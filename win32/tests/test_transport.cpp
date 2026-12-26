#include "../ipc/transport.h"

#include <algorithm>
#include <cassert>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace fcitx::win32::ipc;

struct PipePair {
    HANDLE server = INVALID_HANDLE_VALUE;
    HANDLE client = INVALID_HANDLE_VALUE;
    std::wstring name;

    explicit PipePair(const wchar_t *suffix, DWORD bufferSize = 0) {
        name = pipeName() + L"-test-" + suffix + L"-" +
               std::to_wstring(GetCurrentProcessId());
        if (bufferSize == 0) {
            bufferSize = kHeaderSize + kMaxPayloadSize;
        }
        server = CreateNamedPipeW(name.c_str(),
                                  PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                                  PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE |
                                      PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                  1, bufferSize, bufferSize, 0, nullptr);
        assert(server != INVALID_HANDLE_VALUE);
        OVERLAPPED connect{};
        connect.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        assert(connect.hEvent);
        client =
            CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                        OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        assert(client != INVALID_HANDLE_VALUE);
        const auto connected = ConnectNamedPipe(server, &connect);
        if (!connected) {
            const auto error = GetLastError();
            assert(error == ERROR_IO_PENDING || error == ERROR_PIPE_CONNECTED);
            if (error == ERROR_IO_PENDING) {
                assert(WaitForSingleObject(connect.hEvent, 2000) ==
                       WAIT_OBJECT_0);
            }
        }
        CloseHandle(connect.hEvent);
        DWORD mode = PIPE_READMODE_MESSAGE;
        assert(SetNamedPipeHandleState(client, &mode, nullptr, nullptr));
    }

    ~PipePair() {
        if (client != INVALID_HANDLE_VALUE) {
            CloseHandle(client);
        }
        if (server != INVALID_HANDLE_VALUE) {
            DisconnectNamedPipe(server);
            CloseHandle(server);
        }
    }
};

void writeRaw(HANDLE pipe, const std::vector<uint8_t> &bytes) {
    OVERLAPPED op{};
    op.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    assert(op.hEvent);
    const DWORD expected = static_cast<DWORD>(bytes.size());
    DWORD transferred = 0;
    BOOL ok = WriteFile(pipe, bytes.data(), expected, &transferred, &op);
    if (!ok) {
        assert(GetLastError() == ERROR_IO_PENDING);
        ok = GetOverlappedResult(pipe, &op, &transferred, TRUE);
    }
    assert(ok);
    assert(transferred == expected);
    CloseHandle(op.hEvent);
}

std::vector<uint8_t> frameBytes(MessageType type, uint64_t requestId,
                                uint64_t contextId, uint32_t payloadSize,
                                uint16_t version = kVersion,
                                uint32_t magic = kMagic) {
    Writer writer;
    writer.u32(magic);
    writer.u16(version);
    writer.u16(static_cast<uint16_t>(type));
    writer.u32(payloadSize);
    writer.u64(requestId);
    writer.u64(contextId);
    return writer.take();
}

void writeValidFrame(HANDLE pipe, MessageType type, uint64_t requestId,
                     uint64_t contextId, const std::vector<uint8_t> &payload) {
    auto bytes = frameBytes(type, requestId, contextId,
                            static_cast<uint32_t>(payload.size()));
    bytes.insert(bytes.end(), payload.begin(), payload.end());
    writeRaw(pipe, bytes);
}

void checkFrame(const Frame &frame, MessageType type, uint64_t requestId,
                uint64_t contextId, const std::vector<uint8_t> &payload) {
    assert(frame.type == type);
    assert(frame.requestId == requestId);
    assert(frame.contextId == contextId);
    assert(frame.payload == payload);
}

void copyBytes(void *buffer, DWORD size, const std::vector<uint8_t> &src,
               size_t offset = 0) {
    const auto available = src.size() > offset ? src.size() - offset : 0;
    const auto count = std::min<size_t>(size, available);
    if (count) {
        std::memcpy(buffer, src.data() + offset, count);
    }
}

