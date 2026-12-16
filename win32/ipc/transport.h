#pragma once

#include "protocol.h"
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <new>

#include <sddl.h>

namespace fcitx::win32::ipc {

inline std::wstring userSid() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return {};
    }
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<uint8_t> data(size);
    std::wstring result;
    if (size &&
        GetTokenInformation(token, TokenUser, data.data(), size, &size)) {
        LPWSTR sid = nullptr;
        if (ConvertSidToStringSidW(
                reinterpret_cast<TOKEN_USER *>(data.data())->User.Sid, &sid)) {
            result = sid;
            LocalFree(sid);
        }
    }
    CloseHandle(token);
    return result;
}

inline std::wstring pipeName() {
    const auto sid = userSid();
    DWORD session = 0;
    if (sid.empty() || !ProcessIdToSessionId(GetCurrentProcessId(), &session)) {
        return {};
    }
    auto name = LR"(\\.\pipe\fcitx5-windows-v2-)" + sid + L"-" +
                std::to_wstring(session);
#ifdef FCITX5_UI_TEST
    name += L"-ui-test";
#endif
    return name;
}

inline std::wstring inputPipeName() {
    auto name = pipeName();
    return name.empty() ? name : name + L"-input";
}

inline bool transfer(HANDLE pipe, bool write, void *data, DWORD size,
                     DWORD timeout, HANDLE stopEvent = nullptr) {
    OVERLAPPED operation{};
    operation.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!operation.hEvent) {
        return false;
    }
    DWORD transferred = 0;
    BOOL success = write ? WriteFile(pipe, data, size, &transferred, &operation)
                         : ReadFile(pipe, data, size, &transferred, &operation);
    if (!success && GetLastError() == ERROR_IO_PENDING) {
        HANDLE events[] = {operation.hEvent, stopEvent};
        const auto wait =
            WaitForMultipleObjects(stopEvent ? 2 : 1, events, FALSE, timeout);
        if (wait != WAIT_OBJECT_0) {
            const auto error = wait == WAIT_TIMEOUT  ? ERROR_SEM_TIMEOUT
                               : wait == WAIT_FAILED ? GetLastError()
                                                     : ERROR_OPERATION_ABORTED;
            CancelIoEx(pipe, &operation);
            GetOverlappedResult(pipe, &operation, &transferred, TRUE);
            CloseHandle(operation.hEvent);
            SetLastError(error);
            return false;
        }
        success = GetOverlappedResult(pipe, &operation, &transferred, FALSE);
    }
    const auto error = !success ? GetLastError() : ERROR_INVALID_DATA;
    CloseHandle(operation.hEvent);
    if (!success || (write && transferred != size)) {
        SetLastError(error);
        return false;
    }
    return true;
}

namespace detail {

// Deadline shared by the header and payload reads of one frame. INFINITE is
// kept distinct from a finite tick count so that timeouts never wrap.
class FrameDeadline {
  public:
    explicit FrameDeadline(DWORD timeout)
        : infinite_(timeout == INFINITE),
          deadline_(infinite_ ? 0 : GetTickCount64() + timeout) {}

    DWORD remaining() const {
        if (infinite_) {
            return INFINITE;
        }
        const auto now = GetTickCount64();
        return now >= deadline_ ? 0 : static_cast<DWORD>(deadline_ - now);
    }

  private:
    bool infinite_;
    ULONGLONG deadline_;
};

// Start an overlapped read and wait for it with the frame's remaining timeout
// and optional stop event. Every exit path leaves the operation completed, so
// the caller may safely reuse it or release its event and buffer.
enum class ReadResult { Completed, TimedOut, Stopped, Failed };

inline ReadResult waitRead(HANDLE pipe, void *buffer, DWORD size,
                           OVERLAPPED &operation, DWORD &transferred,
                           const FrameDeadline &deadline, HANDLE stopEvent,
                           bool &moreData) {
    transferred = 0;
    moreData = false;
    BOOL success = ReadFile(pipe, buffer, size, nullptr, &operation);
    const auto readError = success ? ERROR_SUCCESS : GetLastError();

    // A synchronous failure other than ERROR_MORE_DATA means no I/O was
    // started. Preserve ReadFile's error exactly as the old code did.
    if (!success && readError != ERROR_IO_PENDING &&
        readError != ERROR_MORE_DATA) {
        SetLastError(readError);
        return ReadResult::Failed;
    }

    if (readError == ERROR_IO_PENDING) {
        HANDLE events[] = {operation.hEvent, stopEvent};
        const auto wait = WaitForMultipleObjects(stopEvent ? 2 : 1, events,
                                                 FALSE, deadline.remaining());
        if (wait != WAIT_OBJECT_0) {
            const auto error = wait == WAIT_TIMEOUT  ? ERROR_SEM_TIMEOUT
                               : wait == WAIT_FAILED ? GetLastError()
                                                     : ERROR_OPERATION_ABORTED;
            CancelIoEx(pipe, &operation);
            // Wait for the cancelled operation to complete before releasing
            // its OVERLAPPED, event or buffer.
            GetOverlappedResult(pipe, &operation, &transferred, TRUE);
            SetLastError(error);
            return wait == WAIT_TIMEOUT ? ReadResult::TimedOut
                                        : ReadResult::Stopped;
        }
    }

    // ERROR_MORE_DATA is a completed read of a message whose remainder is
    // still queued on the pipe, not a failure. For an OVERLAPPED handle, the
    // authoritative byte count always comes from GetOverlappedResult.
    DWORD overlappedBytes = 0;
    const BOOL completed =
        GetOverlappedResult(pipe, &operation, &overlappedBytes, FALSE);
    const auto completionError = completed ? ERROR_SUCCESS : GetLastError();
    if (!completed && completionError != ERROR_MORE_DATA) {
        SetLastError(completionError);
        return ReadResult::Failed;
    }
    transferred = overlappedBytes;
    moreData = completionError == ERROR_MORE_DATA;
    SetLastError(moreData ? ERROR_MORE_DATA : ERROR_SUCCESS);
    return ReadResult::Completed;
}

inline void invalidFrame() { SetLastError(ERROR_INVALID_DATA); }

} // namespace detail

