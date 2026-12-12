#include "windowsrender.h"
#include "../win32/ipc/diagnostic_log.h"
#include "../win32/ipc/installation.h"
#include "../win32/ipc/pipeidentity.h"
#include "../win32/ipc/service.h"
#include <algorithm>
#include <vector>

namespace fcitx::win32 {
namespace {

namespace fs = std::filesystem;

std::string pathToUtf8(const fs::path &path) {
    const auto u8 = path.generic_u8string();
    return {reinterpret_cast<const char *>(u8.data()), u8.size()};
}

bool validVersionValue(HKEY root, const wchar_t *subkey) {
    wchar_t pv[128]{};
    DWORD size = sizeof(pv);
    if (RegGetValueW(root, subkey, L"pv", RRF_RT_REG_SZ, nullptr, pv, &size) !=
        ERROR_SUCCESS) {
        return false;
    }
    const std::wstring_view v(pv);
    return !v.empty() && v != L"0.0.0.0";
}

} // namespace

bool WindowsRenderCoordinator::detectWebView2Runtime() {
    static constexpr wchar_t kClientGuid[] =
        L"{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}";
    const std::wstring machineSubkey =
        std::wstring(L"SOFTWARE\\WOW6432Node\\Microsoft\\EdgeUpdate\\Clients\\") +
        kClientGuid;
    const std::wstring nativeMachineSubkey =
        std::wstring(L"SOFTWARE\\Microsoft\\EdgeUpdate\\Clients\\") +
        kClientGuid;
    const std::wstring userSubkey =
        std::wstring(L"Software\\Microsoft\\EdgeUpdate\\Clients\\") +
        kClientGuid;
    return validVersionValue(HKEY_LOCAL_MACHINE, machineSubkey.c_str()) ||
           validVersionValue(HKEY_LOCAL_MACHINE, nativeMachineSubkey.c_str()) ||
           validVersionValue(HKEY_CURRENT_USER, userSubkey.c_str());
}

WindowsRenderCoordinator::WindowsRenderCoordinator() {
    std::wstring modulePath(32768, L'\0');
    const auto len = GetModuleFileNameW(nullptr, modulePath.data(),
                                        static_cast<DWORD>(modulePath.size()));
    if (len > 0 && len < modulePath.size()) {
        modulePath.resize(len);
        rootDir_ = fs::path(modulePath).parent_path().parent_path();
        rendererExe_ = rootDir_ / "render" / "Fcitx5Renderer.exe";
        builtinSkinDir_ = rootDir_ / "share" / "fcitx5" / "skins";
    }
    userSkinDir_ = skin::defaultUserSkinDirectory();
    runtimeAvailable_ = detectWebView2Runtime();
}

WindowsRenderCoordinator::~WindowsRenderCoordinator() { stop(); }

void WindowsRenderCoordinator::start(ipc::CandidateRenderMode initialMode,
                                     const std::string &initialSkin,
                                     bool detailedLogging) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (acceptThread_.joinable())
            return;
        stopping_ = false;
        configuredMode_ = initialMode;
        if (ipc::validSkinId(initialSkin))
            activeSkinId_ = initialSkin;
        detailedLogging_ = detailedLogging;
        runtimeAvailable_ = detectWebView2Runtime();
        stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        disconnectRendererEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!stopEvent_ || !disconnectRendererEvent_)
            return;
    }
    acceptThread_ = std::thread([this]() { acceptLoop(); });
    if (initialMode == ipc::CandidateRenderMode::WebView) {
        std::lock_guard<std::mutex> lock(mutex_);
        ensureRendererLaunched(false);
    }
}

void WindowsRenderCoordinator::stop() {
    stopping_ = true;
    if (stopEvent_)
        SetEvent(stopEvent_);
    if (disconnectRendererEvent_)
        SetEvent(disconnectRendererEvent_);
    sendCv_.notify_all();
    if (acceptThread_.joinable())
        acceptThread_.join();
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto &[_, ch] : clients_)
        closeChannelHandles(ch);
    clients_.clear();
    if (stopEvent_) {
        CloseHandle(stopEvent_);
        stopEvent_ = nullptr;
    }
    if (disconnectRendererEvent_) {
        CloseHandle(disconnectRendererEvent_);
        disconnectRendererEvent_ = nullptr;
    }
}

