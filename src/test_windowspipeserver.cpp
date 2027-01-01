#include "../win32/ipc/pipeidentity.h"
#include "../win32/ipc/transport.h"
#include "windowsfrontend.h"
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <fcitx-utils/environ.h>
#include <fcitx-utils/event.h>
#include <fcitx-utils/eventdispatcher.h>
#include <fcitx/event.h>
#include <fcitx/inputcontext.h>
#include <fcitx/instance.h>
#include <filesystem>
#include <future>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
namespace ipc = fcitx::win32::ipc;

namespace {

std::atomic<unsigned> gPipeSeq{1};

std::wstring uniqueTestPipeName() {
    return L"\\\\.\\pipe\\fcitx5-windows-server-test-" +
           std::to_wstring(GetCurrentProcessId()) + L"-" +
           std::to_wstring(gPipeSeq.fetch_add(1));
}

class RawPipeClient {
  public:
    explicit RawPipeClient(std::wstring pipeName)
        : pipeName_(std::move(pipeName)) {}
    ~RawPipeClient() { close(); }

    RawPipeClient(const RawPipeClient &) = delete;
    RawPipeClient &operator=(const RawPipeClient &) = delete;

    bool connect(DWORD handshakeTimeoutMs = 2000) {
        const auto deadline =
            GetTickCount64() + static_cast<ULONGLONG>(handshakeTimeoutMs);
        while (GetTickCount64() < deadline) {
            if (WaitNamedPipeW(pipeName_.c_str(), 100)) {
                pipe_ = CreateFileW(
                    pipeName_.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                    OPEN_EXISTING, ipc::kPipeClientFlags, nullptr);
                if (pipe_ != INVALID_HANDLE_VALUE) {
                    break;
                }
            }
            Sleep(15);
        }
        if (pipe_ == INVALID_HANDLE_VALUE) {
            return false;
        }
        DWORD mode = PIPE_READMODE_MESSAGE;
        if (!SetNamedPipeHandleState(pipe_, &mode, nullptr, nullptr)) {
            close();
            return false;
        }
        ipc::Frame hello;
        hello.type = ipc::MessageType::Hello;
        hello.requestId = nextRequestId_++;
        ipc::Frame reply;
        if (!ipc::writeFrame(pipe_, hello, handshakeTimeoutMs) ||
            !ipc::readFrame(pipe_, reply, handshakeTimeoutMs) ||
            reply.type != ipc::MessageType::HelloReply ||
            reply.requestId != hello.requestId) {
            close();
            return false;
        }
        return true;
    }

    void close() {
        if (pipe_ != INVALID_HANDLE_VALUE) {
            CloseHandle(pipe_);
            pipe_ = INVALID_HANDLE_VALUE;
        }
    }

    bool sendOnly(ipc::MessageType type, uint64_t contextId,
                  std::vector<uint8_t> payload, DWORD writeTimeoutMs = 500) {
        ipc::Frame frame;
        frame.type = type;
        frame.requestId = nextRequestId_++;
        frame.contextId = contextId;
        frame.payload = std::move(payload);
        return ipc::writeFrame(pipe_, frame, writeTimeoutMs);
    }

    bool request(ipc::MessageType type, uint64_t contextId,
                 std::vector<uint8_t> payload, ipc::Frame &reply,
                 DWORD ioTimeoutMs = 500, DWORD *lastError = nullptr) {
        ipc::Frame frame;
        frame.type = type;
        frame.requestId = nextRequestId_++;
        frame.contextId = contextId;
        frame.payload = std::move(payload);
        if (!ipc::writeFrame(pipe_, frame, ioTimeoutMs)) {
            if (lastError) {
                *lastError = GetLastError();
            }
            close();
            return false;
        }
        if (!ipc::readFrame(pipe_, reply, ioTimeoutMs)) {
            if (lastError) {
                *lastError = GetLastError();
            }
            close();
            return false;
        }
        assert(reply.requestId == frame.requestId);
        return true;
    }

    uint64_t createAndFocusContext(DWORD ioTimeoutMs = 1000) {
        ipc::Writer writer;
        writer.string("test-client");
        writer.u64(1ULL << 1);
        ipc::Frame reply;
        assert(request(ipc::MessageType::CreateContext, 0, writer.take(), reply,
                       ioTimeoutMs));
        assert(reply.type == ipc::MessageType::CreateContextReply);
        ipc::Reader reader(reply.payload.data(), reply.payload.size());
        uint64_t contextId = 0;
        assert(reader.u64(contextId) && contextId != 0 && !reader.remaining());
        assert(request(ipc::MessageType::FocusIn, contextId, {}, reply,
                       ioTimeoutMs));
        assert(reply.type == ipc::MessageType::Ack);
        return contextId;
    }