// Deterministic I/O seam for the transport state machine. Real named-pipe
// tests cover immediate message transfers; these hooks script immediate and
// pending completions without depending on kernel timing.
struct FakeIo {
    using ReadFn =
        std::function<BOOL(HANDLE, void *, DWORD, DWORD *, OVERLAPPED *)>;
    using ResultFn = std::function<BOOL(HANDLE, OVERLAPPED *, DWORD *, BOOL)>;
    using TickFn = std::function<ULONGLONG()>;

    static inline ReadFn readImpl;
    static inline ResultFn resultImpl;
    static inline TickFn tickImpl;
    static inline int readCalls = 0;
    static inline int cancelCalls = 0;
    static inline int resultWaitCalls = 0;

    static void reset() {
        readImpl = nullptr;
        resultImpl = nullptr;
        tickImpl = nullptr;
        readCalls = cancelCalls = resultWaitCalls = 0;
    }

    static BOOL readFile(HANDLE pipe, void *buffer, DWORD size,
                         DWORD *bytesRead, OVERLAPPED *operation) {
        ++readCalls;
        return readImpl(pipe, buffer, size, bytesRead, operation);
    }

    static BOOL getOverlappedResult(HANDLE pipe, OVERLAPPED *operation,
                                    DWORD *transferred, BOOL wait) {
        if (wait) {
            ++resultWaitCalls;
        }
        return resultImpl(pipe, operation, transferred, wait);
    }

    static BOOL cancelIoEx(HANDLE, OVERLAPPED *) {
        ++cancelCalls;
        return TRUE;
    }

    static ULONGLONG tickCount() { return tickImpl ? tickImpl() : 0; }
};

void testValidFrames() {
    PipePair pipes(L"valid");
    std::vector<std::vector<uint8_t>> payloads = {
        {},
        {0x01},
        {0x00, 0xff, 0x00, 0x7f, 0x80, 0x00, 0x00},
        std::vector<uint8_t>(512, 0x5a),
        std::vector<uint8_t>(kMaxPayloadSize, 0xa5),
    };
    // Reuse one Frame across all reads: the largest payload grows capacity,
    // and subsequent small/empty reads must still produce exact contents.
    Frame frame;
    for (size_t i = 0; i < payloads.size(); ++i) {
        const auto &payload = payloads[i];
        writeValidFrame(pipes.server, MessageType::KeyReply, 100 + i, 200 + i,
                        payload);
        assert(readFrame(pipes.client, frame, 5000));
        checkFrame(frame, MessageType::KeyReply, 100 + i, 200 + i, payload);
    }
    // A small read after the 1 MiB read must overwrite, not append/truncate.
    writeValidFrame(pipes.server, MessageType::Ack, 999, 888, {0x42});
    assert(readFrame(pipes.client, frame, 5000));
    checkFrame(frame, MessageType::Ack, 999, 888, {0x42});
}

