#include "../i18n/translator.h"
#include "../ipc/service.h"
#include <iostream>

int wmain(int argc, wchar_t **argv) {
    namespace ipc = fcitx::win32::ipc;
    namespace i18n = fcitx::win32::i18n;
    if (argc != 2 && argc != 3)
        return 1;
    const std::filesystem::path file(argv[1]);
    ipc::GlobalSettings saved;
    if (!i18n::readSettings(file, saved))
        return 2;
    const auto active = i18n::resolveLanguage(saved.language);
    i18n::Translator translator(active);
    ipc::InputMethodsReply catalog;
    catalog.selection = {7, {"keyboard-us", "pinyin"}};
    catalog.methods = {{"keyboard-us",
                        translator.text("input-method", "English Keyboard"), "",
                        "A", "keyboard", true, true, "en"},
                       {"pinyin", translator.text("input-method", "Pinyin"), "",
                        "P", "pinyin", true, false, "zh_CN"},
                       {"wbx", "Wubi", "", "W", "table", true, false,
                        "zh_CN"}};
    bool prediction = false;
    std::string prevPage = "Up\nminus";
    uint64_t chttransRevision = 1;
    std::string chttransEngine = "OpenCC";
    std::string chttransS2T = "default";
    std::string chttransT2S = "default";
    ipc::ServiceSecurity security;
    for (;;) {
        HANDLE pipe = CreateNamedPipeW(
            ipc::pipeName().c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT |
                PIPE_REJECT_REMOTE_CLIENTS,
            1, ipc::kMaxPayloadSize, ipc::kMaxPayloadSize, 0, security.get());
        if (pipe == INVALID_HANDLE_VALUE)
            return 3;
        OVERLAPPED connect{};
        connect.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        const auto connected = ConnectNamedPipe(pipe, &connect);
        const auto error = connected ? ERROR_SUCCESS : GetLastError();
        if (error == ERROR_IO_PENDING) {
            DWORD bytes = 0;
            WaitForSingleObject(connect.hEvent, INFINITE);
            if (!GetOverlappedResult(pipe, &connect, &bytes, FALSE))
                return 4;
        } else if (error != ERROR_SUCCESS && error != ERROR_PIPE_CONNECTED)
            return 5;
        CloseHandle(connect.hEvent);
        ipc::Frame request;
        while (ipc::readFrame(pipe, request, 10000)) {
            ipc::Frame reply = ipc::requireErrorResponse(
                request, ipc::IpcErrorCode::InvalidRequest,
                "unsupported in UI test fixture");
            if (request.contextId) {
                ipc::writeFrame(pipe, reply, 1000);
                continue;
            }
            switch (request.type) {
            case ipc::MessageType::Hello: {
                reply.type = ipc::MessageType::HelloReply;
                ipc::Writer writer;
                writer.u16(ipc::kVersion);
                reply.payload = writer.take();
                break;
            }
            case ipc::MessageType::GetGlobalSettings:
            case ipc::MessageType::SetGlobalSettings: {
                ipc::GlobalSettingsReply global;
                global.coreActiveLanguage = active;
                if (!i18n::readSettings(file, global.settings))
                    global.error = ipc::SettingsError::SaveFailed;
                else if (request.type == ipc::MessageType::SetGlobalSettings) {
                    ipc::GlobalSettings requested;
                    global.error =
                        ipc::decodeGlobalSettings(request.payload, requested)
                            ? i18n::saveSettings(file, requested,
                                                 global.settings)
                            : ipc::SettingsError::Invalid;
                }
                global.resolvedLanguage =
                    i18n::resolveLanguage(global.settings.language);
                reply.type = ipc::MessageType::GlobalSettingsReply;
                reply.payload = ipc::encodeGlobalSettingsReply(global);
                break;
            }
            case ipc::MessageType::GetInputMethods:
            case ipc::MessageType::SetInputMethods:
                if (request.type == ipc::MessageType::SetInputMethods) {
                    ipc::InputMethodSelection selected;
                    if (!ipc::decodeSelection(request.payload, selected))
                        break;
                    catalog.selection.enabled = selected.enabled;
                    ++catalog.selection.revision;
                }
                reply.type = ipc::MessageType::InputMethodsReply;
                reply.payload = ipc::encodeInputMethods(catalog);
                break;
            case ipc::MessageType::GetMethodConfig:
            case ipc::MessageType::SetMethodConfig: {
                ipc::MethodConfigRequest config;
                if (!ipc::decodeMethodConfigRequest(request.payload, config))
                    break;
                if (request.type == ipc::MessageType::SetMethodConfig) {
                    for (const auto &value : config.values) {
                        if (value.path == "Prediction")
                            prediction = value.value == "True";
                        else if (value.path == "PrevPage")
                            prevPage = value.value;
                    }
                    ++catalog.selection.revision;
                }
                ipc::MethodConfigReply description;
                description.id = config.id;
                description.panel =
                    config.id == "keyboard-us" ? "keyboard" : "pinyin";
                description.revision = catalog.selection.revision;
                if (description.panel == "pinyin") {
                    description.options.push_back(
                        {"Prediction", "Prediction",
                         prediction ? "True" : "False", "False",
                         ipc::ConfigKind::Boolean});
                    description.options.push_back({"PrevPage", "Previous Page",
                                                   prevPage, "Up\nminus",
                                                   ipc::ConfigKind::KeyList});
                }
                reply.type = ipc::MessageType::MethodConfigReply;
                reply.payload = ipc::encodeMethodConfig(description);
                break;
            }
            case ipc::MessageType::GetAddonConfig:
            case ipc::MessageType::SetAddonConfig: {
                ipc::MethodConfigRequest config;
                if (!ipc::decodeMethodConfigRequest(request.payload, config))
                    break;
                ipc::MethodConfigReply description;
                description.id = config.id;
                description.panel = config.id;
                description.revision = chttransRevision;
                if (config.id != "chttrans") {
                    description.error = ipc::SettingsError::Unavailable;
                } else {
                    if (request.type == ipc::MessageType::SetAddonConfig) {
                        for (const auto &value : config.values) {
                            if (value.path == "Engine")
                                chttransEngine = value.value;
                            else if (value.path == "OpenCCS2TProfile")
                                chttransS2T = value.value;
                            else if (value.path == "OpenCCT2SProfile")
                                chttransT2S = value.value;
                        }
                        ++chttransRevision;
                        description.revision = chttransRevision;
                    }
                    description.options.push_back(
                        {"Engine",
                         "Translate engine",
                         chttransEngine,
                         "OpenCC",
                         ipc::ConfigKind::Enum,
                         INT32_MIN,
                         INT32_MAX,
                         {{"Native", "Native"}, {"OpenCC", "OpenCC"}}});
                    description.options.push_back(
                        {"OpenCCS2TProfile",
                         "OpenCC profile for Simplified to Traditional",
                         chttransS2T,
                         "default",
                         ipc::ConfigKind::Enum,
                         INT32_MIN,
                         INT32_MAX,
                         {{"default", "Default"},
                          {"s2t.json", "s2t"},
                          {"s2tw.json", "s2tw"}}});
                    description.options.push_back(
                        {"OpenCCT2SProfile",
                         "OpenCC profile for Traditional to Simplified",
                         chttransT2S,
                         "default",
                         ipc::ConfigKind::Enum,
                         INT32_MIN,
                         INT32_MAX,
                         {{"default", "Default"},
                          {"t2s.json", "t2s"},
                          {"tw2s.json", "tw2s"}}});
                }
                reply.type = ipc::MessageType::AddonConfigReply;
                reply.payload = ipc::encodeMethodConfig(description);
                break;
            }
            case ipc::MessageType::GetPlugins:
                reply.type = ipc::MessageType::PluginsReply;
                reply.payload = ipc::encodePluginsReply(
                    {"C:/isolated-test/plugins",
                     {{"loaded", "Loaded plugin", "Plugin description", "1.2.3",
                       "test-library", ipc::PluginStatus::Loaded},
                      {"pending",
                       "On-demand plugin",
                       {},
                       "1.0.0",
                       "pending-library",
                       ipc::PluginStatus::NotLoaded},
                      {"disabled",
                       "Disabled plugin",
                       {},
                       "1.0.0",
                       "disabled-library",
                       ipc::PluginStatus::Disabled}}});
                if (argc == 3 &&
                    std::wstring_view(argv[2]) == L"--empty-plugins")
                    reply.payload = ipc::encodePluginsReply(
                        {"C:/isolated-test/plugins", {}});
                break;
            case ipc::MessageType::GetDictionaries:
                reply.type = ipc::MessageType::DictionariesReply;
                reply.payload = ipc::encodeDictionariesReply(
                    {true, "C:/isolated-test/dictionaries", {}, {}});
                break;
            case ipc::MessageType::GetSkins: {
                ipc::GlobalSettings current;
                i18n::readSettings(file, current);
                ipc::SkinsReply skins;
                skins.userDirectory = "C:/isolated-test/skins";
                skins.webViewRuntimeAvailable =
                    !(argc == 3 &&
                      std::wstring_view(argv[2]) == L"--no-webview-runtime");
                skins.rendererRunning =
                    skins.webViewRuntimeAvailable &&
                    current.candidateRenderMode ==
                        ipc::CandidateRenderMode::WebView;
                skins.activeSkinId = current.activeSkin;
                skins.loadedSkinId =
                    skins.rendererRunning ? current.activeSkin : std::string{};
                if (argc == 3 && std::wstring_view(argv[2]) == L"--empty-skins") {
                    skins.skins = {};
                } else {
                    skins.skins = {
                        {"macos-default", "macOS Default", "Fcitx5",
                         "Default adaptive skin", ipc::SkinSource::Builtin,
                         current.activeSkin == "macos-default"
                             ? ipc::SkinStatus::Active
                             : ipc::SkinStatus::Valid,
                         true, {}},
                        {"win11-fluent", "Windows 11 Fluent", "Fcitx5",
                         "Fluent style skin", ipc::SkinSource::User,
                         current.activeSkin == "win11-fluent"
                             ? ipc::SkinStatus::Active
                             : ipc::SkinStatus::Valid,
                         true, {}},
                        {"broken-skin", "Broken skin", {}, {},
                         ipc::SkinSource::User, ipc::SkinStatus::Invalid, false,
                         "Invalid skin configuration"}};
                }
                reply.type = ipc::MessageType::SkinsReply;
                reply.payload = ipc::encodeSkinsReply(skins);
                break;
            }
            default:
                break;
            }
            if (!ipc::writeFrame(pipe, reply, 1000))
                break;
        }
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
    }
}
