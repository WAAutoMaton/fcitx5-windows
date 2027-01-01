#include "../ipc/transport.h"
#include "../tsf/pipeclient.h"

#include <atomic>
#include <cassert>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ipc = fcitx::win32::ipc;

namespace fcitx {
// Deterministic concurrency probe: holds PipeClient::mutex_ to simulate an
// in-flight request (which owns the lock for the whole write/read I/O) and
// lets a test verify that closeOnProtocolViolation() blocks instead of closing
// the pipe handle under the request's feet. Friend of PipeClient.
class PipeClientTestAccessor {
  public:
    static void holdMutex(fcitx::PipeClient &client,
                          std::unique_lock<std::mutex> &held) {
        held = std::unique_lock<std::mutex>(client.mutex_);
    }
    // Simulates the outside-lock protocol-violation close that the public API
    // paths call after request() returns and the reply validation fails.
    static void closeOnViolation(fcitx::PipeClient &client,
                                 uint64_t generation) {
        client.closeOnProtocolViolation(generation);
    }
};
} // namespace fcitx

namespace {

std::atomic<unsigned> pipeCounter{1};

std::wstring uniquePipeName() {
    return L"\\\\.\\pipe\\fcitx5-pipeclient-test-" +
           std::to_wstring(GetCurrentProcessId()) + L"-" +
           std::to_wstring(pipeCounter.fetch_add(1));
}

std::vector<uint8_t> encodeContextId(uint64_t contextId) {
    ipc::Writer writer;
    writer.u64(contextId);
    return writer.take();
}

std::vector<uint8_t> encodeError(ipc::IpcErrorCode code, std::string message) {
    auto payload = ipc::encodeErrorReply({code, std::move(message)});
    assert(payload.has_value());
    return std::move(*payload);
}

struct Step {
    enum class Kind { Reply, DropConnection };
    Kind kind = Kind::Reply;
    ipc::MessageType type = ipc::MessageType::Ack;
    std::vector<uint8_t> payload;
    DWORD delayMs = 0;
    bool wrongRequestId = false;
    bool wrongContextId = false;
    bool assignContextId = false;
    uint64_t contextId = 0;
};

Step replyStep(ipc::MessageType type, std::vector<uint8_t> payload = {}) {
    Step step;
    step.type = type;
    step.payload = std::move(payload);
    return step;
}

// Minimal in-process named-pipe server: performs the Hello handshake and then
// answers the scripted request sequence one frame at a time.
class ScriptedPipeServer {
  public:
    explicit ScriptedPipeServer(std::vector<Step> steps)
        : name_(uniquePipeName()), steps_(std::move(steps)) {
        ready_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        assert(ready_);
        thread_ = std::thread([this] { run(); });
    }
    ~ScriptedPipeServer() { shutdown(); }

    ScriptedPipeServer(const ScriptedPipeServer &) = delete;
    ScriptedPipeServer &operator=(const ScriptedPipeServer &) = delete;

    const std::wstring &name() const { return name_; }
    void waitReady() const {
        assert(WaitForSingleObject(ready_, 5000) == WAIT_OBJECT_0);
    }
    void shutdown() {
        if (thread_.joinable()) {
            thread_.join();
        }
        if (ready_) {
            CloseHandle(ready_);
            ready_ = nullptr;
        }
    }
    bool ok() const { return ok_; }
    bool handshake() const { return handshake_; }

