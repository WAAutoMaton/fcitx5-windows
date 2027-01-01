#include "windowsfrontend.h"
#include "../win32/i18n/settings.h"
#include "../win32/ipc/diagnostic_log.h"
#include "../win32/ipc/pipeidentity.h"
#include "../win32/ipc/service.h"
#include "../win32/ipc/shortcuts.h"
#include "../win32/ipc/transport.h"
#include "windowslogging.h"
#include "windowsplugins.h"
#include <algorithm>
#include <chrono>
#include <fcitx-utils/key.h>
#include <fcitx-utils/log.h>
#include <fcitx-utils/standardpaths.h>
#include <fcitx/action.h>
#include <fcitx/candidatelist.h>
#include <fcitx/globalconfig.h>
#include <fcitx/inputmethodentry.h>
#include <fcitx/inputmethodmanager.h>
#include <fcitx/inputpanel.h>
#include <fcitx/statusarea.h>
#include <fcitx/userinterfacemanager.h>
#include <utility>

namespace fcitx::win32 {
namespace {

constexpr uint32_t kModifierShift = 1U << 0;
constexpr uint32_t kModifierControl = 1U << 1;
constexpr uint32_t kModifierAlt = 1U << 2;
constexpr uint32_t kModifierSuper = 1U << 3;
constexpr uint32_t kModifierCaps = 1U << 4;
constexpr uint32_t kModifierRepeat = 1U << 5;

fcitx::Key keyFromWindows(uint32_t virtualKey, uint32_t scanCode,
                          uint32_t modifiers, uint32_t unicode) {
    fcitx::KeyStates states;
    if (modifiers & kModifierShift) {
        states |= fcitx::KeyState::Shift;
    }
    if (modifiers & kModifierControl) {
        states |= fcitx::KeyState::Ctrl;
    }
    if (modifiers & kModifierAlt) {
        states |= fcitx::KeyState::Alt;
    }
    if (modifiers & kModifierSuper) {
        states |= fcitx::KeyState::Super;
    }
    if (modifiers & kModifierCaps) {
        states |= fcitx::KeyState::CapsLock;
    }
    if (modifiers & kModifierRepeat) {
        states |= fcitx::KeyState::Repeat;
    }

    fcitx::KeySym symbol = FcitxKey_None;
    if (unicode) {
        symbol = Key::keySymFromUnicode(unicode);
    } else if (virtualKey >= 'A' && virtualKey <= 'Z') {
        const bool upper = ((modifiers & kModifierShift) != 0) !=
                           ((modifiers & kModifierCaps) != 0);
        symbol = static_cast<fcitx::KeySym>((upper ? 'A' : 'a') +
                                            (virtualKey - 'A'));
    } else if (virtualKey >= '0' && virtualKey <= '9') {
        symbol = static_cast<fcitx::KeySym>(virtualKey);
    } else if (virtualKey >= VK_F1 && virtualKey <= VK_F24) {
        symbol = static_cast<KeySym>(FcitxKey_F1 + virtualKey - VK_F1);
    } else {
        switch (virtualKey) {
        case VK_OEM_3:
            symbol = FcitxKey_grave;
            break;
        case VK_OEM_1:
            symbol = FcitxKey_semicolon;
            break;
        case VK_OEM_PLUS:
            symbol = FcitxKey_equal;
            break;
        case VK_OEM_MINUS:
            symbol = FcitxKey_minus;
            break;
        case VK_OEM_COMMA:
            symbol = FcitxKey_comma;
            break;
        case VK_OEM_PERIOD:
            symbol = FcitxKey_period;
            break;
        case VK_OEM_2:
            symbol = FcitxKey_slash;
            break;
        case VK_OEM_4:
            symbol = FcitxKey_bracketleft;
            break;
        case VK_OEM_5:
            symbol = FcitxKey_backslash;
            break;
        case VK_OEM_6:
            symbol = FcitxKey_bracketright;
            break;
        case VK_OEM_7:
            symbol = FcitxKey_apostrophe;
            break;
        case VK_SPACE:
            symbol = FcitxKey_space;
            break;
        case VK_RETURN:
            symbol = FcitxKey_Return;
            break;
        case VK_BACK:
            symbol = FcitxKey_BackSpace;
            break;
        case VK_TAB:
            symbol = FcitxKey_Tab;
            break;
        case VK_ESCAPE:
            symbol = FcitxKey_Escape;
            break;
        case VK_LEFT:
            symbol = FcitxKey_Left;
            break;
        case VK_RIGHT:
            symbol = FcitxKey_Right;
            break;
        case VK_UP:
            symbol = FcitxKey_Up;
            break;
        case VK_DOWN:
            symbol = FcitxKey_Down;
            break;
        case VK_DELETE:
            symbol = FcitxKey_Delete;
            break;
        case VK_HOME:
            symbol = FcitxKey_Home;
            break;
        case VK_END:
            symbol = FcitxKey_End;
            break;
        case VK_PRIOR:
            symbol = FcitxKey_Page_Up;
            break;
        case VK_NEXT:
            symbol = FcitxKey_Page_Down;
            break;
        case VK_SHIFT:
        case VK_LSHIFT:
        case VK_RSHIFT:
            symbol = virtualKey == VK_RSHIFT || scanCode == 0x36
                         ? FcitxKey_Shift_R
                         : FcitxKey_Shift_L;
            break;
        case VK_CONTROL:
        case VK_LCONTROL:
        case VK_RCONTROL:
            symbol = virtualKey == VK_RCONTROL || (scanCode & 0x100)
                         ? FcitxKey_Control_R
                         : FcitxKey_Control_L;
            break;
        case VK_MENU:
        case VK_LMENU:
        case VK_RMENU:
            symbol = virtualKey == VK_RMENU || (scanCode & 0x100)
                         ? FcitxKey_Alt_R
                         : FcitxKey_Alt_L;
            break;
        case VK_LWIN:
        case VK_RWIN:
            symbol =
                virtualKey == VK_RWIN ? FcitxKey_Super_R : FcitxKey_Super_L;
            break;
        default:
            break;
        }
    }
    return fcitx::Key(symbol, states, static_cast<int>(scanCode));
}

bool isChineseLanguage(const std::string &language) {
    return language == "wuu" || language == "yue" ||
           language.starts_with("zh_") || language.starts_with("zh-") ||
           language == "zh";
}

#ifdef FCITX5_WINDOWS_ASCII_FALLBACK
std::string asciiTextForKey(uint32_t virtualKey, uint32_t modifiers) {
    if (modifiers & (kModifierControl | kModifierAlt | kModifierSuper)) {
        return {};
    }
    if (virtualKey >= 'A' && virtualKey <= 'Z') {
        const bool upper = ((modifiers & kModifierShift) != 0) !=
                           ((modifiers & kModifierCaps) != 0);
        return std::string(
            1, static_cast<char>((upper ? 'A' : 'a') + (virtualKey - 'A')));
    }
    if (virtualKey >= '0' && virtualKey <= '9') {
        return std::string(1, static_cast<char>(virtualKey));
    }
    if (virtualKey == VK_SPACE &&
        (modifiers & (kModifierControl | kModifierAlt | kModifierSuper)) == 0) {
        return " ";
    }
    return {};
}
#endif
ipc::Frame makeResponse(const ipc::Frame &request, ipc::MessageType type) {
    ipc::Frame response;
    response.type = type;
    response.requestId = request.requestId;
    response.contextId = request.contextId;
    return response;
}

bool pipePeerDisconnected(HANDLE pipe) {
    DWORD available = 0;
    if (PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr)) {
        return false;
    }
    const auto error = GetLastError();
    return error == ERROR_BROKEN_PIPE || error == ERROR_PIPE_NOT_CONNECTED ||
           error == ERROR_NO_DATA;
}

} // namespace