void testPayloadLimits() {
    PipePair pipes(L"limits");
    std::vector<uint8_t> payload(128, 0x11);

    writeValidFrame(pipes.server, MessageType::Ack, 1, 0, payload);
    Frame frame;
    assert(readFrame(pipes.client, frame, 5000));
    checkFrame(frame, MessageType::Ack, 1, 0, payload);

    // Smaller caller limit: the 128-byte payload must be rejected before
    // allocation/read. The message remains queued; use a fresh pipe for each
    // rejection so malformed data cannot affect the next case.
    {
        PipePair limited(L"caller-limit");
        writeValidFrame(limited.server, MessageType::Ack, 2, 0, payload);
        Frame rejected;
        assert(!readFrame(limited.client, rejected, 5000, nullptr, 127));
        assert(GetLastError() == ERROR_INVALID_DATA);
        assert(rejected.payload.empty());
    }

    // Header advertising more than the protocol maximum (must be rejected
    // before any allocation or payload read).
    {
        PipePair oversized(L"protocol-limit");
        writeRaw(oversized.server,
                 frameBytes(MessageType::Ack, 3, 0, kMaxPayloadSize + 1));
        Frame rejected;
        assert(!readFrame(oversized.client, rejected, 5000));
        assert(GetLastError() == ERROR_INVALID_DATA);
        assert(rejected.payload.empty());
    }

    // Header advertising more than a caller-provided limit.
    {
        PipePair oversized(L"custom-limit");
        writeRaw(oversized.server, frameBytes(MessageType::Ack, 4, 0, 4097));
        Frame rejected;
        assert(!readFrame(oversized.client, rejected, 5000, nullptr, 4096));
        assert(GetLastError() == ERROR_INVALID_DATA);
        assert(rejected.payload.empty());
    }

    // Caller passing a limit above kMaxPayloadSize must still be clamped to
    // the protocol maximum.
    {
        PipePair clamped(L"clamped-limit");
        writeRaw(clamped.server,
                 frameBytes(MessageType::Ack, 5, 0, kMaxPayloadSize + 1));
        Frame rejected;
        assert(!readFrame(clamped.client, rejected, 5000, nullptr,
                          kMaxPayloadSize + 1024));
        assert(GetLastError() == ERROR_INVALID_DATA);
        assert(rejected.payload.empty());
    }
}

void testMalformedFrames() {
    {
        PipePair pipes(L"truncated-header");
        writeRaw(pipes.server, std::vector<uint8_t>(kHeaderSize - 1, 0));
        Frame frame;
        assert(!readFrame(pipes.client, frame, 5000));
        assert(GetLastError() == ERROR_INVALID_DATA);
    }
    {
        PipePair pipes(L"bad-magic");
        writeRaw(pipes.server,
                 frameBytes(MessageType::Ack, 1, 0, 0, kVersion, kMagic + 1));
        Frame frame;
        assert(!readFrame(pipes.client, frame, 5000));
        assert(GetLastError() == ERROR_INVALID_DATA);
    }
    {
        PipePair pipes(L"bad-version");
        writeRaw(pipes.server,
                 frameBytes(MessageType::Ack, 1, 0, 0, kVersion - 1));
        Frame frame;
        assert(!readFrame(pipes.client, frame, 5000));
        assert(GetLastError() == ERROR_REVISION_MISMATCH);
    }
    {
        PipePair pipes(L"declared-payload-no-data");
        writeRaw(pipes.server, frameBytes(MessageType::Ack, 1, 0, 8));
        Frame frame;
        assert(!readFrame(pipes.client, frame, 5000));
        assert(GetLastError() == ERROR_INVALID_DATA);
        assert(frame.payload.empty());
    }
    {
        PipePair pipes(L"payload-shorter-than-declared");
        auto bytes = frameBytes(MessageType::Ack, 1, 0, 8);
        const uint8_t shortPayload[] = {1, 2, 3};
        bytes.insert(bytes.end(), std::begin(shortPayload),
                     std::end(shortPayload));
        writeRaw(pipes.server, bytes);
        Frame frame;
        assert(!readFrame(pipes.client, frame, 5000));
        assert(GetLastError() == ERROR_INVALID_DATA);
    }
    {
        PipePair pipes(L"payload-longer-than-declared");
        auto bytes = frameBytes(MessageType::Ack, 1, 0, 2);
        const uint8_t longPayload[] = {1, 2, 3};
        bytes.insert(bytes.end(), std::begin(longPayload),
                     std::end(longPayload));
        writeRaw(pipes.server, bytes);
        Frame frame;
        assert(!readFrame(pipes.client, frame, 5000));
        assert(GetLastError() == ERROR_INVALID_DATA);
    }
    {
        PipePair pipes(L"empty-payload-with-trailer");
        auto bytes = frameBytes(MessageType::Ack, 1, 0, 0);
        bytes.push_back(0xff);
        writeRaw(pipes.server, bytes);
        Frame frame;
        assert(!readFrame(pipes.client, frame, 5000));
        assert(GetLastError() == ERROR_INVALID_DATA);
    }
}