  private:
    void run() {
        HANDLE pipe = CreateNamedPipeW(
            name_.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT |
                PIPE_REJECT_REMOTE_CLIENTS,
            1, ipc::kHeaderSize + ipc::kMaxPayloadSize,
            ipc::kHeaderSize + ipc::kMaxPayloadSize, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            ok_ = false;
            SetEvent(ready_);
            return;
        }
        OVERLAPPED connectOverlapped{};
        connectOverlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!connectOverlapped.hEvent) {
            ok_ = false;
            SetEvent(ready_);
            CloseHandle(pipe);
            return;
        }
        bool connected = false;
        if (ConnectNamedPipe(pipe, &connectOverlapped)) {
            connected = true;
        } else {
            const auto err = GetLastError();
            if (err == ERROR_PIPE_CONNECTED) {
                connected = true;
            } else if (err == ERROR_IO_PENDING) {
                SetEvent(ready_);
                if (WaitForSingleObject(connectOverlapped.hEvent, 5000) ==
                    WAIT_OBJECT_0) {
                    DWORD transferred = 0;
                    connected =
                        GetOverlappedResult(pipe, &connectOverlapped,
                                            &transferred, FALSE) != FALSE;
                } else {
                    CancelIoEx(pipe, &connectOverlapped);
                }
            }
        }
        SetEvent(ready_);
        CloseHandle(connectOverlapped.hEvent);
        if (!connected) {
            ok_ = false;
            CloseHandle(pipe);
            return;
        }
        ok_ = true;
        ipc::Frame request;
        if (!ipc::readFrame(pipe, request, 5000) ||
            request.type != ipc::MessageType::Hello || request.requestId == 0 ||
            request.contextId != 0 || !request.payload.empty()) {
            ok_ = false;
            CloseHandle(pipe);
            return;
        }
        ipc::Writer version;
        version.u16(ipc::kVersion);
        ipc::Frame helloReply = request;
        helloReply.type = ipc::MessageType::HelloReply;
        helloReply.payload = version.take();
        if (!ipc::writeFrame(pipe, helloReply, 1000)) {
            ok_ = false;
            CloseHandle(pipe);
            return;
        }
        handshake_ = true;
        for (const auto &step : steps_) {
            if (!ipc::readFrame(pipe, request, 5000)) {
                ok_ = false;
                break;
            }
            if (step.kind == Step::Kind::DropConnection) {
                break;
            }
            if (step.delayMs) {
                Sleep(step.delayMs);
            }
            ipc::Frame reply = request;
            reply.type = step.type;
            reply.payload = step.payload;
            if (step.wrongRequestId) {
                reply.requestId = request.requestId + 1000;
            }
            if (step.assignContextId) {
                reply.contextId = step.contextId;
            } else if (step.wrongContextId) {
                reply.contextId = request.contextId + 1000;
            }
            if (!ipc::writeFrame(pipe, reply, 1000)) {
                ok_ = false;
                break;
            }
        }
        CloseHandle(pipe);
    }

    std::wstring name_;
    std::vector<Step> steps_;
    HANDLE ready_ = nullptr;
    std::thread thread_;
    bool ok_ = false;
    bool handshake_ = false;
};

// dial() waits for the server pipe and performs the Hello handshake.
void dial(ScriptedPipeServer &server, fcitx::PipeClient &client) {
    server.waitReady();
    assert(client.connect());
    assert(client.connected());
}

fcitx::IpcError sentinelError() {
    fcitx::IpcError error;
    error.kind = fcitx::IpcFailureKind::Remote;
    error.code = ipc::IpcErrorCode::InternalError;
    error.win32Error = 12345;
    error.message = "sentinel";
    return error;
}

void testNormalRequests() {
    constexpr uint64_t contextId = 42;
    ipc::KeyReply expected;
    expected.consumed = true;
    expected.enabled = true;
    expected.commit = "hello";
    expected.preedit = "ni";
    expected.preeditCursor = 2;
    expected.candidateGeneration = 7;

    std::vector<Step> steps;
    {
        Step step = replyStep(ipc::MessageType::CreateContextReply,
                              encodeContextId(contextId));
        step.assignContextId = true;
        step.contextId = contextId;
        steps.push_back(step);
    }
    steps.push_back(replyStep(ipc::MessageType::Ack));
    steps.push_back(
        replyStep(ipc::MessageType::KeyReply, ipc::encodeKeyReply(expected)));
    steps.push_back(
        replyStep(ipc::MessageType::KeyReply, ipc::encodeKeyReply(expected)));
    steps.push_back(replyStep(ipc::MessageType::Ack));
    steps.push_back(replyStep(ipc::MessageType::Ack));
    steps.push_back(replyStep(ipc::MessageType::Ack));
    ScriptedPipeServer server(steps);
    fcitx::PipeClient client(server.name());
    dial(server, client);

    uint64_t created = 0;
    auto error = sentinelError();
    assert(client.createContext(1ULL << 1, created, &error));
    assert(created == contextId);
    assert(error.kind == fcitx::IpcFailureKind::None &&
           error.code == ipc::IpcErrorCode::None &&
           error.win32Error == ERROR_SUCCESS && error.message.empty());
    assert(client.focusIn(contextId, &error));
    assert(error.kind == fcitx::IpcFailureKind::None);

    ipc::KeyReply keyReply;
    assert(client.key(contextId, false, 'A', 0, 0, 0, keyReply, 0, &error));
    assert(keyReply.consumed && keyReply.enabled && keyReply.commit == "hello");
    ipc::KeyReply pollReply;
    assert(client.poll(contextId, pollReply, &error));
    assert(pollReply.preedit == "ni" && pollReply.preeditCursor == 2);
    assert(client.hoverCandidate(
        contextId, 7, ipc::CandidateHoverTarget::Candidate, 0, 1, &error));
    // Legacy call forms without the optional error parameter still work.
    assert(client.focusOut(contextId));
    assert(client.destroyContext(contextId));
    assert(error.kind == fcitx::IpcFailureKind::None);
    server.shutdown();
    assert(server.ok());
}

