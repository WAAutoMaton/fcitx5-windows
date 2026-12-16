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

// Win32 operations used by the frame reader. Templating on this boundary
// keeps production behavior inline while letting tests drive deterministic
// immediate and pending completions without timing assumptions.
struct Win32PipeIo {
    static BOOL readFile(HANDLE pipe, void *buffer, DWORD size,
                         DWORD *bytesRead, OVERLAPPED *operation) {
        return ::ReadFile(pipe, buffer, size, bytesRead, operation);
    }

    static BOOL getOverlappedResult(HANDLE pipe, OVERLAPPED *operation,
                                    DWORD *transferred, BOOL wait) {
        return ::GetOverlappedResult(pipe, operation, transferred, wait);
    }

    static BOOL cancelIoEx(HANDLE pipe, OVERLAPPED *operation) {
        return ::CancelIoEx(pipe, operation);
    }

    static ULONGLONG tickCount() { return GetTickCount64(); }
};

// Deadline shared by the header and payload reads of one frame. INFINITE is
// kept distinct from a finite tick count so that timeouts never wrap. A zero
// timeout remains a poll (zero wait) rather than an already-expired budget.
template <typename Io>
class FrameDeadline {
  public:
    explicit FrameDeadline(DWORD timeout)
        : infinite_(timeout == INFINITE),
          poll_(timeout == 0),
          deadline_(infinite_ || poll_ ? 0 : Io::tickCount() + timeout) {}

    DWORD remaining() const {
        if (infinite_) {
            return INFINITE;
        }
        if (poll_) {
            return 0;
        }
        const auto now = Io::tickCount();
        return now >= deadline_ ? 0 : static_cast<DWORD>(deadline_ - now);
    }

    bool expired() const {
        return !infinite_ && !poll_ && Io::tickCount() >= deadline_;
    }

  private:
    bool infinite_;
    bool poll_;
    ULONGLONG deadline_;
};

// Start an overlapped read and wait for it with the frame's remaining timeout
// and optional stop event. Every exit path leaves the operation completed, so
// the caller may safely reuse the operation or release its event and buffer.
enum class ReadResult { Completed, TimedOut, Stopped, Failed };

template <typename Io>
inline ReadResult waitRead(HANDLE pipe, void *buffer, DWORD size,
                           OVERLAPPED &operation, DWORD &transferred,
                           const FrameDeadline<Io> &deadline,
                           HANDLE stopEvent, bool &moreData) {
    transferred = 0;
    moreData = false;
    // A previous stage may have consumed the whole shared budget. Reject an
    // immediate completion after the deadline instead of bypassing it.
    if (deadline.expired()) {
        SetLastError(ERROR_SEM_TIMEOUT);
        return ReadResult::TimedOut;
    }
    // Reuse of this OVERLAPPED is safe: waitRead returns only after the
    // previous operation has completed (including after CancelIoEx, where
    // GetOverlappedResult(..., TRUE) is called). Internal/InternalHigh belong
    // to the I/O subsystem and must not be touched by application code. For a
    // pending operation Windows resets hEvent to nonsignaled when ReadFile is
    // issued; for an immediate completion we never wait on the event.
    operation.Offset = 0;
    operation.OffsetHigh = 0;
    DWORD bytesRead = 0;
    // Pass the byte count pointer deliberately. The current ReadFile docs
    // recommend NULL for asynchronous handles, but the official "Named Pipe
    // Server Using Overlapped I/O" sample passes it and relies on it for
    // synchronous completion. This project targets Windows 10 1809+ / Windows
    // 11; on those systems an operation that completes before ReadFile returns
    // reports its byte count here. GetOverlappedResult is only valid for
    // pending operations and must not be used for synchronous completions.
    if (Io::readFile(pipe, buffer, size, &bytesRead, &operation)) {
        // ReadFile already finished before returning it. Per the documented
        // overlapped state machine, the byte count is returned by ReadFile
        // itself; GetOverlappedResult must not be called for this operation.
        transferred = bytesRead;
        SetLastError(ERROR_SUCCESS);
        return ReadResult::Completed;
    }
    const auto readError = GetLastError();
    if (readError == ERROR_MORE_DATA) {
        // Immediate partial-message completion in message mode. The request
        // buffer was filled, so the requested size is the fallback count when
        // ReadFile did not report one for an overlapped handle.
        transferred = bytesRead ? bytesRead : size;
        moreData = true;
        SetLastError(ERROR_MORE_DATA);
        return ReadResult::Completed;
    }
    if (readError != ERROR_IO_PENDING) {
        // Immediate transport failure; no operation is pending.
        SetLastError(readError);
        return ReadResult::Failed;
    }

    // Only pending operations are completed through GetOverlappedResult.
    HANDLE events[] = {operation.hEvent, stopEvent};
    const auto wait = WaitForMultipleObjects(stopEvent ? 2 : 1, events, FALSE,
                                             deadline.remaining());
    if (wait != WAIT_OBJECT_0) {
        const auto error = wait == WAIT_TIMEOUT  ? ERROR_SEM_TIMEOUT
                           : wait == WAIT_FAILED ? GetLastError()
                                                 : ERROR_OPERATION_ABORTED;
        Io::cancelIoEx(pipe, &operation);
        // Wait for the cancelled operation to complete before the caller can
        // release the OVERLAPPED, its event or the I/O buffer.
        DWORD cancelledBytes = 0;
        Io::getOverlappedResult(pipe, &operation, &cancelledBytes, TRUE);
        SetLastError(error);
        return wait == WAIT_TIMEOUT ? ReadResult::TimedOut
                                    : ReadResult::Stopped;
    }
    DWORD overlappedBytes = 0;
    const BOOL completed =
        Io::getOverlappedResult(pipe, &operation, &overlappedBytes, FALSE);
    const auto completionError = completed ? ERROR_SUCCESS : GetLastError();
    if (!completed && completionError != ERROR_MORE_DATA) {
        SetLastError(completionError);
        return ReadResult::Failed;
    }
    moreData = completionError == ERROR_MORE_DATA;
    transferred = overlappedBytes;
    if (moreData && !transferred) {
        transferred = size;
    }
    SetLastError(completionError);
    return ReadResult::Completed;
}

