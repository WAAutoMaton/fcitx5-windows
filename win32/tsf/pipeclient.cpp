#include "pipeclient.h"
#include "../ipc/installation.h"
#include "../ipc/pipeidentity.h"
#include "../ipc/transport.h"
#include <atomic>
#include <cstdio>
#include <filesystem>

namespace fcitx {
namespace {
constexpr const char *clientArchitecture() {
#if defined(_M_ARM64EC) || defined(__arm64ec__)
    return "arm64ec";
#elif defined(_M_ARM64) || defined(__aarch64__)
    return "arm64";
#elif defined(_M_IX86) || defined(__i386__)
    return "x86";
#elif defined(_M_X64) || defined(__x86_64__)
    return "x64";
#else
    return sizeof(void *) == 4 ? "x86" : "x64";
#endif
}

struct ConnectionTrace {
    PipeClient &client;
    win32::diagnostic::Logger *logger;
    ULONGLONG started = GetTickCount64();
    TOKEN_ELEVATION_TYPE elevation = TokenElevationTypeDefault;
    bool elevationKnown = false;
    ~ConnectionTrace() {
        if (logger && logger->enabled())
            logger->event(win32::diagnostic::Level::Info, "pipe_connect",
                          {{"client_arch", clientArchitecture()},
                           {"stage", client.connectionStage()},
                           {"error", client.connectionError()},
                           {"server_pid", client.serverProcessId()},
                           {"elevation", static_cast<unsigned>(elevation)},
                           {"elevation_known", elevationKnown},
                           {"elapsed_ms", GetTickCount64() - started}});
        if (client.connectionError() && (!logger || !logger->enabled())) {
            static std::atomic<ULONGLONG> nextTrace{0};
            auto next = nextTrace.load();
            if (started >= next &&
                nextTrace.compare_exchange_strong(next, started + 5000)) {
                wchar_t message[256]{};
                swprintf_s(
                    message,
                    L"Fcitx5: pipe connection failed stage=%hs error=%lu\n",
                    client.connectionStage(), client.connectionError());
                OutputDebugStringW(message);
            }
        }
    }
};
} // namespace

namespace {

void clearError(IpcError *error) {
    if (error) {
        *error = IpcError{};
    }
}

void setFailure(IpcError *error, IpcFailureKind kind, DWORD win32Error,
                std::string message) {
    if (!error) {
        return;
    }
    error->kind = kind;
    error->win32Error = win32Error;
    error->message = std::move(message);
}

} // namespace

PipeClient::~PipeClient() { disconnect(); }

bool PipeClient::connect() {
    std::lock_guard<std::mutex> lock(mutex_);
    ConnectionTrace trace{*this, logger_};
    if (connectedLocked()) {
        return true;
    }
    serverProcessId_ = 0;
    const auto environment = ipc::clientEnvironment(sandbox_);
    trace.elevation = environment.elevationType;
    trace.elevationKnown = environment.elevationKnown;
    const auto policy = ipc::isolationPolicy(environment);
    const bool restricted = policy == ipc::IsolationPolicy::RestrictedInput;
    if (policy == ipc::IsolationPolicy::Refuse || !environment.tokenKnown) {
        connectionError_ = ERROR_ACCESS_DENIED;
        connectionStage_ = "client environment";
        return false;
    }
    const auto name =
        name_.empty() ? (restricted ? ipc::inputPipeName() : ipc::pipeName())
                      : name_;
    connectionStage_ = "WaitNamedPipe";
    if (name.empty() || !WaitNamedPipeW(name.c_str(), 50)) {
        connectionError_ = name.empty() ? ERROR_INVALID_NAME : GetLastError();
        return false;
    }
    connectionStage_ = "CreateFile";
    connectionGeneration_.fetch_add(1, std::memory_order_acq_rel);
    pipe_ = CreateFileW(
        name.c_str(),
        restricted ? ipc::kInputPipeAccess : GENERIC_READ | GENERIC_WRITE, 0,
        nullptr, OPEN_EXISTING, ipc::kPipeClientFlags, nullptr);
    connected_.store(pipe_ != INVALID_HANDLE_VALUE, std::memory_order_release);
    if (!connectedLocked()) {
        connectionError_ = GetLastError();
        return false;
    }
    ULONG server = 0;
    if (GetNamedPipeServerProcessId(pipe_, &server))
        serverProcessId_ = server;
    connectionStage_ = "server ownership";
    if (sandbox_.hostOnly() && (!GetNamedPipeServerProcessId(pipe_, &server) ||
                                !sandbox_.acceptsServer(server))) {
        connectionError_ = ERROR_ACCESS_DENIED;
        closePipeLocked();
        OutputDebugStringW(
            L"Fcitx5: refusing sandboxed or unknown Pipe server.\n");
        return false;
    }
    DWORD mode = PIPE_READMODE_MESSAGE;
    const auto fail = [this](DWORD error) {
        closePipeLocked();
        connectionError_ = error;
        return false;
    };
    ipc::Frame request;
    request.type = ipc::MessageType::Hello;
    request.requestId = nextRequestId_++;
    ipc::Frame response;
    uint16_t version = 0;
    connectionStage_ = "SetNamedPipeHandleState";
    if (!SetNamedPipeHandleState(pipe_, &mode, nullptr, nullptr))
        return fail(GetLastError());
    connectionStage_ = "Hello write";
    if (!writeFrame(request))
        return fail(GetLastError());
    connectionStage_ = "Hello read";
    if (!readFrame(response))
        return fail(GetLastError());
    connectionStage_ = "Hello validation";
    if (response.type != ipc::MessageType::HelloReply ||
        response.requestId != request.requestId || response.contextId != 0)
        return fail(ERROR_INVALID_DATA);
    ipc::Reader reader(response.payload.data(), response.payload.size());
    if (!reader.u16(version) || reader.remaining())
        return fail(ERROR_INVALID_DATA);
    if (version != ipc::kVersion)
        return fail(ERROR_REVISION_MISMATCH);
    if (restricted) {
        connectionStage_ = "server identity handshake";
        request.type = ipc::MessageType::AuthenticateServer;
        request.requestId = nextRequestId_++;
        if (!writeFrame(request) || !readFrame(response))
            return fail(GetLastError());
        uint64_t value = 0;
        ipc::Reader identity(response.payload.data(), response.payload.size());
        if (response.type != ipc::MessageType::ServerIdentityReply ||
            response.requestId != request.requestId || response.contextId ||
            !identity.u64(value) || !value || identity.remaining() ||
            value >= UINTPTR_MAX - 1)
            return fail(ERROR_INVALID_DATA);
        const auto process =
            reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(value));
        HMODULE module = nullptr;
        WCHAR modulePath[32768]{};
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&ipc::inputPipeName),
                           &module);
        const auto length = GetModuleFileNameW(module, modulePath, 32768);
        const auto expected =
            length && length < 32768
                ? (ipc::installationRootForModulePath(modulePath) / L"bin" /
                   L"Fcitx5.exe")
                      .lexically_normal()
                      .wstring()
                : std::wstring{};
        ULONG peerId = 0;
        const bool bound = GetNamedPipeServerProcessId(pipe_, &peerId) &&
                           GetProcessId(process) == peerId;
        const bool verified =
            bound &&
            ipc::verifiedServerHandle(pipe_, process, environment, expected);
        if (bound)
            CloseHandle(process);
        if (!verified)
            return fail(ERROR_ACCESS_DENIED);
    }
    connectionError_ = ERROR_SUCCESS;
    if (GetNamedPipeServerProcessId(pipe_, &server))
        serverProcessId_ = server;
    connectionStage_ = "connected";
    return true;
}

