#include "../ipc/renderframe.h"
#include "../ipc/renderprotocol.h"
#include "../ipc/transport.h"
#include "../tsf/layeredcandidatewindow.h"

#include <wincodec.h>
#include <windows.h>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <numeric>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace ipc = fcitx::win32::ipc;

namespace {

double qpcMillis() {
    LARGE_INTEGER freq{}, counter{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&counter);
    return static_cast<double>(counter.QuadPart) * 1000.0 /
           static_cast<double>(freq.QuadPart);
}

std::wstring utf8ToWide(std::string_view s) {
    if (s.empty())
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(),
                                      static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                        out.data(), n);
    return out;
}

std::string wideToUtf8(std::wstring_view s) {
    if (s.empty())
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, s.data(),
                                      static_cast<int>(s.size()), nullptr, 0,
                                      nullptr, nullptr);
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                        out.data(), n, nullptr, nullptr);
    return out;
}

bool saveBgraPng(const fs::path &path, const uint8_t *pixels, uint32_t width,
                 uint32_t height, uint32_t stride) {
    IWICImagingFactory *factory = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&factory))) ||
        !factory) {
        return false;
    }
    IWICStream *stream = nullptr;
    IWICBitmapEncoder *encoder = nullptr;
    IWICBitmapFrameEncode *frame = nullptr;
    bool ok = false;
    if (SUCCEEDED(factory->CreateStream(&stream)) &&
        SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
        SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr,
                                         &encoder)) &&
        SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) &&
        SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) &&
        SUCCEEDED(frame->Initialize(nullptr)) &&
        SUCCEEDED(frame->SetSize(width, height))) {
        WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppPBGRA;
        if (SUCCEEDED(frame->SetPixelFormat(&fmt)) &&
            SUCCEEDED(frame->WritePixels(
                height, stride, stride * height,
                const_cast<BYTE *>(pixels))) &&
            SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit())) {
            ok = true;
        }
    }
    if (frame)
        frame->Release();
    if (encoder)
        encoder->Release();
    if (stream)
        stream->Release();
    factory->Release();
    return ok;
}

struct LatencyStats {
    double minMs = 0;
    double p50Ms = 0;
    double p95Ms = 0;
    double p99Ms = 0;
    double maxMs = 0;
    double meanMs = 0;
    size_t over40Ms = 0;
};

LatencyStats computeStats(std::vector<double> samples) {
    assert(!samples.empty());
    std::sort(samples.begin(), samples.end());
    auto pct = [&](double p) {
        const size_t idx = std::min(
            samples.size() - 1,
            static_cast<size_t>(std::ceil(p * samples.size())) - 1);
        return samples[idx];
    };
    LatencyStats s;
    s.minMs = samples.front();
    s.p50Ms = pct(0.50);
    s.p95Ms = pct(0.95);
    s.p99Ms = pct(0.99);
    s.maxMs = samples.back();
    s.meanMs = std::accumulate(samples.begin(), samples.end(), 0.0) /
               static_cast<double>(samples.size());
    s.over40Ms = static_cast<size_t>(std::count_if(
        samples.begin(), samples.end(), [](double v) { return v > 40.0; }));
    return s;
}

void verifyPremultipliedPixels(const ipc::RenderedFrameMetadata &meta,
                               const std::vector<uint8_t> &pixels) {
    assert(meta.widthPx >= 40 && meta.heightPx >= 20);
    assert(pixels.size() ==
           static_cast<size_t>(meta.widthPx) * meta.heightPx * 4U);
    size_t nonTransparent = 0;
    size_t semiTransparent = 0;
    for (size_t i = 0; i < pixels.size(); i += 4) {
        const uint8_t b = pixels[i + 0];
        const uint8_t g = pixels[i + 1];
        const uint8_t r = pixels[i + 2];
        const uint8_t a = pixels[i + 3];
        // Allow at most 1 LSB rounding tolerance in GPU premultiplied output.
        assert(b <= a + 1 && g <= a + 1 && r <= a + 1);
        if (a > 16)
            ++nonTransparent;
        if (a > 0 && a < 255)
            ++semiTransparent;
    }
    // Interior panel must have substantial visible pixels, and rounded corners
    // / shadows / anti-aliased glyphs produce semi-transparent alpha pixels.
    assert(nonTransparent >
           (static_cast<size_t>(meta.widthPx) * meta.heightPx) / 6);
    assert(semiTransparent > 0);
}

} // namespace