void testImmediateCompletionPaths() {
    // Immediate header success for a payload-free frame.
    {
        FakeIo::reset();
        Frame source;
        source.type = MessageType::Ack;
        source.requestId = 11;
        source.contextId = 22;
        const auto bytes = encodeFrame(source);
        FakeIo::readImpl = [&bytes](HANDLE, void *buffer, DWORD size,
                                    DWORD *bytesRead, OVERLAPPED *) -> BOOL {
            copyBytes(buffer, size, bytes);
            *bytesRead = size;
            SetLastError(ERROR_SUCCESS);
            return TRUE;
        };
        Frame frame;
        assert(detail::readFrameWith<FakeIo>(reinterpret_cast<HANDLE>(1), frame,
                                             5000, nullptr, kMaxPayloadSize));
        checkFrame(frame, MessageType::Ack, 11, 22, {});
        assert(FakeIo::readCalls == 1);
    }

    // Immediate header ERROR_MORE_DATA, then immediate payload success.
    {
        FakeIo::reset();
        Frame source;
        source.type = MessageType::KeyReply;
        source.requestId = 33;
        source.contextId = 44;
        source.payload = {0xde, 0xad, 0xbe, 0xef, 0x00};
        const auto bytes = encodeFrame(source);
        FakeIo::readImpl = [&bytes](HANDLE, void *buffer, DWORD size,
                                    DWORD *bytesRead, OVERLAPPED *) -> BOOL {
            if (size == kHeaderSize) {
                copyBytes(buffer, size, bytes);
                *bytesRead = size;
                SetLastError(ERROR_MORE_DATA);
                return FALSE;
            }
            copyBytes(buffer, size, bytes, kHeaderSize);
            *bytesRead = size;
            SetLastError(ERROR_SUCCESS);
            return TRUE;
        };
        Frame frame;
        assert(detail::readFrameWith<FakeIo>(reinterpret_cast<HANDLE>(1), frame,
                                             5000, nullptr, kMaxPayloadSize));
        checkFrame(frame, MessageType::KeyReply, 33, 44,
                   {0xde, 0xad, 0xbe, 0xef, 0x00});
        assert(FakeIo::readCalls == 2);
    }

    // Immediate ERROR_MORE_DATA where an overlapped ReadFile leaves the byte
    // count unset: the fully filled requested size is used.
    {
        FakeIo::reset();
        Frame source;
        source.type = MessageType::KeyReply;
        source.requestId = 55;
        source.contextId = 66;
        source.payload = {0x01, 0x02};
        const auto bytes = encodeFrame(source);
        FakeIo::readImpl = [&bytes](HANDLE, void *buffer, DWORD size,
                                    DWORD *bytesRead, OVERLAPPED *) -> BOOL {
            if (size == kHeaderSize) {
                copyBytes(buffer, size, bytes);
                *bytesRead = 0;
                SetLastError(ERROR_MORE_DATA);
                return FALSE;
            }
            copyBytes(buffer, size, bytes, kHeaderSize);
            *bytesRead = size;
            SetLastError(ERROR_SUCCESS);
            return TRUE;
        };
        Frame frame;
        assert(detail::readFrameWith<FakeIo>(reinterpret_cast<HANDLE>(1), frame,
                                             5000, nullptr, kMaxPayloadSize));
        checkFrame(frame, MessageType::KeyReply, 55, 66, {0x01, 0x02});
    }

    // Immediate transport error is preserved and the frame is untouched.
    {
        FakeIo::reset();
        FakeIo::readImpl = [](HANDLE, void *, DWORD, DWORD *bytesRead,
                              OVERLAPPED *) -> BOOL {
            *bytesRead = 0;
            SetLastError(ERROR_BROKEN_PIPE);
            return FALSE;
        };
        Frame frame;
        frame.type = MessageType::KeyReply;
        frame.requestId = 5;
        frame.contextId = 6;
        frame.payload = {9};
        assert(!detail::readFrameWith<FakeIo>(reinterpret_cast<HANDLE>(1),
                                              frame, 5000, nullptr,
                                              kMaxPayloadSize));
        assert(GetLastError() == ERROR_BROKEN_PIPE);
        assert(frame.type == MessageType::KeyReply && frame.requestId == 5 &&
               frame.contextId == 6 &&
               frame.payload == std::vector<uint8_t>{9});
    }
}