void PipeClient::disconnect() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (connectedLocked()) {
        if (logger_)
            logger_->event(win32::diagnostic::Level::Info, "pipe_disconnect");
        closePipeLocked();
    }
}

bool PipeClient::createContext(uint64_t capabilities, uint64_t &contextId,
                               IpcError *error) {
    clearError(error);
    contextId = 0;
    ipc::Writer writer;
    writer.string("win32-tsf");
    writer.u64(capabilities);
    ipc::Frame response;
    uint64_t generation = 0;
    if (!request(ipc::MessageType::CreateContext, 0, writer.take(), response,
                 error, &generation)) {
        return false;
    }
    if (response.type != ipc::MessageType::CreateContextReply) {
        return rejectProtocol(error, "unexpected create_context reply type",
                              generation);
    }
    ipc::Reader reader(response.payload.data(), response.payload.size());
    uint64_t result = 0;
    if (!reader.u64(result) || !result || result != response.contextId ||
        reader.remaining()) {
        return rejectProtocol(error, "invalid create_context reply payload",
                              generation);
    }
    contextId = result;
    return true;
}

bool PipeClient::focusIn(uint64_t contextId, IpcError *error) {
    ipc::Frame response;
    uint64_t generation = 0;
    if (!request(ipc::MessageType::FocusIn, contextId, {}, response, error,
                 &generation)) {
        return false;
    }
    if (response.type != ipc::MessageType::Ack || !response.payload.empty()) {
        return rejectProtocol(error, "unexpected focus_in reply", generation);
    }
    return true;
}