WindowsInputContext::WindowsInputContext(Instance &instance, uint64_t id,
                                         std::string program)
    : InputContext(instance.inputContextManager(), std::move(program)),
      instance_(instance), id_(id) {}

WindowsInputContext::~WindowsInputContext() { destroy(); }

void WindowsInputContext::setCapabilities(uint64_t value) {
    setCapabilityFlags(CapabilityFlags(value));
}

std::string WindowsInputContext::takeCommit() {
    auto result = std::move(pendingCommit_);
    pendingCommit_.clear();
    return result;
}

Text WindowsInputContext::filteredPreedit() const {
    const auto &clientPreedit = inputPanel().clientPreedit();
    const auto &source =
        !clientPreedit.empty() ? clientPreedit : inputPanel().preedit();
    if (source.empty()) {
        return source;
    }
    return instance_.outputFilter(const_cast<WindowsInputContext *>(this),
                                  source);
}

std::string WindowsInputContext::preedit() const {
    return filteredPreedit().toString();
}

uint32_t WindowsInputContext::preeditCursor() const {
    return static_cast<uint32_t>(std::max(filteredPreedit().cursor(), 0));
}

void WindowsInputContext::commitStringImpl(const std::string &text) {
    pendingCommit_ += text;
}

void WindowsInputContext::deleteSurroundingTextImpl(int, unsigned int) {}

void WindowsInputContext::forwardKeyImpl(const ForwardKeyEvent &) {}

void WindowsInputContext::updatePreeditImpl() {}

void WindowsInputContext::resetPreedit() {
    auto committed = takeCommit();
    reset();
    pendingCommit_ = std::move(committed);
}

ipc::KeyReply WindowsInputContext::candidateSnapshot() const {
    ipc::KeyReply reply;
    const auto preeditText = filteredPreedit();
    reply.preedit = preeditText.toString();
    reply.preeditCursor =
        std::min(static_cast<uint32_t>(std::max(preeditText.cursor(), 0)),
                 static_cast<uint32_t>(reply.preedit.size()));
    if (const auto list = inputPanel().candidateList()) {
        auto *self = const_cast<WindowsInputContext *>(this);
        const auto size =
            std::min(list->size(), static_cast<int>(ipc::kMaxCandidates));
        for (int index = 0; index < size; ++index) {
            const auto &candidate = list->candidate(index);
            const auto text = instance_.outputFilter(self, candidate.text());
            const auto label = instance_.outputFilter(
                self, candidate.hasCustomLabel() ? candidate.customLabel()
                                                 : list->label(index));
            const auto comment =
                instance_.outputFilter(self, candidate.comment());
            reply.candidates.push_back(
                {text.toString(), label.toString(), comment.toString()});
        }
        if (list->cursorIndex() >= 0 && list->cursorIndex() < size) {
            reply.selected = static_cast<uint32_t>(list->cursorIndex());
        }
        if (const auto pages = list->toPageable()) {
            reply.hasPrev = pages->hasPrev();
            reply.hasNext = pages->hasNext();
        }
    }
    return reply;
}

void WindowsInputContext::updateCandidateIdentity(ipc::KeyReply &reply) {
    const auto source = inputPanel().candidateList();
    const auto pageable = source ? source->toPageable() : nullptr;
    const auto page = pageable ? pageable->currentPage() : -1;
    if (source != candidateSource_ || page != candidatePage_ ||
        reply.candidates != candidateIdentity_.candidates ||
        reply.preedit != candidateIdentity_.preedit ||
        reply.inputMethod != candidateIdentity_.inputMethod ||
        reply.settingsRevision != candidateIdentity_.settingsRevision) {
        ++candidateGeneration_;
        candidateSource_ = source;
        candidatePage_ = page;
        candidateIdentity_ = reply;
        candidateIdentity_.commit.clear();
    }
    reply.candidateGeneration =
        reply.candidates.empty() ? 0 : candidateGeneration_;
}

ipc::KeyReply WindowsInputContext::snapshot(bool consumed, bool enabled) {
    auto reply = candidateSnapshot();
    reply.consumed = consumed;
    reply.enabled = enabled;
    reply.commit = takeCommit();
    reply.revision = ++revision_;
    return reply;
}

WindowsPipeServer::WindowsPipeServer(Instance &instance,
                                     EventDispatcher &dispatcher,
                                     std::filesystem::path settingsFile,
                                     std::filesystem::path uiSettingsFile,
                                     ipc::UiLanguage activeLanguage,
                                     bool detailedLogging, Options options)
    : instance_(instance), dispatcher_(dispatcher),
      settings_(instance, std::move(settingsFile)), dictionaries_(instance),
      uiSettingsFile_(uiSettingsFile.empty() ? i18n::settingsPath()
                                             : std::move(uiSettingsFile)),
      activeLanguage_(i18n::resolveLanguage(activeLanguage)),
      detailedLogging_(detailedLogging), options_(std::move(options)),
      settingsEpoch_(settings_.revision()) {
    ipc::GlobalSettings global;
    if (i18n::readSettings(uiSettingsFile_, global)) {
        shortcuts_ = global.shortcuts;
        candidateLayout_ = global.candidateLayout;
        candidateRenderMode_ = global.candidateRenderMode;
        activeSkin_ = global.activeSkin;
    }
    settings_.syncChttransHotkey(shortcuts_[ipc::kShortcutToggleChttrans]);
    // Windows owns method selection; upstream default hotkeys must not remain
    // active after the user replaces or clears the Windows shortcuts.
    RawConfig hotkeys;
    for (const auto *name :
         {"TriggerKeys", "AltTriggerKeys", "ActivateKeys", "DeactivateKeys",
          "EnumerateForwardKeys", "EnumerateBackwardKeys",
          "EnumerateGroupForwardKeys", "EnumerateGroupBackwardKeys"})
        hotkeys.get(std::string("Hotkey/") + name, true);
    instance_.globalConfig().load(hotkeys, true);
}

ipc::KeyReply WindowsPipeServer::snapshot(WindowsInputContext &context,
                                          bool consumed) {
    auto reply = context.snapshot(consumed, settings_.chineseMode(&context));
    settings_.decorate(&context, reply);
    reply.settingsRevision = settingsEpoch_;
    reply.detailedLogging = detailedLogging_;
    reply.candidateLayout = candidateLayout_;
    reply.activeRenderMode = render_.activeRenderMode();
    reply.skinRevision = render_.skinRevision();
    context.updateCandidateIdentity(reply);
    reply.statusMenuRevision =
        statusMenus_.at(context.id())->revision(reply.inputMethod);
    context.setLastPublishedReply(reply);
    if (context.hasFocus() && focusedContext_ == context.id()) {
        if (const auto owner = owners_.find(context.id());
            owner != owners_.end()) {
            render_.publishCandidateUpdate(owner->second, context.id(), reply);
        }
    }
    if (diagnostic::coreLogger().enabled())
        diagnostic::coreLogger().event(
            diagnostic::Level::Debug, "core_snapshot",
            {{"input_method", reply.inputMethod},
             {"settings_revision", reply.settingsRevision},
             {"candidate_generation", reply.candidateGeneration},
             {"candidate_count", reply.candidates.size()},
             {"selected", reply.selected},
             {"preedit_bytes", reply.preedit.size()},
             {"commit_bytes", reply.commit.size()},
             {"consumed", consumed ? "true" : "false"}});
    return reply;
}