void testRemoteErrorsAndConnectionLifetime() {
    std::vector<Step> steps;
    steps.push_back(
        replyStep(ipc::MessageType::Error,
                  encodeError(ipc::IpcErrorCode::StaleCandidate,
                              "\xe5\x80\x99\xe9\x80\x89\xe5\xb7\xb2\xe8\xbf\x87"
                              "\xe6\x9c\x9f")));
    steps.push_back(replyStep(ipc::MessageType::Ack));
    steps.push_back(replyStep(
        ipc::MessageType::Error,
        encodeError(ipc::IpcErrorCode::ContextNotFound, "unknown context")));
    steps.push_back(replyStep(
        ipc::MessageType::Error,
        encodeError(ipc::IpcErrorCode::ContextNotFound, "unknown context")));
    ScriptedPipeServer server(steps);
    fcitx::PipeClient client(server.name());
    dial(server, client);

    auto error = sentinelError();
    ipc::KeyReply reply;
    assert(!client.candidateAction(1, 3, ipc::CandidateAction::Select, 0, reply,
                                   &error));
    assert(error.kind == fcitx::IpcFailureKind::Remote);
    assert(error.code == ipc::IpcErrorCode::StaleCandidate);
    assert(error.win32Error == ERROR_SUCCESS);
    assert(error.message ==
           "\xe5\x80\x99\xe9\x80\x89\xe5\xb7\xb2\xe8\xbf\x87\xe6\x9c\x9f");
    // A business rejection like a stale candidate must not break the pipe.
    assert(client.connected());
    assert(client.focusIn(1, &error));
    assert(error.kind == fcitx::IpcFailureKind::None);

    assert(!client.focusIn(9, &error));
    assert(error.kind == fcitx::IpcFailureKind::Remote);
    assert(error.code == ipc::IpcErrorCode::ContextNotFound);
    assert(error.message == "unknown context");
    assert(client.connected());

    // Legacy call without an error output parameter still reports failure only.
    assert(!client.hoverCandidate(9, 1, ipc::CandidateHoverTarget::Candidate, 0,
                                  2));
    assert(client.connected());
    server.shutdown();
    assert(server.ok());
}