bool PipeClient::focusOut(uint64_t contextId, IpcError *error) {
    ipc::Frame response;
    uint64_t generation = 0;
    if (!request(ipc::MessageType::FocusOut, contextId, {}, response, error,
                 &generation)) {
        return false;
    }
    if (response.type != ipc::MessageType::Ack || !response.payload.empty()) {
        return rejectProtocol(error, "unexpected focus_out reply", generation);
    }
    return true;
}

bool PipeClient::destroyContext(uint64_t contextId, IpcError *error) {
    ipc::Frame response;
    uint64_t generation = 0;
    if (!request(ipc::MessageType::DestroyContext, contextId, {}, response,
                 error, &generation)) {
        return false;
    }
    if (response.type != ipc::MessageType::Ack || !response.payload.empty()) {
        return rejectProtocol(error, "unexpected destroy_context reply",
                              generation);
    }
    return true;
}

bool PipeClient::key(uint64_t contextId, bool release, uint32_t virtualKey,
                     uint32_t scanCode, uint32_t modifiers, uint32_t time,
                     KeyReply &reply, uint32_t unicode, IpcError *error) {
    ipc::Writer writer;
    writer.u32(virtualKey);
    writer.u32(scanCode);
    writer.u32(modifiers);
    writer.u32(time);
    writer.u32(unicode);
    ipc::Frame response;
    uint64_t generation = 0;
    if (!request(release ? ipc::MessageType::KeyUp : ipc::MessageType::KeyDown,
                 contextId, writer.take(), response, error, &generation)) {
        return false;
    }
    if (response.type != ipc::MessageType::KeyReply ||
        !ipc::decodeKeyReply(response.payload, reply)) {
        return rejectProtocol(error, "unexpected key reply", generation);
    }
    return true;
}

bool PipeClient::poll(uint64_t contextId, KeyReply &reply, IpcError *error) {
    ipc::Frame response;
    uint64_t generation = 0;
    if (!request(ipc::MessageType::PollState, contextId, {}, response, error,
                 &generation)) {
        return false;
    }
    if (response.type != ipc::MessageType::KeyReply ||
        !ipc::decodeKeyReply(response.payload, reply)) {
        return rejectProtocol(error, "unexpected poll reply", generation);
    }
    return true;
}

bool PipeClient::candidateAction(uint64_t contextId,
                                 uint64_t candidateGeneration,
                                 ipc::CandidateAction action, uint32_t index,
                                 KeyReply &reply, IpcError *error) {
    ipc::Writer writer;
    writer.u64(candidateGeneration);
    writer.u8(static_cast<uint8_t>(action));
    writer.u32(index);
    ipc::Frame response;
    uint64_t generation = 0;
    if (!request(ipc::MessageType::CandidateAction, contextId, writer.take(),
                 response, error, &generation)) {
        return false;
    }
    if (response.type != ipc::MessageType::KeyReply ||
        !ipc::decodeKeyReply(response.payload, reply)) {
        return rejectProtocol(error, "unexpected candidate action reply",
                              generation);
    }
    return true;
}

