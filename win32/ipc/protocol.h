#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fcitx::win32::ipc {

constexpr uint32_t kMagic = 0x46574358;
// Bumped from 20: adds GetAddonConfig/SetAddonConfig/AddonConfigReply for
// shared module configuration (chttrans) and extends GlobalSettings.shortcuts
// with slot 6 for toggling Simplified/Traditional Chinese.
constexpr uint16_t kVersion = 21;
constexpr uint32_t kMaxPayloadSize = 1024 * 1024;
constexpr size_t kHeaderSize = 28;

enum class MessageType : uint16_t {
    Hello = 1,
    HelloReply = 2,
    CreateContext = 3,
    CreateContextReply = 4,
    FocusIn = 5,
    FocusOut = 6,
    DestroyContext = 7,
    KeyDown = 8,
    KeyUp = 9,
    KeyReply = 10,
    Error = 11,
    Ack = 12,
    Reset = 13,
    PollState = 14,
    SetMode = 15,
    OpenSettings = 16,
    GetSettings = 17,
    SetSettings = 18,
    SettingsReply = 19,
    GetDictionaries = 20,
    DictionariesReply = 21,
    GetInputMethods = 22,
    SetInputMethods = 23,
    InputMethodsReply = 24,
    GetMethodConfig = 25,
    SetMethodConfig = 26,
    MethodConfigReply = 27,
    CycleInputMethod = 28,
    SelectInputMethod = 29,
    GetGlobalSettings = 30,
    SetGlobalSettings = 31,
    GlobalSettingsReply = 32,
    OpenUserDataFolder = 33,
    RestartServices = 34,
    StopServices = 35,
    ServiceReply = 36,
    AuthenticateServer = 37,
    ServerIdentityReply = 38,
    CandidateAction = 39,
    GetPlugins = 40,
    PluginsReply = 41,
    GetStatusMenu = 42,
    StatusMenuReply = 43,
    ActivateStatusMenu = 44,
    StatusMenuActionReply = 45,
    GetSkins = 46,
    SkinsReply = 47,
    AttachRenderChannel = 48,
    RenderChannelReply = 49,
    HoverCandidate = 50,
    GetAddonConfig = 51,
    SetAddonConfig = 52,
    AddonConfigReply = 53,
};

enum class CandidateAction : uint8_t {
    Select = 0,
    Finalize = 1,
    Abort = 2,
    PagePrev = 3,
    PageNext = 4,
};
enum class CandidateHoverTarget : uint8_t {
    None = 0,
    Candidate = 1,
    PrevPage = 2,
    NextPage = 3,
};
enum class CandidateLayout : uint8_t { Vertical, Horizontal };
enum class CandidateRenderMode : uint8_t { DirectWrite = 0, WebView = 1 };

constexpr bool validCandidateHoverTarget(CandidateHoverTarget target) {
    return target <= CandidateHoverTarget::NextPage;
}

constexpr bool validCandidateLayout(CandidateLayout layout) {
    return layout <= CandidateLayout::Horizontal;
}

constexpr bool validCandidateRenderMode(CandidateRenderMode mode) {
    return mode <= CandidateRenderMode::WebView;
}

constexpr std::string_view kDefaultSkinId = "win11-fluent";
constexpr size_t kMaxSkinIdLength = 128;

constexpr bool validSkinId(std::string_view id) {
    if (id.empty() || id.size() > kMaxSkinIdLength || id == "." || id == "..")
        return false;
    if (id.find("..") != std::string_view::npos)
        return false;
    for (unsigned char ch : id) {
        if (ch < 0x20 || ch == 0x7f || ch == '/' || ch == '\\' || ch == ':' ||
            ch == '*' || ch == '?' || ch == '"' || ch == '<' || ch == '>' ||
            ch == '|')
            return false;
    }
    return true;
}

enum class PinyinScheme : uint8_t { Full = 0, Double = 1 };
enum class ShuangpinProfile : uint8_t {
    Ziranma = 0,
    MS,
    Ziguang,
    ABC,
    Zhongwenzhixing,
    PinyinJiajia,
    Xiaohe,
    GB,
    Custom,
};
enum class SettingsError : uint8_t {
    None = 0,
    Invalid,
    Unavailable,
    Conflict,
    SaveFailed,
    ApplyFailed,
    LaunchFailed,
    LastInputMethod,
    Busy,
};

enum class UiLanguage : uint8_t {
    System = 0,
    SimplifiedChinese = 1,
    TraditionalChinese = 2,
    English = 3,
    Japanese = 4,
    Korean = 5,
};