  private:
    std::wstring pipeName_;
    HANDLE pipe_ = INVALID_HANDLE_VALUE;
    uint64_t nextRequestId_ = 1;
};

std::vector<uint8_t> encodeKeyDownPayload(uint32_t virtualKey,
                                          uint32_t unicode = 0) {
    ipc::Writer writer;
    writer.u32(virtualKey);
    writer.u32(0);
    writer.u32(0);
    writer.u32(0);
    writer.u32(unicode);
    return writer.take();
}

struct ServerHarness {
    fs::path tempDir;
    std::wstring pipeName;
    fcitx::Instance instance{0, nullptr};
    fcitx::EventDispatcher dispatcher;
    std::unique_ptr<fcitx::win32::WindowsPipeServer> server;
    std::thread loopThread;

    std::atomic<int> keyEventCount{0};
    std::function<void(fcitx::KeyEvent &)> onKeyEvent;
    std::mutex destroyMutex;
    std::condition_variable destroyCv;
    int destroyedContexts = 0;

    std::mutex launcherMutex;
    std::vector<std::wstring> launchedArgs;

    std::unique_ptr<fcitx::HandlerTableEntry<fcitx::EventHandler>> keyWatcher;
    std::unique_ptr<fcitx::HandlerTableEntry<fcitx::EventHandler>>
        destroyWatcher;

    explicit ServerHarness(
        fcitx::win32::WindowsPipeServer::Options options = {})
        : tempDir(fs::temp_directory_path() /
                  ("fcitx5-pipeserver-test-" +
                   std::to_string(GetCurrentProcessId()) + "-" +
                   std::to_string(gPipeSeq.fetch_add(1)))),
          pipeName(uniqueTestPipeName()) {
        fs::create_directories(tempDir);
        instance.initialize();
        dispatcher.attach(&instance.eventLoop());

        keyWatcher = instance.watchEvent(
            fcitx::EventType::InputContextKeyEvent,
            fcitx::EventWatcherPhase::Default, [this](fcitx::Event &event) {
                auto &keyEvent = static_cast<fcitx::KeyEvent &>(event);
                keyEventCount.fetch_add(1);
                if (onKeyEvent) {
                    onKeyEvent(keyEvent);
                }
            });
        destroyWatcher = instance.watchEvent(
            fcitx::EventType::InputContextDestroyed,
            fcitx::EventWatcherPhase::Default, [this](fcitx::Event &) {
                {
                    std::lock_guard<std::mutex> lock(destroyMutex);
                    ++destroyedContexts;
                }
                destroyCv.notify_all();
            });

        options.pipeName = pipeName;
        options.enableRenderer = false;
        options.hostCommandLauncher = [this](const wchar_t *args) {
            std::lock_guard<std::mutex> lock(launcherMutex);
            launchedArgs.emplace_back(args ? args : L"");
        };

        server = std::make_unique<fcitx::win32::WindowsPipeServer>(
            instance, dispatcher, tempDir / "pinyin.conf",
            tempDir / "windows-ui.conf", ipc::UiLanguage::English, false,
            std::move(options));
        server->start();
        loopThread = std::thread([this] { instance.eventLoop().exec(); });
        flushDispatcher();
    }

    ~ServerHarness() {
        dispatcher.schedule([this] { instance.eventLoop().exit(); });
        if (loopThread.joinable()) {
            loopThread.join();
        }
        server->stop();
        server.reset();
        destroyWatcher.reset();
        keyWatcher.reset();
        std::error_code ec;
        fs::remove_all(tempDir, ec);
    }

    void flushDispatcher() {
        std::promise<void> done;
        auto future = done.get_future();
        dispatcher.schedule([&done] { done.set_value(); });
        assert(future.wait_for(std::chrono::seconds(5)) ==
               std::future_status::ready);
    }

    void waitDestroyedAtLeast(int expected, std::chrono::milliseconds timeout =
                                                std::chrono::seconds(5)) {
        std::unique_lock<std::mutex> lock(destroyMutex);
        assert(destroyCv.wait_for(lock, timeout, [this, expected] {
            return destroyedContexts >= expected;
        }));
    }