bool PipeClient::hoverCandidate(uint64_t contextId,
                                uint64_t candidateGeneration,
                                ipc::CandidateHoverTarget target,
                                uint32_t index, uint32_t hoverSerial,
                                IpcError *error) {
    ipc::Writer writer;
    writer.u64(candidateGeneration);
    writer.u8(static_cast<uint8_t>(target));
    writer.u32(index);
    writer.u32(hoverSerial);
    ipc::Frame response;
    uint64_t generation = 0;
    if (!request(ipc::MessageType::HoverCandidate, contextId, writer.take(),
                 response, error, &generation)) {
        return false;
    }
    if (response.type != ipc::MessageType::Ack || !response.payload.empty()) {
        return rejectProtocol(error, "unexpected hover candidate reply",
                              generation);
    }
    return true;
}

bool PipeClient::reset(uint64_t contextId, KeyReply &reply, IpcError *error) {
    ipc::Frame response;
    uint64_t generation = 0;
    if (!request(ipc::MessageType::Reset, contextId, {}, response, error,
                 &generation)) {
        return false;
    }
    if (response.type != ipc::MessageType::KeyReply ||
        !ipc::decodeKeyReply(response.payload, reply)) {
        return rejectProtocol(error, "unexpected reset reply", generation);
    }
    return true;
}

bool PipeClient::setMode(uint64_t contextId, bool enabled, KeyReply &reply,
                         IpcError *error) {
    ipc::Writer writer;
    writer.u8(enabled);
    ipc::Frame response;
    uint64_t generation = 0;
    if (!request(ipc::MessageType::SetMode, contextId, writer.take(), response,
                 error, &generation)) {
        return false;
    }
    if (response.type != ipc::MessageType::KeyReply ||
        !ipc::decodeKeyReply(response.payload, reply)) {
        return rejectProtocol(error, "unexpected set mode reply", generation);
    }
    return true;
}

bool PipeClient::cycleInputMethod(uint64_t contextId, KeyReply &reply,
                                  IpcError *error) {
    ipc::Frame response;
    uint64_t generation = 0;
    if (!request(ipc::MessageType::CycleInputMethod, contextId, {}, response,
                 error, &generation)) {
        return false;
    }
    if (response.type != ipc::MessageType::KeyReply ||
        !ipc::decodeKeyReply(response.payload, reply)) {
        return rejectProtocol(error, "unexpected cycle input method reply",
                              generation);
    }
    return true;
}
bool PipeClient::selectInputMethod(uint64_t contextId, const std::string &id,
                                   KeyReply &reply, IpcError *error) {
    ipc::Writer writer;
    writer.string(id);
    ipc::Frame response;
    uint64_t generation = 0;
    if (!request(ipc::MessageType::SelectInputMethod, contextId, writer.take(),
                 response, error, &generation)) {
        return false;
    }
    if (response.type != ipc::MessageType::KeyReply ||
        !ipc::decodeKeyReply(response.payload, reply)) {
        return rejectProtocol(error, "unexpected select input method reply",
                              generation);
    }
    return true;
}
bool PipeClient::getInputMethods(ipc::InputMethodsReply &reply,
                                 IpcError *error) {
    ipc::Frame response;
    uint64_t generation = 0;
    if (!request(ipc::MessageType::GetInputMethods, 0, {}, response, error,
                 &generation)) {
        return false;
    }
    if (response.type != ipc::MessageType::InputMethodsReply ||
        !ipc::decodeInputMethods(response.payload, reply)) {
        return rejectProtocol(error, "unexpected input methods reply",
                              generation);
    }
    return true;
}
bool PipeClient::setInputMethods(const ipc::InputMethodSelection &selection,
                                 ipc::InputMethodsReply &reply,
                                 IpcError *error) {
    ipc::Frame response;
    uint64_t generation = 0;
    if (!request(ipc::MessageType::SetInputMethods, 0,
                 ipc::encodeSelection(selection), response, error,
                 &generation)) {
        return false;
    }
    if (response.type != ipc::MessageType::InputMethodsReply ||
        !ipc::decodeInputMethods(response.payload, reply)) {
        return rejectProtocol(error, "unexpected input methods reply",
                              generation);
    }
    return true;
}
bool PipeClient::getMethodConfig(const std::string &id,
                                 ipc::MethodConfigReply &reply,
                                 IpcError *error) {
    ipc::Frame response;
    uint64_t generation = 0;
    if (!request(ipc::MessageType::GetMethodConfig, 0,
                 ipc::encodeMethodConfigRequest({id, 0, {}}), response, error,
                 &generation)) {
        return false;
    }
    if (response.type != ipc::MessageType::MethodConfigReply ||
        !ipc::decodeMethodConfig(response.payload, reply)) {
        return rejectProtocol(error, "unexpected method config reply",
                              generation);
    }
    return true;
}
bool PipeClient::setMethodConfig(const ipc::MethodConfigRequest &config,
                                 ipc::MethodConfigReply &reply,
                                 IpcError *error) {
    ipc::Frame response;
    uint64_t generation = 0;
    if (!request(ipc::MessageType::SetMethodConfig, 0,
                 ipc::encodeMethodConfigRequest(config), response, error,
                 &generation)) {
        return false;
    }
    if (response.type != ipc::MessageType::MethodConfigReply ||
        !ipc::decodeMethodConfig(response.payload, reply)) {
        return rejectProtocol(error, "unexpected method config reply",
                              generation);
    }
    return true;
}