void testPendingCompletionPaths() {
    FakeIo::reset();
    Frame source;
    source.type = MessageType::KeyReply;
    source.requestId = 77;
    source.contextId = 88;
    source.payload = {1, 2, 3, 4};
    const auto bytes = encodeFrame(source);
    int resultIndex = 0;
    FakeIo::readImpl = [&bytes](HANDLE, void *buffer, DWORD size,
                                DWORD *bytesRead,
                                OVERLAPPED *operation) -> BOOL {
        if (size == kHeaderSize) {
            copyBytes(buffer, size, bytes);
        } else {
            copyBytes(buffer, size, bytes, kHeaderSize);
        }
        *bytesRead = 0;
        // Complete asynchronously: the event is signaled after ReadFile
        // reported ERROR_IO_PENDING, and results come from GetOverlappedResult.
        SetEvent(operation->hEvent);
        SetLastError(ERROR_IO_PENDING);
        return FALSE;
    };
    FakeIo::resultImpl = [&resultIndex](HANDLE, OVERLAPPED *,
                                        DWORD *transferred, BOOL wait) -> BOOL {
        if (wait) {
            *transferred = 0;
            return TRUE;
        }
        if (resultIndex++ == 0) {
            *transferred = kHeaderSize;
            SetLastError(ERROR_MORE_DATA);
            return FALSE;
        }
        *transferred = 4;
        SetLastError(ERROR_SUCCESS);
        return TRUE;
    };
    Frame frame;
    assert(detail::readFrameWith<FakeIo>(reinterpret_cast<HANDLE>(1), frame,
                                         5000, nullptr, kMaxPayloadSize));
    checkFrame(frame, MessageType::KeyReply, 77, 88, {1, 2, 3, 4});
    assert(FakeIo::readCalls == 2);
    assert(FakeIo::resultWaitCalls == 0);

    // Pending completion reported as an error preserves that error.
    {
        FakeIo::reset();
        FakeIo::tickImpl = [] { return 1000ULL; };
        FakeIo::readImpl = [](HANDLE, void *, DWORD, DWORD *bytesRead,
                              OVERLAPPED *operation) -> BOOL {
            *bytesRead = 0;
            SetEvent(operation->hEvent);
            SetLastError(ERROR_IO_PENDING);
            return FALSE;
        };
        FakeIo::resultImpl = [](HANDLE, OVERLAPPED *, DWORD *transferred,
                                BOOL wait) -> BOOL {
            assert(!wait);
            *transferred = 0;
            SetLastError(ERROR_BROKEN_PIPE);
            return FALSE;
        };
        Frame failed;
        assert(!detail::readFrameWith<FakeIo>(reinterpret_cast<HANDLE>(1),
                                              failed, 5000, nullptr,
                                              kMaxPayloadSize));
        assert(GetLastError() == ERROR_BROKEN_PIPE);
        assert(failed.payload.empty());
    }
}

