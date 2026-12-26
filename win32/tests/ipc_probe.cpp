#include "../ipc/pipeidentity.h"
#include "../ipc/serviceclient.h"
#include "../ipc/transport.h"
#include "../tsf/pipeclient.h"
#include <algorithm>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace {

void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

fcitx::PipeClient::KeyReply key(fcitx::PipeClient &client, uint64_t context,
                                uint32_t value, uint32_t modifiers = 0) {
    fcitx::PipeClient::KeyReply reply;
    if (!client.key(context, false, value, 0, modifiers, 0, reply)) {
        throw std::runtime_error("key request failed for VK " +
                                 std::to_string(value));
    }
    return reply;
}

fcitx::PipeClient::KeyReply type(fcitx::PipeClient &client, uint64_t context,
                                 const std::string &text) {
    fcitx::PipeClient::KeyReply reply;
    for (const auto letter : text) {
        reply = key(client, context, static_cast<uint32_t>(letter));
        require(reply.consumed && reply.commit.empty(),
                "pinyin letter was not composed");
    }
    return reply;
}

uint64_t create(fcitx::PipeClient &client) {
    uint64_t context = 0;
    require(client.connect(), "Core connection failed");
    require(client.createContext(1ULL << 1, context) && client.focusIn(context),
            "context creation failed");
    return context;
}

void checkRawErrorContract() {
    namespace ipc = fcitx::win32::ipc;
    using ipc::MessageType;
    struct PipeCloser {
        HANDLE handle = INVALID_HANDLE_VALUE;
        ~PipeCloser() {
            if (handle != INVALID_HANDLE_VALUE) {
                CloseHandle(handle);
            }
        }
    };
    PipeCloser pipe{CreateFileW(ipc::pipeName().c_str(),
                                GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                OPEN_EXISTING, ipc::kPipeClientFlags, nullptr)};
    require(pipe.handle != INVALID_HANDLE_VALUE,
            "raw error-contract pipe connection failed");
    DWORD mode = PIPE_READMODE_MESSAGE;
    require(SetNamedPipeHandleState(pipe.handle, &mode, nullptr, nullptr) !=
                FALSE,
            "raw error-contract SetNamedPipeHandleState failed");
    auto exchange = [handle = pipe.handle](ipc::Frame &frame) {
        require(ipc::writeFrame(handle, frame, 1000) &&
                    ipc::readFrame(handle, frame, 2000),
                "raw error-contract frame exchange failed");
    };
    ipc::Frame frame;
    frame.type = MessageType::Hello;
    frame.requestId = 1;
    exchange(frame);
    require(frame.type == MessageType::HelloReply && frame.requestId == 1 &&
                frame.contextId == 0,
            "raw Hello handshake failed");

    frame = {};
    frame.type = MessageType::CreateContext;
    frame.requestId = 2;
    {
        ipc::Writer writer;
        writer.string("raw-error-probe");
        writer.u64(1ULL << 1);
        frame.payload = writer.take();
    }
    exchange(frame);
    require(frame.type == MessageType::CreateContextReply &&
                frame.requestId == 2 && frame.contextId != 0,
            "raw CreateContext failed");
    const auto context = frame.contextId;
    ipc::Reader contextReader(frame.payload.data(), frame.payload.size());
    uint64_t payloadContext = 0;
    require(contextReader.u64(payloadContext) && payloadContext == context &&
                contextReader.remaining() == 0,
            "raw CreateContext payload mismatch");

    ipc::ErrorReply error;
    frame = {};
    frame.type = static_cast<MessageType>(60000);
    frame.requestId = 3;
    frame.contextId = context;
    exchange(frame);
    require(frame.type == MessageType::Error && frame.requestId == 3 &&
                frame.contextId == context &&
                ipc::decodeErrorReply(frame.payload, error) &&
                error.code == ipc::IpcErrorCode::UnsupportedMessage &&
                !error.message.empty(),
            "unsupported message did not return UnsupportedMessage");

    frame = {};
    frame.type = MessageType::CreateContext;
    frame.requestId = 4;
    {
        ipc::Writer writer;
        writer.string("missing-capabilities");
        frame.payload = writer.take();
    }
    exchange(frame);
    require(frame.type == MessageType::Error && frame.requestId == 4 &&
                ipc::decodeErrorReply(frame.payload, error) &&
                error.code == ipc::IpcErrorCode::InvalidRequest,
            "malformed CreateContext did not return InvalidRequest");

    frame = {};
    frame.type = MessageType::SetMode;
    frame.requestId = 5;
    frame.contextId = context;
    {
        ipc::Writer writer;
        writer.u8(1);
        frame.payload = writer.take();
    }
    exchange(frame);
    require(frame.type == MessageType::Error && frame.requestId == 5 &&
                ipc::decodeErrorReply(frame.payload, error) &&
                error.code == ipc::IpcErrorCode::ContextNotFocused,
            "unfocused context did not return ContextNotFocused");

    frame = {};
    frame.type = MessageType::FocusIn;
    frame.requestId = 6;
    frame.contextId = 0xffffffffULL;
    exchange(frame);
    require(frame.type == MessageType::Error && frame.requestId == 6 &&
                ipc::decodeErrorReply(frame.payload, error) &&
                error.code == ipc::IpcErrorCode::AccessDenied,
            "unknown context did not return generic AccessDenied");
}

} // namespace

