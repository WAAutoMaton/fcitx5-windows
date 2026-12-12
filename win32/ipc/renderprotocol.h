#pragma once

#include "protocol.h"
#include "transport.h"
#include <cstdint>
#include <string>
#include <vector>

namespace fcitx::win32::ipc {

inline std::wstring renderPipeName() {
    auto base = pipeName();
    if (base.empty())
        return {};
    return base + L"-render";
}

enum class RendererMessageType : uint16_t {
    Hello = 1001,
    Configure = 1002,
    Status = 1003,
    BindClient = 1004,
    UnbindClient = 1005,
    UpdateCandidates = 1006,
    ClearCandidates = 1007,
    HoverCandidate = 1008,
};

struct RendererHelloMsg {
    uint32_t processId = 0;
    std::string runtimeVersion;
    bool operator==(const RendererHelloMsg &) const = default;
};

struct RendererConfigureMsg {
    uint64_t skinRevision = 1;
    std::string activeSkinId;
    std::string builtinSkinDir;
    std::string userSkinDir;
    bool detailedLogging = false;
    bool operator==(const RendererConfigureMsg &) const = default;
};

struct RendererStatusMsg {
    bool webViewReady = false;
    uint64_t skinRevision = 0;
    std::string loadedSkinId;
    std::string rendererError;
    bool operator==(const RendererStatusMsg &) const = default;
};

struct RendererBindClientMsg {
    uint64_t clientId = 0;
    uint64_t sectionHandle = 0;
    uint64_t eventHandle = 0;
    uint32_t totalBytes = 0;
    bool operator==(const RendererBindClientMsg &) const = default;
};

struct RendererUpdateCandidatesMsg {
    uint64_t clientId = 0;
    uint64_t contextId = 0;
    uint64_t revision = 0;
    uint64_t candidateGeneration = 0;
    uint64_t skinRevision = 0;
    uint32_t dpi = 96;
    CandidateLayout layout = CandidateLayout::Vertical;
    bool hasPrev = false;
    bool hasNext = false;
    uint32_t selected = UINT32_MAX;
    std::vector<Candidate> candidates;
    bool operator==(const RendererUpdateCandidatesMsg &) const = default;
};

struct RendererClearCandidatesMsg {
    uint64_t clientId = 0;
    uint64_t contextId = 0;
    bool operator==(const RendererClearCandidatesMsg &) const = default;
};

struct RendererHoverCandidateMsg {
    uint64_t clientId = 0;
    uint64_t contextId = 0;
    uint64_t candidateGeneration = 0;
    CandidateHoverTarget target = CandidateHoverTarget::None;
    uint32_t index = 0;
    uint32_t hoverSerial = 0;
    bool operator==(const RendererHoverCandidateMsg &) const = default;
};

inline Frame makeRendererFrame(RendererMessageType type,
                               std::vector<uint8_t> payload) {
    Frame frame;
    frame.type = static_cast<MessageType>(static_cast<uint16_t>(type));
    frame.payload = std::move(payload);
    return frame;
}

inline std::vector<uint8_t>
encodeRendererHello(const RendererHelloMsg &message) {
    Writer writer;
    writer.u32(message.processId);
    writer.string(message.runtimeVersion);
    return writer.take();
}

inline bool decodeRendererHello(const std::vector<uint8_t> &payload,
                                RendererHelloMsg &message) {
    Reader reader(payload.data(), payload.size());
    RendererHelloMsg result;
    if (!reader.u32(result.processId) ||
        !reader.string(result.runtimeVersion, 256) || reader.remaining() ||
        !result.processId)
        return false;
    message = std::move(result);
    return true;
}

inline std::vector<uint8_t>
encodeRendererConfigure(const RendererConfigureMsg &message) {
    Writer writer;
    writer.u64(message.skinRevision);
    writer.string(message.activeSkinId);
    writer.string(message.builtinSkinDir);
    writer.string(message.userSkinDir);
    writer.u8(message.detailedLogging);
    return writer.take();
}

inline bool decodeRendererConfigure(const std::vector<uint8_t> &payload,
                                    RendererConfigureMsg &message) {
    Reader reader(payload.data(), payload.size());
    RendererConfigureMsg result;
    uint8_t logging = 0;
    if (!reader.u64(result.skinRevision) ||
        !reader.string(result.activeSkinId, kMaxSkinIdLength) ||
        !reader.string(result.builtinSkinDir, 32768) ||
        !reader.string(result.userSkinDir, 32768) || !reader.u8(logging) ||
        logging > 1 || reader.remaining())
        return false;
    result.detailedLogging = logging;
    message = std::move(result);
    return true;
}

inline std::vector<uint8_t>
encodeRendererStatus(const RendererStatusMsg &message) {
    Writer writer;
    writer.u8(message.webViewReady);
    writer.u64(message.skinRevision);
    writer.string(message.loadedSkinId);
    writer.string(message.rendererError);
    return writer.take();
}

inline bool decodeRendererStatus(const std::vector<uint8_t> &payload,
                                 RendererStatusMsg &message) {
    Reader reader(payload.data(), payload.size());
    RendererStatusMsg result;
    uint8_t ready = 0;
    if (!reader.u8(ready) || ready > 1 || !reader.u64(result.skinRevision) ||
        !reader.string(result.loadedSkinId, kMaxSkinIdLength) ||
        !reader.string(result.rendererError, 1024) || reader.remaining())
        return false;
    result.webViewReady = ready;
    message = std::move(result);
    return true;
}

inline std::vector<uint8_t>
encodeRendererBindClient(const RendererBindClientMsg &message) {
    Writer writer;
    writer.u64(message.clientId);
    writer.u64(message.sectionHandle);
    writer.u64(message.eventHandle);
    writer.u32(message.totalBytes);
    return writer.take();
}

inline bool decodeRendererBindClient(const std::vector<uint8_t> &payload,
                                     RendererBindClientMsg &message) {
    Reader reader(payload.data(), payload.size());
    RendererBindClientMsg result;
    if (!reader.u64(result.clientId) || !reader.u64(result.sectionHandle) ||
        !reader.u64(result.eventHandle) || !reader.u32(result.totalBytes) ||
        reader.remaining() || !result.clientId || !result.sectionHandle ||
        !result.eventHandle || !result.totalBytes)
        return false;
    message = result;
    return true;
}

inline std::vector<uint8_t> encodeRendererUnbindClient(uint64_t clientId) {
    Writer writer;
    writer.u64(clientId);
    return writer.take();
}

inline bool decodeRendererUnbindClient(const std::vector<uint8_t> &payload,
                                       uint64_t &clientId) {
    Reader reader(payload.data(), payload.size());
    uint64_t result = 0;
    if (!reader.u64(result) || reader.remaining() || !result)
        return false;
    clientId = result;
    return true;
}

inline std::vector<uint8_t>
encodeRendererUpdateCandidates(const RendererUpdateCandidatesMsg &message) {
    Writer writer;
    writer.u64(message.clientId);
    writer.u64(message.contextId);
    writer.u64(message.revision);
    writer.u64(message.candidateGeneration);
    writer.u64(message.skinRevision);
    writer.u32(message.dpi);
    writer.u8(static_cast<uint8_t>(message.layout));
    writer.u8(message.hasPrev);
    writer.u8(message.hasNext);
    writer.u32(message.selected);
    writer.u32(static_cast<uint32_t>(message.candidates.size()));
    for (const auto &candidate : message.candidates) {
        writer.string(candidate.text);
        writer.string(candidate.label);
        writer.string(candidate.comment);
    }
    return writer.take();
}

inline bool
decodeRendererUpdateCandidates(const std::vector<uint8_t> &payload,
                               RendererUpdateCandidatesMsg &message) {
    Reader reader(payload.data(), payload.size());
    RendererUpdateCandidatesMsg result;
    uint8_t layout = 0, hasPrev = 0, hasNext = 0;
    uint32_t count = 0;
    if (!reader.u64(result.clientId) || !reader.u64(result.contextId) ||
        !reader.u64(result.revision) ||
        !reader.u64(result.candidateGeneration) ||
        !reader.u64(result.skinRevision) || !reader.u32(result.dpi) ||
        !reader.u8(layout) || !reader.u8(hasPrev) || hasPrev > 1 ||
        !reader.u8(hasNext) || hasNext > 1 || !reader.u32(result.selected) ||
        !reader.u32(count) || count == 0 || count > kMaxCandidates ||
        (result.selected != UINT32_MAX && result.selected >= count))
        return false;
    result.layout = static_cast<CandidateLayout>(layout);
    if (!validCandidateLayout(result.layout))
        return false;
    result.hasPrev = hasPrev;
    result.hasNext = hasNext;
    result.candidates.resize(count);
    for (auto &candidate : result.candidates) {
        if (!reader.string(candidate.text) || !reader.string(candidate.label) ||
            !reader.string(candidate.comment))
            return false;
    }
    if (reader.remaining())
        return false;
    message = std::move(result);
    return true;
}

inline std::vector<uint8_t>
encodeRendererClearCandidates(const RendererClearCandidatesMsg &message) {
    Writer writer;
    writer.u64(message.clientId);
    writer.u64(message.contextId);
    return writer.take();
}

inline bool
decodeRendererClearCandidates(const std::vector<uint8_t> &payload,
                              RendererClearCandidatesMsg &message) {
    Reader reader(payload.data(), payload.size());
    RendererClearCandidatesMsg result;
    if (!reader.u64(result.clientId) || !reader.u64(result.contextId) ||
        reader.remaining())
        return false;
    message = result;
    return true;
}

inline std::vector<uint8_t>
encodeRendererHoverCandidate(const RendererHoverCandidateMsg &message) {
    Writer writer;
    writer.u64(message.clientId);
    writer.u64(message.contextId);
    writer.u64(message.candidateGeneration);
    writer.u8(static_cast<uint8_t>(message.target));
    writer.u32(message.index);
    writer.u32(message.hoverSerial);
    return writer.take();
}

inline bool
decodeRendererHoverCandidate(const std::vector<uint8_t> &payload,
                             RendererHoverCandidateMsg &message) {
    Reader reader(payload.data(), payload.size());
    RendererHoverCandidateMsg result;
    uint8_t target = 0;
    if (!reader.u64(result.clientId) || !reader.u64(result.contextId) ||
        !reader.u64(result.candidateGeneration) || !reader.u8(target) ||
        !reader.u32(result.index) || !reader.u32(result.hoverSerial) ||
        reader.remaining() || !result.clientId || !result.contextId ||
        !result.candidateGeneration)
        return false;
    result.target = static_cast<CandidateHoverTarget>(target);
    if (!validCandidateHoverTarget(result.target))
        return false;
    if (result.target == CandidateHoverTarget::Candidate &&
        result.index >= kMaxCandidates)
        return false;
    message = result;
    return true;
}

} // namespace fcitx::win32::ipc