constexpr size_t kShortcutToggleChttrans = 6;
using Shortcuts = std::array<std::string, 7>;

inline Shortcuts defaultShortcuts() {
    return {"Control+space", "Control+Alt+1", "Control+Alt+2",
            "Control+Alt+3", "Control+Alt+4", "Control+Alt+5",
            "Control+Shift+F"};
}

struct GlobalSettings {
    UiLanguage language = UiLanguage::System;
    uint64_t revision = 1;
    bool detailedLogging = false;
    Shortcuts shortcuts = defaultShortcuts();
    CandidateLayout candidateLayout = CandidateLayout::Vertical;
    CandidateRenderMode candidateRenderMode = CandidateRenderMode::WebView;
    std::string activeSkin = std::string(kDefaultSkinId);
    bool operator==(const GlobalSettings &) const = default;
};

struct GlobalSettingsReply {
    SettingsError error = SettingsError::None;
    GlobalSettings settings;
    UiLanguage resolvedLanguage = UiLanguage::English;
    UiLanguage coreActiveLanguage = UiLanguage::English;
};

constexpr bool validLanguage(UiLanguage language, bool allowSystem = true) {
    return language <= UiLanguage::Korean &&
           (allowSystem || language != UiLanguage::System);
}

struct PinyinSettings {
    PinyinScheme scheme = PinyinScheme::Full;
    ShuangpinProfile profile = ShuangpinProfile::Ziranma;
    uint64_t revision = 1;
    bool operator==(const PinyinSettings &) const = default;
};

struct SettingsReply {
    SettingsError error = SettingsError::None;
    PinyinSettings settings;
    bool pinyinAvailable = false;
    bool shuangpinAvailable = false;
};

constexpr bool validSettings(const PinyinSettings &settings) {
    return settings.scheme <= PinyinScheme::Double &&
           settings.profile <= ShuangpinProfile::Custom && settings.revision;
}

constexpr std::string_view profileConfigValue(ShuangpinProfile profile) {
    constexpr std::string_view values[] = {
        "Ziranma",      "MS",     "Ziguang",     "ABC",   "Zhongwenzhixing",
        "PinyinJiajia", "Xiaohe", "GB Standard", "Custom"};
    const auto index = static_cast<unsigned>(profile);
    return index < sizeof(values) / sizeof(values[0]) ? values[index] : "";
}

constexpr bool globalSettingsRequest(MessageType type) {
    return type == MessageType::OpenSettings ||
           type == MessageType::GetSettings ||
           type == MessageType::SetSettings ||
           type == MessageType::GetDictionaries ||
           type == MessageType::GetPlugins || type == MessageType::GetSkins ||
           type == MessageType::GetInputMethods ||
           type == MessageType::SetInputMethods ||
           type == MessageType::GetMethodConfig ||
           type == MessageType::SetMethodConfig ||
           type == MessageType::GetAddonConfig ||
           type == MessageType::SetAddonConfig ||
           type == MessageType::GetGlobalSettings ||
           type == MessageType::SetGlobalSettings ||
           type == MessageType::OpenUserDataFolder ||
           type == MessageType::RestartServices ||
           type == MessageType::StopServices;
}

constexpr bool hostCommand(MessageType type) {
    return type == MessageType::OpenUserDataFolder ||
           type == MessageType::RestartServices ||
           type == MessageType::StopServices;
}

constexpr uint32_t kMaxDictionaries = 4096;
enum class DictionaryStatus : uint8_t { Loading, Loaded, Failed, Disabled };

struct DictionaryInfo {
    std::string name;
    std::string path;
    DictionaryStatus status = DictionaryStatus::Loading;
    bool operator==(const DictionaryInfo &) const = default;
};

struct DictionariesReply {
    bool available = false;
    std::string directory;
    std::string error;
    std::vector<DictionaryInfo> dictionaries;
    bool operator==(const DictionariesReply &) const = default;
};

constexpr uint32_t kMaxPlugins = 4096;
enum class PluginStatus : uint8_t { Loaded, NotLoaded, Disabled };

struct PluginInfo {
    std::string id;
    std::string name;
    std::string comment;
    std::string version;
    std::string library;
    PluginStatus status = PluginStatus::NotLoaded;
    bool operator==(const PluginInfo &) const = default;
};

struct PluginsReply {
    std::string directory;
    std::vector<PluginInfo> plugins;
    bool operator==(const PluginsReply &) const = default;
};

constexpr uint32_t kMaxSkins = 4096;
enum class SkinSource : uint8_t { Builtin = 0, User = 1 };
enum class SkinStatus : uint8_t { Valid = 0, Active = 1, Invalid = 2 };

