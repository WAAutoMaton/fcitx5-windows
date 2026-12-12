#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>
#include <windows.h>

namespace fcitx::win32::ipc {

constexpr uint32_t kRenderPoolMagic = 0x46524D50; // 'FRMP'
constexpr uint32_t kRenderPoolVersion = 2;
constexpr uint32_t kRenderPoolSlots = 3;
constexpr uint32_t kRenderMaxWidth = 2560;
constexpr uint32_t kRenderMaxHeight = 1440;
constexpr uint32_t kRenderSlotBytes = 4 * 1024 * 1024; // 4 MiB per slot
constexpr uint32_t kRenderHeaderBytes = 2048;
constexpr uint32_t kRenderPoolTotalBytes =
    kRenderHeaderBytes + kRenderPoolSlots * kRenderSlotBytes;
constexpr uint32_t kMaxRenderHitCandidates = 32;

enum RenderHitFlags : uint8_t {
    kRenderHitPrevEnabled = 1 << 0,
    kRenderHitNextEnabled = 1 << 1,
    kRenderHitHoverSupported = 1 << 2,
};

struct alignas(4) RenderHitRect {
    int16_t left = 0;
    int16_t top = 0;
    int16_t right = 0;
    int16_t bottom = 0;
    bool empty() const { return right <= left || bottom <= top; }
    bool contains(int32_t x, int32_t y) const {
        return !empty() && x >= left && x < right && y >= top && y < bottom;
    }
    bool operator==(const RenderHitRect &) const = default;
};
static_assert(sizeof(RenderHitRect) == 8,
              "RenderHitRect must have fixed x86/x64 size");

struct alignas(64) SharedFrameSlotHeader {
    std::atomic<uint64_t> sequence; // Odd while writing; even when stable.
    uint64_t contextId;
    uint64_t revision;
    uint64_t candidateGeneration;
    uint64_t skinRevision;
    uint32_t dpi;
    uint32_t widthPx;
    uint32_t heightPx;
    uint32_t strideBytes;
    int32_t contentInsetLeftPx;
    int32_t contentInsetTopPx;
    int32_t contentInsetRightPx;
    int32_t contentInsetBottomPx;
    uint32_t pixelOffsetBytes;
    uint32_t pixelByteCount;
    uint64_t producedTickUs;
    uint32_t hoverSerial;
    uint16_t candidateRectCount;
    uint8_t hitFlags;
    uint8_t hoverTargetKind;
    int32_t hoverTargetIndex;
    uint32_t reserved0;
    RenderHitRect prevPageRect;
    RenderHitRect nextPageRect;
    RenderHitRect candidateRects[kMaxRenderHitCandidates];
    uint8_t reservedPad[104];
};
static_assert(sizeof(SharedFrameSlotHeader) == 512,
              "SharedFrameSlotHeader must have fixed x86/x64 size");
static_assert(std::atomic<uint64_t>::is_always_lock_free,
              "Lock-free 64-bit atomics are required for x86/x64 seqlock");

struct alignas(64) SharedFramePoolHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t slotCount;
    uint32_t slotCapacityBytes;
    std::atomic<uint32_t> latestSlot;
    uint32_t reserved[11];
    SharedFrameSlotHeader slots[kRenderPoolSlots];
    uint8_t padding[kRenderHeaderBytes - 64 -
                    sizeof(SharedFrameSlotHeader) * kRenderPoolSlots];
};
static_assert(sizeof(SharedFramePoolHeader) == kRenderHeaderBytes,
              "SharedFramePoolHeader must match kRenderHeaderBytes");

struct RenderedFrameMetadata {
    uint64_t contextId = 0;
    uint64_t revision = 0;
    uint64_t candidateGeneration = 0;
    uint64_t skinRevision = 0;
    uint32_t dpi = 96;
    uint32_t widthPx = 0;
    uint32_t heightPx = 0;
    uint32_t strideBytes = 0;
    int32_t contentInsetLeftPx = 0;
    int32_t contentInsetTopPx = 0;
    int32_t contentInsetRightPx = 0;
    int32_t contentInsetBottomPx = 0;
    uint64_t producedTickUs = 0;
    uint32_t hoverSerial = 0;
    uint16_t candidateRectCount = 0;
    uint8_t hitFlags = 0;
    uint8_t hoverTargetKind = 0;
    int32_t hoverTargetIndex = -1;
    RenderHitRect prevPageRect{};
    RenderHitRect nextPageRect{};
    std::array<RenderHitRect, kMaxRenderHitCandidates> candidateRects{};
};