void testSharedDeadlineBudget() {
    // A header stage that consumes the whole timeout cannot be followed by an
    // immediately completable payload read: the payload read is never issued.
    {
        FakeIo::reset();
        ULONGLONG now = 1000;
        FakeIo::tickImpl = [&now] { return now; };
        const auto header = frameBytes(MessageType::Ack, 1, 0, 2);
        FakeIo::readImpl = [&header, &now](HANDLE, void *buffer, DWORD size,
                                           DWORD *bytesRead,
                                           OVERLAPPED *) -> BOOL {
            assert(size == kHeaderSize);
            copyBytes(buffer, size, header);
            *bytesRead = size;
            now = 1100; // 100 ms budget fully consumed by the header stage
            SetLastError(ERROR_MORE_DATA);
            return FALSE;
        };
        Frame frame;
        frame.type = MessageType::KeyReply;
        frame.requestId = 42;
        frame.contextId = 43;
        frame.payload = {7, 8};
        assert(!detail::readFrameWith<FakeIo>(
            reinterpret_cast<HANDLE>(1), frame, 100, nullptr, kMaxPayloadSize));
        assert(GetLastError() == ERROR_SEM_TIMEOUT);
        assert(FakeIo::readCalls == 1);
        assert(frame.type == MessageType::Error && frame.requestId == 0 &&
               frame.contextId == 0 && frame.payload.empty());
    }
    // A zero timeout remains a poll: an immediately available frame succeeds.
    {
        FakeIo::reset();
        ULONGLONG now = 2000;
        FakeIo::tickImpl = [&now] { return now; };
        Frame source;
        source.type = MessageType::Ack;
        source.requestId = 2;
        const auto bytes = encodeFrame(source);
        FakeIo::readImpl = [&bytes](HANDLE, void *buffer, DWORD size,
                                    DWORD *bytesRead, OVERLAPPED *) -> BOOL {
            copyBytes(buffer, size, bytes);
            *bytesRead = size;
            SetLastError(ERROR_SUCCESS);
            return TRUE;
        };
        Frame frame;
        assert(detail::readFrameWith<FakeIo>(reinterpret_cast<HANDLE>(1), frame,
                                             0, nullptr, kMaxPayloadSize));
        checkFrame(frame, MessageType::Ack, 2, 0, {});
    }
}

void testPendingPayloadTimeout() {
    FakeIo::reset();
    FakeIo::tickImpl = [] { return GetTickCount64(); };
    const auto header = frameBytes(MessageType::Ack, 1, 0, 64);
    FakeIo::readImpl = [&header](HANDLE, void *buffer, DWORD size,
                                 DWORD *bytesRead, OVERLAPPED *) -> BOOL {
        if (size == kHeaderSize) {
            copyBytes(buffer, size, header);
            *bytesRead = size;
            SetLastError(ERROR_MORE_DATA);
            return FALSE;
        }
        // Payload read stays pending: the event is never signaled.
        *bytesRead = 0;
        SetLastError(ERROR_IO_PENDING);
        return FALSE;
    };
    FakeIo::resultImpl = [](HANDLE, OVERLAPPED *, DWORD *transferred,
                            BOOL wait) -> BOOL {
        assert(wait);
        *transferred = 0;
        return TRUE;
    };
    Frame frame;
    const auto start = GetTickCount64();
    assert(!detail::readFrameWith<FakeIo>(reinterpret_cast<HANDLE>(1), frame,
                                          50, nullptr, kMaxPayloadSize));
    assert(GetLastError() == ERROR_SEM_TIMEOUT);
    assert(GetTickCount64() - start < 1000);
    assert(FakeIo::readCalls == 2);
    assert(FakeIo::cancelCalls == 1);
    assert(FakeIo::resultWaitCalls == 1);
    assert(frame.payload.empty());
}