int main(int argumentCount, char **arguments) {
    if (argumentCount == 2 && std::string(arguments[1]) == "--check-ui-test") {
#ifdef FCITX5_UI_TEST
        return 0;
#else
        return 1;
#endif
    }
    try {
        fcitx::PipeClient client;
        if (argumentCount == 2 && std::string(arguments[1]) == "--diagnose") {
            namespace ipc = fcitx::win32::ipc;
            const ipc::SandboxieApi sandbox;
            const auto identity = ipc::uacLoginIdentity(sandbox);
            const auto &environment = identity.local;
            std::wcout << L"sandboxState="
                       << static_cast<unsigned>(
                              sandbox.process(GetCurrentProcessId()))
                       << L"\nisolation="
                       << static_cast<unsigned>(environment.isolation)
                       << L"\ntokenKnown=" << environment.tokenKnown
                       << L"\nappContainer=" << environment.appContainer
                       << L"\nlowIntegrity=" << environment.lowIntegrity
                       << L"\nuserSid=" << environment.userSid << L"\nsession="
                       << environment.sessionId << L"\nauthenticationId="
                       << environment.authenticationId.HighPart << L":"
                       << environment.authenticationId.LowPart << L"\n";
            std::wcout << L"elevationKnown=" << environment.elevationKnown
                       << L"\nelevation=" << environment.elevationType
                       << L"\nlinkedError=" << identity.linkedError
                       << L"\nlinkedValid=" << ipc::validUacLink(identity)
                       << L"\nuacHostServices="
                       << ipc::uacHostServiceClient(environment) << L"\n";
            std::wcout << L"pipe=" << ipc::pipeName() << L"\n";
            const bool connected = client.connect();
            std::wcout << L"pid=" << GetCurrentProcessId() << L"\nhostOnly="
                       << fcitx::win32::ipc::hostOnlyClient() << L"\nserverPid="
                       << client.serverProcessId() << L"\nerror="
                       << client.connectionError() << L"\n";
            std::cout << "stage=" << client.connectionStage() << "\n";
            HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,
                                         FALSE, client.serverProcessId());
            HANDLE token = nullptr;
            if (process) {
                if (OpenProcessToken(process, TOKEN_QUERY, &token)) {
                    const ipc::TokenQueryHandle lifetime(token);
                    const auto server = ipc::tokenEnvironment(token);
                    const auto relation = ipc::pipeLoginDecision(
                        identity, server, server.sessionId, false);
                    std::cout << "serverLoginMatch="
                              << static_cast<unsigned>(relation.match) << "\n";
                } else {
                    std::cout << "serverTokenError=" << GetLastError() << "\n";
                }
                CloseHandle(process);
            }
            if (connected) {
                fcitx::ipc::InputMethodsReply methods;
                require(client.getInputMethods(methods) &&
                            methods.error == fcitx::ipc::SettingsError::None,
                        "Cannot read host input methods");
                std::cout << "revision=" << methods.selection.revision << "\n";
                for (const auto &id : methods.selection.enabled)
                    std::cout << "method=" << id << "\n";
            }
            return connected ? 0 : 1;
        }
        const auto context = create(client);
        if (argumentCount == 4 && std::string(arguments[1]) == "--hold") {
            const auto wideName = [](const char *text) {
                return std::wstring(text, text + strlen(text));
            };
            const auto ready = OpenEventW(EVENT_MODIFY_STATE, FALSE,
                                          wideName(arguments[2]).c_str());
            const auto stop =
                OpenEventW(SYNCHRONIZE, FALSE, wideName(arguments[3]).c_str());
            require(ready && stop, "cross-architecture events missing");
            std::cout << "server_pid=" << client.serverProcessId() << std::endl;
            require(SetEvent(ready), "ready signal failed");
            bool stopped = false;
            for (unsigned attempt = 0; attempt < 1000; ++attempt) {
                fcitx::PipeClient::KeyReply reply;
                require(client.poll(context, reply),
                        "peer disconnection interrupted polling");
                if (WaitForSingleObject(stop, 10) == WAIT_OBJECT_0) {
                    stopped = true;
                    break;
                }
            }
            CloseHandle(ready);
            CloseHandle(stop);
            require(stopped, "cross-architecture stop timed out");
            require(client.focusOut(context) && client.destroyContext(context),
                    "hold cleanup failed");
            return 0;
        }
        if (argumentCount == 2 &&
            std::string(arguments[1]) == "--check-candidates") {
            fcitx::PipeClient::KeyReply reply;
            require(client.setMode(context, true, reply) && reply.enabled,
                    "No enabled Chinese input method");
            reply = type(client, context, "NI");
            require(!reply.preedit.empty() && !reply.candidates.empty(),
                    "Host Core returned no preedit/candidates");
            std::cout << "method=" << reply.inputMethod
                      << "\ncandidateCount=" << reply.candidates.size() << "\n";
            require(client.reset(context, reply) && client.focusOut(context) &&
                        client.destroyContext(context),
                    "Candidate probe context cleanup failed");
            std::cout << "PASS: host Core preedit and candidates (no "
                         "commit/configuration writes)\n";
            return 0;
        }
        if (argumentCount == 2 && std::string(arguments[1]) == "--ready") {
            require(client.focusOut(context) && client.destroyContext(context),
                    "ready context cleanup failed");
            return 0;
        }
        auto reply = type(client, context, "NIHAO");
        const std::string hello = "\xe4\xbd\xa0\xe5\xa5\xbd";
        require(reply.enabled && !reply.preedit.empty() &&
                    !reply.candidates.empty(),
                "pinyin snapshot missing");
        const auto candidate = std::find_if(
            reply.candidates.begin(), reply.candidates.end(),
            [&hello](const auto &item) { return item.text == hello; });
        require(candidate != reply.candidates.end(),
                "real dictionary did not produce nihao");
        const auto index =
            static_cast<uint32_t>(candidate - reply.candidates.begin());
        require(index < 9, "candidate is not on the first page");
        const auto selected = key(client, context, '1' + index);
        require(selected.consumed && selected.commit == hello &&
                    selected.preedit.empty(),
                "numeric selection failed");
        require(client.reset(context, reply), "reset failed");
        reply = type(client, context, "NIHAO");
        const auto first = reply.candidates.front().text;
        reply = key(client, context, VK_SPACE);
        require(reply.consumed && reply.commit == first,
                "space selection failed");
        require(client.reset(context, reply), "reset failed");
        reply = type(client, context, "NI");
        reply = key(client, context, VK_BACK);
        require(reply.consumed && !reply.preedit.empty(), "backspace failed");
        reply = key(client, context, VK_ESCAPE);
        require(reply.consumed && reply.preedit.empty() &&
                    reply.candidates.empty(),
                "escape failed");
        reply = key(client, context, 'C', 2);
        require(!reply.consumed && reply.commit.empty(),
                "Ctrl+C was intercepted");
        reply = key(client, context, VK_SPACE, 2);
        require(reply.consumed && !reply.enabled, "English mode switch failed");
        reply = key(client, context, 'A');
        require(!reply.consumed && reply.commit.empty(),
                "English key was not passed through");
        reply = key(client, context, VK_SPACE, 2);
        require(reply.consumed && reply.enabled, "Chinese mode switch failed");
        type(client, context, "NI");
        require(client.setMode(context, false, reply) && !reply.enabled &&
                    reply.preedit.empty() && reply.candidates.empty() &&
                    reply.commit.empty(),
                "explicit English mode did not cancel Pinyin");
        require(client.setMode(context, false, reply) && !reply.enabled,
                "explicit mode is not idempotent");
        require(!key(client, context, 'N').consumed,
                "explicit English mode did not pass through letters");
        require(client.setMode(context, true, reply) && reply.enabled,
                "explicit Chinese mode failed");
        require(client.setMode(context, true, reply) && reply.enabled,
                "explicit Chinese mode is not idempotent");
        type(client, context, "NI");
        fcitx::PipeClient second;
        const auto secondContext = create(second);
        require(second.poll(secondContext, reply) && reply.preedit.empty(),
                "contexts leaked preedit");
        require(client.poll(context, reply) && !reply.preedit.empty(),
                "second connection reset first context");
        fcitx::PipeClient::KeyReply unauthorized;
        require(!second.setMode(context, false, unauthorized),
                "cross-connection context access allowed");
        {
            namespace ipc = fcitx::win32::ipc;
            fcitx::IpcError error;
            const std::string foreignMessage = [&] {
                require(!second.setMode(context, false, unauthorized, &error),
                        "cross-connection context access allowed");
                require(error.kind == fcitx::IpcFailureKind::Remote &&
                            error.code == ipc::IpcErrorCode::AccessDenied,
                        "foreign context denial differs from generic "
                        "AccessDenied");
                return error.message;
            }();
            require(client.connected() && second.connected(),
                    "context ownership error disconnected the pipe");
            require(!client.focusIn(0xffffffffffffULL, &error) &&
                        error.kind == fcitx::IpcFailureKind::Remote &&
                        error.code == ipc::IpcErrorCode::AccessDenied &&
                        error.message == foreignMessage,
                    "unknown context denial is externally distinguishable");
            require(client.connected(),
                    "unknown context disconnected the pipe");
            fcitx::PipeClient::KeyReply keyReply;
            require(!client.key(context, false, 'A', 0, 0, 0, keyReply,
                                0x110000, &error) &&
                        error.kind == fcitx::IpcFailureKind::Remote &&
                        error.code == ipc::IpcErrorCode::InvalidRequest,
                    "invalid key payload did not return InvalidRequest");
            require(!client.candidateAction(context, 0xdeadbeefULL,
                                            ipc::CandidateAction::Select, 0,
                                            keyReply, &error) &&
                        error.kind == fcitx::IpcFailureKind::Remote &&
                        error.code == ipc::IpcErrorCode::StaleCandidate,
                    "stale generation did not return StaleCandidate");
            require(client.connected(),
                    "stale candidate disconnected the pipe");
            require(client.poll(context, keyReply),
                    "candidate snapshot failed");
            require(keyReply.candidateGeneration &&
                        !keyReply.candidates.empty(),
                    "no live candidate generation for index check");
            require(!client.candidateAction(
                        context, keyReply.candidateGeneration,
                        ipc::CandidateAction::Select, 9999, keyReply, &error) &&
                        error.kind == fcitx::IpcFailureKind::Remote &&
                        error.code == ipc::IpcErrorCode::InvalidCandidate,
                    "invalid candidate index did not return InvalidCandidate");
            fcitx::PipeClient idle;
            uint64_t idleContext = 0;
            require(idle.connect() &&
                        idle.createContext(1ULL << 1, idleContext),
                    "unfocused context creation failed");
            require(!idle.key(idleContext, false, 'A', 0, 0, 0, keyReply, 0,
                              &error) &&
                        error.kind == fcitx::IpcFailureKind::Remote &&
                        error.code == ipc::IpcErrorCode::ContextNotFocused,
                    "unfocused context did not return ContextNotFocused");
            require(idle.destroyContext(idleContext),
                    "unfocused context cleanup failed");
            checkRawErrorContract();
        }
        require(client.focusOut(context) && client.destroyContext(context),
                "context destruction failed");
        require(second.focusOut(secondContext) &&
                    second.destroyContext(secondContext),
                "second destruction failed");
        std::cout
            << "PASS: real pinyin preedit, candidates, numeric/space "
               "selection, reset, shortcuts, modes and isolated clients\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