// Every malformed ErrorReply is a protocol violation, never a Remote error,
// and closes the pipe. A fresh connection is used for each malformed payload.
void testInvalidErrorPayloadsAreProtocolErrors() {
    std::vector<uint8_t> legacyPayload;
    {
        ipc::Writer writer;
        writer.string("stale or invalid candidate action");
        legacyPayload = writer.take();
    }
    std::vector<uint8_t> unknownCode;
    {
        ipc::Writer writer;
        writer.u16(static_cast<uint16_t>(ipc::kLastIpcErrorCode) + 1);
        writer.string("bogus");
        unknownCode = writer.take();
    }
    std::vector<uint8_t> noneCode;
    {
        ipc::Writer writer;
        writer.u16(0);
        writer.string("none");
        noneCode = writer.take();
    }
    const std::vector<std::vector<uint8_t>> malformed{
        legacyPayload, {}, unknownCode, noneCode};
    for (const auto &payload : malformed) {
        ScriptedPipeServer server(
            {replyStep(ipc::MessageType::Error, payload)});
        fcitx::PipeClient client(server.name());
        dial(server, client);
        auto error = sentinelError();
        assert(!client.focusIn(1, &error));
        assert(error.kind == fcitx::IpcFailureKind::Protocol);
        assert(error.code == ipc::IpcErrorCode::None);
        assert(error.win32Error == ERROR_INVALID_DATA);
        assert(GetLastError() == ERROR_INVALID_DATA);
        assert(!error.message.empty());
        assert(!client.connected());
        server.shutdown();
        assert(server.ok());
    }
}

// Unexpected reply types and bad payload decodes are protocol violations and
// close the pipe; a fresh connection is used for each case.
void testUnexpectedReplyTypesAreProtocolErrors() {
    enum class Call { FocusIn, Key, Poll, HoverCandidate };
    struct UnexpectedCase {
        std::vector<Step> steps;
        Call call;
    };
    ipc::KeyReply keyReply;
    const std::vector<UnexpectedCase> cases{
        {{replyStep(ipc::MessageType::KeyReply, ipc::encodeKeyReply(keyReply))},
         Call::FocusIn},
        {{replyStep(ipc::MessageType::Ack)}, Call::Key},
        {{replyStep(ipc::MessageType::KeyReply, std::vector<uint8_t>{0})},
         Call::Poll},
        {{replyStep(ipc::MessageType::Ack, std::vector<uint8_t>{1})},
         Call::HoverCandidate},
    };
    for (const auto &testCase : cases) {
        ScriptedPipeServer server(testCase.steps);
        fcitx::PipeClient client(server.name());
        dial(server, client);
        auto error = sentinelError();
        ipc::KeyReply reply;
        bool ok = false;
        switch (testCase.call) {
        case Call::FocusIn:
            ok = client.focusIn(1, &error);
            break;
        case Call::Key:
            ok = client.key(1, false, 'A', 0, 0, 0, reply, 0, &error);
            break;
        case Call::Poll:
            ok = client.poll(1, reply, &error);
            break;
        case Call::HoverCandidate:
            ok = client.hoverCandidate(
                1, 7, ipc::CandidateHoverTarget::Candidate, 0, 1, &error);
            break;
        }
        assert(!ok);
        assert(error.kind == fcitx::IpcFailureKind::Protocol &&
               error.win32Error == ERROR_INVALID_DATA);
        assert(GetLastError() == ERROR_INVALID_DATA);
        assert(!client.connected());
        server.shutdown();
        assert(server.ok());
    }
}

void testReplyIdMismatchIsProtocolErrorAndClosesPipe() {
    {
        Step step = replyStep(ipc::MessageType::Ack);
        step.wrongRequestId = true;
        ScriptedPipeServer server({step});
        fcitx::PipeClient client(server.name());
        dial(server, client);
        auto error = sentinelError();
        assert(!client.focusIn(1, &error));
        assert(error.kind == fcitx::IpcFailureKind::Protocol);
        assert(error.win32Error == ERROR_INVALID_DATA);
        assert(GetLastError() == ERROR_INVALID_DATA);
        assert(!client.connected());
        server.shutdown();
    }
    {
        Step step = replyStep(ipc::MessageType::Ack);
        step.wrongContextId = true;
        ScriptedPipeServer server({step});
        fcitx::PipeClient client(server.name());
        dial(server, client);
        auto error = sentinelError();
        assert(!client.focusIn(5, &error));
        assert(error.kind == fcitx::IpcFailureKind::Protocol);
        assert(error.win32Error == ERROR_INVALID_DATA);
        assert(GetLastError() == ERROR_INVALID_DATA);
        assert(!client.connected());
        server.shutdown();
    }
}