void WindowsRenderCoordinator::closeChannelHandles(ClientChannel &channel) {
    if (channel.headerView) {
        UnmapViewOfFile(channel.headerView);
        channel.headerView = nullptr;
    }
    if (channel.event) {
        CloseHandle(channel.event);
        channel.event = nullptr;
    }
    if (channel.section) {
        CloseHandle(channel.section);
        channel.section = nullptr;
    }
}

void WindowsRenderCoordinator::applySettings(ipc::CandidateRenderMode mode,
                                             const std::string &activeSkin,
                                             bool detailedLogging,
                                             bool explicitTrigger) {
    std::lock_guard<std::mutex> lock(mutex_);
    runtimeAvailable_ = detectWebView2Runtime();
    const bool skinChanged =
        ipc::validSkinId(activeSkin) && activeSkin != activeSkinId_;
    const bool modeChanged = mode != configuredMode_;
    const bool loggingChanged = detailedLogging != detailedLogging_;
    configuredMode_ = mode;
    if (ipc::validSkinId(activeSkin))
        activeSkinId_ = activeSkin;
    detailedLogging_ = detailedLogging;
    if (skinChanged || modeChanged)
        ++skinRevision_;

    if (configuredMode_ == ipc::CandidateRenderMode::DirectWrite) {
        rendererWebViewReady_ = false;
        loadedSkinId_.clear();
        rendererError_.clear();
        lastPublishedVisual_.reset();
        latestCandidateHover_.reset();
        if (disconnectRendererEvent_)
            SetEvent(disconnectRendererEvent_);
        sendCv_.notify_all();
        return;
    }

    if (disconnectRendererEvent_ && !rendererConnected_)
        ResetEvent(disconnectRendererEvent_);

    if (rendererConnected_) {
        if (explicitTrigger || modeChanged || skinChanged || loggingChanged) {
            configDirty_ = true;
            lastPublishedVisual_.reset();
            latestCandidateHover_.reset();
            sendCv_.notify_all();
        }
    } else {
        ensureRendererLaunched(explicitTrigger);
    }
}

void WindowsRenderCoordinator::ensureRendererLaunched(bool explicitTrigger) {
    if (stopping_ || configuredMode_ != ipc::CandidateRenderMode::WebView)
        return;
    if (!runtimeAvailable_) {
        rendererError_ = "Microsoft Edge WebView2 Runtime is not installed.";
        return;
    }
    std::error_code ec;
    if (rendererExe_.empty() || !fs::exists(rendererExe_, ec)) {
        rendererError_ = "Fcitx5Renderer.exe is missing from installation.";
        return;
    }
    if (!ipc::serviceAutoStartAllowed())
        return;
    const auto now = GetTickCount64();
    if (!explicitTrigger && lastLaunchTick_ && now >= lastLaunchTick_ &&
        now - lastLaunchTick_ < 5000) {
        return;
    }
    lastLaunchTick_ = now;
    try {
        ipc::launchServiceExecutable(rendererExe_, true);
        rendererError_.clear();
    } catch (const std::exception &ex) {
        rendererError_ = ex.what();
    }
}

ipc::CandidateRenderMode WindowsRenderCoordinator::activeRenderMode() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (configuredMode_ == ipc::CandidateRenderMode::WebView &&
        rendererConnected_ && rendererWebViewReady_) {
        return ipc::CandidateRenderMode::WebView;
    }
    return ipc::CandidateRenderMode::DirectWrite;
}

uint64_t WindowsRenderCoordinator::skinRevision() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return skinRevision_;
}