WindowsPipeServer::~WindowsPipeServer() { stop(); }

void WindowsPipeServer::start() {
    if (thread_.joinable()) {
        return;
    }
    stopping_ = false;
    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stopEvent_) {
        return;
    }
    if (options_.enableRenderer) {
        render_.start(candidateRenderMode_, activeSkin_, detailedLogging_);
    }
    thread_ = std::thread([this]() { run(false); });
    inputThread_ = std::thread([this]() { run(true); });
}

std::chrono::milliseconds
WindowsPipeServer::requestTimeout(ipc::MessageType type,
                                  bool restricted) const {
    if (restricted) {
        return options_.restrictedTimeout;
    }
    return ipc::globalSettingsRequest(type) ? options_.desktopAdminTimeout
                                            : options_.desktopInputTimeout;
}

void WindowsPipeServer::stop() {
    stopping_ = true;
    if (stopEvent_) {
        SetEvent(stopEvent_);
    }
    if (thread_.joinable()) {
        thread_.join();
    }
    if (inputThread_.joinable()) {
        inputThread_.join();
    }
    for (auto &client : clients_) {
        client.thread.join();
    }
    clients_.clear();
    render_.stop();
    statusMenus_.clear();
    contexts_.clear();
    owners_.clear();
    if (stopEvent_) {
        CloseHandle(stopEvent_);
        stopEvent_ = nullptr;
    }
}

void WindowsPipeServer::run(bool inputOnly) {
    const auto name =
        !options_.pipeName.empty()
            ? (inputOnly ? options_.pipeName + L"-input" : options_.pipeName)
            : (inputOnly ? ipc::inputPipeName() : ipc::pipeName());
    const auto descriptor = inputOnly ? ipc::inputPipeSecurity(ipc::userSid())
                                      : L"D:P(A;;GA;;;" + ipc::userSid() + L")";
    PSECURITY_DESCRIPTOR security = nullptr;
    if (name.empty() ||
        !ConvertStringSecurityDescriptorToSecurityDescriptorW(
            descriptor.c_str(), SDDL_REVISION_1, &security, nullptr)) {
        return;
    }
    SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), security,
                                   FALSE};
    bool first = true;
    while (!stopping_) {
        HANDLE pipe = CreateNamedPipeW(
            name.c_str(),
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED |
                (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0),
            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT |
                PIPE_REJECT_REMOTE_CLIENTS,
            PIPE_UNLIMITED_INSTANCES, ipc::kHeaderSize + ipc::kMaxPayloadSize,
            ipc::kHeaderSize + ipc::kMaxPayloadSize, 0, &attributes);
        if (pipe == INVALID_HANDLE_VALUE) {
            FCITX_ERROR() << "Unable to create Fcitx5 Windows named pipe";
            break;
        }
        first = false;
        OVERLAPPED connection{};
        connection.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!connection.hEvent) {
            CloseHandle(pipe);
            break;
        }
        BOOL connected = ConnectNamedPipe(pipe, &connection);
        if (!connected) {
            const auto error = GetLastError();
            if (error == ERROR_PIPE_CONNECTED) {
                connected = TRUE;
            } else if (error == ERROR_IO_PENDING) {
                HANDLE events[] = {connection.hEvent, stopEvent_};
                if (WaitForMultipleObjects(2, events, FALSE, INFINITE) ==
                    WAIT_OBJECT_0) {
                    DWORD transferred = 0;
                    connected = GetOverlappedResult(pipe, &connection,
                                                    &transferred, FALSE);
                } else {
                    CancelIoEx(pipe, &connection);
                    DWORD transferred = 0;
                    GetOverlappedResult(pipe, &connection, &transferred, TRUE);
                }
            }
        }
        CloseHandle(connection.hEvent);
        if (connected && !stopping_) {
            std::lock_guard<std::mutex> lock(clientsMutex_);
            std::erase_if(clients_, [](ClientThread &client) {
                if (!client.finished->load()) {
                    return false;
                }
                client.thread.join();
                return true;
            });
            const auto inputClients = std::count_if(
                clients_.begin(), clients_.end(),
                [](const ClientThread &client) { return client.inputOnly; });
            if (clients_.size() >= 64 || (inputOnly && inputClients >= 16)) {
                DisconnectNamedPipe(pipe);
                CloseHandle(pipe);
                continue;
            }
            auto finished = std::make_shared<std::atomic_bool>(false);
            std::thread worker(
                [this, pipe, id = ++nextClientId_, finished, inputOnly] {
                    runClient(pipe, id, inputOnly);
                    finished->store(true);
                });
            clients_.push_back(
                {std::move(worker), std::move(finished), inputOnly});
        } else {
            CloseHandle(pipe);
        }
    }
    LocalFree(security);
}

