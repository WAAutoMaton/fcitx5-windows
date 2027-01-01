#pragma once

#include "../ipc/diagnostic_log.h"
#include "../ipc/isolationpolicy.h"
#include "../ipc/protocol.h"
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <windows.h>

namespace fcitx {
namespace ipc = win32::ipc;

// How a PipeClient request failed. Transport failures preserve the raw Win32
// error, Protocol failures mean the reply itself was malformed/unexpected, and
// Remote failures carry a structured error returned by the server.
enum class IpcFailureKind {
    None,
    Transport,
    Protocol,
    Remote,
};

struct IpcError {
    IpcFailureKind kind = IpcFailureKind::None;
    ipc::IpcErrorCode code = ipc::IpcErrorCode::None;
    DWORD win32Error = ERROR_SUCCESS;
    std::string message;
};

class PipeClient {
  public:
    using KeyReply = ipc::KeyReply;
    static constexpr DWORD kDefaultIoTimeoutMs = 500;
    static constexpr DWORD kSettingsIoTimeoutMs = 3000;
    // Deterministic concurrency tests hold mutex_ to simulate an in-flight
    // request and verify closeOnProtocolViolation() waits for it before
    // closing the pipe handle.
    friend class PipeClientTestAccessor;

    explicit PipeClient(std::wstring name = {}, ipc::SandboxieApi sandbox = {},
                        win32::diagnostic::Logger *logger = nullptr,
                        DWORD ioTimeoutMs = kDefaultIoTimeoutMs)
        : logger_(logger), name_(std::move(name)), sandbox_(sandbox),
          ioTimeoutMs_(ioTimeoutMs ? ioTimeoutMs : kDefaultIoTimeoutMs) {}
    ~PipeClient();

    bool connect();
    void disconnect();
    bool connected() const {
        return connected_.load(std::memory_order_acquire);
    }
    DWORD connectionError() const { return connectionError_; }
    const char *connectionStage() const { return connectionStage_; }
    DWORD serverProcessId() const { return serverProcessId_; }
    void setLogger(win32::diagnostic::Logger *logger) { logger_ = logger; }
    void setIoTimeout(DWORD timeoutMs) {
        std::lock_guard<std::mutex> lock(mutex_);
        ioTimeoutMs_ = timeoutMs ? timeoutMs : kDefaultIoTimeoutMs;
    }
    DWORD ioTimeout() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return ioTimeoutMs_;
    }