ipc::SkinsReply WindowsRenderCoordinator::skinsSnapshot() const {
    ipc::SkinsReply reply;
    std::string activeSkin;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        reply.userDirectory = pathToUtf8(userSkinDir_);
        reply.webViewRuntimeAvailable = detectWebView2Runtime();
        reply.rendererRunning = rendererConnected_ && rendererWebViewReady_;
        reply.activeSkinId = activeSkinId_;
        reply.loadedSkinId = loadedSkinId_;
        reply.rendererError = rendererError_;
        activeSkin =
            !loadedSkinId_.empty() ? loadedSkinId_ : activeSkinId_;
    }
    reply.skins =
        skin::discoverSkins(builtinSkinDir_, userSkinDir_, activeSkin);
    return reply;
}

void WindowsRenderCoordinator::registerClientProcess(uint64_t clientId,
                                                     ULONG processId) {
    if (!clientId || !processId)
        return;
    std::lock_guard<std::mutex> lock(mutex_);
    clients_[clientId].processId = processId;
}

void WindowsRenderCoordinator::detachClient(uint64_t clientId) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = clients_.find(clientId);
    if (it == clients_.end())
        return;
    const bool hadSection = it->second.section != nullptr;
    closeChannelHandles(it->second);
    clients_.erase(it);
    if (latestCandidateUpdate_ &&
        latestCandidateUpdate_->clientId == clientId) {
        latestCandidateUpdate_.reset();
    }
    if (lastPublishedVisual_ && lastPublishedVisual_->clientId == clientId) {
        lastPublishedVisual_.reset();
    }
    if (latestCandidateHover_ && latestCandidateHover_->clientId == clientId) {
        latestCandidateHover_.reset();
    }
    if (hadSection && rendererConnected_) {
        controlQueue_.push_back(ipc::makeRendererFrame(
            ipc::RendererMessageType::UnbindClient,
            ipc::encodeRendererUnbindClient(clientId)));
        sendCv_.notify_all();
    }
}

bool WindowsRenderCoordinator::duplicateChannelForRenderer(
    ULONG rendererPid, uint64_t clientId, const ClientChannel &channel,
    ipc::RendererBindClientMsg &outMsg) {
    if (!rendererPid || !channel.section || !channel.event)
        return false;
    HANDLE rendererProc = OpenProcess(PROCESS_DUP_HANDLE, FALSE, rendererPid);
    if (!rendererProc)
        return false;
    HANDLE dupSection = nullptr;
    HANDLE dupEvent = nullptr;
    const BOOL okSection = DuplicateHandle(
        GetCurrentProcess(), channel.section, rendererProc, &dupSection,
        FILE_MAP_WRITE, FALSE, 0);
    const BOOL okEvent =
        okSection &&
        DuplicateHandle(GetCurrentProcess(), channel.event, rendererProc,
                        &dupEvent, EVENT_MODIFY_STATE | SYNCHRONIZE, FALSE, 0);
    if (!okSection || !okEvent) {
        if (dupSection) {
            HANDLE cleanup = nullptr;
            if (DuplicateHandle(rendererProc, dupSection, GetCurrentProcess(),
                                &cleanup, 0, FALSE, DUPLICATE_CLOSE_SOURCE))
                CloseHandle(cleanup);
        }
        CloseHandle(rendererProc);
        return false;
    }
    CloseHandle(rendererProc);
    outMsg.clientId = clientId;
    outMsg.sectionHandle = reinterpret_cast<ULONG_PTR>(dupSection);
    outMsg.eventHandle = reinterpret_cast<ULONG_PTR>(dupEvent);
    outMsg.totalBytes = ipc::kRenderPoolTotalBytes;
    return true;
}