void WindowsPipeServer::runClient(HANDLE pipe, uint64_t clientId,
                                  bool inputOnly) {
    const auto host = ipc::uacLoginIdentity();
    ipc::ClientEnvironment caller;
    ipc::Frame hello;
    bool restricted = inputOnly;
    uint64_t previousRequest = 0;
    bool authenticated = false;
    if (!ipc::readFrame(pipe, hello, 2000, stopEvent_, 4096) ||
        hello.type != ipc::MessageType::Hello || hello.contextId ||
        !hello.payload.empty() || !hello.requestId) {
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
        return;
    }
    const auto decision =
        ipc::authorizedPipeClient(pipe, host, caller, inputOnly);
    ULONG peerPid = 0;
    GetNamedPipeClientProcessId(pipe, &peerPid);
    diagnostic::coreLogger().event(
        decision ? diagnostic::Level::Info : diagnostic::Level::Warning,
        "pipe_identity",
        {{"client", clientId},
         {"peer_pid", peerPid},
         {"input_only", inputOnly},
         {"match", static_cast<unsigned>(decision.match)},
         {"reason", static_cast<unsigned>(decision.reason)},
         {"linked_error", host.linkedError},
         {"elevation", static_cast<unsigned>(caller.elevationType)},
         {"elevation_known", caller.elevationKnown},
         {"error", decision.error}});
    if (!decision) {
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
        return;
    }
    render_.registerClientProcess(clientId, peerPid);
    restricted = restricted || caller.appContainer;
    previousRequest = hello.requestId;
    ipc::Writer version;
    version.u16(ipc::kVersion);
    auto greeting = makeResponse(hello, ipc::MessageType::HelloReply);
    greeting.payload = version.take();
    bool ready = writeFrame(pipe, greeting);
    while (ready && !stopping_) {
        ipc::Frame request;
        if (!ipc::readFrame(
                pipe, request,
                restricted ? (authenticated ? 60000 : 2000) : INFINITE,
                stopEvent_, restricted ? 65536 : ipc::kMaxPayloadSize) ||
            request.requestId <= previousRequest) {
            break;
        }
        previousRequest = request.requestId;
        if (request.type == ipc::MessageType::AuthenticateServer) {
            if (authenticated || request.contextId || !request.payload.empty())
                break;
            ipc::ServerIdentityHandle identity(pipe);
            if (!identity.value())
                break;
            auto reply =
                makeResponse(request, ipc::MessageType::ServerIdentityReply);
            ipc::Writer writer;
            writer.u64(identity.value());
            reply.payload = writer.take();
            if (!writeFrame(pipe, reply))
                break;
            identity.delivered();
            authenticated = true;
            continue;
        }
        if (restricted &&
            (!authenticated || !ipc::restrictedRequestAllowed(request.type))) {
            writeFrame(pipe, ipc::requireErrorResponse(
                                 request, ipc::IpcErrorCode::AccessDenied,
                                 "access denied"));
            break;
        }
        const auto requestType = request.type;
        const auto requestId = request.requestId;
        const auto contextId = request.contextId;
        auto pending = std::make_shared<PendingReply>();
        dispatcher_.schedule([this, request = std::move(request), pending,
                              clientId, restricted]() {
            dispatchRequest(request, pending, clientId, restricted);
        });
        const auto deadline = std::chrono::steady_clock::now() +
                              requestTimeout(requestType, restricted);
        const auto pollStep =
            std::max(options_.peerPollInterval, std::chrono::milliseconds(1));
        bool peerDisconnected = false;
        std::unique_lock<std::mutex> lock(pending->mutex);
        while (pending->state != PendingState::Completed && !stopping_) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                break;
            }
            const auto remaining =
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline -
                                                                      now);
            const auto waitStep = std::max(std::min(remaining, pollStep),
                                           std::chrono::milliseconds(1));
            if (pending->condition.wait_for(lock, waitStep, [&pending] {
                    return pending->state == PendingState::Completed;
                })) {
                break;
            }
            lock.unlock();
            const bool broken = pipePeerDisconnected(pipe);
            lock.lock();
            if (broken) {
                peerDisconnected = true;
                break;
            }
        }
        if (pending->state != PendingState::Completed || peerDisconnected ||
            stopping_) {
            bool cancelled = false;
            std::function<void(bool)> abandonedAfterReply;
            if (pending->state == PendingState::Pending) {
                pending->state = PendingState::Cancelled;
                cancelled = true;
            } else if (pending->state == PendingState::Running) {
                pending->abandoned = true;
            } else {
                abandonedAfterReply = std::move(pending->afterReply);
            }
            lock.unlock();
            if (abandonedAfterReply) {
                dispatcher_.schedule([action = std::move(abandonedAfterReply)] {
                    action(false);
                });
            }
            if (diagnostic::coreLogger().enabled()) {
                diagnostic::coreLogger().event(
                    diagnostic::Level::Warning, "core_request_abandoned",
                    {{"type", static_cast<unsigned>(requestType)},
                     {"request", requestId},
                     {"context", contextId},
                     {"client", clientId},
                     {"restricted", restricted},
                     {"cancelled", cancelled},
                     {"peer_disconnected", peerDisconnected},
                     {"stopping", stopping_.load()},
                     {"elapsed_ms", GetTickCount64() - pending->submittedAt}});
            }
            break;
        }
        auto response = std::move(pending->frame);
        auto afterReply = std::move(pending->afterReply);
        lock.unlock();
        if (restricted && response.type == ipc::MessageType::KeyReply) {
            ipc::KeyReply snapshot;
            if (!ipc::decodeKeyReply(response.payload, snapshot))
                break;
            snapshot.inputMethodIcon.clear();
            response.payload = ipc::encodeKeyReply(snapshot);
        }
        const auto written = writeFrame(pipe, response);
        if (afterReply) {
            dispatcher_.schedule(
                [action = std::move(afterReply), written] { action(written); });
        }
        if (!written) {
            break;
        }
    }
    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);
    render_.detachClient(clientId);
    dispatcher_.schedule([this, clientId] {
        for (auto iter = owners_.begin(); iter != owners_.end();) {
            if (iter->second == clientId) {
                statusMenus_.erase(iter->first);
                if (focusedContext_ == iter->first)
                    focusedContext_ = 0;
                contexts_.erase(iter->first);
                iter = owners_.erase(iter);
            } else {
                ++iter;
            }
        }
    });
}

void WindowsPipeServer::dispatchRequest(
    const ipc::Frame &request, const std::shared_ptr<PendingReply> &pending,
    uint64_t clientId, bool restricted) {
    {
        std::lock_guard<std::mutex> lock(pending->mutex);
        if (pending->state != PendingState::Pending) {
            if (diagnostic::coreLogger().enabled()) {
                diagnostic::coreLogger().event(
                    diagnostic::Level::Debug, "core_request_cancelled",
                    {{"type", static_cast<unsigned>(request.type)},
                     {"request", request.requestId},
                     {"context", request.contextId},
                     {"client", clientId},
                     {"dispatch_ms", GetTickCount64() - pending->submittedAt}});
            }
            return;
        }
        pending->state = PendingState::Running;
    }
    process(request, pending, clientId, restricted);
}