struct SkinInfo {
    std::string id;
    std::string name;
    std::string author;
    std::string description;
    SkinSource source = SkinSource::User;
    SkinStatus status = SkinStatus::Valid;
    bool supportsLightDark = false;
    std::string error;
    bool operator==(const SkinInfo &) const = default;
};

struct SkinsReply {
    std::string userDirectory;
    bool webViewRuntimeAvailable = false;
    bool rendererRunning = false;
    std::string activeSkinId;
    std::string loadedSkinId;
    std::string rendererError;
    std::vector<SkinInfo> skins;
    bool operator==(const SkinsReply &) const = default;
};

struct RenderChannelRequest {
    uint32_t dpi = 96;
    uint32_t maxWidthPx = 1600;
    uint32_t maxHeightPx = 1000;
    bool operator==(const RenderChannelRequest &) const = default;
};

struct RenderChannelReply {
    bool available = false;
    uint64_t sectionHandle = 0;
    uint64_t eventHandle = 0;
    uint32_t totalBytes = 0;
    uint64_t skinRevision = 0;
    bool operator==(const RenderChannelReply &) const = default;
};

constexpr uint32_t kMaxCandidates = 32;

struct Candidate {
    std::string text;
    std::string label;
    std::string comment;
    bool operator==(const Candidate &) const = default;
};

struct KeyReply {
    bool consumed = false;
    bool enabled = true;
    std::string inputMethod;
    std::string inputMethodName;
    std::string inputMethodSubMode;
    std::string inputMethodSubModeLabel;
    std::string iconLabel;
    std::string inputMethodIcon;
    std::string inputMethodPanel;
    std::string commit;
    std::string preedit;
    uint32_t preeditCursor = 0;
    uint64_t revision = 0;
    uint64_t settingsRevision = 0;
    bool detailedLogging = false;
    uint64_t statusMenuRevision = 0;
    uint64_t candidateGeneration = 0;
    uint32_t selected = UINT32_MAX;
    bool hasPrev = false;
    bool hasNext = false;
    std::vector<Candidate> candidates;
    CandidateLayout candidateLayout = CandidateLayout::Vertical;
    CandidateRenderMode activeRenderMode = CandidateRenderMode::DirectWrite;
    uint64_t skinRevision = 0;
};

struct Frame {
    MessageType type = MessageType::Error;
    uint64_t requestId = 0;
    uint64_t contextId = 0;
    std::vector<uint8_t> payload;
};

class Writer {
  public:
    void u8(uint8_t value) { data_.push_back(value); }

    void u16(uint16_t value) {
        data_.push_back(static_cast<uint8_t>(value));
        data_.push_back(static_cast<uint8_t>(value >> 8));
    }

    void u32(uint32_t value) {
        for (int i = 0; i < 4; i++) {
            data_.push_back(static_cast<uint8_t>(value >> (i * 8)));
        }
    }

    void u64(uint64_t value) {
        for (int i = 0; i < 8; i++) {
            data_.push_back(static_cast<uint8_t>(value >> (i * 8)));
        }
    }

    void bytes(const void *data, size_t size) {
        if (size == 0) {
            return;
        }
        const auto *begin = static_cast<const uint8_t *>(data);
        data_.insert(data_.end(), begin, begin + size);
    }

    void string(std::string_view value) {
        u32(static_cast<uint32_t>(value.size()));
        bytes(value.data(), value.size());
    }

    std::vector<uint8_t> take() { return std::move(data_); }

  private:
    std::vector<uint8_t> data_;
};

class Reader {
  public:
    Reader(const uint8_t *data, size_t size) : data_(data), size_(size) {}

    bool u8(uint8_t &value) {
        if (remaining() < 1) {
            return false;
        }
        value = data_[offset_++];
        return true;
    }

    bool u16(uint16_t &value) {
        if (remaining() < 2) {
            return false;
        }
        value = static_cast<uint16_t>(data_[offset_]) |
                (static_cast<uint16_t>(data_[offset_ + 1]) << 8);
        offset_ += 2;
        return true;
    }

    bool u32(uint32_t &value) {
        if (remaining() < 4) {
            return false;
        }
        value = 0;
        for (int i = 0; i < 4; i++) {
            value |= static_cast<uint32_t>(data_[offset_++]) << (i * 8);
        }
        return true;
    }

    bool u64(uint64_t &value) {
        if (remaining() < 8) {
            return false;
        }
        value = 0;
        for (int i = 0; i < 8; i++) {
            value |= static_cast<uint64_t>(data_[offset_++]) << (i * 8);
        }
        return true;
    }