bool WindowsRenderCoordinator::attachChannel(
    uint64_t clientId, const ipc::RenderChannelRequest &request,
    ipc::RenderChannelReply &reply) {
    reply = {};
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = clients_.find(clientId);
    if (it == clients_.end() || !it->second.processId)
        return false;

    auto &ch = it->second;
    const uint32_t newDpi = std::clamp(request.dpi, 48U, 384U);
    const bool dpiChanged = ch.dpi != newDpi;
    ch.dpi = newDpi;

    if (configuredMode_ == ipc::CandidateRenderMode::WebView &&
        !rendererConnected_) {
        ensureRendererLaunched(false);
    }

    const bool createdChannel = !ch.section || !ch.event;
    if (createdChannel) {
        closeChannelHandles(ch);
        ch.section =
            CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                               ipc::kRenderPoolTotalBytes, nullptr);
        if (!ch.section)
            return true;
        ch.event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!ch.event) {
            closeChannelHandles(ch);
            return true;
        }
        ch.headerView = static_cast<uint8_t *>(MapViewOfFile(
            ch.section, FILE_MAP_WRITE, 0, 0, ipc::kRenderPoolTotalBytes));
        if (!ch.headerView) {
            closeChannelHandles(ch);
            return true;
        }
        ipc::initializeFramePoolMemory(ch.headerView,
                                       ipc::kRenderPoolTotalBytes);
        UnmapViewOfFile(ch.headerView);
        ch.headerView = nullptr;

        if (rendererConnected_ && rendererPid_) {
            ipc::RendererBindClientMsg bindMsg;
            if (duplicateChannelForRenderer(rendererPid_, clientId, ch,
                                            bindMsg)) {
                controlQueue_.push_back(ipc::makeRendererFrame(
                    ipc::RendererMessageType::BindClient,
                    ipc::encodeRendererBindClient(bindMsg)));
                sendCv_.notify_all();
            }
        }
    }

    HANDLE clientProc = OpenProcess(PROCESS_DUP_HANDLE, FALSE, ch.processId);
    if (!clientProc)
        return true;
    HANDLE clientSection = nullptr;
    HANDLE clientEvent = nullptr;
    const BOOL okSec =
        DuplicateHandle(GetCurrentProcess(), ch.section, clientProc,
                        &clientSection, FILE_MAP_READ, FALSE, 0);
    const BOOL okEvt =
        okSec && DuplicateHandle(GetCurrentProcess(), ch.event, clientProc,
                                 &clientEvent, SYNCHRONIZE, FALSE, 0);
    if (!okSec || !okEvt) {
        if (clientSection) {
            HANDLE cleanup = nullptr;
            if (DuplicateHandle(clientProc, clientSection, GetCurrentProcess(),
                                &cleanup, 0, FALSE, DUPLICATE_CLOSE_SOURCE))
                CloseHandle(cleanup);
        }
        CloseHandle(clientProc);
        return true;
    }
    CloseHandle(clientProc);

    if (createdChannel || dpiChanged) {
        if (lastPublishedVisual_ &&
            lastPublishedVisual_->clientId == clientId) {
            lastPublishedVisual_.reset();
        }
    }

    reply.available = true;
    reply.sectionHandle = reinterpret_cast<ULONG_PTR>(clientSection);
    reply.eventHandle = reinterpret_cast<ULONG_PTR>(clientEvent);
    reply.totalBytes = ipc::kRenderPoolTotalBytes;
    reply.skinRevision = skinRevision_;
    return true;
}