bool PipeClient::getAddonConfig(const std::string &id,
                                ipc::MethodConfigReply &reply,
                                IpcError *error) {
    ipc::Frame response;
    uint64_t generation = 0;
    if (!request(ipc::MessageType::GetAddonConfig, 0,
                 ipc::encodeMethodConfigRequest({id, 0, {}}), response, error,
                 &generation)) {
        return false;
    }
    if (response.type != ipc::MessageType::AddonConfigReply ||
        !ipc::decodeMethodConfig(response.payload, reply)) {
        return rejectProtocol(error, "unexpected addon config reply",
                              generation);
    }
    return true;
}

bool PipeClient::setAddonConfig(const ipc::MethodConfigRequest &config,
                                ipc::MethodConfigReply &reply,
                                IpcError *error) {
    ipc::Frame response;
    uint64_t generation = 0;
    if (!request(ipc::MessageType::SetAddonConfig, 0,
                 ipc::encodeMethodConfigRequest(config), response, error,
                 &generation)) {
        return false;
    }
    if (response.type != ipc::MessageType::AddonConfigReply ||
        !ipc::decodeMethodConfig(response.payload, reply)) {
        return rejectProtocol(error, "unexpected addon config reply",
                              generation);
    }
    return true;
}

bool PipeClient::getSettings(ipc::SettingsReply &reply, IpcError *error) {
    ipc::Frame response;
    uint64_t generation = 0;
    if (!request(ipc::MessageType::GetSettings, 0, {}, response, error,
                 &generation)) {
        return false;
    }
    if (response.type != ipc::MessageType::SettingsReply ||
        !ipc::decodeSettingsReply(response.payload, reply)) {
        return rejectProtocol(error, "unexpected settings reply", generation);
    }
    return true;
}

bool PipeClient::getDictionaries(ipc::DictionariesReply &reply,
                                 IpcError *error) {
    ipc::Frame response;
    uint64_t generation = 0;
    if (!request(ipc::MessageType::GetDictionaries, 0, {}, response, error,
                 &generation)) {
        return false;
    }
    if (response.type != ipc::MessageType::DictionariesReply ||
        !ipc::decodeDictionariesReply(response.payload, reply)) {
        return rejectProtocol(error, "unexpected dictionaries reply",
                              generation);
    }
    return true;
}

bool PipeClient::getPlugins(ipc::PluginsReply &reply, IpcError *error) {
    ipc::Frame response;
    uint64_t generation = 0;
    if (!request(ipc::MessageType::GetPlugins, 0, {}, response, error,
                 &generation)) {
        return false;
    }
    if (response.type != ipc::MessageType::PluginsReply ||
        !ipc::decodePluginsReply(response.payload, reply)) {
        return rejectProtocol(error, "unexpected plugins reply", generation);
    }
    return true;
}