inline void invalidFrame() { SetLastError(ERROR_INVALID_DATA); }

template <typename Io>
inline bool readFrameWith(HANDLE pipe, Frame &frame, DWORD timeout,
                          HANDLE stopEvent, DWORD maxPayload) {
    // Clamp to the protocol limit so the limit is enforced even if a caller
    // passes a larger value. This is validation only; no buffer is sized by it.
    maxPayload = std::min<DWORD>(maxPayload, kMaxPayloadSize);
    const FrameDeadline<Io> deadline(timeout);
    // A single event is reused for both reads of this frame.
    OVERLAPPED operation{};
    operation.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!operation.hEvent) {
        return false;
    }
    const auto fail = [&operation](DWORD error) {
        CloseHandle(operation.hEvent);
        SetLastError(error);
        return false;
    };

    // Read exactly the fixed header from the current message. In message mode
    // ERROR_MORE_DATA is expected when the message also carries a payload.
    std::array<uint8_t, kHeaderSize> header{};
    DWORD transferred = 0;
    bool moreData = false;
    auto result = waitRead<Io>(pipe, header.data(),
                               static_cast<DWORD>(header.size()), operation,
                               transferred, deadline, stopEvent, moreData);
    if (result != ReadResult::Completed) {
        return fail(GetLastError());
    }
    // The operation must have produced exactly the 28-byte header. Whether
    // ERROR_MORE_DATA is set is checked after parsing payloadSize below.
    if (transferred != kHeaderSize) {
        CloseHandle(operation.hEvent);
        invalidFrame();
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
    if (!parsed || magic != kMagic) {
        CloseHandle(operation.hEvent);
        invalidFrame();
        return false;
    }
    if (version != kVersion) {
        CloseHandle(operation.hEvent);
        SetLastError(ERROR_REVISION_MISMATCH);
        return false;
    }
    if (payloadSize > std::min<DWORD>(maxPayload, kMaxPayloadSize)) {
        CloseHandle(operation.hEvent);
        invalidFrame();
        return false;
    }
    // A message that ends at the header cannot carry the declared payload.
    // Reject it here so a subsequent read never sees payload bytes as a new
    // frame header.
    if (payloadSize != 0 && !moreData) {
        CloseHandle(operation.hEvent);
        invalidFrame();
        return false;
    }

    if (payloadSize == 0) {
        // An empty payload needs no heap storage and no second read. The
        // header must have ended its message; trailing bytes would
        // desynchronize the next read and are rejected here.
        if (moreData) {
            CloseHandle(operation.hEvent);
            invalidFrame();
            return false;
        }
        frame.type = static_cast<MessageType>(type);
        frame.requestId = requestId;
        frame.contextId = contextId;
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
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return false;
    }

    result = waitRead<Io>(pipe, frame.payload.data(), payloadSize, operation,
                          transferred, deadline, stopEvent, moreData);
    if (result != ReadResult::Completed) {
        const auto error = GetLastError();
        // Do not publish partially received data or a mix of old metadata
        // with a truncated payload.
        frame.type = MessageType::Error;
        frame.requestId = 0;
        frame.contextId = 0;
        frame.payload.clear();
        CloseHandle(operation.hEvent);
        SetLastError(error);
        return false;
    }
    const bool valid = transferred == payloadSize && !moreData;
    CloseHandle(operation.hEvent);
    if (!valid) {
        frame.type = MessageType::Error;
        frame.requestId = 0;
        frame.contextId = 0;
        frame.payload.clear();
        invalidFrame();
        return false;
    }
    frame.type = static_cast<MessageType>(type);
    frame.requestId = requestId;
    frame.contextId = contextId;
    return true;
}

} // namespace detail

inline bool readFrame(HANDLE pipe, Frame &frame, DWORD timeout,
                      HANDLE stopEvent = nullptr,
                      DWORD maxPayload = kMaxPayloadSize) {
    return detail::readFrameWith<detail::Win32PipeIo>(
        pipe, frame, timeout, stopEvent, maxPayload);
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