void WindowsRenderCoordinator::publishCandidateUpdate(
    uint64_t clientId, uint64_t contextId, const ipc::KeyReply &reply,
    bool force) {
    if (reply.candidates.empty()) {
        publishCandidateClear(clientId, contextId);
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (configuredMode_ != ipc::CandidateRenderMode::WebView)
        return;
    if (!rendererConnected_) {
        ensureRendererLaunched(false);
        return;
    }
    const auto it = clients_.find(clientId);
    if (it == clients_.end() || !it->second.section || !it->second.event) {
        return;
    }
    const uint32_t dpi = it->second.dpi;

    PublishedVisualState visual;
    visual.clientId = clientId;
    visual.contextId = contextId;
    visual.candidateGeneration = reply.candidateGeneration;
    visual.skinRevision = skinRevision_;
    visual.dpi = dpi;
    visual.layout = reply.candidateLayout;
    visual.hasPrev = reply.hasPrev;
    visual.hasNext = reply.hasNext;
    visual.selected = reply.selected;
    visual.candidates = reply.candidates;
    if (!force && lastPublishedVisual_ && *lastPublishedVisual_ == visual) {
        return;
    }
    lastPublishedVisual_ = std::move(visual);

    ipc::RendererUpdateCandidatesMsg msg;
    msg.clientId = clientId;
    msg.contextId = contextId;
    msg.revision = reply.revision;
    msg.candidateGeneration = reply.candidateGeneration;
    msg.skinRevision = skinRevision_;
    msg.dpi = dpi;
    msg.layout = reply.candidateLayout;
    msg.hasPrev = reply.hasPrev;
    msg.hasNext = reply.hasNext;
    msg.selected = reply.selected;
    msg.candidates = reply.candidates;
    latestCandidateUpdate_ = std::move(msg);
    latestCandidateClear_.reset();
    latestCandidateHover_.reset();
    sendCv_.notify_all();
}

void WindowsRenderCoordinator::publishCandidateClear(uint64_t clientId,
                                                     uint64_t contextId) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (lastPublishedVisual_ && lastPublishedVisual_->clientId == clientId &&
        lastPublishedVisual_->contextId == contextId) {
        lastPublishedVisual_.reset();
    }
    if (latestCandidateHover_ && latestCandidateHover_->clientId == clientId &&
        latestCandidateHover_->contextId == contextId) {
        latestCandidateHover_.reset();
    }
    if (!rendererConnected_)
        return;
    if (latestCandidateUpdate_ &&
        latestCandidateUpdate_->clientId == clientId &&
        latestCandidateUpdate_->contextId == contextId) {
        latestCandidateUpdate_.reset();
    }
    latestCandidateClear_ = ipc::RendererClearCandidatesMsg{clientId, contextId};
    sendCv_.notify_all();
}

void WindowsRenderCoordinator::publishCandidateHover(
    uint64_t clientId, uint64_t contextId, uint64_t candidateGeneration,
    ipc::CandidateHoverTarget target, uint32_t index, uint32_t hoverSerial) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (configuredMode_ != ipc::CandidateRenderMode::WebView ||
        !rendererConnected_ || !rendererWebViewReady_)
        return;
    const auto it = clients_.find(clientId);
    if (it == clients_.end() || !it->second.section || !it->second.event)
        return;
    latestCandidateHover_ = ipc::RendererHoverCandidateMsg{
        clientId, contextId, candidateGeneration, target, index, hoverSerial};
    sendCv_.notify_all();
}

void WindowsRenderCoordinator::invalidatePublishedVisual() {
    std::lock_guard<std::mutex> lock(mutex_);
    lastPublishedVisual_.reset();
}

void WindowsRenderCoordinator::acceptLoop() {
    const auto name = ipc::renderPipeName();
    if (name.empty())
        return;
    ipc::ServiceSecurity security;
    while (!stopping_) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (disconnectRendererEvent_ &&
                configuredMode_ == ipc::CandidateRenderMode::WebView) {
                ResetEvent(disconnectRendererEvent_);
            }
        }
        HANDLE pipe = CreateNamedPipeW(
            name.c_str(),
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED |
                FILE_FLAG_FIRST_PIPE_INSTANCE,
            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT |
                PIPE_REJECT_REMOTE_CLIENTS,
            1, ipc::kMaxPayloadSize, ipc::kMaxPayloadSize, 0, security.get());
        if (pipe == INVALID_HANDLE_VALUE) {
            if (WaitForSingleObject(stopEvent_, 200) == WAIT_OBJECT_0)
                break;
            continue;
        }
        OVERLAPPED connectOv{};
        connectOv.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!connectOv.hEvent) {
            CloseHandle(pipe);
            break;
        }
        const BOOL immediate = ConnectNamedPipe(pipe, &connectOv);
        const DWORD err = immediate ? ERROR_SUCCESS : GetLastError();
        bool connected = immediate || err == ERROR_PIPE_CONNECTED;
        if (!connected && err == ERROR_IO_PENDING) {
            HANDLE waits[2] = {connectOv.hEvent, stopEvent_};
            const DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
            if (w == WAIT_OBJECT_0) {
                DWORD transferred = 0;
                connected =
                    GetOverlappedResult(pipe, &connectOv, &transferred, FALSE) !=
                    FALSE;
            } else {
                CancelIoEx(pipe, &connectOv);
                DWORD transferred = 0;
                GetOverlappedResult(pipe, &connectOv, &transferred, TRUE);
            }
        }
        CloseHandle(connectOv.hEvent);

        if (!connected || stopping_) {
            CloseHandle(pipe);
            continue;
        }

        const auto host = ipc::uacLoginIdentity();
        ipc::ClientEnvironment caller;
        const auto decision =
            ipc::authorizedPipeClient(pipe, host, caller, false);
        ULONG peerPid = 0;
        bool verified =
            decision.match == ipc::PipeLoginMatch::ExactLogin &&
            GetNamedPipeClientProcessId(pipe, &peerPid) && peerPid != 0;
        if (verified && !rendererExe_.empty()) {
            HANDLE proc = OpenProcess(
                PROCESS_QUERY_LIMITED_INFORMATION | READ_CONTROL, FALSE,
                peerPid);
            if (proc) {
                std::wstring image(32768, L'\0');
                DWORD sz = static_cast<DWORD>(image.size());
                verified =
                    QueryFullProcessImageNameW(proc, 0, image.data(), &sz) &&
                    ipc::sameInstallationPath(
                        fs::path(std::wstring_view(image.data(), sz)),
                        rendererExe_);
                CloseHandle(proc);
            } else {
                verified = false;
            }
        }
        if (!verified) {
            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
            continue;
        }

        handleRendererSession(pipe, peerPid);
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
    }
}