    bool string(std::string &value, size_t maximum = kMaxPayloadSize) {
        uint32_t size = 0;
        if (!u32(size) || size > maximum || size > remaining()) {
            return false;
        }
        value.assign(reinterpret_cast<const char *>(data_ + offset_), size);
        offset_ += size;
        return true;
    }

    size_t remaining() const { return size_ - offset_; }

  private:
    const uint8_t *data_;
    size_t size_;
    size_t offset_ = 0;
};

// Codes carried by MessageType::Error frames. Only codes with real producers
// are defined; structured business replies keep using SettingsError /
// StatusMenuError in their own reply types.
enum class IpcErrorCode : uint16_t {
    None = 0,
    InvalidRequest,
    ContextNotFound,
    ContextNotFocused,
    StaleCandidate,
    InvalidCandidate,
    InternalError,
    AccessDenied,
    UnsupportedMessage,
};

constexpr IpcErrorCode kLastIpcErrorCode = IpcErrorCode::UnsupportedMessage;
constexpr bool validIpcErrorCode(IpcErrorCode code) {
    const auto value = static_cast<uint16_t>(code);
    return value != static_cast<uint16_t>(IpcErrorCode::None) &&
           value <= static_cast<uint16_t>(kLastIpcErrorCode);
}

struct ErrorReply {
    IpcErrorCode code = IpcErrorCode::None;
    std::string message;
};

constexpr size_t kMaxErrorMessageLength = 4096;

// Encode and decode enforce the same contract: a non-None, known error code
// and a message within kMaxErrorMessageLength. Empty messages are allowed.
// Failure is explicit so callers never emit a payload the decoder rejects.
inline std::optional<std::vector<uint8_t>>
encodeErrorReply(const ErrorReply &reply) {
    if (!validIpcErrorCode(reply.code) ||
        reply.message.size() > kMaxErrorMessageLength) {
        return std::nullopt;
    }
    Writer writer;
    writer.u16(static_cast<uint16_t>(reply.code));
    writer.string(reply.message);
    return writer.take();
}

inline bool decodeErrorReply(const std::vector<uint8_t> &payload,
                             ErrorReply &reply) {
    Reader reader(payload.data(), payload.size());
    uint16_t rawCode = 0;
    ErrorReply result;
    if (!reader.u16(rawCode) ||
        !reader.string(result.message, kMaxErrorMessageLength) ||
        reader.remaining()) {
        return false;
    }
    result.code = static_cast<IpcErrorCode>(rawCode);
    if (!validIpcErrorCode(result.code)) {
        return false;
    }
    reply = std::move(result);
    return true;
}

// Returns std::nullopt only for an invalid code or an oversized message; all
// in-tree callers use short literals and valid codes, so creation cannot fail.
inline std::optional<Frame> makeErrorResponse(const Frame &request,
                                              IpcErrorCode code,
                                              std::string_view message) {
    auto payload = encodeErrorReply({code, std::string(message)});
    if (!payload) {
        return std::nullopt;
    }
    Frame response;
    response.type = MessageType::Error;
    response.requestId = request.requestId;
    response.contextId = request.contextId;
    response.payload = std::move(*payload);
    return response;
}

// Call-site helper for server error replies: guarantees a well-formed,
// decodable ErrorReply frame even if a caller passes an invalid code or
// oversized message, without aborting the host process.
inline Frame requireErrorResponse(const Frame &request, IpcErrorCode code,
                                  std::string_view message) {
    if (auto response = makeErrorResponse(request, code, message)) {
        return std::move(*response);
    }
    const auto fallbackCode =
        validIpcErrorCode(code) ? code : IpcErrorCode::InternalError;
    Frame response;
    response.type = MessageType::Error;
    response.requestId = request.requestId;
    response.contextId = request.contextId;
    Writer writer;
    writer.u16(static_cast<uint16_t>(fallbackCode));
    writer.string("");
    response.payload = writer.take();
    return response;
}

inline std::vector<uint8_t> encodeSettings(const PinyinSettings &settings) {
    Writer writer;
    writer.u8(static_cast<uint8_t>(settings.scheme));
    writer.u8(static_cast<uint8_t>(settings.profile));
    writer.u64(settings.revision);
    return writer.take();
}

inline std::vector<uint8_t>
encodeGlobalSettings(const GlobalSettings &settings) {
    Writer writer;
    writer.u8(static_cast<uint8_t>(settings.language));
    writer.u64(settings.revision);
    writer.u8(settings.detailedLogging);
    for (const auto &keys : settings.shortcuts)
        writer.string(keys);
    writer.u8(static_cast<uint8_t>(settings.candidateLayout));
    writer.u8(static_cast<uint8_t>(settings.candidateRenderMode));
    writer.string(settings.activeSkin);
    return writer.take();
}

