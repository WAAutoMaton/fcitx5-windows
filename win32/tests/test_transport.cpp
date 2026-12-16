#include "../ipc/transport.h"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>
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
        server = CreateNamedPipeW(
            name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT |
                PIPE_REJECT_REMOTE_CLIENTS,
            1, bufferSize, bufferSize, 0, nullptr);
        assert(server != INVALID_HANDLE_VALUE);
        OVERLAPPED connect{};
        connect.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        assert(connect.hEvent);
        client = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                             nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED,
                             nullptr);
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
    const auto ok = WriteFile(pipe, bytes.data(), static_cast<DWORD>(bytes.size()),
                              nullptr, &op);
    if (!ok) {
        assert(GetLastError() == ERROR_IO_PENDING);
        assert(GetOverlappedResult(pipe, &op, nullptr, TRUE));
    }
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
        writeRaw(oversized.server, frameBytes(MessageType::Ack, 3, 0,
                                              kMaxPayloadSize + 1));
        Frame rejected;
        assert(!readFrame(oversized.client, rejected, 5000));
        assert(GetLastError() == ERROR_INVALID_DATA);
        assert(rejected.payload.empty());
    }

    // Header advertising more than a caller-provided limit.
    {
        PipePair oversized(L"custom-limit");
        writeRaw(oversized.server,
                 frameBytes(MessageType::Ack, 4, 0, 4097));
        Frame rejected;
        assert(!readFrame(oversized.client, rejected, 5000, nullptr, 4096));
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
        writeRaw(pipes.server, frameBytes(MessageType::Ack, 1, 0, 0,
                                          kVersion, kMagic + 1));
        Frame frame;
        assert(!readFrame(pipes.client, frame, 5000));
        assert(GetLastError() == ERROR_INVALID_DATA);
    }
    {
        PipePair pipes(L"bad-version");
        writeRaw(pipes.server, frameBytes(MessageType::Ack, 1, 0, 0,
                                          kVersion - 1));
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
    {
        // A frame whose header arrives but whose payload never does must
        // still respect the single overall timeout budget.
        PipePair pipes(L"payload-timeout");
        // Header declares 16 payload bytes but the message contains only one
        // payload byte: header read sees ERROR_MORE_DATA, then the payload
        // read blocks on the remaining bytes that never arrive.
        {
            auto bytes = frameBytes(MessageType::Ack, 1, 0, 16);
            bytes.push_back(0x01);
            writeRaw(pipes.server, bytes);
        }
        const auto start = GetTickCount64();
        Frame frame;
        assert(!readFrame(pipes.client, frame, 100));
        assert(GetLastError() == ERROR_SEM_TIMEOUT);
        assert(GetTickCount64() - start < 1000);
    }
    {
        // Deterministic cancellation during a payload read: header declares
        // 16 payload bytes but the message carries only one, so the payload
        // read waits for bytes that never arrive; set the stop event after it
        // has started.
        PipePair pipes(L"stop-payload");
        {
            auto bytes = frameBytes(MessageType::Ack, 1, 0, 16);
            bytes.push_back(0x01);
            writeRaw(pipes.server, bytes);
        }
        HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        assert(stop);
        std::thread waiter([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            SetEvent(stop);
        });
        Frame frame;
        assert(!readFrame(pipes.client, frame, INFINITE, stop));
        assert(GetLastError() == ERROR_OPERATION_ABORTED);
        waiter.join();
        CloseHandle(stop);
    }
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
    testTimeoutAndCancellation();

    Frame oversized;
    oversized.payload.resize(kMaxPayloadSize + 1);
    assert(!writeFrame(INVALID_HANDLE_VALUE, oversized, 1000));
    return 0;
}