inline bool validRenderedFrameGeometry(uint32_t widthPx, uint32_t heightPx,
                                       uint32_t strideBytes,
                                       uint32_t pixelByteCount) {
    if (widthPx == 0 || heightPx == 0 || widthPx > kRenderMaxWidth ||
        heightPx > kRenderMaxHeight) {
        return false;
    }
    const uint64_t minStride = static_cast<uint64_t>(widthPx) * 4ULL;
    if (strideBytes < minStride || (strideBytes % 4U) != 0 ||
        strideBytes > kRenderMaxWidth * 4U) {
        return false;
    }
    const uint64_t required =
        static_cast<uint64_t>(strideBytes) * static_cast<uint64_t>(heightPx);
    return required <= kRenderSlotBytes && pixelByteCount == required;
}

inline void initializeFramePoolMemory(void *memory, size_t size) {
    if (!memory || size < kRenderPoolTotalBytes)
        return;
    std::memset(memory, 0, kRenderHeaderBytes);
    auto *header = static_cast<SharedFramePoolHeader *>(memory);
    header->magic = kRenderPoolMagic;
    header->version = kRenderPoolVersion;
    header->slotCount = kRenderPoolSlots;
    header->slotCapacityBytes = kRenderSlotBytes;
    header->latestSlot.store(0, std::memory_order_relaxed);
    for (uint32_t i = 0; i < kRenderPoolSlots; ++i) {
        header->slots[i].sequence.store(0, std::memory_order_relaxed);
        header->slots[i].pixelOffsetBytes =
            kRenderHeaderBytes + i * kRenderSlotBytes;
    }
}

class FramePoolWriter {
  public:
    FramePoolWriter() = default;
    FramePoolWriter(const FramePoolWriter &) = delete;
    FramePoolWriter &operator=(const FramePoolWriter &) = delete;
    ~FramePoolWriter() { close(); }

    bool attach(HANDLE section, HANDLE event, bool initialize = false) {
        close();
        if (!section)
            return false;
        void *view = MapViewOfFile(section, FILE_MAP_WRITE, 0, 0,
                                   kRenderPoolTotalBytes);
        if (!view)
            return false;
        section_ = section;
        event_ = event;
        view_ = static_cast<uint8_t *>(view);
        if (initialize) {
            initializeFramePoolMemory(view_, kRenderPoolTotalBytes);
        } else {
            const auto *header = headerPtr();
            if (header->magic != kRenderPoolMagic ||
                header->version != kRenderPoolVersion ||
                header->slotCount != kRenderPoolSlots ||
                header->slotCapacityBytes != kRenderSlotBytes) {
                close();
                return false;
            }
        }
        return true;
    }