void testTimeoutIsTransportError() {
    Step step = replyStep(ipc::MessageType::Ack);
    step.delayMs = 900;
    ScriptedPipeServer server({step});
    fcitx::PipeClient client(server.name());
    dial(server, client);
    auto error = sentinelError();
    assert(!client.focusIn(1, &error));
    assert(error.kind == fcitx::IpcFailureKind::Transport);
    assert(error.code == ipc::IpcErrorCode::None);
    assert(error.win32Error == ERROR_SEM_TIMEOUT);
    assert(GetLastError() == ERROR_SEM_TIMEOUT);
    assert(!client.connected());
    server.shutdown();
}

void testCustomIoTimeout() {
    {
        fcitx::PipeClient client;
        assert(client.ioTimeout() == fcitx::PipeClient::kDefaultIoTimeoutMs);
        client.setIoTimeout(0);
        assert(client.ioTimeout() == fcitx::PipeClient::kDefaultIoTimeoutMs);
        client.setIoTimeout(fcitx::PipeClient::kSettingsIoTimeoutMs);
        assert(client.ioTimeout() == fcitx::PipeClient::kSettingsIoTimeoutMs);
    }
    // A widened timeout waits past the default 500 ms budget for slow admin
    // replies (such as Settings saves).
    {
        Step step = replyStep(ipc::MessageType::Ack);
        step.delayMs = 700;
        ScriptedPipeServer server({step});
        fcitx::PipeClient client(server.name(), {}, nullptr, 1500);
        dial(server, client);
        auto error = sentinelError();
        assert(client.focusIn(1, &error));
        assert(error.kind == fcitx::IpcFailureKind::None);
        assert(client.connected());
        server.shutdown();
        assert(server.ok());
    }
    // A shorter timeout fails promptly with ERROR_SEM_TIMEOUT.
    {
        Step step = replyStep(ipc::MessageType::Ack);
        step.delayMs = 500;
        ScriptedPipeServer server({step});
        fcitx::PipeClient client(server.name(), {}, nullptr, 150);
        dial(server, client);
        const auto started = GetTickCount64();
        auto error = sentinelError();
        assert(!client.focusIn(1, &error));
        const auto elapsed = GetTickCount64() - started;
        assert(error.kind == fcitx::IpcFailureKind::Transport);
        assert(error.win32Error == ERROR_SEM_TIMEOUT);
        assert(elapsed < 450);
        assert(!client.connected());
        server.shutdown();
    }
}

void testDisconnectIsTransportError() {
    Step step;
    step.kind = Step::Kind::DropConnection;
    ScriptedPipeServer server({step});
    fcitx::PipeClient client(server.name());
    dial(server, client);
    auto error = sentinelError();
    assert(!client.focusIn(1, &error));
    assert(error.kind == fcitx::IpcFailureKind::Transport);
    assert(error.code == ipc::IpcErrorCode::None);
    assert(error.win32Error != ERROR_SUCCESS);
    assert(error.win32Error == GetLastError());
    assert(error.win32Error == ERROR_BROKEN_PIPE ||
           error.win32Error == ERROR_PIPE_NOT_CONNECTED);
    assert(!client.connected());
    server.shutdown();
}

void testNotConnectedIsTransportError() {
    const auto name = L"\\\\.\\pipe\\fcitx5-pipeclient-test-never-" +
                      std::to_wstring(GetCurrentProcessId());
    fcitx::PipeClient client(name);
    auto error = sentinelError();
    assert(!client.focusIn(1, &error));
    assert(error.kind == fcitx::IpcFailureKind::Transport);
    assert(error.code == ipc::IpcErrorCode::None);
    assert(error.win32Error == ERROR_PIPE_NOT_CONNECTED);
    assert(GetLastError() == ERROR_PIPE_NOT_CONNECTED);
    // Invalid hostCommand reports Protocol + ERROR_INVALID_PARAMETER
    // consistently.
    DWORD commandError = ERROR_SUCCESS;
    error = sentinelError();
    assert(
        !client.hostCommand(ipc::MessageType::FocusIn, commandError, &error));
    assert(commandError == ERROR_INVALID_PARAMETER);
    assert(error.kind == fcitx::IpcFailureKind::Protocol);
    assert(error.code == ipc::IpcErrorCode::None);
    assert(error.win32Error == ERROR_INVALID_PARAMETER);
    assert(GetLastError() == ERROR_INVALID_PARAMETER);
    // Legacy call form remains usable.
    assert(!client.focusIn(1));
}