void WindowsPipeServer::process(const ipc::Frame &request,
                                const std::shared_ptr<PendingReply> &pending,
                                uint64_t clientId, bool restricted) {
    using ipc::MessageType;
    if (diagnostic::coreLogger().enabled())
        diagnostic::coreLogger().event(
            diagnostic::Level::Debug, "core_request",
            {{"type", static_cast<unsigned>(request.type)},
             {"request", request.requestId},
             {"context", request.contextId},
             {"client", clientId},
             {"payload_bytes", request.payload.size()},
             {"dispatch_ms", GetTickCount64() - pending->submittedAt}});
    auto response = makeResponse(request, MessageType::Ack);
    ipc::Reader reader(request.payload.data(), request.payload.size());
    ipc::Writer writer;
    if ((ipc::hostCommand(request.type) &&
         !ipc::validHostCommandRequest(request)) ||
        (request.type == MessageType::Hello &&
         (request.contextId || !request.payload.empty())) ||
        (ipc::globalSettingsRequest(request.type) &&
         (request.contextId ||
          (request.type != MessageType::SetSettings &&
           request.type != MessageType::SetGlobalSettings &&
           request.type != MessageType::SetInputMethods &&
           request.type != MessageType::GetMethodConfig &&
           request.type != MessageType::SetMethodConfig &&
           request.type != MessageType::GetAddonConfig &&
           request.type != MessageType::SetAddonConfig &&
           !request.payload.empty()))) ||
        (request.type == MessageType::CreateContext && request.contextId) ||
        ((request.type == MessageType::FocusIn ||
          request.type == MessageType::FocusOut ||
          request.type == MessageType::DestroyContext ||
          request.type == MessageType::Reset ||
          request.type == MessageType::PollState ||
          request.type == MessageType::GetStatusMenu) &&
         !request.payload.empty())) {
        complete(pending, ipc::requireErrorResponse(
                              request, ipc::IpcErrorCode::InvalidRequest,
                              "invalid request"));
        return;
    }
    if (request.type != MessageType::Hello &&
        request.type != MessageType::CreateContext &&
        !ipc::globalSettingsRequest(request.type)) {
        const auto owner = owners_.find(request.contextId);
        if (owner == owners_.end() || owner->second != clientId) {
            // Do not disclose whether a Context ID exists: unseen and
            // foreign-owned contexts are externally identical. Keep the
            // distinction only in the internal diagnostic log.
            diagnostic::coreLogger().event(
                diagnostic::Level::Warning, "context_access_rejected",
                {{"context", request.contextId},
                 {"client", clientId},
                 {"exists", owner != owners_.end()},
                 {"foreign_owner",
                  owner != owners_.end() && owner->second != clientId}});
            complete(pending, ipc::requireErrorResponse(
                                  request, ipc::IpcErrorCode::AccessDenied,
                                  "context access denied"));
            return;
        }
    }

    switch (request.type) {
    case MessageType::OpenUserDataFolder:
    case MessageType::RestartServices:
    case MessageType::StopServices: {
        const auto error = hostCommands_.reserve(request.type);
        writer.u32(error);
        response.type = MessageType::ServiceReply;
        response.payload = writer.take();
        if (error == ERROR_SUCCESS) {
            pending->afterReply = [this, type = request.type](bool delivered) {
                try {
                    hostCommands_.afterReply(
                        type, delivered, [this](const wchar_t *arguments) {
                            if (options_.hostCommandLauncher) {
                                options_.hostCommandLauncher(arguments);
                                return;
                            }
                            const auto core =
                                StandardPaths::fcitxPath("bindir") /
                                "Fcitx5.exe";
                            ipc::launchServiceExecutable(core, true, arguments);
                        });
                } catch (const std::exception &error) {
                    FCITX_ERROR()
                        << "Host service command failed: " << error.what();
                }
            };
        }
        break;
    }
    case MessageType::GetGlobalSettings:
    case MessageType::SetGlobalSettings: {
        ipc::GlobalSettingsReply reply;
        reply.coreActiveLanguage = activeLanguage_;
        if (!i18n::readSettings(uiSettingsFile_, reply.settings)) {
            reply.error = ipc::SettingsError::SaveFailed;
        } else if (request.type == MessageType::SetGlobalSettings) {
            ipc::GlobalSettings requested;
            reply.error = ipc::decodeGlobalSettings(request.payload, requested)
                              ? i18n::saveSettings(uiSettingsFile_, requested,
                                                   reply.settings)
                              : ipc::SettingsError::Invalid;
        }
        if (reply.error == ipc::SettingsError::None) {
            const bool renderSettingsChanged =
                candidateLayout_ != reply.settings.candidateLayout ||
                candidateRenderMode_ != reply.settings.candidateRenderMode ||
                activeSkin_ != reply.settings.activeSkin ||
                detailedLogging_ != reply.settings.detailedLogging;
            shortcuts_ = reply.settings.shortcuts;
            settings_.syncChttransHotkey(
                shortcuts_[ipc::kShortcutToggleChttrans]);
            candidateLayout_ = reply.settings.candidateLayout;
            candidateRenderMode_ = reply.settings.candidateRenderMode;
            activeSkin_ = reply.settings.activeSkin;
            detailedLogging_ = reply.settings.detailedLogging;
            applyDiagnosticLogging(detailedLogging_);
            if (request.type == MessageType::SetGlobalSettings ||
                renderSettingsChanged) {
                render_.applySettings(
                    candidateRenderMode_, activeSkin_, detailedLogging_,
                    request.type == MessageType::SetGlobalSettings);
                render_.invalidatePublishedVisual();
                if (focusedContext_ && contexts_.contains(focusedContext_) &&
                    owners_.contains(focusedContext_)) {
                    auto latest =
                        contexts_.at(focusedContext_)->lastPublishedReply();
                    latest.candidateLayout = candidateLayout_;
                    latest.activeRenderMode = render_.activeRenderMode();
                    latest.skinRevision = render_.skinRevision();
                    contexts_.at(focusedContext_)
                        ->setLastPublishedReply(latest);
                }
            }
        }
        if (diagnostic::coreLogger().enabled())
            diagnostic::coreLogger().event(
                reply.error == ipc::SettingsError::None
                    ? diagnostic::Level::Info
                    : diagnostic::Level::Warning,
                "global_settings",
                {{"revision", reply.settings.revision},
                 {"error", static_cast<unsigned>(reply.error)}});
        reply.resolvedLanguage = i18n::resolveLanguage(reply.settings.language);
        response.type = MessageType::GlobalSettingsReply;
        response.payload = ipc::encodeGlobalSettingsReply(reply);
        break;
    }
    case MessageType::GetInputMethods:
    case MessageType::SetInputMethods: {
        auto error = ipc::SettingsError::None;
        if (request.type == MessageType::SetInputMethods) {
            ipc::InputMethodSelection selection;
            const bool valid = ipc::decodeSelection(request.payload, selection);
            error = valid ? settings_.applySelection(selection)
                          : ipc::SettingsError::Invalid;
            if (valid && settings_.resetRequired()) {
                ++settingsEpoch_;
                for (auto &[id, context] : contexts_) {
                    context->reset();
                    context->takeCommit();
                    settings_.reconcile(context.get());
                    context->takeCommit();
                }
            }
        }
        response.type = MessageType::InputMethodsReply;
        response.payload =
            ipc::encodeInputMethods(settings_.inputMethods(error));
        break;
    }
    case MessageType::GetMethodConfig:
    case MessageType::SetMethodConfig: {
        ipc::MethodConfigRequest config;
        if (!ipc::decodeMethodConfigRequest(request.payload, config) ||
            (request.type == MessageType::GetMethodConfig &&
             (config.revision || !config.values.empty()))) {
            response = ipc::requireErrorResponse(
                request, ipc::IpcErrorCode::InvalidRequest,
                "invalid method config request");
            break;
        }
        auto error = ipc::SettingsError::None;
        if (request.type == MessageType::SetMethodConfig) {
            error = settings_.applyMethodConfig(config);
            if (settings_.resetRequired()) {
                ++settingsEpoch_;
                for (auto &[id, context] : contexts_) {
                    context->reset();
                    context->takeCommit();
                }
            }
        }
        response.type = MessageType::MethodConfigReply;
        response.payload =
            ipc::encodeMethodConfig(settings_.methodConfig(config.id, error));
        break;
    }
    case MessageType::GetAddonConfig:
    case MessageType::SetAddonConfig: {
        ipc::MethodConfigRequest config;
        if (!ipc::decodeMethodConfigRequest(request.payload, config) ||
            (request.type == MessageType::GetAddonConfig &&
             (config.revision || !config.values.empty()))) {
            response = ipc::requireErrorResponse(
                request, ipc::IpcErrorCode::InvalidRequest,
                "invalid addon config request");
            break;
        }
        auto error = ipc::SettingsError::None;
        if (request.type == MessageType::SetAddonConfig) {
            error = settings_.applyAddonConfig(config);
            if (error == ipc::SettingsError::None &&
                settings_.resetRequired()) {
                ++settingsEpoch_;
                render_.invalidatePublishedVisual();
            }
        }
        response.type = MessageType::AddonConfigReply;
        response.payload =
            ipc::encodeMethodConfig(settings_.addonConfig(config.id, error));
        break;
    }
    case MessageType::GetPlugins:
        response.type = MessageType::PluginsReply;
        response.payload =
            ipc::encodePluginsReply(pluginSnapshot(instance_.addonManager()));
        break;
    case MessageType::GetSkins:
        response.type = MessageType::SkinsReply;
        response.payload = ipc::encodeSkinsReply(render_.skinsSnapshot());
        break;
    case MessageType::AttachRenderChannel: {
        ipc::RenderChannelRequest channelReq;
        ipc::RenderChannelReply channelReply;
        if (!ipc::decodeRenderChannelRequest(request.payload, channelReq) ||
            !render_.attachChannel(clientId, channelReq, channelReply)) {
            response = ipc::requireErrorResponse(
                request, ipc::IpcErrorCode::InvalidRequest,
                "invalid render channel request");
            break;
        }
        if (channelReply.available && focusedContext_ == request.contextId &&
            contexts_.contains(request.contextId)) {
            auto latest = contexts_.at(request.contextId)->lastPublishedReply();
            latest.candidateLayout = candidateLayout_;
            latest.activeRenderMode = render_.activeRenderMode();
            latest.skinRevision = render_.skinRevision();
            if (!latest.candidates.empty()) {
                render_.publishCandidateUpdate(clientId, request.contextId,
                                               latest, true);
            }
        }
        response.type = MessageType::RenderChannelReply;
        response.payload = ipc::encodeRenderChannelReply(channelReply);
        break;
    }
    case MessageType::GetDictionaries: {
        response.type = MessageType::DictionariesReply;
        const auto dictionaries = dictionaries_.snapshot();
        if (diagnostic::coreLogger().enabled())
            diagnostic::coreLogger().event(
                diagnostic::Level::Debug, "dictionary_status",
                {{"available", dictionaries.available ? "true" : "false"},
                 {"count", dictionaries.dictionaries.size()},
                 {"error", dictionaries.error.empty() ? "false" : "true"}});
        response.payload = ipc::encodeDictionariesReply(dictionaries);
        break;
    }
    case MessageType::OpenSettings:
    case MessageType::GetSettings:
    case MessageType::SetSettings: {
        auto error = ipc::SettingsError::None;
        if (request.type == MessageType::OpenSettings) {
            if (restricted && GetTickCount64() < nextRestrictedSettings_) {
                error = ipc::SettingsError::Busy;
            } else {
                if (restricted)
                    nextRestrictedSettings_ = GetTickCount64() + 2000;
                error = settings_.openWindow();
            }
        } else if (request.type == MessageType::SetSettings) {
            ipc::PinyinSettings requested;
            const bool valid = ipc::decodeSettings(request.payload, requested);
            error = valid ? settings_.apply(requested)
                          : ipc::SettingsError::Invalid;
            if (valid && settings_.resetRequired()) {
                ++settingsEpoch_;
                std::vector<WindowsInputContext *> enabled;
                for (auto &[id, context] : contexts_) {
                    const auto *entry =
                        instance_.inputMethodEntry(context.get());
                    if (entry && entry->addon() == "pinyin") {
                        enabled.push_back(context.get());
                    }
                    context->resetPreedit();
                }
                instance_.inputMethodManager().setDefaultInputMethod(
                    settings_.chineseEntry());
                for (auto *context : enabled) {
                    instance_.setCurrentInputMethod(
                        context, settings_.chineseEntry(), true);
                }
            }
        }
        response.type = MessageType::SettingsReply;
        response.payload = ipc::encodeSettingsReply(settings_.snapshot(error));
        break;
    }
    case MessageType::Hello:
        response.type = MessageType::HelloReply;
        writer.u16(ipc::kVersion);
        response.payload = writer.take();
        break;
    case MessageType::CreateContext: {
        std::string program;
        uint64_t capabilities = 0;
        if (!reader.string(program) || !reader.u64(capabilities) ||
            reader.remaining() ||
            (restricted && std::count_if(owners_.begin(), owners_.end(),
                                         [clientId](const auto &owner) {
                                             return owner.second == clientId;
                                         }) >= 4)) {
            response = ipc::requireErrorResponse(
                request, ipc::IpcErrorCode::InvalidRequest,
                "invalid create_context request");
            break;
        }
        const auto contextId = nextContextId_++;
        auto context = std::make_unique<WindowsInputContext>(
            instance_, contextId, std::move(program));
        context->setCapabilities(capabilities & ((1ULL << 1) | (1ULL << 38)));
        statusMenus_.emplace(contextId, std::make_unique<WindowsStatusMenu>(
                                            instance_, *context));
        contexts_.emplace(contextId, std::move(context));
        owners_.emplace(contextId, clientId);
        response.type = MessageType::CreateContextReply;
        response.contextId = contextId;
        writer.u64(contextId);
        response.payload = writer.take();
        break;
    }
    case MessageType::FocusIn: {
        auto iter = contexts_.find(request.contextId);
        if (iter == contexts_.end()) {
            response = ipc::requireErrorResponse(
                request, ipc::IpcErrorCode::ContextNotFound, "unknown context");
        } else {
            if (focusedContext_ && statusMenus_.contains(focusedContext_))
                statusMenus_.at(focusedContext_)->release();
            statusMenus_.at(request.contextId)->release();
            focusedContext_ = request.contextId;
            iter->second->focusIn();
            instance_.setCurrentInputMethod(iter->second.get(),
                                            settings_.chineseEntry(), true);
            response.payload = writer.take();
        }
        break;
    }
    case MessageType::FocusOut: {
        auto iter = contexts_.find(request.contextId);
        if (iter == contexts_.end()) {
            response = ipc::requireErrorResponse(
                request, ipc::IpcErrorCode::ContextNotFound, "unknown context");
        } else {
            statusMenus_.at(request.contextId)->release();
            if (focusedContext_ == request.contextId)
                focusedContext_ = 0;
            iter->second->reset();
            iter->second->takeCommit();
            iter->second->shortcutKeys.reset();
            iter->second->focusOut();
            iter->second->setLastPublishedReply({});
            render_.publishCandidateClear(clientId, request.contextId);
            response.payload = writer.take();
        }
        break;
    }
    case MessageType::DestroyContext: {
        auto iter = contexts_.find(request.contextId);
        if (iter == contexts_.end()) {
            response = ipc::requireErrorResponse(
                request, ipc::IpcErrorCode::ContextNotFound, "unknown context");
        } else {
            if (iter->second->hasFocus()) {
                iter->second->shortcutKeys.reset();
                iter->second->focusOut();
            }
            render_.publishCandidateClear(clientId, request.contextId);
            statusMenus_.erase(request.contextId);
            if (focusedContext_ == request.contextId)
                focusedContext_ = 0;
            contexts_.erase(iter);
            owners_.erase(request.contextId);
            response.payload = writer.take();
        }
        break;
    }
    case MessageType::KeyDown:
    case MessageType::KeyUp: {
        uint32_t virtualKey = 0;
        uint32_t scanCode = 0;
        uint32_t modifiers = 0;
        uint32_t time = 0;
        uint32_t unicode = 0;
        if (!reader.u32(virtualKey) || !reader.u32(scanCode) ||
            !reader.u32(modifiers) || !reader.u32(time) ||
            !reader.u32(unicode) || unicode > 0x10ffff ||
            (unicode >= 0xd800 && unicode <= 0xdfff) || reader.remaining()) {
            response = ipc::requireErrorResponse(
                request, ipc::IpcErrorCode::InvalidRequest,
                "invalid key request");
            break;
        }
        auto iter = contexts_.find(request.contextId);
        if (iter == contexts_.end()) {
            response = ipc::requireErrorResponse(
                request, ipc::IpcErrorCode::ContextNotFound, "unknown context");
            break;
        }
        auto &context = *iter->second;
        if (!context.hasFocus()) {
            response = ipc::requireErrorResponse(
                request, ipc::IpcErrorCode::ContextNotFocused,
                "context is not focused");
            break;
        }
        const bool release = request.type == MessageType::KeyUp;
        const bool held = virtualKey < context.shortcutKeys.size() &&
                          context.shortcutKeys.test(virtualKey);
        const auto action =
            ipc::shortcutAction(shortcuts_, virtualKey, scanCode, modifiers);
        if (held || action >= 0) {
            bool consumed = held;
            if (!release && action >= 0 && !(modifiers & kModifierRepeat)) {
                if (action ==
                    static_cast<int>(ipc::kShortcutToggleChttrans)) {
                    const auto *entry = instance_.inputMethodEntry(&context);
                    const auto lang =
                        entry ? entry->languageCode() : std::string{};
                    const bool supportsChttrans =
                        lang == "zh_CN" || lang == "zh_HK" || lang == "zh_TW" ||
                        lang == "wuu" || lang == "yue";
                    if (supportsChttrans) {
                        if (auto *toggle =
                                instance_.userInterfaceManager().lookupAction(
                                    "chttrans");
                            toggle &&
                            toggle->isParent(&context.statusArea())) {
                            toggle->activate(&context);
                            consumed = true;
                        }
                    }
                } else {
                    context.takeCommit();
                    consumed = action == 0
                                   ? settings_.cycle(&context)
                                   : settings_.selectIndex(&context, action - 1);
                    context.takeCommit();
                }
                if (consumed && virtualKey < context.shortcutKeys.size())
                    context.shortcutKeys.set(virtualKey);
            }
            if (release && virtualKey < context.shortcutKeys.size())
                context.shortcutKeys.reset(virtualKey);
            response.type = MessageType::KeyReply;
            response.payload = ipc::encodeKeyReply(snapshot(context, consumed));
            break;
        }
        auto key = keyFromWindows(virtualKey, scanCode, modifiers, unicode);
        KeyEvent event(&context, key, request.type == MessageType::KeyUp,
                       static_cast<int>(time));
        bool consumed = context.keyEvent(event);
        // TSF has already claimed idle punctuation. Pass through an unhandled
        // character for Chinese engines instead of losing it in the host.
        const bool punctuation = (unicode >= '!' && unicode <= '/') ||
                                 (unicode >= ':' && unicode <= '@') ||
                                 (unicode >= '[' && unicode <= '`') ||
                                 (unicode >= '{' && unicode <= '~');
        const auto *entry = instance_.inputMethodEntry(&context);
        const bool chineseInputMethod =
            entry && isChineseLanguage(entry->languageCode());
        if (!consumed && !release && punctuation &&
            !(modifiers & (kModifierControl | kModifierAlt | kModifierSuper)) &&
            chineseInputMethod && context.preedit().empty()) {
            context.commitString(std::string(1, static_cast<char>(unicode)));
            consumed = true;
        }
#ifdef FCITX5_WINDOWS_ASCII_FALLBACK
        if (!consumed && request.type == MessageType::KeyDown &&
            instance_.inputMethodEntry(&context) == nullptr) {
            auto text = asciiTextForKey(virtualKey, modifiers);
            if (!text.empty()) {
                context.commitString(text);
                consumed = true;
            }
        }
#endif
        response.type = MessageType::KeyReply;
        response.payload = ipc::encodeKeyReply(snapshot(context, consumed));
        break;
    }
    case MessageType::GetStatusMenu:
    case MessageType::ActivateStatusMenu: {
        auto &context = *contexts_.at(request.contextId);
        const bool allowed =
            !restricted && context.hasFocus() &&
            focusedContext_ == request.contextId &&
            instance_.lastFocusedInputContext() == &context &&
            !context.capabilityFlags().testAny(CapabilityFlags{
                CapabilityFlag::Password, CapabilityFlag::Sensitive});
        const auto *entry = instance_.inputMethodEntry(&context);
        const auto method = entry ? entry->uniqueName() : std::string{};
        auto &menu = *statusMenus_.at(request.contextId);
        if (request.type == MessageType::GetStatusMenu) {
            ipc::StatusMenuReply reply;
            if (!allowed)
                reply.error = ipc::StatusMenuError::Unavailable;
            else {
                // Focus changes release the previous cache, so only the
                // currently focused context retains an executable tree.
                reply = menu.query(method);
            }
            if (diagnostic::coreLogger().enabled())
                diagnostic::coreLogger().event(
                    diagnostic::Level::Debug, "status_menu_snapshot",
                    {{"context", request.contextId},
                     {"generation", reply.generation},
                     {"node_count", reply.nodes.size()},
                     {"error", static_cast<unsigned>(reply.error)}});
            response.type = MessageType::StatusMenuReply;
            response.payload = ipc::encodeStatusMenu(reply);
        } else {
            ipc::StatusMenuActionReply reply;
            uint64_t generation = 0;
            uint32_t node = 0;
            if (!reader.u64(generation) || !reader.u32(node) ||
                reader.remaining())
                reply.error = ipc::StatusMenuError::Invalid;
            else if (!allowed)
                reply.error = ipc::StatusMenuError::Unavailable;
            else
                reply.error = menu.activate(method, generation, node);
            if (reply.error == ipc::StatusMenuError::None)
                reply.state = snapshot(context, false);
            if (diagnostic::coreLogger().enabled())
                diagnostic::coreLogger().event(
                    diagnostic::Level::Debug, "status_menu_action",
                    {{"context", request.contextId},
                     {"generation", generation},
                     {"error", static_cast<unsigned>(reply.error)}});
            response.type = MessageType::StatusMenuActionReply;
            response.payload = ipc::encodeStatusMenuAction(reply);
        }
        break;
    }
    case MessageType::CandidateAction: {
        uint64_t generation = 0;
        uint8_t action = 0;
        uint32_t index = 0;
        auto &context = *contexts_.at(request.contextId);
        auto identity = context.candidateSnapshot();
        settings_.decorate(&context, identity);
        identity.settingsRevision = settingsEpoch_;
        context.updateCandidateIdentity(identity);
        const auto list = context.inputPanel().candidateList();
        const auto reject = [&](ipc::IpcErrorCode code, const char *reason) {
            response = ipc::requireErrorResponse(request, code, reason);
        };
        const bool validPayload =
            reader.u64(generation) && reader.u8(action) &&
            action <= static_cast<uint8_t>(ipc::CandidateAction::PageNext) &&
            reader.u32(index) && reader.remaining() == 0;
        if (!validPayload) {
            reject(ipc::IpcErrorCode::InvalidRequest,
                   "invalid candidate action request");
            break;
        }
        if (!context.hasFocus()) {
            reject(ipc::IpcErrorCode::ContextNotFocused,
                   "context is not focused");
            break;
        }
        if (!generation || generation != identity.candidateGeneration ||
            !list) {
            reject(ipc::IpcErrorCode::StaleCandidate,
                   "candidate generation is stale");
            break;
        }
        if (action == static_cast<uint8_t>(ipc::CandidateAction::Abort)) {
            context.reset();
            context.takeCommit();
        } else if (action ==
                   static_cast<uint8_t>(ipc::CandidateAction::PagePrev)) {
            if (const auto pages = list->toPageable();
                pages && pages->hasPrev()) {
                pages->prev();
                context.updateUserInterface(UserInterfaceComponent::InputPanel);
            }
        } else if (action ==
                   static_cast<uint8_t>(ipc::CandidateAction::PageNext)) {
            if (const auto pages = list->toPageable();
                pages && pages->hasNext()) {
                pages->next();
                context.updateUserInterface(UserInterfaceComponent::InputPanel);
            }
        } else if (index >= identity.candidates.size() ||
                   list->candidate(index).isPlaceHolder()) {
            reject(ipc::IpcErrorCode::InvalidCandidate,
                   "invalid candidate index");
            break;
        } else if (action ==
                   static_cast<uint8_t>(ipc::CandidateAction::Select)) {
            const auto cursor = list->toCursorModifiable();
            if (!cursor) {
                reject(ipc::IpcErrorCode::InternalError,
                       "candidate cursor is not modifiable");
                break;
            }
            cursor->setCursorIndex(static_cast<int>(index));
            context.updateUserInterface(UserInterfaceComponent::InputPanel);
        } else {
            list->candidate(index).select(&context);
        }
        response.type = MessageType::KeyReply;
        response.payload = ipc::encodeKeyReply(snapshot(context, false));
        break;
    }
    case MessageType::HoverCandidate: {
        uint64_t generation = 0;
        uint8_t rawTarget = 0;
        uint32_t index = 0;
        uint32_t hoverSerial = 0;
        if (!reader.u64(generation) || !reader.u8(rawTarget) ||
            !reader.u32(index) || !reader.u32(hoverSerial) ||
            reader.remaining()) {
            response = ipc::requireErrorResponse(
                request, ipc::IpcErrorCode::InvalidRequest,
                "invalid hover candidate payload");
            break;
        }
        const auto target = static_cast<ipc::CandidateHoverTarget>(rawTarget);
        if (!ipc::validCandidateHoverTarget(target)) {
            response = ipc::requireErrorResponse(
                request, ipc::IpcErrorCode::InvalidRequest,
                "invalid hover candidate target");
            break;
        }
        if (target == ipc::CandidateHoverTarget::Candidate &&
            index >= ipc::kMaxCandidates) {
            response = ipc::requireErrorResponse(
                request, ipc::IpcErrorCode::InvalidCandidate,
                "invalid hover candidate index");
            break;
        }
        auto &context = *contexts_.at(request.contextId);
        if (context.hasFocus() && focusedContext_ == context.id()) {
            auto identity = context.candidateSnapshot();
            settings_.decorate(&context, identity);
            identity.settingsRevision = settingsEpoch_;
            context.updateCandidateIdentity(identity);
            const bool validTarget =
                target != ipc::CandidateHoverTarget::Candidate ||
                index < identity.candidates.size();
            if (generation && generation == identity.candidateGeneration &&
                validTarget) {
                if (const auto owner = owners_.find(context.id());
                    owner != owners_.end()) {
                    render_.publishCandidateHover(owner->second, context.id(),
                                                  generation, target, index,
                                                  hoverSerial);
                }
            }
        }
        response.type = MessageType::Ack;
        break;
    }
    case MessageType::SetMode: {
        uint8_t enabled = 0;
        if (!reader.u8(enabled) || enabled > 1 || reader.remaining()) {
            response = ipc::requireErrorResponse(
                request, ipc::IpcErrorCode::InvalidRequest,
                "invalid set mode request");
            break;
        }
        auto &context = *contexts_.at(request.contextId);
        if (!context.hasFocus()) {
            response = ipc::requireErrorResponse(
                request, ipc::IpcErrorCode::ContextNotFocused,
                "context is not focused");
            break;
        }
        context.takeCommit();
        settings_.setMode(&context, enabled != 0);
        context.takeCommit();
        response.type = MessageType::KeyReply;
        response.payload = ipc::encodeKeyReply(snapshot(context, false));
        break;
    }
    case MessageType::CycleInputMethod:
    case MessageType::SelectInputMethod: {
        auto &context = *contexts_.at(request.contextId);
        std::string id;
        if (!context.hasFocus()) {
            response = ipc::requireErrorResponse(
                request, ipc::IpcErrorCode::ContextNotFocused,
                "context is not focused");
            break;
        }
        const bool invalidId = request.type == MessageType::SelectInputMethod &&
                               (!reader.string(id) || !ipc::validMethodId(id));
        if (invalidId || reader.remaining()) {
            response = ipc::requireErrorResponse(
                request, ipc::IpcErrorCode::InvalidRequest,
                "invalid input method request");
            break;
        }
        context.takeCommit();
        // A removed entry falls back to the current list on focus/reconnect.
        if (request.type == MessageType::CycleInputMethod) {
            settings_.cycle(&context);
        } else if (!settings_.select(&context, id)) {
            settings_.reconcile(&context);
        }
        context.takeCommit();
        response.type = MessageType::KeyReply;
        response.payload = ipc::encodeKeyReply(snapshot(context, false));
        break;
    }
    case MessageType::Reset:
    case MessageType::PollState: {
        auto &context = *contexts_.at(request.contextId);
        if (request.type == MessageType::Reset) {
            context.reset();
            context.takeCommit();
        }
        response.type = MessageType::KeyReply;
        response.payload = ipc::encodeKeyReply(snapshot(context, false));
        break;
    }
    default:
        response = ipc::requireErrorResponse(
            request, ipc::IpcErrorCode::UnsupportedMessage,
            "unsupported message");
        break;
    }
    complete(pending, std::move(response));
}