    bool createNew() {
        close();
        HANDLE section =
            CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                               kRenderPoolTotalBytes, nullptr);
        if (!section)
            return false;
        HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!event) {
            CloseHandle(section);
            return false;
        }
        if (!attach(section, event, true)) {
            CloseHandle(event);
            CloseHandle(section);
            return false;
        }
        ownsHandles_ = true;
        return true;
    }

    void close() {
        if (view_) {
            UnmapViewOfFile(view_);
            view_ = nullptr;
        }
        if (ownsHandles_) {
            if (event_)
                CloseHandle(event_);
            if (section_)
                CloseHandle(section_);
        }
        section_ = nullptr;
        event_ = nullptr;
        ownsHandles_ = false;
        writeCursor_ = 0;
    }

    bool valid() const { return view_ != nullptr; }
    HANDLE sectionHandle() const { return section_; }
    HANDLE eventHandle() const { return event_; }

    void clear() {
        if (!view_)
            return;
        auto *header = headerPtr();
        for (uint32_t i = 0; i < kRenderPoolSlots; ++i) {
            auto &slot = header->slots[i];
            const auto prev =
                slot.sequence.load(std::memory_order_relaxed) | 1ULL;
            slot.sequence.store(prev, std::memory_order_release);
            slot.contextId = 0;
            slot.revision = 0;
            slot.candidateGeneration = 0;
            slot.widthPx = 0;
            slot.heightPx = 0;
            slot.pixelByteCount = 0;
            slot.hoverSerial = 0;
            slot.candidateRectCount = 0;
            slot.hitFlags = 0;
            slot.hoverTargetKind = 0;
            slot.hoverTargetIndex = -1;
            slot.prevPageRect = {};
            slot.nextPageRect = {};
            slot.sequence.store(prev + 1ULL, std::memory_order_release);
        }
    }

    bool publish(const RenderedFrameMetadata &meta, const uint8_t *srcPixels,
                 uint32_t srcStrideBytes) {
        if (!view_ || !srcPixels || meta.widthPx == 0 || meta.heightPx == 0)
            return false;
        const uint32_t dstStride = meta.widthPx * 4U;
        const uint64_t total64 =
            static_cast<uint64_t>(dstStride) * static_cast<uint64_t>(meta.heightPx);
        if (total64 > kRenderSlotBytes || srcStrideBytes < dstStride)
            return false;
        const uint32_t byteCount = static_cast<uint32_t>(total64);
        if (!validRenderedFrameGeometry(meta.widthPx, meta.heightPx, dstStride,
                                        byteCount))
            return false;

        auto *header = headerPtr();
        const uint32_t slotIndex = writeCursor_ % kRenderPoolSlots;
        ++writeCursor_;
        auto &slot = header->slots[slotIndex];
        const uint32_t offset = kRenderHeaderBytes + slotIndex * kRenderSlotBytes;

        uint64_t seq = slot.sequence.load(std::memory_order_relaxed);
        if ((seq & 1ULL) == 0)
            ++seq;
        slot.sequence.store(seq, std::memory_order_release);
        std::atomic_thread_fence(std::memory_order_seq_cst);

        uint8_t *dst = view_ + offset;
        if (srcStrideBytes == dstStride) {
            std::memcpy(dst, srcPixels, byteCount);
        } else {
            for (uint32_t y = 0; y < meta.heightPx; ++y) {
                std::memcpy(dst + static_cast<size_t>(y) * dstStride,
                            srcPixels + static_cast<size_t>(y) * srcStrideBytes,
                            dstStride);
            }
        }

        slot.contextId = meta.contextId;
        slot.revision = meta.revision;
        slot.candidateGeneration = meta.candidateGeneration;
        slot.skinRevision = meta.skinRevision;
        slot.dpi = meta.dpi;
        slot.widthPx = meta.widthPx;
        slot.heightPx = meta.heightPx;
        slot.strideBytes = dstStride;
        slot.contentInsetLeftPx = meta.contentInsetLeftPx;
        slot.contentInsetTopPx = meta.contentInsetTopPx;
        slot.contentInsetRightPx = meta.contentInsetRightPx;
        slot.contentInsetBottomPx = meta.contentInsetBottomPx;
        slot.pixelOffsetBytes = offset;
        slot.pixelByteCount = byteCount;
        slot.producedTickUs = meta.producedTickUs;
        slot.hoverSerial = meta.hoverSerial;
        const uint16_t rectCount =
            meta.candidateRectCount <= kMaxRenderHitCandidates
                ? meta.candidateRectCount
                : static_cast<uint16_t>(kMaxRenderHitCandidates);
        slot.candidateRectCount = rectCount;
        slot.hitFlags = meta.hitFlags;
        slot.hoverTargetKind = meta.hoverTargetKind;
        slot.hoverTargetIndex = meta.hoverTargetIndex;
        slot.reserved0 = 0;
        slot.prevPageRect = meta.prevPageRect;
        slot.nextPageRect = meta.nextPageRect;
        for (uint32_t i = 0; i < rectCount; ++i)
            slot.candidateRects[i] = meta.candidateRects[i];
        for (uint32_t i = rectCount; i < kMaxRenderHitCandidates; ++i)
            slot.candidateRects[i] = {};

        slot.sequence.store(seq + 1ULL, std::memory_order_release);
        header->latestSlot.store(slotIndex, std::memory_order_release);
        if (event_)
            SetEvent(event_);
        return true;
    }

  private:
    SharedFramePoolHeader *headerPtr() const {
        return reinterpret_cast<SharedFramePoolHeader *>(view_);
    }

    HANDLE section_ = nullptr;
    HANDLE event_ = nullptr;
    uint8_t *view_ = nullptr;
    uint32_t writeCursor_ = 0;
    bool ownsHandles_ = false;
};

class FramePoolReader {
  public:
    FramePoolReader() = default;
    FramePoolReader(const FramePoolReader &) = delete;
    FramePoolReader &operator=(const FramePoolReader &) = delete;
    ~FramePoolReader() { close(); }

    bool attachOwned(HANDLE section, HANDLE event, size_t totalBytes) {
        close();
        if (!section || !event || totalBytes < kRenderPoolTotalBytes) {
            if (section)
                CloseHandle(section);
            if (event)
                CloseHandle(event);
            return false;
        }
        const void *view =
            MapViewOfFile(section, FILE_MAP_READ, 0, 0, totalBytes);
        if (!view) {
            CloseHandle(section);
            CloseHandle(event);
            return false;
        }
        section_ = section;
        event_ = event;
        view_ = static_cast<const uint8_t *>(view);
        size_ = totalBytes;
        const auto *header = headerPtr();
        if (header->magic != kRenderPoolMagic ||
            header->version != kRenderPoolVersion ||
            header->slotCount != kRenderPoolSlots ||
            header->slotCapacityBytes != kRenderSlotBytes) {
            close();
            return false;
        }
        return true;
    }