    std::vector<std::wstring> launchedCommands() {
        std::lock_guard<std::mutex> lock(launcherMutex);
        return launchedArgs;
    }
};

// 1. Client sends KeyDown while Core event loop is blocked, times out at
// 500 ms and disconnects. Server detects the broken pipe, cancels the queued
// request before execution, and cleans up the disconnected client's context.
void testQueuedKeyCancelledOnClientDisconnect() {
    ServerHarness harness;
    harness.onKeyEvent = [](fcitx::KeyEvent &event) {
        event.inputContext()->commitString("committed");
        event.filterAndAccept();
    };

    RawPipeClient client(harness.pipeName);
    assert(client.connect());
    const auto contextId = client.createAndFocusContext();

    // Baseline: normal KeyDown executes and delivers commit.
    ipc::Frame reply;
    assert(client.request(ipc::MessageType::KeyDown, contextId,
                          encodeKeyDownPayload('A', 'a'), reply, 1000));
    assert(reply.type == ipc::MessageType::KeyReply);
    ipc::KeyReply keyReply;
    assert(ipc::decodeKeyReply(reply.payload, keyReply));
    assert(keyReply.consumed && keyReply.commit == "committed");
    assert(harness.keyEventCount.load() == 1);

    // Block the Core main event loop.
    std::promise<void> loopBlocked;
    std::promise<void> releaseLoop;
    auto releaseFuture = releaseLoop.get_future();
    harness.dispatcher.schedule([&] {
        loopBlocked.set_value();
        releaseFuture.wait();
    });
    assert(loopBlocked.get_future().wait_for(std::chrono::seconds(2)) ==
           std::future_status::ready);

    // Client sends KeyDown with 500 ms timeout; it must time out and close.
    DWORD error = ERROR_SUCCESS;
    assert(!client.request(ipc::MessageType::KeyDown, contextId,
                           encodeKeyDownPayload('B', 'b'), reply, 500, &error));
    assert(error == ERROR_SEM_TIMEOUT);

    // Give the server worker thread a moment to notice the broken pipe via
    // PeekNamedPipe and mark the queued PendingReply as Cancelled.
    Sleep(150);

    // Unblock the Core main event loop and drain queued callbacks.
    releaseLoop.set_value();
    harness.waitDestroyedAtLeast(1);
    harness.flushDispatcher();

    // The timed-out KeyDown must never have executed.
    assert(harness.keyEventCount.load() == 1);
}

// 2. Non-idempotent admin request (StopServices) queued while Core is blocked
// is cancelled on client timeout/disconnect, never reserving HostCommands.
void testQueuedHostCommandCancelledOnClientDisconnect() {
    ServerHarness harness;

    RawPipeClient client1(harness.pipeName);
    assert(client1.connect());

    std::promise<void> loopBlocked;
    std::promise<void> releaseLoop;
    auto releaseFuture = releaseLoop.get_future();
    harness.dispatcher.schedule([&] {
        loopBlocked.set_value();
        releaseFuture.wait();
    });
    assert(loopBlocked.get_future().wait_for(std::chrono::seconds(2)) ==
           std::future_status::ready);

    ipc::Frame reply;
    DWORD error = ERROR_SUCCESS;
    assert(!client1.request(ipc::MessageType::StopServices, 0, {}, reply, 200,
                            &error));
    assert(error == ERROR_SEM_TIMEOUT);

    Sleep(150);
    releaseLoop.set_value();
    harness.flushDispatcher();
    assert(harness.launchedCommands().empty());

    // A subsequent client must still be able to reserve and execute
    // StopServices without hitting ERROR_BUSY.
    RawPipeClient client2(harness.pipeName);
    assert(client2.connect());
    assert(client2.request(ipc::MessageType::StopServices, 0, {}, reply, 1000));
    assert(reply.type == ipc::MessageType::ServiceReply);
    ipc::Reader reader(reply.payload.data(), reply.payload.size());
    uint32_t serviceError = ERROR_BUSY;
    assert(reader.u32(serviceError) && !reader.remaining());
    assert(serviceError == ERROR_SUCCESS);
    harness.flushDispatcher();

    const auto launched = harness.launchedCommands();
    assert(launched.size() == 1 && launched[0] == L"--stop-services");
}

// 3. Even if a desktop client stays connected with a long timeout, the server
// enforces a bounded desktop deadline instead of waiting indefinitely.
void testDesktopServerDeadlineWithoutClientDisconnect() {
    fcitx::win32::WindowsPipeServer::Options options;
    options.desktopInputTimeout = std::chrono::milliseconds(200);
    options.peerPollInterval = std::chrono::milliseconds(20);
    ServerHarness harness(std::move(options));

    RawPipeClient client(harness.pipeName);
    assert(client.connect());
    const auto contextId = client.createAndFocusContext();

    std::promise<void> loopBlocked;
    std::promise<void> releaseLoop;
    auto releaseFuture = releaseLoop.get_future();
    harness.dispatcher.schedule([&] {
        loopBlocked.set_value();
        releaseFuture.wait();
    });
    assert(loopBlocked.get_future().wait_for(std::chrono::seconds(2)) ==
           std::future_status::ready);

    // Client waits up to 3000 ms; server must drop it after ~200 ms.
    const auto started = GetTickCount64();
    ipc::Frame reply;
    DWORD error = ERROR_SUCCESS;
    assert(!client.request(ipc::MessageType::KeyDown, contextId,
                           encodeKeyDownPayload('C', 'c'), reply, 3000,
                           &error));
    const auto elapsed = GetTickCount64() - started;
    assert(error == ERROR_BROKEN_PIPE || error == ERROR_PIPE_NOT_CONNECTED);
    assert(elapsed < 1500);

    releaseLoop.set_value();
    harness.waitDestroyedAtLeast(1);
    harness.flushDispatcher();
    assert(harness.keyEventCount.load() == 0);
}

// 4. If a client disconnects while its request is already Running on the Core
// main thread, the worker abandons safely without deadlock and the context is
// cleaned up after the in-flight execution finishes.
void testRunningRequestAbandonedOnClientDisconnect() {
    ServerHarness harness;
    std::promise<void> enteredRunning;
    std::promise<void> releaseRunning;
    auto releaseFuture = releaseRunning.get_future();
    harness.onKeyEvent = [&](fcitx::KeyEvent &event) {
        enteredRunning.set_value();
        releaseFuture.wait();
        event.inputContext()->commitString("late");
        event.filterAndAccept();
    };

    RawPipeClient client(harness.pipeName);
    assert(client.connect());
    const auto contextId = client.createAndFocusContext();

    // Send KeyDown and wait until Core main thread is actively inside
    // process().
    assert(client.sendOnly(ipc::MessageType::KeyDown, contextId,
                           encodeKeyDownPayload('D', 'd')));
    assert(enteredRunning.get_future().wait_for(std::chrono::seconds(2)) ==
           std::future_status::ready);

    // Client disconnects while process() is Running.
    client.close();
    Sleep(150);

    // Let process() complete; worker has already abandoned and scheduled
    // cleanup.
    releaseRunning.set_value();
    harness.waitDestroyedAtLeast(1);
    harness.flushDispatcher();
    assert(harness.keyEventCount.load() == 1);

    // HostCommands reservation must also never stay leaked if clients
    // disconnect right after sending StopServices.
    for (int i = 0; i < 5; ++i) {
        RawPipeClient dropper(harness.pipeName);
        assert(dropper.connect());
        assert(dropper.sendOnly(ipc::MessageType::StopServices, 0, {}));
        dropper.close();
        Sleep(40);
        harness.flushDispatcher();
    }
    assert(harness.launchedCommands().empty());

    RawPipeClient finalClient(harness.pipeName);
    assert(finalClient.connect());
    ipc::Frame reply;
    assert(finalClient.request(ipc::MessageType::StopServices, 0, {}, reply,
                               1000));
    assert(reply.type == ipc::MessageType::ServiceReply);
    ipc::Reader reader(reply.payload.data(), reply.payload.size());
    uint32_t serviceError = ERROR_BUSY;
    assert(reader.u32(serviceError) && !reader.remaining());
    assert(serviceError == ERROR_SUCCESS);
    harness.flushDispatcher();
    const auto launched = harness.launchedCommands();
    assert(launched.size() == 1 && launched[0] == L"--stop-services");
}

// 5. Admin/settings requests use the longer desktopAdminTimeout budget rather
// than the shorter input timeout.
void testAdminRequestUsesLongerServerTimeout() {
    fcitx::win32::WindowsPipeServer::Options options;
    options.desktopInputTimeout = std::chrono::milliseconds(150);
    options.desktopAdminTimeout = std::chrono::milliseconds(1500);
    options.peerPollInterval = std::chrono::milliseconds(20);
    ServerHarness harness(std::move(options));

    RawPipeClient client(harness.pipeName);
    assert(client.connect());

    std::promise<void> loopBlocked;
    harness.dispatcher.schedule([&] {
        loopBlocked.set_value();
        Sleep(350);
    });
    assert(loopBlocked.get_future().wait_for(std::chrono::seconds(2)) ==
           std::future_status::ready);

    ipc::Frame reply;
    assert(client.request(ipc::MessageType::GetGlobalSettings, 0, {}, reply,
                          2000));
    assert(reply.type == ipc::MessageType::GlobalSettingsReply);
}

} // namespace

int main() {
    fcitx::setEnvironment("SKIP_FCITX_USER_PATH", "1");
    fcitx::setEnvironment("SKIP_FCITX_SYSTEM_PATH", "1");
    testQueuedKeyCancelledOnClientDisconnect();
    testQueuedHostCommandCancelledOnClientDisconnect();
    testDesktopServerDeadlineWithoutClientDisconnect();
    testRunningRequestAbandonedOnClientDisconnect();
    testAdminRequestUsesLongerServerTimeout();
    return 0;
}