inline bool readGlobalSettings(Reader &reader, GlobalSettings &settings) {
    GlobalSettings result;
    uint8_t language = 0;
    uint8_t detailedLogging = 0;
    if (!reader.u8(language) || !reader.u64(result.revision) ||
        !reader.u8(detailedLogging) || detailedLogging > 1 ||
        !result.revision) {
        return false;
    }
    result.language = static_cast<UiLanguage>(language);
    if (!validLanguage(result.language)) {
        return false;
    }
    result.detailedLogging = detailedLogging;
    for (auto &keys : result.shortcuts)
        if (!reader.string(keys, 512))
            return false;
    uint8_t candidateLayout = 0;
    uint8_t candidateRenderMode = 0;
    if (!reader.u8(candidateLayout) || !reader.u8(candidateRenderMode) ||
        !reader.string(result.activeSkin, kMaxSkinIdLength))
        return false;
    result.candidateLayout = static_cast<CandidateLayout>(candidateLayout);
    result.candidateRenderMode =
        static_cast<CandidateRenderMode>(candidateRenderMode);
    if (!validCandidateLayout(result.candidateLayout) ||
        !validCandidateRenderMode(result.candidateRenderMode) ||
        !validSkinId(result.activeSkin))
        return false;
    settings = std::move(result);
    return true;
}

inline bool decodeGlobalSettings(const std::vector<uint8_t> &payload,
                                 GlobalSettings &settings) {
    Reader reader(payload.data(), payload.size());
    GlobalSettings result;
    if (!readGlobalSettings(reader, result) || reader.remaining())
        return false;
    settings = std::move(result);
    return true;
}

inline std::vector<uint8_t>
encodeGlobalSettingsReply(const GlobalSettingsReply &reply) {
    Writer writer;
    writer.u8(static_cast<uint8_t>(reply.error));
    const auto settings = encodeGlobalSettings(reply.settings);
    writer.bytes(settings.data(), settings.size());
    writer.u8(static_cast<uint8_t>(reply.resolvedLanguage));
    writer.u8(static_cast<uint8_t>(reply.coreActiveLanguage));
    return writer.take();
}

inline bool decodeGlobalSettingsReply(const std::vector<uint8_t> &payload,
                                      GlobalSettingsReply &reply) {
    Reader reader(payload.data(), payload.size());
    GlobalSettingsReply result;
    uint8_t error = 0, resolved = 0, active = 0;
    if (!reader.u8(error) ||
        error > static_cast<uint8_t>(SettingsError::Busy) ||
        !readGlobalSettings(reader, result.settings) || !reader.u8(resolved) ||
        !reader.u8(active) || reader.remaining())
        return false;
    result.error = static_cast<SettingsError>(error);
    result.resolvedLanguage = static_cast<UiLanguage>(resolved);
    result.coreActiveLanguage = static_cast<UiLanguage>(active);
    if (!validLanguage(result.resolvedLanguage, false) ||
        !validLanguage(result.coreActiveLanguage, false))
        return false;
    reply = result;
    return true;
}

inline bool readSettings(Reader &reader, PinyinSettings &settings) {
    uint8_t scheme = 0, profile = 0;
    if (!reader.u8(scheme) || !reader.u8(profile) ||
        !reader.u64(settings.revision)) {
        return false;
    }
    settings.scheme = static_cast<PinyinScheme>(scheme);
    settings.profile = static_cast<ShuangpinProfile>(profile);
    return validSettings(settings);
}

inline bool decodeSettings(const std::vector<uint8_t> &payload,
                           PinyinSettings &settings) {
    Reader reader(payload.data(), payload.size());
    PinyinSettings result;
    if (!readSettings(reader, result) || reader.remaining()) {
        return false;
    }
    settings = result;
    return true;
}

inline std::vector<uint8_t> encodeSettingsReply(const SettingsReply &reply) {
    Writer writer;
    writer.u8(static_cast<uint8_t>(reply.error));
    writer.u8(reply.pinyinAvailable);
    writer.u8(reply.shuangpinAvailable);
    const auto settings = encodeSettings(reply.settings);
    writer.bytes(settings.data(), settings.size());
    return writer.take();
}

