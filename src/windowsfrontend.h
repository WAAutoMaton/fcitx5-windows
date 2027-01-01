#pragma once

#include "../win32/ipc/hostcommands.h"
#include "../win32/ipc/protocol.h"
#include "windowsdictionaries.h"
#include "windowsrender.h"
#include "windowssettings.h"
#include "windowsstatusmenu.h"
#include <atomic>
#include <bitset>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <fcitx-utils/eventdispatcher.h>
#include <fcitx/candidatelist.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputcontextmanager.h>
#include <fcitx/instance.h>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include <windows.h>

namespace fcitx::win32 {

class WindowsInputContext final : public InputContext {
  public:
    WindowsInputContext(Instance &instance, uint64_t id, std::string program);
    ~WindowsInputContext() override;

    const char *frontend() const override { return "win32"; }

    uint64_t id() const { return id_; }
    void setCapabilities(uint64_t value);
    std::string takeCommit();
    Text filteredPreedit() const;
    std::string preedit() const;
    uint32_t preeditCursor() const;
    ipc::KeyReply snapshot(bool consumed, bool enabled);
    void resetPreedit();
    std::bitset<256> shortcutKeys;
    ipc::KeyReply candidateSnapshot() const;
    void updateCandidateIdentity(ipc::KeyReply &reply);
    void setLastPublishedReply(ipc::KeyReply reply) {
        lastPublishedReply_ = std::move(reply);
        lastPublishedReply_.commit.clear();
    }
    const ipc::KeyReply &lastPublishedReply() const {
        return lastPublishedReply_;
    }

  protected:
    void commitStringImpl(const std::string &text) override;
    void deleteSurroundingTextImpl(int offset, unsigned int size) override;
    void forwardKeyImpl(const ForwardKeyEvent &key) override;
    void updatePreeditImpl() override;

  private:
    Instance &instance_;
    uint64_t id_;
    std::string pendingCommit_;
    uint64_t revision_ = 0;
    uint64_t candidateGeneration_ = 0;
    ipc::KeyReply candidateIdentity_;
    ipc::KeyReply lastPublishedReply_;
    std::shared_ptr<CandidateList> candidateSource_;
    int candidatePage_ = -1;
};

struct WindowsPipeServerOptions {
    std::wstring pipeName;
    bool enableRenderer = true;
    std::chrono::milliseconds desktopInputTimeout{2000};
    std::chrono::milliseconds desktopAdminTimeout{5000};
    std::chrono::milliseconds restrictedTimeout{2000};
    std::chrono::milliseconds peerPollInterval{25};
    std::function<void(const wchar_t *)> hostCommandLauncher;
};

class WindowsPipeServer {
  public:
    using Options = WindowsPipeServerOptions;

    WindowsPipeServer(Instance &instance, EventDispatcher &dispatcher,
                      std::filesystem::path settingsFile = {},
                      std::filesystem::path uiSettingsFile = {},
                      ipc::UiLanguage activeLanguage = ipc::UiLanguage::System,
                      bool detailedLogging = false, Options options = {});
    ~WindowsPipeServer();

    void start();
    void stop();

  private:
    enum class PendingState {
        Pending,
        Running,
        Completed,
        Cancelled,
    };

    struct PendingReply {
        ULONGLONG submittedAt = GetTickCount64();
        std::mutex mutex;
        std::condition_variable condition;
        PendingState state = PendingState::Pending;
        bool abandoned = false;
        ipc::Frame frame;
        std::function<void(bool)> afterReply;
    };

    std::chrono::milliseconds requestTimeout(ipc::MessageType type,
                                             bool restricted) const;
    void run(bool inputOnly);
    void runClient(HANDLE pipe, uint64_t clientId, bool inputOnly);
    void dispatchRequest(const ipc::Frame &request,
                         const std::shared_ptr<PendingReply> &pending,
                         uint64_t clientId, bool restricted);
    void process(const ipc::Frame &request,
                 const std::shared_ptr<PendingReply> &pending,
                 uint64_t clientId, bool restricted);
    void complete(const std::shared_ptr<PendingReply> &pending,
                  ipc::Frame response);
    bool readFrame(HANDLE pipe, ipc::Frame &frame);
    bool writeFrame(HANDLE pipe, const ipc::Frame &frame);
    ipc::KeyReply snapshot(WindowsInputContext &context, bool consumed);
    Instance &instance_;
    EventDispatcher &dispatcher_;
    WindowsSettings settings_;
    WindowsDictionaries dictionaries_;
    std::filesystem::path uiSettingsFile_;
    ipc::UiLanguage activeLanguage_;
    bool detailedLogging_ = false;
    Options options_;
    ipc::Shortcuts shortcuts_ = ipc::defaultShortcuts();
    ipc::CandidateLayout candidateLayout_ = ipc::CandidateLayout::Vertical;
    ipc::CandidateRenderMode candidateRenderMode_ =
        ipc::CandidateRenderMode::WebView;
    std::string activeSkin_{ipc::kDefaultSkinId};
    WindowsRenderCoordinator render_;
    uint64_t settingsEpoch_ = 1;
    ipc::HostCommands hostCommands_;
    std::atomic_bool stopping_ = false;
    std::thread thread_;
    std::thread inputThread_;
    std::mutex clientsMutex_;
    std::atomic_uint64_t nextClientId_ = 0;
    ULONGLONG nextRestrictedSettings_ = 0;
    HANDLE stopEvent_ = nullptr;
    struct ClientThread {
        std::thread thread;
        std::shared_ptr<std::atomic_bool> finished;
        bool inputOnly;
    };
    std::vector<ClientThread> clients_;
    std::unordered_map<uint64_t, uint64_t> owners_;
    uint64_t nextContextId_ = 1;
    uint64_t focusedContext_ = 0;
    std::unordered_map<uint64_t, std::unique_ptr<WindowsStatusMenu>>
        statusMenus_;
    std::unordered_map<uint64_t, std::unique_ptr<WindowsInputContext>>
        contexts_;
};

} // namespace fcitx::win32