// Deterministic handle-lifecycle test: while a simulated in-flight request
// holds mutex_ (as request() does for its whole write/read I/O), a protocol
// violation close must block until the lock is released, and must not close
// the pipe handle in the middle of the request. This exercises the exact
// race between request() releasing the lock and the public API's reply
// validation calling closeOnProtocolViolation(). The server script is empty:
// no request is ever sent through request(), the connection is used only to
// provide a live pipe for the handshake and is then abandoned deliberately.
void testConcurrentProtocolViolationWaitsForInFlightRequest() {
    ScriptedPipeServer server({});
    fcitx::PipeClient client(server.name());
    dial(server, client);
    assert(client.connected());
    const auto generation = client.connectionGeneration();

    std::unique_lock<std::mutex> held;
    fcitx::PipeClientTestAccessor::holdMutex(client, held);
    assert(held.owns_lock());

    std::atomic<bool> closeReturned{false};
    std::thread closer([&] {
        fcitx::PipeClientTestAccessor::closeOnViolation(client, generation);
        closeReturned.store(true);
    });

    // The closer must be blocked on mutex_ while the "request" owns it; the
    // pipe handle must still be open and unchanged.
    Sleep(150);
    assert(!closeReturned.load());
    assert(client.connected());

    // Releasing the simulated request lets the close proceed.
    held.unlock();
    for (int i = 0; i < 200 && !closeReturned.load(); ++i)
        Sleep(10);
    assert(closeReturned.load());
    assert(!client.connected());
    closer.join();
    server.shutdown();
    assert(server.ok());
}

// A late protocol-violation close from a previous connection generation must
// not tear down a newer reconnected pipe.
void testStaleProtocolViolationDoesNotCloseNewConnection() {
    ScriptedPipeServer server({replyStep(ipc::MessageType::Ack)});
    fcitx::PipeClient client(server.name());
    dial(server, client);
    const auto currentGen = client.connectionGeneration();
    assert(currentGen > 0);

    fcitx::PipeClientTestAccessor::closeOnViolation(client, currentGen - 1);
    assert(client.connected());
    assert(client.focusIn(1));
    server.shutdown();
    assert(server.ok());
}

// After a protocol violation the connection is untrusted: the next request
// must fail with Transport/not-connected and must not reuse the closed pipe.
// The server has a single scripted step (the bad poll payload); after the
// client closes the pipe the server's loop ends normally, so ok() holds.
void testProtocolViolationLeavesConnectionUntrusted() {
    ScriptedPipeServer server(
        {replyStep(ipc::MessageType::KeyReply, std::vector<uint8_t>{0})});
    fcitx::PipeClient client(server.name());
    dial(server, client);

    auto error = sentinelError();
    ipc::KeyReply reply;
    assert(!client.poll(1, reply, &error));
    assert(error.kind == fcitx::IpcFailureKind::Protocol);
    assert(error.win32Error == ERROR_INVALID_DATA);
    assert(!client.connected());

    // Subsequent requests must fail fast as not connected, not reuse the pipe.
    assert(!client.poll(1, reply, &error));
    assert(error.kind == fcitx::IpcFailureKind::Transport);
    assert(error.win32Error == ERROR_PIPE_NOT_CONNECTED);
    assert(!client.connected());
    server.shutdown();
    assert(server.ok());
}

} // namespace

int main() {
    testNormalRequests();
    testRemoteErrorsAndConnectionLifetime();
    testInvalidErrorPayloadsAreProtocolErrors();
    testUnexpectedReplyTypesAreProtocolErrors();
    testReplyIdMismatchIsProtocolErrorAndClosesPipe();
    testTimeoutIsTransportError();
    testCustomIoTimeout();
    testDisconnectIsTransportError();
    testNotConnectedIsTransportError();
    testConcurrentProtocolViolationWaitsForInFlightRequest();
    testStaleProtocolViolationDoesNotCloseNewConnection();
    testProtocolViolationLeavesConnectionUntrusted();
    return 0;
}
