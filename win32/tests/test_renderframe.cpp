#include "../ipc/renderframe.h"
#include <atomic>
#include <cassert>
#include <thread>
#include <vector>

using namespace fcitx::win32::ipc;

int main() {
    assert(validRenderedFrameGeometry(400, 80, 1600, 128000));
    assert(!validRenderedFrameGeometry(0, 80, 1600, 0));
    assert(!validRenderedFrameGeometry(400, 80, 1200, 96000));
    assert(!validRenderedFrameGeometry(3000, 2000, 12000, 24000000));

    FramePoolWriter writer;
    assert(writer.createNew() && writer.valid());

    HANDLE readSection = nullptr;
    HANDLE readEvent = nullptr;
    assert(DuplicateHandle(GetCurrentProcess(), writer.sectionHandle(),
                           GetCurrentProcess(), &readSection, FILE_MAP_READ,
                           FALSE, 0));
    assert(DuplicateHandle(GetCurrentProcess(), writer.eventHandle(),
                           GetCurrentProcess(), &readEvent, SYNCHRONIZE, FALSE,
                           0));
    // Verify the read-only handle rejects writable mappings.
    assert(MapViewOfFile(readSection, FILE_MAP_WRITE, 0, 0,
                         kRenderPoolTotalBytes) == nullptr);

    FramePoolReader reader;
    assert(reader.attachOwned(readSection, readEvent, kRenderPoolTotalBytes));

    RenderedFrameMetadata meta;
    meta.contextId = 101;
    meta.candidateGeneration = 7;
    meta.skinRevision = 2;
    meta.dpi = 144;
    meta.widthPx = 32;
    meta.heightPx = 16;
    meta.strideBytes = 32 * 4;
    meta.contentInsetLeftPx = 8;
    meta.contentInsetTopPx = 6;
    meta.contentInsetRightPx = 8;
    meta.contentInsetBottomPx = 10;
    meta.producedTickUs = 123456;
    meta.hoverSerial = 5;
    meta.hitFlags = kRenderHitPrevEnabled | kRenderHitNextEnabled |
                    kRenderHitHoverSupported;
    meta.hoverTargetKind = 1;
    meta.hoverTargetIndex = 0;
    meta.candidateRectCount = 2;
    meta.prevPageRect = {2, 2, 10, 14};
    meta.nextPageRect = {20, 2, 30, 14};
    meta.candidateRects[0] = {4, 2, 16, 8};
    meta.candidateRects[1] = {4, 8, 16, 14};

    std::vector<uint8_t> pixels(32 * 16 * 4);
    for (size_t i = 0; i < pixels.size(); ++i)
        pixels[i] = static_cast<uint8_t>((i * 31 + 17) & 0xff);

    assert(writer.publish(meta, pixels.data(), 32 * 4));
    assert(WaitForSingleObject(reader.eventHandle(), 100) == WAIT_OBJECT_0);

    RenderedFrameMetadata readMeta;
    std::vector<uint8_t> readPixels;
    assert(!reader.readMatching(102, 7, readMeta, readPixels));
    assert(!reader.readMatching(101, 8, readMeta, readPixels));
    assert(reader.readMatching(101, 7, readMeta, readPixels));
    const RenderHitRect expectedPrev{2, 2, 10, 14};
    const RenderHitRect expectedNext{20, 2, 30, 14};
    const RenderHitRect expectedCand0{4, 2, 16, 8};
    const RenderHitRect expectedCand1{4, 8, 16, 14};
    assert(readMeta.widthPx == 32 && readMeta.heightPx == 16 &&
           readMeta.contentInsetLeftPx == 8 && readMeta.contentInsetTopPx == 6 &&
           readMeta.hoverSerial == 5 &&
           readMeta.hitFlags == (kRenderHitPrevEnabled | kRenderHitNextEnabled |
                                 kRenderHitHoverSupported) &&
           readMeta.hoverTargetKind == 1 && readMeta.hoverTargetIndex == 0 &&
           readMeta.candidateRectCount == 2 &&
           readMeta.prevPageRect == expectedPrev &&
           readMeta.nextPageRect == expectedNext &&
           readMeta.candidateRects[0] == expectedCand0 &&
           readMeta.candidateRects[1] == expectedCand1 &&
           readPixels == pixels);

    // Concurrent lock-free stress across the triple buffer.
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> latestGen{10};
    std::thread producer([&]() {
        for (uint64_t g = 11; g <= 500; ++g) {
            RenderedFrameMetadata m = meta;
            m.candidateGeneration = g;
            std::fill(pixels.begin(), pixels.end(),
                      static_cast<uint8_t>(g & 0xff));
            assert(writer.publish(m, pixels.data(), 32 * 4));
            latestGen.store(g, std::memory_order_release);
        }
        stop.store(true, std::memory_order_release);
    });

    unsigned verified = 0;
    while (!stop.load(std::memory_order_acquire) || verified == 0) {
        const uint64_t g = latestGen.load(std::memory_order_acquire);
        if (reader.readMatching(101, g, readMeta, readPixels)) {
            const uint8_t expectedByte =
                static_cast<uint8_t>(readMeta.candidateGeneration & 0xff);
            for (uint8_t b : readPixels)
                assert(b == expectedByte);
            ++verified;
            if (stop.load(std::memory_order_acquire))
                break;
        }
    }
    producer.join();
    assert(verified > 0);

    writer.clear();
    assert(!reader.readMatching(101, latestGen.load(), readMeta, readPixels));
    return 0;
}
