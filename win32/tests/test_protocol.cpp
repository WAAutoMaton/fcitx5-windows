#include "../ipc/protocol.h"
#include "../ipc/renderprotocol.h"
#include <cassert>
#include <string>

using namespace fcitx::win32::ipc;

namespace {
std::vector<uint8_t> mustEncode(const ErrorReply &reply) {
    auto payload = encodeErrorReply(reply);
    assert(payload.has_value());
    return std::move(*payload);
}
} // namespace

int main() {
    Frame wideIds;
    wideIds.type = MessageType::KeyDown;
    wideIds.requestId = 0x8877665544332211ULL;
    wideIds.contextId = 0xffeeddccbbaa0099ULL;
    const std::vector<uint8_t> expected = {
        0x58, 0x43, 0x57, 0x46, 21,   0,    8,    0,    0,    0,
        0,    0,    0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
        0x99, 0,    0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
    assert(encodeFrame(wideIds) == expected && expected.size() == kHeaderSize);
    Frame restoredIds;
    assert(decodeFrame(expected, restoredIds));
    assert(restoredIds.requestId == wideIds.requestId &&
           restoredIds.contextId == wideIds.contextId);

    // Structured ErrorReply codec: every defined code round-trips.
    const IpcErrorCode allCodes[] = {
        IpcErrorCode::InvalidRequest,    IpcErrorCode::ContextNotFound,
        IpcErrorCode::ContextNotFocused, IpcErrorCode::StaleCandidate,
        IpcErrorCode::InvalidCandidate,  IpcErrorCode::InternalError,
        IpcErrorCode::AccessDenied,      IpcErrorCode::UnsupportedMessage};
    for (const auto code : allCodes) {
        assert(validIpcErrorCode(code));
        ErrorReply original{code, "message text"};
        ErrorReply decoded;
        assert(decodeErrorReply(mustEncode(original), decoded));
        assert(decoded.code == code && decoded.message == original.message);
    }
    assert(!validIpcErrorCode(IpcErrorCode::None));
    {
        ErrorReply empty{IpcErrorCode::ContextNotFound, ""};
        ErrorReply decoded;
        assert(decodeErrorReply(mustEncode(empty), decoded));
        assert(decoded.code == IpcErrorCode::ContextNotFound &&
               decoded.message.empty());
    }
    {
        const std::string chinese =
            "\xe6\x97\xa0\xe6\x95\x88\xe7\x9a\x84\xe5\x80\x99\xe9\x80\x89"
            "\xe8\xaf\x8d\xe7\xb4\xa2\xe5\xbc\x95";
        ErrorReply original{IpcErrorCode::InvalidCandidate, chinese};
        ErrorReply decoded;
        assert(decodeErrorReply(mustEncode(original), decoded));
        assert(decoded.code == IpcErrorCode::InvalidCandidate &&
               decoded.message == chinese);
    }
    {
        ErrorReply atLimit{IpcErrorCode::InternalError,
                           std::string(kMaxErrorMessageLength, 'x')};
        ErrorReply decoded;
        assert(decodeErrorReply(mustEncode(atLimit), decoded));
        assert(decoded.message.size() == kMaxErrorMessageLength);
    }
    {
        ErrorReply tooLong{IpcErrorCode::InternalError,
                           std::string(kMaxErrorMessageLength + 1, 'y')};
        assert(!encodeErrorReply(tooLong).has_value());
    }
    {
        // Encoding and decoding enforce the same contract.
        assert(!encodeErrorReply({IpcErrorCode::None, "no code"}).has_value());
        assert(!encodeErrorReply({static_cast<IpcErrorCode>(0xffff), "unknown"})
                    .has_value());
        assert(!encodeErrorReply({IpcErrorCode::InvalidRequest,
                                  std::string(kMaxErrorMessageLength + 1, 'z')})
                    .has_value());
        // Empty messages remain intentionally supported.
        const auto empty = encodeErrorReply({IpcErrorCode::InvalidRequest, ""});
        assert(empty.has_value());
        ErrorReply decoded;
        assert(decodeErrorReply(*empty, decoded) && decoded.message.empty());
    }
    {
        ErrorReply original{IpcErrorCode::InvalidRequest, "truncated"};
        auto payload = mustEncode(original);
        ErrorReply sentinel{IpcErrorCode::AccessDenied, "keep-me"};
        auto truncated = payload;
        truncated.pop_back();
        assert(!decodeErrorReply(truncated, sentinel));
        assert(sentinel.code == IpcErrorCode::AccessDenied &&
               sentinel.message == "keep-me");
        truncated = payload;
        truncated.resize(1);
        assert(!decodeErrorReply(truncated, sentinel));
        assert(!decodeErrorReply(std::vector<uint8_t>{}, sentinel));
        assert(sentinel.code == IpcErrorCode::AccessDenied &&
               sentinel.message == "keep-me");
        auto trailing = payload;
        trailing.push_back(0);
        assert(!decodeErrorReply(trailing, sentinel));
        assert(sentinel.code == IpcErrorCode::AccessDenied &&
               sentinel.message == "keep-me");
    }
    {
        const uint16_t rawCodes[] = {
            0, static_cast<uint16_t>(kLastIpcErrorCode) + 1, 0xffff};
        for (const auto raw : rawCodes) {
            Writer writer;
            writer.u16(raw);
            writer.string("x");
            ErrorReply sentinel{IpcErrorCode::AccessDenied, "keep-me"};
            assert(!decodeErrorReply(writer.take(), sentinel));
            assert(sentinel.code == IpcErrorCode::AccessDenied &&
                   sentinel.message == "keep-me");
        }
    }
    {
        Frame request;
        request.type = MessageType::FocusIn;
        request.requestId = 0x1122334455667788ULL;
        request.contextId = 0x99aabbccddeeff00ULL;
        const auto response = makeErrorResponse(
            request, IpcErrorCode::ContextNotFound, "unknown context");
        assert(response.has_value());
        assert(response->type == MessageType::Error &&
               response->requestId == request.requestId &&
               response->contextId == request.contextId);
        ErrorReply decoded;
        assert(decodeErrorReply(response->payload, decoded) &&
               decoded.code == IpcErrorCode::ContextNotFound &&
               decoded.message == "unknown context");
        assert(
            !makeErrorResponse(request, IpcErrorCode::None, "bad").has_value());
        assert(!makeErrorResponse(request, IpcErrorCode::InvalidRequest,
                                  std::string(kMaxErrorMessageLength + 1, 'q'))
                    .has_value());
        // The checked helper succeeds for valid literal call sites and falls
        // back to a well-formed, decodable ErrorReply for invalid inputs.
        const auto checked = requireErrorResponse(
            request, IpcErrorCode::AccessDenied, "access denied");
        assert(checked.requestId == request.requestId &&
               checked.contextId == request.contextId);
        const auto fallbackInvalidCode =
            requireErrorResponse(request, IpcErrorCode::None, "bad");
        assert(fallbackInvalidCode.type == MessageType::Error &&
               fallbackInvalidCode.requestId == request.requestId &&
               fallbackInvalidCode.contextId == request.contextId);
        assert(decodeErrorReply(fallbackInvalidCode.payload, decoded) &&
               decoded.code == IpcErrorCode::InternalError &&
               decoded.message.empty());
        const auto fallbackOversized =
            requireErrorResponse(request, IpcErrorCode::InvalidRequest,
                                 std::string(kMaxErrorMessageLength + 1, 'q'));
        assert(decodeErrorReply(fallbackOversized.payload, decoded) &&
               decoded.code == IpcErrorCode::InvalidRequest &&
               decoded.message.empty());
    }
    assert(hostCommand(MessageType::OpenUserDataFolder));
    assert(hostCommand(MessageType::RestartServices));
    assert(hostCommand(MessageType::StopServices));
    assert(!hostCommand(MessageType::OpenSettings));
    assert(globalSettingsRequest(MessageType::OpenUserDataFolder));
    assert(globalSettingsRequest(MessageType::RestartServices));
    assert(globalSettingsRequest(MessageType::StopServices));
    assert(globalSettingsRequest(MessageType::GetGlobalSettings));
    assert(globalSettingsRequest(MessageType::SetGlobalSettings));
    assert(globalSettingsRequest(MessageType::GetAddonConfig));
    assert(globalSettingsRequest(MessageType::SetAddonConfig));
    assert(!globalSettingsRequest(MessageType::AddonConfigReply));
    assert(globalSettingsRequest(MessageType::GetSkins));
    assert(!globalSettingsRequest(MessageType::AttachRenderChannel));
    assert(!globalSettingsRequest(MessageType::HoverCandidate));
    assert(kVersion == 21);
    assert(validCandidateHoverTarget(CandidateHoverTarget::None));
    assert(validCandidateHoverTarget(CandidateHoverTarget::Candidate));
    assert(validCandidateHoverTarget(CandidateHoverTarget::PrevPage));
    assert(validCandidateHoverTarget(CandidateHoverTarget::NextPage));
    assert(!validCandidateHoverTarget(static_cast<CandidateHoverTarget>(4)));
    assert(validLanguage(UiLanguage::Japanese, false));
    assert(validLanguage(UiLanguage::Korean, false));
    assert(!validLanguage(
        static_cast<UiLanguage>(static_cast<uint8_t>(UiLanguage::Korean) + 1)));
    assert(validSkinId("macos-default"));
    assert(validSkinId("win11-fluent"));
    assert(!validSkinId(""));
    assert(!validSkinId(".."));
    assert(!validSkinId("../escape"));
    assert(!validSkinId("dir/name"));
    assert(!validSkinId("dir\\name"));
    assert(!validSkinId("C:skin"));
    assert(kDefaultSkinId == "win11-fluent");
    GlobalSettings defaultGlobal;
    assert(defaultGlobal.candidateRenderMode == CandidateRenderMode::WebView &&
           defaultGlobal.activeSkin == "win11-fluent");
    GlobalSettings global{UiLanguage::TraditionalChinese, 42, true};
    global.candidateLayout = CandidateLayout::Horizontal;
    global.candidateRenderMode = CandidateRenderMode::DirectWrite;
    global.activeSkin = "macos-default";
    GlobalSettings restoredGlobal;
    assert(decodeGlobalSettings(encodeGlobalSettings(global), restoredGlobal) &&
           restoredGlobal == global);
    global.candidateRenderMode = CandidateRenderMode::WebView;
    global.activeSkin = "win11-fluent";
    assert(decodeGlobalSettings(encodeGlobalSettings(global), restoredGlobal) &&
           restoredGlobal == global);
    auto globalPayload = encodeGlobalSettings(global);
    const size_t layoutOffset =
        globalPayload.size() - (4 + global.activeSkin.size()) - 2;
    globalPayload[layoutOffset] = 2;
    assert(!decodeGlobalSettings(globalPayload, restoredGlobal));
    globalPayload = encodeGlobalSettings(global);
    globalPayload[layoutOffset + 1] = 2;
    assert(!decodeGlobalSettings(globalPayload, restoredGlobal));
    auto badSkinGlobal = global;
    badSkinGlobal.activeSkin = "../bad";
    assert(!decodeGlobalSettings(encodeGlobalSettings(badSkinGlobal),
                                 restoredGlobal));
    globalPayload = encodeGlobalSettings(global);
    globalPayload[9] = 2;
    assert(!decodeGlobalSettings(globalPayload, restoredGlobal));
    globalPayload = encodeGlobalSettings(global);
    globalPayload[0] = static_cast<uint8_t>(UiLanguage::Korean) + 1;
    assert(!decodeGlobalSettings(globalPayload, restoredGlobal));
    auto japaneseGlobal = global;
    japaneseGlobal.language = UiLanguage::Japanese;
    assert(decodeGlobalSettings(encodeGlobalSettings(japaneseGlobal),
                                restoredGlobal) &&
           restoredGlobal == japaneseGlobal);
    auto koreanGlobal = global;
    koreanGlobal.language = UiLanguage::Korean;
    assert(decodeGlobalSettings(encodeGlobalSettings(koreanGlobal),
                                restoredGlobal) &&
           restoredGlobal == koreanGlobal);
    globalPayload = encodeGlobalSettings(global);
    globalPayload.push_back(0);
    assert(!decodeGlobalSettings(globalPayload, restoredGlobal));
    globalPayload = encodeGlobalSettings(global);
    globalPayload.pop_back();
    assert(!decodeGlobalSettings(globalPayload, restoredGlobal));
    global.shortcuts[0] = "Control+Shift+J\nAlt+<59>";
    global.shortcuts[5].clear();
    global.shortcuts[kShortcutToggleChttrans] = "Control+Shift+T";
    assert(decodeGlobalSettings(encodeGlobalSettings(global), restoredGlobal) &&
           restoredGlobal == global);
    auto oversizedGlobal = global;
    oversizedGlobal.shortcuts[0] = std::string(513, 'x');
    assert(!decodeGlobalSettings(encodeGlobalSettings(oversizedGlobal),
                                 restoredGlobal));
    GlobalSettingsReply globalReply;
    globalReply.settings = global;
    globalReply.resolvedLanguage = UiLanguage::TraditionalChinese;
    globalReply.coreActiveLanguage = UiLanguage::English;
    GlobalSettingsReply decodedGlobalReply;
    auto globalReplyPayload = encodeGlobalSettingsReply(globalReply);
    assert(decodeGlobalSettingsReply(globalReplyPayload, decodedGlobalReply));
    assert(decodedGlobalReply.settings == global &&
           decodedGlobalReply.coreActiveLanguage == UiLanguage::English);
    globalReplyPayload[globalReplyPayload.size() - 2] =
        static_cast<uint8_t>(UiLanguage::System);
    assert(!decodeGlobalSettingsReply(globalReplyPayload, decodedGlobalReply));
    Frame source;
    source.type = MessageType::KeyDown;
    source.requestId = 42;
    source.contextId = 7;
    Writer writer;
    writer.u32(65);
    writer.string("测试");
    source.payload = writer.take();

    Frame decoded;
    assert(decodeFrame(encodeFrame(source), decoded));
    assert(decoded.type == source.type);
    assert(decoded.requestId == source.requestId);
    assert(decoded.contextId == source.contextId);
    Reader reader(decoded.payload.data(), decoded.payload.size());
    uint32_t key = 0;
    std::string text;
    assert(reader.u32(key));
    assert(reader.string(text));
    assert(key == 65);
    assert(text == "测试");

    auto invalid = encodeFrame(source);
    invalid[0] ^= 0xff;
    assert(!decodeFrame(invalid, decoded));
    invalid = encodeFrame(source);
    invalid[4] = 1;
    assert(!decodeFrame(invalid, decoded));
    KeyReply snapshot;
    snapshot.consumed = true;
    snapshot.preedit = "nihao";
    snapshot.preeditCursor = 5;
    snapshot.revision = 42;
    snapshot.settingsRevision = 7;
    snapshot.detailedLogging = true;
    snapshot.candidateLayout = CandidateLayout::Horizontal;
    snapshot.activeRenderMode = CandidateRenderMode::WebView;
    snapshot.skinRevision = 77;
    snapshot.statusMenuRevision = 99;
    snapshot.inputMethodSubMode = "schema";
    snapshot.inputMethodSubModeLabel = "S";
    snapshot.candidateGeneration = 11;
    snapshot.selected = 0;
    snapshot.candidates.push_back({"\xe4\xbd\xa0\xe5\xa5\xbd", "1", "ni hao"});
    KeyReply reply;
    auto payload = encodeKeyReply(snapshot);
    assert(decodeKeyReply(payload, reply));
    assert(reply.consumed && reply.detailedLogging &&
           reply.candidateLayout == CandidateLayout::Horizontal &&
           reply.activeRenderMode == CandidateRenderMode::WebView &&
           reply.skinRevision == 77 && reply.preedit == "nihao" &&
           reply.preeditCursor == 5);
    assert(reply.revision == 42 && reply.settingsRevision == 7 &&
           reply.candidateGeneration == 11 && reply.statusMenuRevision == 99 &&
           reply.inputMethodSubMode == "schema" &&
           reply.inputMethodSubModeLabel == "S" &&
           reply.candidates.front().text == snapshot.candidates.front().text);
    payload.push_back(0);
    assert(!decodeKeyReply(payload, reply));
    for (size_t length = 0; length + 1 < payload.size(); ++length) {
        KeyReply truncated;
        assert(!decodeKeyReply({payload.begin(), payload.begin() + length},
                               truncated));
    }
    const auto emptyReply = encodeKeyReply(KeyReply{});
    auto invalidLayout = emptyReply;
    invalidLayout[invalidLayout.size() - 10] = 2;
    assert(!decodeKeyReply(invalidLayout, reply));
    auto invalidRenderMode = emptyReply;
    invalidRenderMode[invalidRenderMode.size() - 9] = 2;
    assert(!decodeKeyReply(invalidRenderMode, reply));
    auto invalidLogging = emptyReply;
    // Flags, nine string lengths, preedit cursor and two revisions.
    invalidLogging[2 + 9 * 4 + 4 + 2 * 8] = 2;
    assert(!decodeKeyReply(invalidLogging, reply));
    snapshot.preeditCursor = 6;
    assert(!decodeKeyReply(encodeKeyReply(snapshot), reply));
    snapshot.preeditCursor = 5;
    snapshot.selected = 1;
    assert(!decodeKeyReply(encodeKeyReply(snapshot), reply));
    snapshot.selected = UINT32_MAX;
    snapshot.candidates.resize(kMaxCandidates + 1);
    assert(!decodeKeyReply(encodeKeyReply(snapshot), reply));
    PinyinSettings settings;
    settings.scheme = PinyinScheme::Double;
    settings.profile = ShuangpinProfile::Xiaohe;
    settings.revision = 19;
    PinyinSettings restored;
    assert(decodeSettings(encodeSettings(settings), restored) &&
           restored == settings);
    auto settingsPayload = encodeSettings(settings);
    settingsPayload[0] = 2;
    assert(!decodeSettings(settingsPayload, restored));
    settingsPayload = encodeSettings(settings);
    settingsPayload[1] = 255;
    assert(!decodeSettings(settingsPayload, restored));
    settingsPayload = encodeSettings(settings);
    settingsPayload.pop_back();
    assert(!decodeSettings(settingsPayload, restored));
    settingsPayload = encodeSettings(settings);
    settingsPayload.push_back(0);
    assert(!decodeSettings(settingsPayload, restored));
    settings.revision = 0;
    assert(!decodeSettings(encodeSettings(settings), restored));
    SettingsReply settingsReply;
    settingsReply.error = SettingsError::Conflict;
    settingsReply.pinyinAvailable = settingsReply.shuangpinAvailable = true;
    settingsReply.settings = restored;
    SettingsReply restoredReply;
    assert(
        decodeSettingsReply(encodeSettingsReply(settingsReply), restoredReply));
    assert(restoredReply.error == SettingsError::Conflict &&
           restoredReply.settings == restored &&
           restoredReply.shuangpinAvailable);
    assert(profileConfigValue(ShuangpinProfile::GB) == "GB Standard");
    assert(globalSettingsRequest(MessageType::GetSettings) &&
           !globalSettingsRequest(MessageType::SetMode));
    assert(globalSettingsRequest(MessageType::GetDictionaries));
    DictionariesReply dictionaries;
    dictionaries.available = true;
    dictionaries.directory = "C:/Users/test/pinyin/dictionaries";
    dictionaries.dictionaries = {
        {"poetry.dict", "C:/poetry.dict", DictionaryStatus::Loaded},
        {"broken.dict", "C:/broken.dict", DictionaryStatus::Failed},
        {"pending.dict", "C:/pending.dict", DictionaryStatus::Loading},
        {"disabled.dict", "C:/disabled.dict", DictionaryStatus::Disabled}};
    DictionariesReply restoredDictionaries;
    const auto dictionaryPayload = encodeDictionariesReply(dictionaries);
    assert(decodeDictionariesReply(dictionaryPayload, restoredDictionaries) &&
           restoredDictionaries == dictionaries);
    for (size_t length = 0; length < dictionaryPayload.size(); ++length) {
        const auto saved = restoredDictionaries;
        assert(!decodeDictionariesReply(
            {dictionaryPayload.begin(), dictionaryPayload.begin() + length},
            restoredDictionaries));
        assert(restoredDictionaries == saved);
    }
    auto badDictionary = dictionaryPayload;
    badDictionary.push_back(0);
    assert(!decodeDictionariesReply(badDictionary, restoredDictionaries));
    badDictionary = dictionaryPayload;
    badDictionary[0] = 2;
    assert(!decodeDictionariesReply(badDictionary, restoredDictionaries));
    badDictionary = dictionaryPayload;
    badDictionary.back() = 4;
    assert(!decodeDictionariesReply(badDictionary, restoredDictionaries));
    dictionaries.dictionaries.resize(kMaxDictionaries + 1);
    assert(!decodeDictionariesReply(encodeDictionariesReply(dictionaries),
                                    restoredDictionaries));
    assert(globalSettingsRequest(MessageType::GetPlugins));
    PluginsReply plugins{
        "C:/Users/test/Fcitx5/plugins",
        {{"loaded", "Loaded plugin", "Description", "1.2.3", "library",
          PluginStatus::Loaded},
         {"pending", "On demand", {}, {}, {}, PluginStatus::NotLoaded},
         {"disabled", "Disabled", {}, {}, {}, PluginStatus::Disabled}}};
    PluginsReply restoredPlugins;
    const auto pluginPayload = encodePluginsReply(plugins);
    assert(decodePluginsReply(pluginPayload, restoredPlugins) &&
           restoredPlugins == plugins);
    for (size_t length = 0; length < pluginPayload.size(); ++length) {
        assert(!decodePluginsReply(
            {pluginPayload.begin(), pluginPayload.begin() + length},
            restoredPlugins));
        assert(restoredPlugins == plugins);
    }
    auto badPlugin = pluginPayload;
    badPlugin.back() = 3;
    assert(!decodePluginsReply(badPlugin, restoredPlugins));
    badPlugin = pluginPayload;
    badPlugin.push_back(0);
    assert(!decodePluginsReply(badPlugin, restoredPlugins));
    plugins.plugins.resize(kMaxPlugins + 1);
    assert(!decodePluginsReply(encodePluginsReply(plugins), restoredPlugins));
    InputMethodsReply methods;
    methods.selection = {8, {"keyboard-us", "pinyin", "wbx"}};
    methods.methods = {{"pinyin", "Pinyin", "fcitx-pinyin", "P", "pinyin", true,
                        false, "zh_CN"}};
    InputMethodsReply decodedMethods;
    const auto methodsPayload = encodeInputMethods(methods);
    assert(decodeInputMethods(methodsPayload, decodedMethods));
    assert(decodedMethods.selection == methods.selection &&
           decodedMethods.methods == methods.methods);
    for (size_t n = 0; n < methodsPayload.size(); ++n) {
        assert(!decodeInputMethods(
            {methodsPayload.begin(), methodsPayload.begin() + n},
            decodedMethods));
    }
    assert(!validSelection({1, {"pinyin", "pinyin"}}));
    assert(!validSelection({1, {"../pinyin"}}));
    assert(!validSelection({0, {"pinyin"}}));
    InputMethodSelection selection;
    assert(decodeSelection(encodeSelection({1, {}}), selection) &&
           selection.enabled.empty());
    MethodConfigReply config;
    config.id = "pinyin";
    config.panel = "pinyin";
    config.revision = 9;
    ConfigOption option;
    option.path = "Fuzzy/IN_ING";
    option.label = "in <-> ing";
    option.kind = ConfigKind::Boolean;
    option.value = "True";
    option.defaultValue = "False";
    config.options.push_back(option);
    assert(validConfigValue(option, "False") &&
           !validConfigValue(option, "true"));
    option.kind = ConfigKind::Integer;
    option.minimum = 3;
    option.maximum = 10;
    assert(validConfigValue(option, "7") && !validConfigValue(option, "11") &&
           !validConfigValue(option, "7.5"));
    MethodConfigReply decodedConfig;
    const auto configPayload = encodeMethodConfig(config);
    assert(decodeMethodConfig(configPayload, decodedConfig) &&
           decodedConfig.options.front().path == "Fuzzy/IN_ING");
    for (size_t n = 0; n < configPayload.size(); ++n) {
        assert(!decodeMethodConfig(
            {configPayload.begin(), configPayload.begin() + n}, decodedConfig));
    }
    MethodConfigRequest request{"pinyin", 9, {{"Fuzzy/IN_ING", "True"}}},
        restoredRequest;
    assert(decodeMethodConfigRequest(encodeMethodConfigRequest(request),
                                     restoredRequest));
    assert(restoredRequest.values == request.values);
    request.values.push_back(request.values.front());
    assert(!decodeMethodConfigRequest(encodeMethodConfigRequest(request),
                                      restoredRequest));

    SkinsReply skins;
    skins.userDirectory = "C:/Users/test/AppData/Roaming/Fcitx5/skins";
    skins.webViewRuntimeAvailable = true;
    skins.rendererRunning = true;
    skins.activeSkinId = "win11-fluent";
    skins.loadedSkinId = "win11-fluent";
    skins.skins = {{"macos-default",
                    "macOS Default",
                    "Fcitx5",
                    "Default adaptive skin",
                    SkinSource::Builtin,
                    SkinStatus::Valid,
                    true,
                    {}},
                   {"win11-fluent",
                    "Windows 11 Fluent",
                    "Fcitx5",
                    "Fluent acrylic skin",
                    SkinSource::User,
                    SkinStatus::Active,
                    true,
                    {}},
                   {"broken",
                    "broken",
                    {},
                    {},
                    SkinSource::User,
                    SkinStatus::Invalid,
                    false,
                    "missing config"}};
    SkinsReply restoredSkins;
    const auto skinsPayload = encodeSkinsReply(skins);
    assert(decodeSkinsReply(skinsPayload, restoredSkins) &&
           restoredSkins == skins);
    for (size_t n = 0; n < skinsPayload.size(); ++n) {
        assert(!decodeSkinsReply(
            {skinsPayload.begin(), skinsPayload.begin() + n}, restoredSkins));
    }

    RenderChannelRequest channelReq{144, 1920, 1080}, restoredChannelReq;
    assert(decodeRenderChannelRequest(encodeRenderChannelRequest(channelReq),
                                      restoredChannelReq) &&
           restoredChannelReq == channelReq);
    assert(!decodeRenderChannelRequest(
        encodeRenderChannelRequest({0, 100, 100}), restoredChannelReq));

    RenderChannelReply channelReply{true, 0x1234, 0x5678, 12583424, 3},
        restoredChannelReply;
    assert(decodeRenderChannelReply(encodeRenderChannelReply(channelReply),
                                    restoredChannelReply) &&
           restoredChannelReply == channelReply);
    assert(!decodeRenderChannelReply(
        encodeRenderChannelReply({true, 0, 0x5678, 1024, 1}),
        restoredChannelReply));

    RendererUpdateCandidatesMsg renderUpdate;
    renderUpdate.clientId = 5;
    renderUpdate.contextId = 9;
    renderUpdate.revision = 44;
    renderUpdate.candidateGeneration = 12;
    renderUpdate.skinRevision = 3;
    renderUpdate.dpi = 144;
    renderUpdate.layout = CandidateLayout::Horizontal;
    renderUpdate.hasNext = true;
    renderUpdate.selected = 0;
    renderUpdate.candidates = {{"你好", "1", "ni hao"}};
    RendererUpdateCandidatesMsg restoredRenderUpdate;
    assert(decodeRendererUpdateCandidates(
               encodeRendererUpdateCandidates(renderUpdate),
               restoredRenderUpdate) &&
           restoredRenderUpdate == renderUpdate);

    RendererHoverCandidateMsg renderHover{
        5, 9, 12, CandidateHoverTarget::Candidate, 2, 77};
    RendererHoverCandidateMsg restoredRenderHover;
    assert(
        decodeRendererHoverCandidate(encodeRendererHoverCandidate(renderHover),
                                     restoredRenderHover) &&
        restoredRenderHover == renderHover);
    RendererHoverCandidateMsg pageHover{
        5, 9, 12, CandidateHoverTarget::NextPage, 0, 78};
    assert(decodeRendererHoverCandidate(encodeRendererHoverCandidate(pageHover),
                                        restoredRenderHover) &&
           restoredRenderHover == pageHover);
    RendererHoverCandidateMsg invalidHover = renderHover;
    invalidHover.index = kMaxCandidates;
    assert(!decodeRendererHoverCandidate(
        encodeRendererHoverCandidate(invalidHover), restoredRenderHover));
    invalidHover = renderHover;
    invalidHover.target = static_cast<CandidateHoverTarget>(9);
    assert(!decodeRendererHoverCandidate(
        encodeRendererHoverCandidate(invalidHover), restoredRenderHover));
    return 0;
}