    void close() {
        if (view_) {
            UnmapViewOfFile(view_);
            view_ = nullptr;
        }
        if (event_) {
            CloseHandle(event_);
            event_ = nullptr;
        }
        if (section_) {
            CloseHandle(section_);
            section_ = nullptr;
        }
        size_ = 0;
    }

    bool valid() const { return view_ != nullptr; }
    HANDLE eventHandle() const { return event_; }

    bool readMatching(uint64_t expectedContextId,
                      uint64_t expectedCandidateGeneration,
                      RenderedFrameMetadata &outMeta,
                      std::vector<uint8_t> &outPixels,
                      uint64_t minRevision = 0) const {
        if (!view_ || !expectedContextId || !expectedCandidateGeneration)
            return false;
        const auto *header = headerPtr();
        const uint32_t latest =
            header->latestSlot.load(std::memory_order_acquire);
        for (uint32_t attempt = 0; attempt < kRenderPoolSlots; ++attempt) {
            const uint32_t idx =
                (latest + kRenderPoolSlots - attempt) % kRenderPoolSlots;
            if (tryReadSlot(idx, expectedContextId, expectedCandidateGeneration,
                            minRevision, outMeta, outPixels)) {
                return true;
            }
        }
        return false;
    }

  private:
    const SharedFramePoolHeader *headerPtr() const {
        return reinterpret_cast<const SharedFramePoolHeader *>(view_);
    }

    bool tryReadSlot(uint32_t slotIndex, uint64_t expectedContextId,
                     uint64_t expectedCandidateGeneration, uint64_t minRevision,
                     RenderedFrameMetadata &outMeta,
                     std::vector<uint8_t> &outPixels) const {
        if (slotIndex >= kRenderPoolSlots)
            return false;
        const auto &slot = headerPtr()->slots[slotIndex];
        for (int spin = 0; spin < 2; ++spin) {
            const uint64_t seq1 =
                slot.sequence.load(std::memory_order_acquire);
            if (seq1 == 0 || (seq1 & 1ULL) != 0)
                return false;

            RenderedFrameMetadata meta;
            meta.contextId = slot.contextId;
            meta.revision = slot.revision;
            meta.candidateGeneration = slot.candidateGeneration;
            meta.skinRevision = slot.skinRevision;
            meta.dpi = slot.dpi;
            meta.widthPx = slot.widthPx;
            meta.heightPx = slot.heightPx;
            meta.strideBytes = slot.strideBytes;
            meta.contentInsetLeftPx = slot.contentInsetLeftPx;
            meta.contentInsetTopPx = slot.contentInsetTopPx;
            meta.contentInsetRightPx = slot.contentInsetRightPx;
            meta.contentInsetBottomPx = slot.contentInsetBottomPx;
            meta.producedTickUs = slot.producedTickUs;
            meta.hoverSerial = slot.hoverSerial;
            meta.candidateRectCount = slot.candidateRectCount;
            meta.hitFlags = slot.hitFlags;
            meta.hoverTargetKind = slot.hoverTargetKind;
            meta.hoverTargetIndex = slot.hoverTargetIndex;
            meta.prevPageRect = slot.prevPageRect;
            meta.nextPageRect = slot.nextPageRect;
            if (meta.candidateRectCount > kMaxRenderHitCandidates)
                return false;
            for (uint32_t i = 0; i < meta.candidateRectCount; ++i)
                meta.candidateRects[i] = slot.candidateRects[i];
            for (uint32_t i = meta.candidateRectCount;
                 i < kMaxRenderHitCandidates; ++i)
                meta.candidateRects[i] = {};
            const uint32_t offset = slot.pixelOffsetBytes;
            const uint32_t byteCount = slot.pixelByteCount;

            if (meta.contextId != expectedContextId ||
                meta.candidateGeneration != expectedCandidateGeneration ||
                meta.revision < minRevision)
                return false;
            if (!validRenderedFrameGeometry(meta.widthPx, meta.heightPx,
                                            meta.strideBytes, byteCount))
                return false;
            const uint32_t expectedOffset =
                kRenderHeaderBytes + slotIndex * kRenderSlotBytes;
            if (offset != expectedOffset ||
                static_cast<uint64_t>(offset) + byteCount > size_)
                return false;

            outPixels.resize(byteCount);
            std::memcpy(outPixels.data(), view_ + offset, byteCount);
            std::atomic_thread_fence(std::memory_order_acquire);
            const uint64_t seq2 =
                slot.sequence.load(std::memory_order_acquire);
            if (seq1 == seq2) {
                outMeta = meta;
                return true;
            }
        }
        return false;
    }

    HANDLE section_ = nullptr;
    HANDLE event_ = nullptr;
    const uint8_t *view_ = nullptr;
    size_t size_ = 0;
};

} // namespace fcitx::win32::ipc