int wmain(int argc, wchar_t **argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    assert(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)));

    fs::path rendererExe;
    fs::path builtinSkins;
    fs::path userSkins;
    fs::path outputDir;

    for (int i = 1; i < argc; ++i) {
        const std::wstring_view arg(argv[i]);
        if (arg == L"--renderer" && i + 1 < argc)
            rendererExe = argv[++i];
        else if (arg == L"--builtin-skins" && i + 1 < argc)
            builtinSkins = argv[++i];
        else if (arg == L"--user-skins" && i + 1 < argc)
            userSkins = argv[++i];
        else if (arg == L"--output-dir" && i + 1 < argc)
            outputDir = argv[++i];
    }

    if (rendererExe.empty() || builtinSkins.empty() || outputDir.empty()) {
        std::fprintf(stderr,
                     "Usage: webview_render_bench --renderer <exe> "
                     "--builtin-skins <dir> [--user-skins <dir>] "
                     "--output-dir <dir>\n");
        return 2;
    }

    std::error_code ec;
    fs::create_directories(outputDir, ec);
    if (userSkins.empty()) {
        userSkins = outputDir / "user-skins";
        fs::create_directories(userSkins, ec);
    }

    const fs::path isolatedUserRoot = fs::absolute(outputDir / "user-root");
    fs::create_directories(isolatedUserRoot, ec);
    SetEnvironmentVariableW(L"FCITX5_TEST_USER_ROOT",
                            isolatedUserRoot.c_str());

    const std::wstring pipeName =
        LR"(\\.\pipe\fcitx5-webview-bench-)" +
        std::to_wstring(GetCurrentProcessId()) + L"-" +
        std::to_wstring(GetTickCount64());
    const std::wstring sddl = L"D:P(A;;GA;;;" + ipc::userSid() + L")";
    PSECURITY_DESCRIPTOR sd = nullptr;
    assert(ConvertStringSecurityDescriptorToSecurityDescriptorW(
        sddl.c_str(), SDDL_REVISION_1, &sd, nullptr));
    SECURITY_ATTRIBUTES sa{sizeof(sa), sd, FALSE};
    HANDLE pipe = CreateNamedPipeW(
        pipeName.c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED |
            FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT |
            PIPE_REJECT_REMOTE_CLIENTS,
        1, ipc::kMaxPayloadSize, ipc::kMaxPayloadSize, 0, &sa);
    LocalFree(sd);
    assert(pipe != INVALID_HANDLE_VALUE);

    OVERLAPPED connectOv{};
    connectOv.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    assert(connectOv.hEvent != nullptr);
    const BOOL immediate = ConnectNamedPipe(pipe, &connectOv);
    assert(!immediate && GetLastError() == ERROR_IO_PENDING);

    const double spawnStartMs = qpcMillis();
    std::wstring cmdLine = L"\"" + fs::absolute(rendererExe).wstring() +
                           L"\" --standalone-pipe \"" + pipeName + L"\"";
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    assert(CreateProcessW(fs::absolute(rendererExe).c_str(), cmdLine.data(),
                          nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                          nullptr, &si, &pi));
    CloseHandle(pi.hThread);

    assert(WaitForSingleObject(connectOv.hEvent, 10000) == WAIT_OBJECT_0);
    CloseHandle(connectOv.hEvent);

    ipc::Frame helloFrame;
    assert(ipc::readFrame(pipe, helloFrame, 5000));
    ipc::RendererHelloMsg hello;
    assert(ipc::decodeRendererHello(helloFrame.payload, hello));
    assert(hello.processId == pi.dwProcessId);
    std::printf("[Bench] Renderer connected (PID=%u, WebView2=%s)\n",
                hello.processId, hello.runtimeVersion.c_str());

    // Create shared frame pool and bind clientId=1.
    HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr,
                                        PAGE_READWRITE, 0,
                                        ipc::kRenderPoolTotalBytes, nullptr);
    HANDLE frameEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    assert(section && frameEvent);
    void *initView =
        MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, ipc::kRenderPoolTotalBytes);
    assert(initView != nullptr);
    ipc::initializeFramePoolMemory(initView, ipc::kRenderPoolTotalBytes);
    UnmapViewOfFile(initView);

    HANDLE rendererSection = nullptr;
    HANDLE rendererEvent = nullptr;
    assert(DuplicateHandle(GetCurrentProcess(), section, pi.hProcess,
                           &rendererSection, FILE_MAP_WRITE, FALSE, 0));
    assert(DuplicateHandle(GetCurrentProcess(), frameEvent, pi.hProcess,
                           &rendererEvent, EVENT_MODIFY_STATE | SYNCHRONIZE,
                           FALSE, 0));

    HANDLE readerSection = nullptr;
    HANDLE readerEvent = nullptr;
    assert(DuplicateHandle(GetCurrentProcess(), section, GetCurrentProcess(),
                           &readerSection, FILE_MAP_READ, FALSE, 0));
    assert(DuplicateHandle(GetCurrentProcess(), frameEvent, GetCurrentProcess(),
                           &readerEvent, SYNCHRONIZE, FALSE, 0));

    ipc::FramePoolReader reader;
    assert(reader.attachOwned(readerSection, readerEvent,
                              ipc::kRenderPoolTotalBytes));

    constexpr uint64_t kClientId = 1;
    constexpr uint64_t kContextId = 100;

    ipc::RendererBindClientMsg bindMsg{
        kClientId, reinterpret_cast<ULONG_PTR>(rendererSection),
        reinterpret_cast<ULONG_PTR>(rendererEvent), ipc::kRenderPoolTotalBytes};
    assert(ipc::writeFrame(
        pipe,
        ipc::makeRendererFrame(ipc::RendererMessageType::BindClient,
                               ipc::encodeRendererBindClient(bindMsg)),
        2000));

    auto configureSkin = [&](uint64_t skinRev, const std::string &skinId) {
        const double t0 = qpcMillis();
        ipc::RendererConfigureMsg cfg;
        cfg.skinRevision = skinRev;
        cfg.activeSkinId = skinId;
        cfg.builtinSkinDir = wideToUtf8(fs::absolute(builtinSkins).wstring());
        cfg.userSkinDir = wideToUtf8(fs::absolute(userSkins).wstring());
        cfg.detailedLogging = false;
        assert(ipc::writeFrame(
            pipe,
            ipc::makeRendererFrame(ipc::RendererMessageType::Configure,
                                   ipc::encodeRendererConfigure(cfg)),
            2000));

        for (;;) {
            ipc::Frame statusFrame;
            assert(ipc::readFrame(pipe, statusFrame, 15000));
            if (static_cast<ipc::RendererMessageType>(
                    static_cast<uint16_t>(statusFrame.type)) ==
                ipc::RendererMessageType::Status) {
                ipc::RendererStatusMsg status;
                assert(ipc::decodeRendererStatus(statusFrame.payload, status));
                assert(status.webViewReady && status.rendererError.empty());
                if (status.skinRevision == skinRev) {
                    return qpcMillis() - t0;
                }
            }
        }
    };

    uint64_t skinRev = 1;
    configureSkin(skinRev, "macos-default");
    const double coldStartMs = qpcMillis() - spawnStartMs;
    std::printf("[Bench] Cold start to first WebView skin ready: %.2f ms\n",
                coldStartMs);

    fcitx::LayeredCandidateWindow layeredWindow;
    const RECT anchor{240, 220, 260, 244};
    uint64_t revision = 0;
    uint64_t candGen = 0;
    ipc::RenderedFrameMetadata meta{};
    std::vector<uint8_t> pixels;

    const std::vector<ipc::Candidate> fiveCands = {
        {"你好世界", "1", "nǐ hǎo"},
        {"输入法皮肤", "2", ""},
        {"离屏渲染", "3", "SSR"},
        {"零拷贝共享内存", "4", ""},
        {"丝滑无卡顿", "5", ""}};
    const std::vector<ipc::Candidate> nineCands = {
        {"候选词一", "1", "ping"}, {"候选词二", "2", ""},
        {"候选词三", "3", ""},     {"候选词四", "4", ""},
        {"候选词五", "5", ""},     {"候选词六", "6", ""},
        {"候选词七", "7", ""},     {"候选词八", "8", ""},
        {"候选词九", "9", ""}};

    auto renderOnce = [&](uint32_t dpi, ipc::CandidateLayout layout,
                          const std::vector<ipc::Candidate> &cands,
                          uint32_t selected, double &outRenderMs,
                          double &outEndToEndMs) {
        ++revision;
        ++candGen;
        ResetEvent(reader.eventHandle());

        ipc::RendererUpdateCandidatesMsg upd;
        upd.clientId = kClientId;
        upd.contextId = kContextId;
        upd.revision = revision;
        upd.candidateGeneration = candGen;
        upd.skinRevision = skinRev;
        upd.dpi = dpi;
        upd.layout = layout;
        upd.hasPrev = false;
        upd.hasNext = true;
        upd.selected = selected;
        upd.candidates = cands;

        const double t0 = qpcMillis();
        assert(ipc::writeFrame(
            pipe,
            ipc::makeRendererFrame(ipc::RendererMessageType::UpdateCandidates,
                                   ipc::encodeRendererUpdateCandidates(upd)),
            2000));

        for (;;) {
            const DWORD w = WaitForSingleObject(reader.eventHandle(), 5000);
            assert(w == WAIT_OBJECT_0);
            if (reader.readMatching(kContextId, candGen, meta, pixels,
                                    revision)) {
                break;
            }
        }
        const double t1 = qpcMillis();
        assert(layeredWindow.show(meta, pixels.data(), nullptr, anchor));
        const double t2 = qpcMillis();

        outRenderMs = t1 - t0;
        outEndToEndMs = t2 - t0;
    };

    // Warmup 15 frames so Chromium JIT & DirectComposition settle.
    for (int i = 0; i < 15; ++i) {
        double rMs = 0, eMs = 0;
        renderOnce(96, ipc::CandidateLayout::Vertical, fiveCands,
                   static_cast<uint32_t>(i % 5), rMs, eMs);
    }

    struct Scenario {
        const char *name;
        const char *skinId;
        uint32_t dpi;
        ipc::CandidateLayout layout;
        bool nineItems;
        int iterations;
    };

    std::vector<Scenario> scenarios = {
        {"macos-default_96dpi_vert_5", "macos-default", 96,
         ipc::CandidateLayout::Vertical, false, 60},
        {"macos-default_144dpi_horiz_5", "macos-default", 144,
         ipc::CandidateLayout::Horizontal, false, 60},
        {"win11-fluent_192dpi_vert_9", "win11-fluent", 192,
         ipc::CandidateLayout::Vertical, true, 60},
        {"black-gold_144dpi_horiz_9", "black-gold", 144,
         ipc::CandidateLayout::Horizontal, true, 60},
    };

    // Also include any user skins placed in userSkins directory!
    std::vector<std::string> extraSkinNames;
    for (const auto &entry : fs::directory_iterator(userSkins, ec)) {
        const auto ext = entry.path().extension().string();
        if (entry.is_directory() || ext == ".conf" || ext == ".zip") {
            extraSkinNames.push_back(entry.path().stem().string());
        }
    }
    for (const auto &extra : extraSkinNames) {
        scenarios.push_back({extra.c_str(), extra.c_str(), 144,
                             ipc::CandidateLayout::Horizontal, false, 30});
    }

    std::ofstream reportJson(outputDir / "benchmark_report.json",
                             std::ios::binary);
    reportJson << "{\n  \"runtimeVersion\": \"" << hello.runtimeVersion
               << "\",\n  \"coldStartMs\": " << coldStartMs
               << ",\n  \"scenarios\": [\n";

    std::string currentSkin = "macos-default";
    for (size_t sIdx = 0; sIdx < scenarios.size(); ++sIdx) {
        const auto &sc = scenarios[sIdx];
        double skinSwitchMs = 0.0;
        if (currentSkin != sc.skinId) {
            ++skinRev;
            skinSwitchMs = configureSkin(skinRev, sc.skinId);
            currentSkin = sc.skinId;
            // 3 warmup frames after skin or DPI switch
            for (int w = 0; w < 3; ++w) {
                double r = 0, e = 0;
                renderOnce(sc.dpi, sc.layout,
                           sc.nineItems ? nineCands : fiveCands, 0, r, e);
            }
        } else {
            double r = 0, e = 0;
            renderOnce(sc.dpi, sc.layout, sc.nineItems ? nineCands : fiveCands,
                       0, r, e);
        }

        std::vector<double> renderSamples;
        std::vector<double> e2eSamples;
        renderSamples.reserve(static_cast<size_t>(sc.iterations));
        e2eSamples.reserve(static_cast<size_t>(sc.iterations));

        const auto &candSet = sc.nineItems ? nineCands : fiveCands;
        for (int iter = 0; iter < sc.iterations; ++iter) {
            double rMs = 0, eMs = 0;
            renderOnce(sc.dpi, sc.layout, candSet,
                       static_cast<uint32_t>(iter % candSet.size()), rMs, eMs);
            renderSamples.push_back(rMs);
            e2eSamples.push_back(eMs);
        }

        verifyPremultipliedPixels(meta, pixels);
        assert(meta.candidateRectCount == candSet.size());
        for (size_t i = 0; i < candSet.size(); ++i) {
            const auto &r = meta.candidateRects[i];
            assert(!r.empty() && r.left >= 0 && r.top >= 0 &&
                   static_cast<uint32_t>(r.right) <= meta.widthPx &&
                   static_cast<uint32_t>(r.bottom) <= meta.heightPx);
        }
        assert((meta.hitFlags & ipc::kRenderHitNextEnabled) != 0 &&
               !meta.nextPageRect.empty());
        assert((meta.hitFlags & ipc::kRenderHitPrevEnabled) == 0);
        if (std::string_view(sc.skinId) == "win11-fluent") {
            assert((meta.hitFlags & ipc::kRenderHitHoverSupported) != 0);
        } else if (std::string_view(sc.skinId) == "macos-default" ||
                   std::string_view(sc.skinId) == "black-gold") {
            assert((meta.hitFlags & ipc::kRenderHitHoverSupported) == 0);
        }
        const fs::path pngPath =
            outputDir / (std::string("sample_") + sc.name + ".png");
        assert(saveBgraPng(pngPath, pixels.data(), meta.widthPx, meta.heightPx,
                           meta.strideBytes));

        const auto rStats = computeStats(renderSamples);
        const auto eStats = computeStats(e2eSamples);
        std::printf(
            "[Bench] %-30s | size=%4ux%-3u inset=(%u,%u,%u,%u) | "
            "SSR P50=%5.2fms P95=%5.2fms P99=%5.2fms | "
            "E2E+ULW P50=%5.2fms P95=%5.2fms P99=%5.2fms max=%5.2fms "
            "(>40ms: %zu/%d)\n",
            sc.name, meta.widthPx, meta.heightPx, meta.contentInsetLeftPx,
            meta.contentInsetTopPx, meta.contentInsetRightPx,
            meta.contentInsetBottomPx, rStats.p50Ms, rStats.p95Ms, rStats.p99Ms,
            eStats.p50Ms, eStats.p95Ms, eStats.p99Ms, eStats.maxMs,
            eStats.over40Ms, sc.iterations);

        reportJson << "    {\n"
                   << "      \"name\": \"" << sc.name << "\",\n"
                   << "      \"skin\": \"" << sc.skinId << "\",\n"
                   << "      \"skinSwitchMs\": " << skinSwitchMs << ",\n"
                   << "      \"dpi\": " << sc.dpi << ",\n"
                   << "      \"widthPx\": " << meta.widthPx << ",\n"
                   << "      \"heightPx\": " << meta.heightPx << ",\n"
                   << "      \"e2eP50Ms\": " << eStats.p50Ms << ",\n"
                   << "      \"e2eP95Ms\": " << eStats.p95Ms << ",\n"
                   << "      \"e2eP99Ms\": " << eStats.p99Ms << ",\n"
                   << "      \"e2eMaxMs\": " << eStats.maxMs << ",\n"
                   << "      \"over40MsCount\": " << eStats.over40Ms << "\n"
                   << "    }" << (sIdx + 1 < scenarios.size() ? "," : "")
                   << "\n";

        // Verify steady-state latency stays comfortably within smooth SLO.
        assert(eStats.p50Ms < 25.0);
        assert(eStats.p95Ms < 40.0);
    }

    // Burst coalescing test: fire 12 rapid updates back-to-back without waiting,
    // then verify the final revision arrives cleanly without backlog stall!
    const double burstStartMs = qpcMillis();
    ResetEvent(reader.eventHandle());
    for (int b = 0; b < 12; ++b) {
        ++revision;
        ++candGen;
        ipc::RendererUpdateCandidatesMsg upd;
        upd.clientId = kClientId;
        upd.contextId = kContextId;
        upd.revision = revision;
        upd.candidateGeneration = candGen;
        upd.skinRevision = skinRev;
        upd.dpi = 144;
        upd.layout = ipc::CandidateLayout::Horizontal;
        upd.selected = static_cast<uint32_t>(b % fiveCands.size());
        upd.candidates = fiveCands;
        assert(ipc::writeFrame(
            pipe,
            ipc::makeRendererFrame(ipc::RendererMessageType::UpdateCandidates,
                                   ipc::encodeRendererUpdateCandidates(upd)),
            2000));
    }
    for (;;) {
        assert(WaitForSingleObject(reader.eventHandle(), 5000) ==
               WAIT_OBJECT_0);
        if (reader.readMatching(kContextId, candGen, meta, pixels, revision)) {
            break;
        }
    }
    const double burstSettleMs = qpcMillis() - burstStartMs;
    std::printf("[Bench] 12-keystroke burst coalesced to latest frame in %.2f ms\n",
                burstSettleMs);
    assert(burstSettleMs < 80.0);

    // Hover highlight end-to-end check on win11-fluent (HoverBehavior=Add).
    ++skinRev;
    configureSkin(skinRev, "win11-fluent");
    double hoverBaseRenderMs = 0, hoverBaseE2eMs = 0;
    renderOnce(144, ipc::CandidateLayout::Vertical, fiveCands, 0,
               hoverBaseRenderMs, hoverBaseE2eMs);
    assert((meta.hitFlags & ipc::kRenderHitHoverSupported) != 0);
    assert(meta.candidateRectCount == fiveCands.size());
    const auto baseMeta = meta;
    const auto basePixels = pixels;
    const auto targetRect = baseMeta.candidateRects[2];
    assert(!targetRect.empty());

    auto countChangedPixelsInRect =
        [](const ipc::RenderedFrameMetadata &aMeta,
           const std::vector<uint8_t> &aPx,
           const ipc::RenderedFrameMetadata &bMeta,
           const std::vector<uint8_t> &bPx,
           const ipc::RenderHitRect &rect) -> size_t {
        if (aMeta.widthPx != bMeta.widthPx || aMeta.heightPx != bMeta.heightPx)
            return 0;
        size_t changed = 0;
        for (int32_t y = rect.top; y < rect.bottom; ++y) {
            for (int32_t x = rect.left; x < rect.right; ++x) {
                const size_t off =
                    (static_cast<size_t>(y) * aMeta.widthPx +
                     static_cast<size_t>(x)) *
                    4U;
                if (std::memcmp(&aPx[off], &bPx[off], 4) != 0)
                    ++changed;
            }
        }
        return changed;
    };

    ResetEvent(reader.eventHandle());
    ipc::RendererHoverCandidateMsg hoverOn{
        kClientId, kContextId, candGen, ipc::CandidateHoverTarget::Candidate, 2,
        1};
    assert(ipc::writeFrame(
        pipe,
        ipc::makeRendererFrame(ipc::RendererMessageType::HoverCandidate,
                               ipc::encodeRendererHoverCandidate(hoverOn)),
        2000));
    for (;;) {
        assert(WaitForSingleObject(reader.eventHandle(), 5000) ==
               WAIT_OBJECT_0);
        if (reader.readMatching(kContextId, candGen, meta, pixels, revision) &&
            meta.hoverSerial == 1) {
            break;
        }
    }
    const size_t hoveredDiff =
        countChangedPixelsInRect(baseMeta, basePixels, meta, pixels, targetRect);
    std::printf("[Bench] win11-fluent hover highlight changed %zu pixels in candidate #2\n",
                hoveredDiff);
    assert(hoveredDiff > 50);

    ResetEvent(reader.eventHandle());
    ipc::RendererHoverCandidateMsg hoverOff{
        kClientId, kContextId, candGen, ipc::CandidateHoverTarget::None, 0, 2};
    assert(ipc::writeFrame(
        pipe,
        ipc::makeRendererFrame(ipc::RendererMessageType::HoverCandidate,
                               ipc::encodeRendererHoverCandidate(hoverOff)),
        2000));
    for (;;) {
        assert(WaitForSingleObject(reader.eventHandle(), 5000) ==
               WAIT_OBJECT_0);
        if (reader.readMatching(kContextId, candGen, meta, pixels, revision) &&
            meta.hoverSerial == 2) {
            break;
        }
    }
    const size_t clearedDiff =
        countChangedPixelsInRect(baseMeta, basePixels, meta, pixels, targetRect);
    std::printf("[Bench] win11-fluent hover clear diff from base = %zu pixels\n",
                clearedDiff);
    assert(clearedDiff == 0);

    reportJson << "  ],\n  \"burst12SettleMs\": " << burstSettleMs << "\n}\n";
    reportJson.close();

    layeredWindow.hide();
    reader.close();
    CloseHandle(section);
    CloseHandle(frameEvent);
    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);

    // Closing the pipe should cause Fcitx5Renderer.exe to exit cleanly on its own!
    assert(WaitForSingleObject(pi.hProcess, 5000) == WAIT_OBJECT_0);
    CloseHandle(pi.hProcess);
    CoUninitialize();

    std::puts("[Bench] PASS: All WebView2 SSR skins, DPIs, alpha checks, and latency SLOs verified.");
    return 0;
}
