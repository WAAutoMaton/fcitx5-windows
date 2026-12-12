#pragma once

#include "../win32/ipc/protocol.h"
#include "../win32/ipc/renderframe.h"
#include "../win32/ipc/renderprotocol.h"
#include "../win32/ipc/skinloader.h"
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <windows.h>

namespace fcitx::win32 {

class WindowsRenderCoordinator {
  public:
    WindowsRenderCoordinator();
    ~WindowsRenderCoordinator();

    WindowsRenderCoordinator(const WindowsRenderCoordinator &) = delete;
    WindowsRenderCoordinator &
    operator=(const WindowsRenderCoordinator &) = delete;

    void start(ipc::CandidateRenderMode initialMode,
               const std::string &initialSkin, bool detailedLogging);
    void stop();

    void applySettings(ipc::CandidateRenderMode mode,
                       const std::string &activeSkin, bool detailedLogging,
                       bool explicitTrigger);

    ipc::CandidateRenderMode activeRenderMode() const;
    uint64_t skinRevision() const;
    ipc::SkinsReply skinsSnapshot() const;

    void registerClientProcess(uint64_t clientId, ULONG processId);
    void detachClient(uint64_t clientId);

    bool attachChannel(uint64_t clientId,
                       const ipc::RenderChannelRequest &request,
                       ipc::RenderChannelReply &reply);

    void publishCandidateUpdate(uint64_t clientId, uint64_t contextId,
                                const ipc::KeyReply &reply, bool force = false);
    void publishCandidateClear(uint64_t clientId, uint64_t contextId);
    void publishCandidateHover(uint64_t clientId, uint64_t contextId,
                               uint64_t candidateGeneration,
                               ipc::CandidateHoverTarget target, uint32_t index,
                               uint32_t hoverSerial);
    void invalidatePublishedVisual();

    static bool detectWebView2Runtime();

  private:
    struct PublishedVisualState {
        uint64_t clientId = 0;
        uint64_t contextId = 0;
        uint64_t candidateGeneration = 0;
        uint64_t skinRevision = 0;
        uint32_t dpi = 96;
        ipc::CandidateLayout layout = ipc::CandidateLayout::Vertical;
        bool hasPrev = false;
        bool hasNext = false;
        uint32_t selected = UINT32_MAX;
        std::vector<ipc::Candidate> candidates;
        bool operator==(const PublishedVisualState &) const = default;
    };

    struct ClientChannel {
        ULONG processId = 0;
        uint32_t dpi = 96;
        HANDLE section = nullptr;
        HANDLE event = nullptr;
        uint8_t *headerView = nullptr;
    };

    void acceptLoop();
    void handleRendererSession(HANDLE pipe, ULONG rendererPid);
    void ensureRendererLaunched(bool explicitTrigger);
    bool duplicateChannelForRenderer(ULONG rendererPid, uint64_t clientId,
                                     const ClientChannel &channel,
                                     ipc::RendererBindClientMsg &outMsg);
    void closeChannelHandles(ClientChannel &channel);

    std::filesystem::path rootDir_;
    std::filesystem::path rendererExe_;
    std::filesystem::path builtinSkinDir_;
    std::filesystem::path userSkinDir_;

    mutable std::mutex mutex_;
    std::condition_variable sendCv_;
    ipc::CandidateRenderMode configuredMode_ =
        ipc::CandidateRenderMode::WebView;
    std::string activeSkinId_{ipc::kDefaultSkinId};
    uint64_t skinRevision_ = 1;
    bool detailedLogging_ = false;
    bool runtimeAvailable_ = false;

    bool rendererConnected_ = false;
    bool rendererWebViewReady_ = false;
    ULONG rendererPid_ = 0;
    std::string loadedSkinId_;
    std::string rendererError_;
    ULONGLONG lastLaunchTick_ = 0;

    std::unordered_map<uint64_t, ClientChannel> clients_;
    std::deque<ipc::Frame> controlQueue_;
    std::optional<ipc::RendererUpdateCandidatesMsg> latestCandidateUpdate_;
    std::optional<ipc::RendererClearCandidatesMsg> latestCandidateClear_;
    std::optional<ipc::RendererHoverCandidateMsg> latestCandidateHover_;
    std::optional<PublishedVisualState> lastPublishedVisual_;
    bool configDirty_ = false;

    std::atomic_bool stopping_{false};
    HANDLE stopEvent_ = nullptr;
    HANDLE disconnectRendererEvent_ = nullptr;
    std::thread acceptThread_;
};

} // namespace fcitx::win32