inline bool decodeSettingsReply(const std::vector<uint8_t> &payload,
                                SettingsReply &reply) {
    Reader reader(payload.data(), payload.size());
    SettingsReply result;
    uint8_t error = 0, pinyin = 0, shuangpin = 0;
    if (!reader.u8(error) ||
        error > static_cast<uint8_t>(SettingsError::Busy) ||
        !reader.u8(pinyin) || pinyin > 1 || !reader.u8(shuangpin) ||
        shuangpin > 1 || !readSettings(reader, result.settings) ||
        reader.remaining()) {
        return false;
    }
    result.error = static_cast<SettingsError>(error);
    result.pinyinAvailable = pinyin;
    result.shuangpinAvailable = shuangpin;
    reply = result;
    return true;
}

inline std::vector<uint8_t>
encodeDictionariesReply(const DictionariesReply &reply) {
    Writer writer;
    writer.u8(reply.available);
    writer.string(reply.directory);
    writer.string(reply.error);
    writer.u32(static_cast<uint32_t>(reply.dictionaries.size()));
    for (const auto &dictionary : reply.dictionaries) {
        writer.string(dictionary.name);
        writer.string(dictionary.path);
        writer.u8(static_cast<uint8_t>(dictionary.status));
    }
    return writer.take();
}

inline bool decodeDictionariesReply(const std::vector<uint8_t> &payload,
                                    DictionariesReply &reply) {
    Reader reader(payload.data(), payload.size());
    DictionariesReply result;
    uint8_t available = 0;
    uint32_t count = 0;
    if (!reader.u8(available) || available > 1 ||
        !reader.string(result.directory) || !reader.string(result.error) ||
        !reader.u32(count) || count > kMaxDictionaries ||
        count > reader.remaining() / 9) {
        return false;
    }
    result.available = available;
    for (uint32_t i = 0; i < count; ++i) {
        DictionaryInfo dictionary;
        uint8_t status = 0;
        if (!reader.string(dictionary.name) ||
            !reader.string(dictionary.path) || !reader.u8(status) ||
            status > static_cast<uint8_t>(DictionaryStatus::Disabled)) {
            return false;
        }
        dictionary.status = static_cast<DictionaryStatus>(status);
        result.dictionaries.push_back(std::move(dictionary));
    }
    if (reader.remaining()) {
        return false;
    }
    reply = std::move(result);
    return true;
}

inline std::vector<uint8_t> encodePluginsReply(const PluginsReply &reply) {
    Writer writer;
    writer.string(reply.directory);
    writer.u32(static_cast<uint32_t>(reply.plugins.size()));
    for (const auto &plugin : reply.plugins) {
        writer.string(plugin.id);
        writer.string(plugin.name);
        writer.string(plugin.comment);
        writer.string(plugin.version);
        writer.string(plugin.library);
        writer.u8(static_cast<uint8_t>(plugin.status));
    }
    return writer.take();
}

inline bool decodePluginsReply(const std::vector<uint8_t> &payload,
                               PluginsReply &reply) {
    Reader reader(payload.data(), payload.size());
    PluginsReply result;
    uint32_t count = 0;
    if (!reader.string(result.directory) || !reader.u32(count) ||
        count > kMaxPlugins || count > reader.remaining() / 21) {
        return false;
    }
    for (uint32_t i = 0; i < count; ++i) {
        PluginInfo plugin;
        uint8_t status = 0;
        if (!reader.string(plugin.id) || !reader.string(plugin.name) ||
            !reader.string(plugin.comment) || !reader.string(plugin.version) ||
            !reader.string(plugin.library) || !reader.u8(status) ||
            status > static_cast<uint8_t>(PluginStatus::Disabled)) {
            return false;
        }
        plugin.status = static_cast<PluginStatus>(status);
        result.plugins.push_back(std::move(plugin));
    }
    if (reader.remaining()) {
        return false;
    }
    reply = std::move(result);
    return true;
}

inline std::vector<uint8_t> encodeSkinsReply(const SkinsReply &reply) {
    Writer writer;
    writer.string(reply.userDirectory);
    writer.u8(reply.webViewRuntimeAvailable);
    writer.u8(reply.rendererRunning);
    writer.string(reply.activeSkinId);
    writer.string(reply.loadedSkinId);
    writer.string(reply.rendererError);
    writer.u32(static_cast<uint32_t>(reply.skins.size()));
    for (const auto &skin : reply.skins) {
        writer.string(skin.id);
        writer.string(skin.name);
        writer.string(skin.author);
        writer.string(skin.description);
        writer.u8(static_cast<uint8_t>(skin.source));
        writer.u8(static_cast<uint8_t>(skin.status));
        writer.u8(skin.supportsLightDark);
        writer.string(skin.error);
    }
    return writer.take();
}