void testPendingPayloadCancellation() {
    FakeIo::reset();
    const auto header = frameBytes(MessageType::Ack, 3, 0, 64);
    HANDLE pending = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    assert(pending);
    HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    assert(stop);
    FakeIo::readImpl = [&header, pending](HANDLE, void *buffer, DWORD size,
                                          DWORD *bytesRead,
                                          OVERLAPPED *) -> BOOL {
        if (size == kHeaderSize) {
            copyBytes(buffer, size, header);
            *bytesRead = size;
            SetLastError(ERROR_MORE_DATA);
            return FALSE;
        }
        *bytesRead = 0;
        // Announce that the payload read is now pending; the test sets the
        // stop event only after this point.
        SetEvent(pending);
        SetLastError(ERROR_IO_PENDING);
        return FALSE;
    };
    FakeIo::resultImpl = [](HANDLE, OVERLAPPED *, DWORD *transferred,
                            BOOL wait) -> BOOL {
        assert(wait);
        *transferred = 0;
        return TRUE;
    };
    bool ok = true;
    DWORD readerError = 0;
    std::thread reader([&] {
        Frame frame;
        ok = detail::readFrameWith<FakeIo>(reinterpret_cast<HANDLE>(1), frame,
                                           INFINITE, stop, kMaxPayloadSize);
        readerError = GetLastError();
    });
    assert(WaitForSingleObject(pending, 2000) == WAIT_OBJECT_0);
    SetEvent(stop);
    reader.join();
    assert(!ok);
    assert(readerError == ERROR_OPERATION_ABORTED);
    assert(FakeIo::readCalls == 2);
    assert(FakeIo::cancelCalls == 1);
    assert(FakeIo::resultWaitCalls == 1);
    CloseHandle(pending);
    CloseHandle(stop);
}

void testFrameStateConsistency() {
    // Header-stage rejection leaves a pre-existing frame untouched.
    {
        FakeIo::reset();
        const auto bad =
            frameBytes(MessageType::Ack, 9, 0, 0, kVersion, kMagic + 1);
        FakeIo::readImpl = [&bad](HANDLE, void *buffer, DWORD size,
                                  DWORD *bytesRead, OVERLAPPED *) -> BOOL {
            copyBytes(buffer, size, bad);
            *bytesRead = size;
            SetLastError(ERROR_SUCCESS);
            return TRUE;
        };
        Frame frame;
        frame.type = MessageType::KeyReply;
        frame.requestId = 55;
        frame.contextId = 66;
        frame.payload = {1, 2, 3};
        assert(!detail::readFrameWith<FakeIo>(reinterpret_cast<HANDLE>(1),
                                              frame, 5000, nullptr,
                                              kMaxPayloadSize));
        assert(GetLastError() == ERROR_INVALID_DATA);
        assert(frame.type == MessageType::KeyReply && frame.requestId == 55 &&
               frame.contextId == 66 &&
               frame.payload == std::vector<uint8_t>({1, 2, 3}));
    }
    // Payload-stage failure publishes neither partial payload nor metadata.
    {
        FakeIo::reset();
        const auto header = frameBytes(MessageType::KeyReply, 111, 222, 4);
        int call = 0;
        FakeIo::readImpl = [&header, &call](HANDLE, void *buffer, DWORD size,
                                            DWORD *bytesRead,
                                            OVERLAPPED *) -> BOOL {
            if (call++ == 0) {
                copyBytes(buffer, size, header);
                *bytesRead = size;
                SetLastError(ERROR_MORE_DATA);
                return FALSE;
            }
            std::memset(buffer, 0xaa, 2);
            *bytesRead = 2;
            SetLastError(ERROR_SUCCESS);
            return TRUE;
        };
        Frame frame;
        frame.type = MessageType::KeyReply;
        frame.requestId = 55;
        frame.contextId = 66;
        frame.payload = {1, 2, 3};
        assert(!detail::readFrameWith<FakeIo>(reinterpret_cast<HANDLE>(1),
                                              frame, 5000, nullptr,
                                              kMaxPayloadSize));
        assert(GetLastError() == ERROR_INVALID_DATA);
        assert(frame.type == MessageType::Error && frame.requestId == 0 &&
               frame.contextId == 0 && frame.payload.empty());
    }
}