bool PipeClient::getSkins(ipc::SkinsReply &reply, IpcError *error) {
    ipc::Frame response;
    uint64_t generation = 0;
    if (!request(ipc::MessageType::GetSkins, 0, {}, response, error,
                 &generation)) {
        return false;
    }
    if (response.type != ipc::MessageType::SkinsReply ||
        !ipc::decodeSkinsReply(response.payload, reply)) {
        return rejectProtocol(error, "unexpected skins reply", generation);
    }
    return true;
}

bool PipeClient::attachRenderChannel(
    uint64_t contextId, const ipc::RenderChannelRequest &channelReq,
    ipc::RenderChannelReply &reply, IpcError *error) {
    ipc::Frame response;
    uint64_t generation = 0;
    if (!request(ipc::MessageType::AttachRenderChannel, contextId,
                 ipc::encodeRenderChannelRequest(channelReq), response, error,
                 &generation)) {
        return false;
    }
    if (response.type != ipc::MessageType::RenderChannelReply ||
        !ipc::decodeRenderChannelReply(response.payload, reply)) {
        return rejectProtocol(error, "unexpected render channel reply",
                              generation);
    }
    return true;
}

bool PipeClient::getGlobalSettings(ipc::GlobalSettingsReply &reply,
                                   IpcError *error) {
    ipc::Frame response;
    uint64_t generation = 0;
    if (!request(ipc::MessageType::GetGlobalSettings, 0, {}, response, error,
                 &generation)) {
        return false;
    }
    if (response.type != ipc::MessageType::GlobalSettingsReply ||
        !ipc::decodeGlobalSettingsReply(response.payload, reply)) {
        return rejectProtocol(error, "unexpected global settings reply",
                              generation);
    }
    return true;
}

bool PipeClient::setGlobalSettings(const ipc::GlobalSettings &settings,
                                   ipc::GlobalSettingsReply &reply,
                                   IpcError *error) {
    ipc::Frame response;
    uint64_t generation = 0;
    if (!request(ipc::MessageType::SetGlobalSettings, 0,
                 ipc::encodeGlobalSettings(settings), response, error,
                 &generation)) {
        return false;
    }
    if (response.type != ipc::MessageType::GlobalSettingsReply ||
        !ipc::decodeGlobalSettingsReply(response.payload, reply)) {
        return rejectProtocol(error, "unexpected global settings reply",
                              generation);
    }
    return true;
}

bool PipeClient::setSettings(const ipc::PinyinSettings &settings,
                             ipc::SettingsReply &reply, IpcError *error) {
    ipc::Frame response;
    uint64_t generation = 0;
    if (!request(ipc::MessageType::SetSettings, 0,
                 ipc::encodeSettings(settings), response, error, &generation)) {
        return false;
    }
    if (response.type != ipc::MessageType::SettingsReply ||
        !ipc::decodeSettingsReply(response.payload, reply)) {
        return rejectProtocol(error, "unexpected settings reply", generation);
    }
    return true;
}

bool PipeClient::openSettings(ipc::SettingsReply &reply, IpcError *error) {
    ULONG server = 0;
    {
        // Snapshot the server PID under mutex_: reading pipe_ here while
        // another thread could be closing it is a handle-lifetime race.
        std::lock_guard<std::mutex> lock(mutex_);
        if (connectedLocked())
            GetNamedPipeServerProcessId(pipe_, &server);
    }
    if (server)
        AllowSetForegroundWindow(server);
    ipc::Frame response;
    uint64_t generation = 0;
    if (!request(ipc::MessageType::OpenSettings, 0, {}, response, error,
                 &generation)) {
        return false;
    }
    if (response.type != ipc::MessageType::SettingsReply ||
        !ipc::decodeSettingsReply(response.payload, reply)) {
        return rejectProtocol(error, "unexpected settings reply", generation);
    }
    return true;
}