inline bool readFrame(HANDLE pipe, Frame &frame, DWORD timeout,
                      HANDLE stopEvent = nullptr,
                      DWORD maxPayload = kMaxPayloadSize) {
    // Clamp to the protocol limit so the limit is enforced even if a caller
    // passes a larger value. This is validation only; no buffer is sized by it.
    maxPayload = std::min<DWORD>(maxPayload, kMaxPayloadSize);
    const detail::FrameDeadline deadline(timeout);
    // A single event is reused for both reads of this frame. For INFINITE
    // waits the timeout is 0 rather than the deadline, avoiding wraparound.
    OVERLAPPED operation{};
    operation.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!operation.hEvent) {
        return false;
    }

    // Read exactly the fixed header from the current message. In message mode
    // ERROR_MORE_DATA is expected when the message also carries a payload.
    std::array<uint8_t, kHeaderSize> header{};
    DWORD transferred = 0;
    bool moreData = false;
    auto result = detail::waitRead(pipe, header.data(),
                                   static_cast<DWORD>(header.size()), operation,
                                   transferred, deadline, stopEvent, moreData);
    if (result != detail::ReadResult::Completed) {
        const auto error = GetLastError();
        CloseHandle(operation.hEvent);
        SetLastError(error);
        return false;
    }
    // The operation must have produced exactly the 28-byte header. Whether
    // ERROR_MORE_DATA is set is checked after parsing payloadSize below.
    if (transferred != kHeaderSize) {
        CloseHandle(operation.hEvent);
        detail::invalidFrame();
        return false;
    }

    uint32_t magic = 0;
    uint16_t version = 0;
    uint16_t type = 0;
    uint32_t payloadSize = 0;
    uint64_t requestId = 0;
    uint64_t contextId = 0;
    Reader reader(header.data(), header.size());
    const bool parsed = reader.u32(magic) && reader.u16(version) &&
                        reader.u16(type) && reader.u32(payloadSize) &&
                        reader.u64(requestId) && reader.u64(contextId) &&
                        reader.remaining() == 0;
    if (!parsed || magic != kMagic ||
        payloadSize > std::min<DWORD>(maxPayload, kMaxPayloadSize)) {
        CloseHandle(operation.hEvent);
        detail::invalidFrame();
        return false;
    }
    if (version != kVersion) {
        CloseHandle(operation.hEvent);
        SetLastError(ERROR_REVISION_MISMATCH);
        return false;
    }
    // A message that ends at the header cannot carry the declared payload.
    // Reject it here so a subsequent read never sees payload bytes as a new
    // frame header.
    if (payloadSize != 0 && !moreData) {
        CloseHandle(operation.hEvent);
        detail::invalidFrame();
        return false;
    }

    // Reserve the decoded values before touching frame so a malformed header
    // cannot leave a partially updated Frame behind.
    frame.type = static_cast<MessageType>(type);
    frame.requestId = requestId;
    frame.contextId = contextId;
    if (payloadSize == 0) {
        // An empty payload needs no heap storage and no second read. The
        // header must have ended its message; trailing bytes would
        // desynchronize the next read and are rejected here.
        if (moreData) {
            CloseHandle(operation.hEvent);
            detail::invalidFrame();
            return false;
        }
        frame.payload.clear();
        CloseHandle(operation.hEvent);
        return true;
    }

    // Validate everything before allocating. payloadSize <= kMaxPayloadSize
    // (1 MiB), so this always fits DWORD and std::vector::size_type.
    try {
        frame.payload.resize(payloadSize);
    } catch (const std::bad_alloc &) {
        CloseHandle(operation.hEvent);
        detail::invalidFrame();
        return false;
    }

    result = detail::waitRead(pipe, frame.payload.data(), payloadSize, operation,
                              transferred, deadline, stopEvent, moreData);
    if (result != detail::ReadResult::Completed) {
        const auto error = GetLastError();
        CloseHandle(operation.hEvent);
        SetLastError(error);
        return false;
    }
    const bool valid = transferred == payloadSize && !moreData;
    CloseHandle(operation.hEvent);
    if (!valid) {
        detail::invalidFrame();
        return false;
    }
    return true;
}

inline bool writeFrame(HANDLE pipe, const Frame &frame, DWORD timeout,
                       HANDLE stopEvent = nullptr) {
    if (frame.payload.size() > kMaxPayloadSize) {
        return false;
    }
    auto data = encodeFrame(frame);
    return transfer(pipe, true, data.data(), static_cast<DWORD>(data.size()),
                    timeout, stopEvent);
}

} // namespace fcitx::win32::ipc