inline bool decodeSkinsReply(const std::vector<uint8_t> &payload,
                             SkinsReply &reply) {
    Reader reader(payload.data(), payload.size());
    SkinsReply result;
    uint8_t runtime = 0, running = 0;
    uint32_t count = 0;
    if (!reader.string(result.userDirectory) || !reader.u8(runtime) ||
        runtime > 1 || !reader.u8(running) || running > 1 ||
        !reader.string(result.activeSkinId, kMaxSkinIdLength) ||
        !reader.string(result.loadedSkinId, kMaxSkinIdLength) ||
        !reader.string(result.rendererError, 1024) || !reader.u32(count) ||
        count > kMaxSkins || count > reader.remaining() / 23) {
        return false;
    }
    result.webViewRuntimeAvailable = runtime;
    result.rendererRunning = running;
    for (uint32_t i = 0; i < count; ++i) {
        SkinInfo skin;
        uint8_t source = 0, status = 0, dual = 0;
        if (!reader.string(skin.id, kMaxSkinIdLength) ||
            !validSkinId(skin.id) || !reader.string(skin.name, 512) ||
            !reader.string(skin.author, 512) ||
            !reader.string(skin.description, 2048) || !reader.u8(source) ||
            source > static_cast<uint8_t>(SkinSource::User) ||
            !reader.u8(status) ||
            status > static_cast<uint8_t>(SkinStatus::Invalid) ||
            !reader.u8(dual) || dual > 1 || !reader.string(skin.error, 1024)) {
            return false;
        }
        skin.source = static_cast<SkinSource>(source);
        skin.status = static_cast<SkinStatus>(status);
        skin.supportsLightDark = dual;
        result.skins.push_back(std::move(skin));
    }
    if (reader.remaining())
        return false;
    reply = std::move(result);
    return true;
}

inline std::vector<uint8_t>
encodeRenderChannelRequest(const RenderChannelRequest &request) {
    Writer writer;
    writer.u32(request.dpi);
    writer.u32(request.maxWidthPx);
    writer.u32(request.maxHeightPx);
    return writer.take();
}

inline bool decodeRenderChannelRequest(const std::vector<uint8_t> &payload,
                                       RenderChannelRequest &request) {
    Reader reader(payload.data(), payload.size());
    RenderChannelRequest result;
    if (!reader.u32(result.dpi) || !reader.u32(result.maxWidthPx) ||
        !reader.u32(result.maxHeightPx) || reader.remaining() ||
        result.dpi < 48 || result.dpi > 960 || result.maxWidthPx == 0 ||
        result.maxWidthPx > 16384 || result.maxHeightPx == 0 ||
        result.maxHeightPx > 16384) {
        return false;
    }
    request = result;
    return true;
}

inline std::vector<uint8_t>
encodeRenderChannelReply(const RenderChannelReply &reply) {
    Writer writer;
    writer.u8(reply.available);
    writer.u64(reply.sectionHandle);
    writer.u64(reply.eventHandle);
    writer.u32(reply.totalBytes);
    writer.u64(reply.skinRevision);
    return writer.take();
}

inline bool decodeRenderChannelReply(const std::vector<uint8_t> &payload,
                                     RenderChannelReply &reply) {
    Reader reader(payload.data(), payload.size());
    RenderChannelReply result;
    uint8_t available = 0;
    if (!reader.u8(available) || available > 1 ||
        !reader.u64(result.sectionHandle) || !reader.u64(result.eventHandle) ||
        !reader.u32(result.totalBytes) || !reader.u64(result.skinRevision) ||
        reader.remaining()) {
        return false;
    }
    result.available = available;
    if (result.available &&
        (!result.sectionHandle || !result.eventHandle || !result.totalBytes))
        return false;
    reply = result;
    return true;
}

inline std::vector<uint8_t> encodeKeyReply(const KeyReply &reply) {
    Writer writer;
    writer.u8(reply.consumed);
    writer.u8(reply.enabled);
    writer.string(reply.inputMethod);
    writer.string(reply.inputMethodName);
    writer.string(reply.inputMethodSubMode);
    writer.string(reply.inputMethodSubModeLabel);
    writer.string(reply.iconLabel);
    writer.string(reply.inputMethodIcon);
    writer.string(reply.inputMethodPanel);
    writer.string(reply.commit);
    writer.string(reply.preedit);
    writer.u32(reply.preeditCursor);
    writer.u64(reply.revision);
    writer.u64(reply.settingsRevision);
    writer.u8(reply.detailedLogging);
    writer.u64(reply.statusMenuRevision);
    writer.u64(reply.candidateGeneration);
    writer.u32(reply.selected);
    writer.u8(reply.hasPrev);
    writer.u8(reply.hasNext);
    writer.u32(static_cast<uint32_t>(reply.candidates.size()));
    for (const auto &candidate : reply.candidates) {
        writer.string(candidate.text);
        writer.string(candidate.label);
        writer.string(candidate.comment);
    }
    writer.u8(static_cast<uint8_t>(reply.candidateLayout));
    writer.u8(static_cast<uint8_t>(reply.activeRenderMode));
    writer.u64(reply.skinRevision);
    return writer.take();
}