bool PipeClient::hostCommand(ipc::MessageType command, DWORD &error,
                             IpcError *ipcError) {
    clearError(ipcError);
    error = ERROR_INVALID_PARAMETER;
    if (!ipc::hostCommand(command)) {
        setFailure(ipcError, IpcFailureKind::Protocol, ERROR_INVALID_PARAMETER,
                   "invalid host command");
        SetLastError(ERROR_INVALID_PARAMETER);
        return false;
    }
    ULONG server = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (connectedLocked())
            GetNamedPipeServerProcessId(pipe_, &server);
    }
    if (server)
        AllowSetForegroundWindow(server);
    ipc::Frame response;
    uint64_t generation = 0;
    if (!request(command, 0, {}, response, ipcError, &generation)) {
        return false;
    }
    if (response.type != ipc::MessageType::ServiceReply) {
        return rejectProtocol(ipcError, "unexpected service reply type",
                              generation);
    }
    ipc::Reader reader(response.payload.data(), response.payload.size());
    uint32_t result = 0;
    if (!reader.u32(result) || reader.remaining()) {
        return rejectProtocol(ipcError, "invalid service reply payload",
                              generation);
    }
    error = result;
    return true;
}

// Connection policy (applies to every request):
//   Transport failure          -> close pipe; preserve raw Win32 error.
//   Protocol violation         -> close pipe; ERROR_INVALID_DATA, never Remote.
//   Remote Error (well-formed) -> keep pipe open; business rejection only.
// A malformed ErrorReply is a protocol violation, not a remote business
// error, so it follows the protocol policy and must not be reported as Remote.
bool PipeClient::request(ipc::MessageType type, uint64_t contextId,
                         const std::vector<uint8_t> &payload,
                         ipc::Frame &response, IpcError *error,
                         uint64_t *generation) {
    clearError(error);
    std::lock_guard<std::mutex> lock(mutex_);
    if (generation) {
        *generation = connectionGeneration_.load(std::memory_order_acquire);
    }
    const auto started = GetTickCount64();
    if (!connectedLocked()) {
        const auto errorCode =
            connectionError_ ? connectionError_ : ERROR_PIPE_NOT_CONNECTED;
        setFailure(error, IpcFailureKind::Transport, errorCode,
                   "pipe is not connected");
        SetLastError(errorCode);
        return false;
    }
    ipc::Frame frame;
    frame.type = type;
    frame.requestId = nextRequestId_++;
    frame.contextId = contextId;
    frame.payload = payload;
    const bool transferred = writeFrame(frame) && readFrame(response);
    if (!transferred) {
        // Preserve the raw Win32 error from WriteFile/ReadFile/timeout; never
        // disguise a local transport failure as a server-side Error reply.
        const auto errorCode = GetLastError();
        if (logger_ && logger_->enabled())
            logger_->event(win32::diagnostic::Level::Warning,
                           "pipe_request_failed",
                           {{"type", static_cast<unsigned>(type)},
                            {"request", frame.requestId},
                            {"payload_bytes", payload.size()},
                            {"error", errorCode},
                            {"elapsed_ms", GetTickCount64() - started}});
        closePipeLocked();
        setFailure(error, IpcFailureKind::Transport, errorCode,
                   "pipe I/O failed");
        SetLastError(errorCode);
        return false;
    }
    if (response.requestId != frame.requestId ||
        (type != ipc::MessageType::CreateContext &&
         response.contextId != contextId)) {
        // A valid Frame with mismatched IDs is a protocol violation. The old
        // code closed the pipe here; keep that behavior and report
        // ERROR_INVALID_DATA.
        if (logger_ && logger_->enabled())
            logger_->event(win32::diagnostic::Level::Warning,
                           "pipe_request_failed",
                           {{"type", static_cast<unsigned>(type)},
                            {"request", frame.requestId},
                            {"payload_bytes", payload.size()},
                            {"error", ERROR_INVALID_DATA},
                            {"elapsed_ms", GetTickCount64() - started}});
        closePipeLocked();
        setFailure(error, IpcFailureKind::Protocol, ERROR_INVALID_DATA,
                   "reply request/context id mismatch");
        SetLastError(ERROR_INVALID_DATA);
        return false;
    }
    if (response.type == ipc::MessageType::Error) {
        ipc::ErrorReply remote;
        if (!ipc::decodeErrorReply(response.payload, remote)) {
            closePipeLocked();
            setFailure(error, IpcFailureKind::Protocol, ERROR_INVALID_DATA,
                       "invalid error reply payload");
            SetLastError(ERROR_INVALID_DATA);
            return false;
        }
        // Well-formed remote errors are business rejections: keep the pipe
        // open so the caller can continue issuing requests.
        if (error) {
            error->kind = IpcFailureKind::Remote;
            error->code = remote.code;
            error->message = std::move(remote.message);
        }
        return false;
    }
    if (logger_) {
        if (response.type == ipc::MessageType::KeyReply) {
            ipc::KeyReply reply;
            if (ipc::decodeKeyReply(response.payload, reply))
                logger_->setEnabled(reply.detailedLogging);
        } else if (response.type == ipc::MessageType::GlobalSettingsReply) {
            ipc::GlobalSettingsReply reply;
            if (ipc::decodeGlobalSettingsReply(response.payload, reply) &&
                reply.error == ipc::SettingsError::None)
                logger_->setEnabled(reply.settings.detailedLogging);
        }
        if (logger_->enabled())
            logger_->event(
                win32::diagnostic::Level::Debug, "pipe_request",
                {{"type", static_cast<unsigned>(type)},
                 {"request", frame.requestId},
                 {"context", contextId},
                 {"payload_bytes", payload.size()},
                 {"reply_bytes", response.payload.size()},
                 {"reply_type", static_cast<unsigned>(response.type)},
                 {"server_pid", serverProcessId_},
                 {"elapsed_ms", GetTickCount64() - started}});
    }
    return true;
}