void WindowsRenderCoordinator::handleRendererSession(HANDLE pipe,
                                                     ULONG rendererPid) {
    ipc::Frame helloFrame;
    if (!ipc::readFrame(pipe, helloFrame, 2000, stopEvent_, 4096) ||
        static_cast<ipc::RendererMessageType>(
            static_cast<uint16_t>(helloFrame.type)) !=
            ipc::RendererMessageType::Hello) {
        return;
    }
    ipc::RendererHelloMsg hello;
    if (!ipc::decodeRendererHello(helloFrame.payload, hello) ||
        hello.processId != rendererPid) {
        return;
    }

    std::atomic_bool sessionEnded{false};
    HANDLE sessionStop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!sessionStop)
        return;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (configuredMode_ != ipc::CandidateRenderMode::WebView) {
            CloseHandle(sessionStop);
            return;
        }
        rendererConnected_ = true;
        rendererWebViewReady_ = false;
        rendererPid_ = rendererPid;
        controlQueue_.clear();
        lastPublishedVisual_.reset();

        ipc::RendererConfigureMsg cfg;
        cfg.skinRevision = skinRevision_;
        cfg.activeSkinId = activeSkinId_;
        cfg.builtinSkinDir = pathToUtf8(builtinSkinDir_);
        cfg.userSkinDir = pathToUtf8(userSkinDir_);
        cfg.detailedLogging = detailedLogging_;
        controlQueue_.push_back(ipc::makeRendererFrame(
            ipc::RendererMessageType::Configure,
            ipc::encodeRendererConfigure(cfg)));
        configDirty_ = false;

        for (const auto &[clientId, ch] : clients_) {
            if (!ch.section || !ch.event)
                continue;
            ipc::RendererBindClientMsg bindMsg;
            if (duplicateChannelForRenderer(rendererPid, clientId, ch,
                                            bindMsg)) {
                controlQueue_.push_back(ipc::makeRendererFrame(
                    ipc::RendererMessageType::BindClient,
                    ipc::encodeRendererBindClient(bindMsg)));
            }
        }
    }

    std::thread writer([this, pipe, sessionStop, &sessionEnded]() {
        while (!stopping_ && !sessionEnded.load(std::memory_order_acquire)) {
            std::vector<ipc::Frame> batch;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                sendCv_.wait_for(lock, std::chrono::milliseconds(100), [&]() {
                    return stopping_ ||
                           sessionEnded.load(std::memory_order_acquire) ||
                           WaitForSingleObject(disconnectRendererEvent_, 0) ==
                               WAIT_OBJECT_0 ||
                           configDirty_ || !controlQueue_.empty() ||
                           latestCandidateClear_.has_value() ||
                           latestCandidateUpdate_.has_value() ||
                           latestCandidateHover_.has_value();
                });
                if (stopping_ || sessionEnded.load(std::memory_order_acquire) ||
                    WaitForSingleObject(disconnectRendererEvent_, 0) ==
                        WAIT_OBJECT_0) {
                    break;
                }
                if (configDirty_) {
                    ipc::RendererConfigureMsg cfg;
                    cfg.skinRevision = skinRevision_;
                    cfg.activeSkinId = activeSkinId_;
                    cfg.builtinSkinDir = pathToUtf8(builtinSkinDir_);
                    cfg.userSkinDir = pathToUtf8(userSkinDir_);
                    cfg.detailedLogging = detailedLogging_;
                    batch.push_back(ipc::makeRendererFrame(
                        ipc::RendererMessageType::Configure,
                        ipc::encodeRendererConfigure(cfg)));
                    configDirty_ = false;
                }
                while (!controlQueue_.empty()) {
                    batch.push_back(std::move(controlQueue_.front()));
                    controlQueue_.pop_front();
                }
                if (latestCandidateClear_) {
                    batch.push_back(ipc::makeRendererFrame(
                        ipc::RendererMessageType::ClearCandidates,
                        ipc::encodeRendererClearCandidates(
                            *latestCandidateClear_)));
                    latestCandidateClear_.reset();
                }
                if (latestCandidateUpdate_) {
                    batch.push_back(ipc::makeRendererFrame(
                        ipc::RendererMessageType::UpdateCandidates,
                        ipc::encodeRendererUpdateCandidates(
                            *latestCandidateUpdate_)));
                    latestCandidateUpdate_.reset();
                }
                if (latestCandidateHover_) {
                    batch.push_back(ipc::makeRendererFrame(
                        ipc::RendererMessageType::HoverCandidate,
                        ipc::encodeRendererHoverCandidate(
                            *latestCandidateHover_)));
                    latestCandidateHover_.reset();
                }
            }
            for (const auto &frame : batch) {
                if (!ipc::writeFrame(pipe, frame, 1000, sessionStop)) {
                    sessionEnded.store(true, std::memory_order_release);
                    SetEvent(sessionStop);
                    break;
                }
            }
        }
        sessionEnded.store(true, std::memory_order_release);
        SetEvent(sessionStop);
    });

    // Reader loop on current accept thread (since nMaxInstances == 1).
    ipc::Frame incoming;
    while (!stopping_ && !sessionEnded.load(std::memory_order_acquire)) {
        if (WaitForSingleObject(disconnectRendererEvent_, 0) == WAIT_OBJECT_0)
            break;
        if (!ipc::readFrame(pipe, incoming, INFINITE, sessionStop, 65536)) {
            break;
        }
        if (static_cast<ipc::RendererMessageType>(
                static_cast<uint16_t>(incoming.type)) ==
            ipc::RendererMessageType::Status) {
            ipc::RendererStatusMsg status;
            if (ipc::decodeRendererStatus(incoming.payload, status)) {
                std::lock_guard<std::mutex> lock(mutex_);
                rendererWebViewReady_ = status.webViewReady;
                loadedSkinId_ = status.loadedSkinId;
                rendererError_ = status.rendererError;
                if (diagnostic::coreLogger().enabled()) {
                    diagnostic::coreLogger().event(
                        diagnostic::Level::Info, "renderer_status",
                        {{"ready", status.webViewReady ? "true" : "false"},
                         {"skin_revision", status.skinRevision}});
                }
            }
        }
    }

    sessionEnded.store(true, std::memory_order_release);
    SetEvent(sessionStop);
    sendCv_.notify_all();
    if (writer.joinable())
        writer.join();
    CloseHandle(sessionStop);

    std::lock_guard<std::mutex> lock(mutex_);
    rendererConnected_ = false;
    rendererWebViewReady_ = false;
    rendererPid_ = 0;
    loadedSkinId_.clear();
    lastPublishedVisual_.reset();
    latestCandidateHover_.reset();
}

} // namespace fcitx::win32