void WindowsPipeServer::complete(const std::shared_ptr<PendingReply> &pending,
                                 ipc::Frame response) {
    if (diagnostic::coreLogger().enabled())
        diagnostic::coreLogger().event(
            diagnostic::Level::Debug, "core_reply",
            {{"type", static_cast<unsigned>(response.type)},
             {"request", response.requestId},
             {"context", response.contextId},
             {"elapsed_ms", GetTickCount64() - pending->submittedAt}});
    std::function<void(bool)> abandonedAfterReply;
    {
        std::lock_guard<std::mutex> lock(pending->mutex);
        pending->state = PendingState::Completed;
        if (pending->abandoned) {
            abandonedAfterReply = std::move(pending->afterReply);
        } else {
            pending->frame = std::move(response);
        }
    }
    if (abandonedAfterReply) {
        abandonedAfterReply(false);
        return;
    }
    pending->condition.notify_one();
}

bool WindowsPipeServer::readFrame(HANDLE pipe, ipc::Frame &frame) {
    return ipc::readFrame(pipe, frame, INFINITE, stopEvent_);
}

bool WindowsPipeServer::writeFrame(HANDLE pipe, const ipc::Frame &frame) {
    return ipc::writeFrame(pipe, frame, 1000, stopEvent_);
}

} // namespace fcitx::win32