bool PipeClient::rejectProtocol(IpcError *error, const char *message,
                                uint64_t generation) {
    closeOnProtocolViolation(generation);
    setFailure(error, IpcFailureKind::Protocol, ERROR_INVALID_DATA, message);
    SetLastError(ERROR_INVALID_DATA);
    return false;
}

void PipeClient::closeOnProtocolViolation(uint64_t generation) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (connectionGeneration_.load(std::memory_order_acquire) == generation) {
        closePipeLocked();
    }
}

// Requires mutex_ held by the caller. Closing a HANDLE while another thread is
// in the middle of ReadFile/WriteFile on it is a race: the I/O may be cancelled
// mid-transfer and a concurrent request may then reuse a pipe_ that was just
// closed. Every pipe lifecycle transition (connect/disconnect/request failure/
// protocol violation) therefore happens under mutex_; the one caller that must
// take the lock itself is closeOnProtocolViolation(), which runs outside
// request() and uses closePipeLocked() only after locking and verifying the
// connection generation.
void PipeClient::closePipeLocked() {
    if (connectedLocked()) {
        CloseHandle(pipe_);
        pipe_ = INVALID_HANDLE_VALUE;
        connected_.store(false, std::memory_order_release);
    }
}

bool PipeClient::readFrame(ipc::Frame &frame) {
    return ipc::readFrame(pipe_, frame, ioTimeoutMs_);
}

bool PipeClient::writeFrame(const ipc::Frame &frame) {
    return ipc::writeFrame(pipe_, frame, ioTimeoutMs_);
}

} // namespace fcitx

namespace fcitx {
bool PipeClient::getStatusMenu(uint64_t context, ipc::StatusMenuReply &reply,
                               IpcError *error) {
    ipc::Frame response;
    uint64_t generation = 0;
    if (!request(ipc::MessageType::GetStatusMenu, context, {}, response, error,
                 &generation)) {
        return false;
    }
    if (response.type != ipc::MessageType::StatusMenuReply ||
        !ipc::decodeStatusMenu(response.payload, reply)) {
        return rejectProtocol(error, "unexpected status menu reply",
                              generation);
    }
    return true;
}
bool PipeClient::activateStatusMenu(uint64_t context, uint64_t generation,
                                    uint32_t node,
                                    ipc::StatusMenuActionReply &reply,
                                    IpcError *error) {
    ipc::Writer writer;
    writer.u64(generation);
    writer.u32(node);
    ipc::Frame response;
    uint64_t connectionGen = 0;
    if (!request(ipc::MessageType::ActivateStatusMenu, context, writer.take(),
                 response, error, &connectionGen)) {
        return false;
    }
    if (response.type != ipc::MessageType::StatusMenuActionReply ||
        !ipc::decodeStatusMenuAction(response.payload, reply)) {
        return rejectProtocol(error, "unexpected status menu action reply",
                              connectionGen);
    }
    return true;
}
} // namespace fcitx