void testAsyncPipePendingReads() {
    // Exercise a real overlapped message-mode pipe where the header read
    // enters ERROR_IO_PENDING before the peer writes the message, and then
    // completes asynchronously with ERROR_MORE_DATA followed by the payload.
    {
        PipePair pipes(L"async-pending-small");
        const std::vector<uint8_t> payload(64, 0x3c);
        Frame received;
        bool ok = false;
        std::thread reader(
            [&] { ok = readFrame(pipes.client, received, 5000); });
        Sleep(20);
        writeValidFrame(pipes.server, MessageType::KeyReply, 301, 401, payload);
        reader.join();
        assert(ok);
        checkFrame(received, MessageType::KeyReply, 301, 401, payload);
    }

    // Exercise a message significantly larger than the pipe buffer so the
    // kernel must stream the payload while the reader drains it asynchronously.
    {
        PipePair pipes(L"async-pending-large", 4096);
        std::vector<uint8_t> payload(65536);
        for (size_t i = 0; i < payload.size(); ++i) {
            payload[i] = static_cast<uint8_t>((i * 31 + 7) & 0xff);
        }
        Frame received;
        bool ok = false;
        std::thread reader(
            [&] { ok = readFrame(pipes.client, received, 5000); });
        Sleep(20);
        writeValidFrame(pipes.server, MessageType::KeyReply, 302, 402, payload);
        reader.join();
        assert(ok);
        checkFrame(received, MessageType::KeyReply, 302, 402, payload);
    }
}

void testTimeoutAndCancellation() {
    {
        PipePair pipes(L"timeout");
        const auto start = GetTickCount64();
        Frame frame;
        assert(!readFrame(pipes.client, frame, 25));
        assert(GetLastError() == ERROR_SEM_TIMEOUT);
        assert(GetTickCount64() - start < 1000);
    }
    {
        PipePair pipes(L"stop");
        HANDLE stop = CreateEventW(nullptr, TRUE, TRUE, nullptr);
        assert(stop);
        Frame frame;
        assert(!readFrame(pipes.client, frame, INFINITE, stop));
        assert(GetLastError() == ERROR_OPERATION_ABORTED);
        CloseHandle(stop);
    }
    // Pending payload timeout and cancellation are covered deterministically
    // by testPendingPayloadTimeout / testPendingPayloadCancellation through
    // FakeIo. A real message-mode pipe cannot present a schedulable "header
    // consumed, payload still pending" state: one WriteFile is one atomic
    // message, and a message larger than the pipe buffer is streamed by the
    // kernel to completion as soon as the reader frees buffer space.
}

} // namespace

int main() {
    using namespace fcitx::win32::ipc;
    const auto name =
        pipeName() + L"-test-" + std::to_wstring(GetCurrentProcessId());
    assert(!userSid().empty());
    assert(!name.empty());

    // Preserve the original smoke test shape for a header-only message.
    {
        PipePair pipes(L"legacy");
        Frame reply;
        const auto start = GetTickCount64();
        assert(!readFrame(pipes.client, reply, 25));
        assert(GetLastError() == ERROR_SEM_TIMEOUT);
        assert(GetTickCount64() - start < 1000);

        Frame source;
        source.type = MessageType::Ack;
        source.requestId = 3;
        writeValidFrame(pipes.server, source.type, source.requestId,
                        source.contextId, source.payload);
        assert(readFrame(pipes.client, reply, 1000));
        assert(reply.requestId == 3 && reply.type == MessageType::Ack);

        auto oldVersion = frameBytes(MessageType::Ack, 3, 0, 0, kVersion - 1);
        writeRaw(pipes.server, oldVersion);
        assert(!readFrame(pipes.client, reply, 1000));
        assert(GetLastError() == ERROR_REVISION_MISMATCH);
    }

    testValidFrames();
    testPayloadLimits();
    testMalformedFrames();
    testAsyncPipePendingReads();
    testTimeoutAndCancellation();
    testImmediateCompletionPaths();
    testPendingCompletionPaths();
    testSharedDeadlineBudget();
    testPendingPayloadTimeout();
    testPendingPayloadCancellation();
    testFrameStateConsistency();

    Frame oversized;
    oversized.payload.resize(kMaxPayloadSize + 1);
    assert(!writeFrame(INVALID_HANDLE_VALUE, oversized, 1000));
    return 0;
}