    bool createContext(uint64_t capabilities, uint64_t &contextId,
                       IpcError *error = nullptr);
    bool focusIn(uint64_t contextId, IpcError *error = nullptr);
    bool focusOut(uint64_t contextId, IpcError *error = nullptr);
    bool destroyContext(uint64_t contextId, IpcError *error = nullptr);
    bool key(uint64_t contextId, bool release, uint32_t virtualKey,
             uint32_t scanCode, uint32_t modifiers, uint32_t time,
             KeyReply &reply, uint32_t unicode = 0, IpcError *error = nullptr);
    bool poll(uint64_t contextId, KeyReply &reply, IpcError *error = nullptr);
    bool candidateAction(uint64_t contextId, uint64_t candidateGeneration,
                         ipc::CandidateAction action, uint32_t index,
                         KeyReply &reply, IpcError *error = nullptr);
    bool hoverCandidate(uint64_t contextId, uint64_t candidateGeneration,
                        ipc::CandidateHoverTarget target, uint32_t index,
                        uint32_t hoverSerial, IpcError *error = nullptr);
    bool getStatusMenu(uint64_t contextId, ipc::StatusMenuReply &reply,
                       IpcError *error = nullptr);
    bool activateStatusMenu(uint64_t contextId, uint64_t generation,
                            uint32_t node, ipc::StatusMenuActionReply &reply,
                            IpcError *error = nullptr);
    uint64_t connectionGeneration() const {
        return connectionGeneration_.load(std::memory_order_acquire);
    }
    bool reset(uint64_t contextId, KeyReply &reply, IpcError *error = nullptr);
    bool setMode(uint64_t contextId, bool enabled, KeyReply &reply,
                 IpcError *error = nullptr);
    bool cycleInputMethod(uint64_t contextId, KeyReply &reply,
                          IpcError *error = nullptr);
    bool selectInputMethod(uint64_t contextId, const std::string &id,
                           KeyReply &reply, IpcError *error = nullptr);
    bool getInputMethods(ipc::InputMethodsReply &reply,
                         IpcError *error = nullptr);
    bool setInputMethods(const ipc::InputMethodSelection &selection,
                         ipc::InputMethodsReply &reply,
                         IpcError *error = nullptr);
    bool getMethodConfig(const std::string &id, ipc::MethodConfigReply &reply,
                         IpcError *error = nullptr);
    bool setMethodConfig(const ipc::MethodConfigRequest &config,
                         ipc::MethodConfigReply &reply,
                         IpcError *error = nullptr);
    bool getAddonConfig(const std::string &id, ipc::MethodConfigReply &reply,
                        IpcError *error = nullptr);
    bool setAddonConfig(const ipc::MethodConfigRequest &config,
                        ipc::MethodConfigReply &reply,
                        IpcError *error = nullptr);
    bool getSettings(ipc::SettingsReply &reply, IpcError *error = nullptr);
    bool getGlobalSettings(ipc::GlobalSettingsReply &reply,
                           IpcError *error = nullptr);
    bool setGlobalSettings(const ipc::GlobalSettings &settings,
                           ipc::GlobalSettingsReply &reply,
                           IpcError *error = nullptr);
    bool getDictionaries(ipc::DictionariesReply &reply,
                         IpcError *error = nullptr);
    bool getPlugins(ipc::PluginsReply &reply, IpcError *error = nullptr);
    bool getSkins(ipc::SkinsReply &reply, IpcError *error = nullptr);
    bool attachRenderChannel(uint64_t contextId,
                             const ipc::RenderChannelRequest &request,
                             ipc::RenderChannelReply &reply,
                             IpcError *error = nullptr);
    bool setSettings(const ipc::PinyinSettings &settings,
                     ipc::SettingsReply &reply, IpcError *error = nullptr);
    bool openSettings(ipc::SettingsReply &reply, IpcError *error = nullptr);
    bool hostCommand(ipc::MessageType command, DWORD &error,
                     IpcError *ipcError = nullptr);

  private:
    // Classifies the raw reply (transport/protocol/remote) and fills *error.
    // Returns true only when a well-formed non-Error reply was received, and
    // optionally records the connection generation used for the exchange.
    bool request(ipc::MessageType type, uint64_t contextId,
                 const std::vector<uint8_t> &payload, ipc::Frame &response,
                 IpcError *error, uint64_t *generation = nullptr);
    // Marks an unexpected reply type or a failed payload decode as Protocol
    // and closes the pipe if it is still on the same connection generation
    // (see the connection policy in pipeclient.cpp).
    // Called from outside request(), so it takes mutex_ before closing.
    bool rejectProtocol(IpcError *error, const char *message,
                        uint64_t generation);
    void closeOnProtocolViolation(uint64_t generation);
    // Requires mutex_ held by the caller.
    bool connectedLocked() const { return pipe_ != INVALID_HANDLE_VALUE; }
    // Closes pipe_ without touching mutex_; the caller must already hold
    // mutex_ (request()/connect()/disconnect() call this while locked).
    void closePipeLocked();
    bool readFrame(ipc::Frame &frame);
    bool writeFrame(const ipc::Frame &frame);
    win32::diagnostic::Logger *logger_ = nullptr;

    HANDLE pipe_ = INVALID_HANDLE_VALUE;
    std::atomic<bool> connected_{false};
    std::wstring name_;
    ipc::SandboxieApi sandbox_;
    DWORD ioTimeoutMs_ = kDefaultIoTimeoutMs;
    DWORD connectionError_ = ERROR_SUCCESS;
    const char *connectionStage_ = "not connected";
    DWORD serverProcessId_ = 0;
    uint64_t nextRequestId_ = 1;
    std::atomic<uint64_t> connectionGeneration_{0};
    mutable std::mutex mutex_;
};

} // namespace fcitx