inline bool decodeKeyReply(const std::vector<uint8_t> &payload,
                           KeyReply &reply) {
    Reader reader(payload.data(), payload.size());
    KeyReply result;
    uint8_t consumed = 0, enabled = 0, hasPrev = 0, hasNext = 0;
    uint32_t count = 0;
    uint8_t detailedLogging = 0;
    if (!reader.u8(consumed) || consumed > 1 || !reader.u8(enabled) ||
        enabled > 1 || !reader.string(result.inputMethod) ||
        !reader.string(result.inputMethodName) ||
        !reader.string(result.inputMethodSubMode) ||
        !reader.string(result.inputMethodSubModeLabel) ||
        !reader.string(result.iconLabel) ||
        !reader.string(result.inputMethodIcon) ||
        !reader.string(result.inputMethodPanel) ||
        !reader.string(result.commit) || !reader.string(result.preedit) ||
        !reader.u32(result.preeditCursor) ||
        result.preeditCursor > result.preedit.size() ||
        !reader.u64(result.revision) || !reader.u64(result.settingsRevision) ||
        !reader.u8(detailedLogging) || detailedLogging > 1 ||
        !reader.u64(result.statusMenuRevision) ||
        !reader.u64(result.candidateGeneration) ||
        !reader.u32(result.selected) || !reader.u8(hasPrev) || hasPrev > 1 ||
        !reader.u8(hasNext) || hasNext > 1 || !reader.u32(count) ||
        count > kMaxCandidates ||
        (result.selected != UINT32_MAX && result.selected >= count)) {
        return false;
    }
    result.consumed = consumed;
    result.enabled = enabled;
    result.hasPrev = hasPrev;
    result.hasNext = hasNext;
    result.detailedLogging = detailedLogging;
    result.candidates.resize(count);
    for (auto &candidate : result.candidates) {
        if (!reader.string(candidate.text) || !reader.string(candidate.label) ||
            !reader.string(candidate.comment)) {
            return false;
        }
    }
    uint8_t candidateLayout = 0;
    uint8_t activeRenderMode = 0;
    if (!reader.u8(candidateLayout) || !reader.u8(activeRenderMode) ||
        !reader.u64(result.skinRevision) || reader.remaining()) {
        return false;
    }
    result.candidateLayout = static_cast<CandidateLayout>(candidateLayout);
    result.activeRenderMode =
        static_cast<CandidateRenderMode>(activeRenderMode);
    if (!validCandidateLayout(result.candidateLayout) ||
        !validCandidateRenderMode(result.activeRenderMode))
        return false;
    reply = std::move(result);
    return true;
}

inline std::vector<uint8_t> encodeFrame(const Frame &frame) {
    Writer writer;
    writer.u32(kMagic);
    writer.u16(kVersion);
    writer.u16(static_cast<uint16_t>(frame.type));
    writer.u32(static_cast<uint32_t>(frame.payload.size()));
    writer.u64(frame.requestId);
    writer.u64(frame.contextId);
    writer.bytes(frame.payload.data(), frame.payload.size());
    return writer.take();
}

inline bool decodeFrame(const std::vector<uint8_t> &data, Frame &frame) {
    if (data.size() < kHeaderSize) {
        return false;
    }
    Reader reader(data.data(), data.size());
    uint32_t magic = 0;
    uint16_t version = 0;
    uint16_t type = 0;
    uint32_t payloadSize = 0;
    if (!reader.u32(magic) || !reader.u16(version) || !reader.u16(type) ||
        !reader.u32(payloadSize) || !reader.u64(frame.requestId) ||
        !reader.u64(frame.contextId) || magic != kMagic ||
        version != kVersion || payloadSize > kMaxPayloadSize ||
        payloadSize != reader.remaining()) {
        return false;
    }
    frame.type = static_cast<MessageType>(type);
    frame.payload.assign(data.end() - payloadSize, data.end());
    return true;
}

} // namespace fcitx::win32::ipc

#include "inputmethodprotocol.h"

#include "statusmenuprotocol.h"
