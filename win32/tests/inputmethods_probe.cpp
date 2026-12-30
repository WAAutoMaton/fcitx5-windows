#include "../tsf/pipeclient.h"
#include <algorithm>
#include <filesystem>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}
const fcitx::ipc::ConfigOption &
option(const fcitx::ipc::MethodConfigReply &config, const std::string &path) {
    auto found =
        std::find_if(config.options.begin(), config.options.end(),
                     [&](const auto &item) { return item.path == path; });
    require(found != config.options.end(), "missing engine config option");
    return *found;
}
bool punctuation(fcitx::PipeClient &client, uint64_t context,
                 const bool *requested = nullptr) {
    using namespace fcitx::ipc;
    for (int attempt = 0; attempt < 20; ++attempt) {
        StatusMenuReply menu;
        require(client.getStatusMenu(context, menu),
                "punctuation menu transport");
        if (menu.error == StatusMenuError::None) {
            for (const auto &node : menu.nodes) {
                if (node.kind != StatusMenuNodeKind::Command || !node.enabled ||
                    (node.label != "Full width punctuation" &&
                     node.label != "Half width punctuation")) {
                    continue;
                }
                const bool chinese = node.label == "Full width punctuation";
                if (requested && *requested != chinese) {
                    StatusMenuActionReply action;
                    require(client.activateStatusMenu(context, menu.generation,
                                                      node.nodeId, action) &&
                                action.error == StatusMenuError::None,
                            "punctuation menu action failed");
                }
                return chinese;
            }
        }
        Sleep(550);
    }
    throw std::runtime_error("punctuation menu unavailable");
}
void candidate(fcitx::PipeClient &client, uint64_t context, const char *keys,
               const std::string &text) {
    fcitx::PipeClient::KeyReply reply;
    require(client.reset(context, reply), "reset failed");
    for (const char *key = keys; *key; ++key) {
        require(client.key(context, false, *key, 0, 0, 0, reply) &&
                    reply.consumed,
                "engine rejected input");
    }
    if (reply.commit == text) {
        return;
    }
    auto found =
        std::find_if(reply.candidates.begin(), reply.candidates.end(),
                     [&](const auto &item) { return item.text == text; });
    require(found != reply.candidates.end(), "real engine candidate missing");
    const auto index = found - reply.candidates.begin();
    require(index < 9 &&
                client.key(context, false, '1' + static_cast<uint32_t>(index),
                           0, 0, 0, reply) &&
                reply.commit == text,
            "real engine commit missing");
}
} // namespace

int main(int argc, char **argv) {
    using namespace fcitx::ipc;
    try {
        fcitx::PipeClient client;
        InputMethodsReply catalog;
        require(client.connect() && client.getInputMethods(catalog),
                "catalog unavailable");
        if (argc == 3 && std::string(argv[1]) == "--localization") {
            const std::string language = argv[2];
            GlobalSettingsReply global;
            require(client.getGlobalSettings(global) &&
                        global.error == SettingsError::None,
                    "language retrieval failed");
            const auto expected =
                language == "zh_CN"   ? UiLanguage::SimplifiedChinese
                : language == "zh_TW" ? UiLanguage::TraditionalChinese
                : language == "ja_JP" ? UiLanguage::Japanese
                : language == "ko_KR" ? UiLanguage::Korean
                                      : UiLanguage::English;
            require((language == "zh_CN" || language == "zh_TW" ||
                     language == "en_US" || language == "ja_JP" ||
                     language == "ko_KR") &&
                        global.coreActiveLanguage == expected,
                    "unexpected active language");
            if (expected == UiLanguage::Japanese) {
                auto found = std::find_if(
                    catalog.methods.begin(), catalog.methods.end(),
                    [](const auto &item) { return item.id == "keyboard-us"; });
                require(found != catalog.methods.end() &&
                            found->name ==
                                "\u82f1\u8a9e\u30ad\u30fc\u30dc\u30fc\u30c9",
                        "Japanese Windows catalog translation missing");
            }
            if (expected == UiLanguage::Korean) {
                auto found = std::find_if(
                    catalog.methods.begin(), catalog.methods.end(),
                    [](const auto &item) { return item.id == "keyboard-us"; });
                require(found != catalog.methods.end() &&
                            found->name ==
                                "\uc601\uc5b4 \ud0a4\ubcf4\ub4dc",
                        "Korean Windows catalog translation missing");
            }
            const struct {
                const char *method;
                const char *path;
                const char *english;
                const char *simplified;
                const char *traditional;
                const char *japanese;
                const char *korean;
            } labels[] = {
                {"pinyin", "PrevPage", "Previous Page", "\u4e0a\u4e00\u9875",
                 "\u4e0a\u4e00\u9801", "\u524d\u306e\u30da\u30fc\u30b8",
                 "\uc774\uc804 \ud398\uc774\uc9c0"},
                {"pinyin", "CurrentCandidate", "Select Current Candidate",
                 "\u9009\u62e9\u5f53\u524d\u5019\u9009\u8bcd",
                 "\u9078\u64c7\u76ee\u524d\u5019\u9078\u8a5e",
                 "Select Current Candidate", "Select Current Candidate"},
                {"shuangpin", "CommitRawInput", "Commit Raw Input",
                 "\u63d0\u4ea4\u539f\u59cb\u5b57\u7b26\u4e32",
                 "\u63d0\u4ea4\u539f\u59cb\u5b57\u4e32", "Commit Raw Input",
                 "Commit Raw Input"},
                {"wbx", "DefaultCandidate", "Select Current Candidate",
                 "\u9009\u62e9\u5f53\u524d\u5019\u9009\u8bcd",
                 "\u9078\u64c7\u76ee\u524d\u5019\u9078\u8a5e",
                 "Select Current Candidate", "Select Current Candidate"},
                {"wbx", "SecondCandidate", "Select Second Candidate",
                 "\u9009\u62e9\u7b2c\u4e8c\u4e2a\u5019\u9009\u8bcd",
                 "\u9078\u64c7\u7b2c\u4e8c\u500b\u5019\u9078\u8a5e",
                 "Select Second Candidate",
                 "\ub450 \ubc88\uc9f8 \ud6c4\ubcf4 \uc120\ud0dd"}};
            for (const auto &label : labels) {
                MethodConfigReply config;
                require(client.getMethodConfig(label.method, config) &&
                            config.error == SettingsError::None,
                        "localized config retrieval failed");
                const auto &actual = option(config, label.path).label;
                std::cout << label.method << "/" << label.path << "=" << actual
                          << "\n";
                require(actual == (expected == UiLanguage::SimplifiedChinese
                                       ? label.simplified
                                   : expected == UiLanguage::TraditionalChinese
                                       ? label.traditional
                                   : expected == UiLanguage::Japanese
                                       ? label.japanese
                                   : expected == UiLanguage::Korean
                                       ? label.korean
                                       : label.english),
                        "engine config translation missing");
            }
            std::cout
                << "PASS: localized Pinyin/Shuangpin/table descriptions\n";
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--inspect") {
            for (const auto &method : catalog.methods) {
                std::cout << method.id << " panel=" << method.panel
                          << " available=" << method.available << "\n";
            }
            for (const auto &id : catalog.selection.enabled) {
                std::cout << "enabled=" << id << "\n";
            }
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--persistence-write") {
            auto next = catalog.selection;
            next.enabled = {"wbx", "shuangpin", "keyboard-us"};
            require(client.setInputMethods(next, catalog) &&
                        catalog.error == SettingsError::None,
                    "persist list failed");
            MethodConfigReply config;
            require(client.getMethodConfig("shuangpin", config) &&
                        client.setMethodConfig({"shuangpin",
                                                config.revision,
                                                {{"ShuangpinProfile", "Xiaohe"},
                                                 {"Fuzzy/IN_ING", "True"},
                                                 {"PageSize", "7"}}},
                                               config) &&
                        config.error == SettingsError::None,
                    "persist pinyin failed");
            require(client.getMethodConfig("wbx", config) &&
                        client.setMethodConfig(
                            {"wbx", config.revision, {{"PageSize", "6"}}},
                            config) &&
                        config.error == SettingsError::None,
                    "persist table failed");
            GlobalSettingsReply global;
            require(client.getGlobalSettings(global),
                    "shortcut persistence read failed");
            auto custom = global.settings;
            custom.shortcuts[0] = "Control+Shift+J";
            custom.shortcuts[5].clear();
            require(client.setGlobalSettings(custom, global) &&
                        global.error == SettingsError::None,
                    "shortcut persistence write failed");
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--persistence-read") {
            require(
                catalog.selection.enabled ==
                    std::vector<std::string>{"wbx", "shuangpin", "keyboard-us"},
                "restart lost method order");
            MethodConfigReply config;
            require(client.getMethodConfig("pinyin", config) &&
                        option(config, "Fuzzy/IN_ING").value == "True" &&
                        option(config, "PageSize").value == "7",
                    "restart lost fuzzy config");
            require(client.getMethodConfig("shuangpin", config) &&
                        option(config, "ShuangpinProfile").value == "Xiaohe",
                    "restart lost profile");
            require(client.getMethodConfig("wbx", config) &&
                        option(config, "PageSize").value == "6",
                    "restart lost table config");
            GlobalSettingsReply global;
            require(client.getGlobalSettings(global) &&
                        global.settings.shortcuts[0] == "Control+Shift+J" &&
                        global.settings.shortcuts[5].empty(),
                    "restart lost shortcuts");
            auto defaults = global.settings;
            defaults.shortcuts = defaultShortcuts();
            require(client.setGlobalSettings(defaults, global) &&
                        global.error == SettingsError::None,
                    "persisted shortcuts restore failed");
            std::cout << "PASS: restart preserves list order, shared pinyin "
                         "options/profile and table options\n";
            return 0;
        }
        require(catalog.selection.enabled ==
                    std::vector<std::string>{"keyboard-us", "pinyin"},
                "unexpected defaults");
        for (const auto &id :
             {"keyboard-us", "pinyin", "shuangpin", "wbx", "wbpy", "cangjie",
              "db", "erbi", "qxm", "wanfeng", "zrm"}) {
            auto found =
                std::find_if(catalog.methods.begin(), catalog.methods.end(),
                             [&](const auto &item) {
                                 return item.id == id && item.available;
                             });
            require(found != catalog.methods.end(),
                    "Chinese addon method unavailable");
        }
        MethodConfigReply pinyin, shuangpin, wubi;
        require(client.getMethodConfig("pinyin", pinyin) &&
                    client.getMethodConfig("shuangpin", shuangpin) &&
                    client.getMethodConfig("wbx", wubi),
                "config retrieval failed");
        require(pinyin.panel == shuangpin.panel && wubi.panel == "table",
                "shared panel declaration failed");
        const auto originalFuzzy = option(pinyin, "Fuzzy/IN_ING").value;
        const auto originalProfile =
            option(shuangpin, "ShuangpinProfile").value;
        const auto originalPageSize = option(wubi, "PageSize").value;
        for (const auto *config : {&pinyin, &shuangpin}) {
            require(std::none_of(config->options.begin(), config->options.end(),
                                 [](const auto &item) {
                                     return item.path == "WindowsPunctuation";
                                 }),
                    "removed punctuation setting is still exposed");
        }
        uint64_t context = 0;
        require(client.createContext(1ULL << 1, context) &&
                    client.focusIn(context),
                "context setup failed");
        auto next = catalog.selection;
        next.enabled = {"keyboard-us", "pinyin", "shuangpin",
                        "wbx",         "wbpy",   "cangjie"};
        require(client.setInputMethods(next, catalog) &&
                    catalog.error == SettingsError::None,
                "add failed");
        fcitx::PipeClient::KeyReply reply;
        require(client.selectInputMethod(context, "keyboard-us", reply) &&
                    !reply.enabled,
                "keyboard select failed");
        for (const auto &id :
             {"pinyin", "shuangpin", "wbx", "wbpy", "cangjie", "keyboard-us"}) {
            require(client.key(context, false, VK_SPACE, 0, 2, 0, reply) &&
                        reply.consumed && reply.inputMethod == id,
                    "Ctrl+Space order failed");
            const auto previous = reply.inputMethod;
            require(client.key(context, false, VK_SPACE, 0, 2 | 32, 0, reply) &&
                        reply.inputMethod == previous,
                    "repeat cycled input method");
            require(client.key(context, true, VK_SPACE, 0, 2, 0, reply) &&
                        reply.inputMethod == previous,
                    "release cycled input method");
        }
        GlobalSettingsReply global;
        require(client.getGlobalSettings(global),
                "global shortcuts unavailable");
        const auto originalShortcuts = global.settings.shortcuts;
        for (unsigned i = 1; i <= 5; ++i) {
            require(client.key(context, false, '0' + i, 0, 6, 0, reply),
                    "quick switch request failed");
            require(reply.consumed, "available quick switch was not consumed");
            require(reply.inputMethod == catalog.selection.enabled[i - 1],
                    "quick switch ignored method order");
            const auto selected = reply.inputMethod;
            require(client.key(context, false, '0' + i, 0, 6 | 32, 0, reply) &&
                        reply.inputMethod == selected,
                    "quick switch repeat changed selection");
            require(client.key(context, true, '0' + i, 0, 0, 0, reply) &&
                        reply.consumed && reply.inputMethod == selected,
                    "quick switch release lost consumption");
        }
        auto custom = global.settings;
        custom.shortcuts[0] = "Control+Shift+J";
        custom.shortcuts[1] = "Alt+<59>";
        custom.shortcuts[5].clear();
        require(client.setGlobalSettings(custom, global) &&
                    global.error == SettingsError::None,
                "custom shortcuts save failed");
        const auto beforeShortcut = reply.inputMethod;
        require(client.key(context, false, VK_SPACE, 0x39, 2, 0, reply) &&
                    !reply.consumed && reply.inputMethod == beforeShortcut,
                "old Ctrl+Space binding remained active");
        require(client.key(context, false, 'J', 0x24, 3, 0, reply) &&
                    reply.consumed && reply.inputMethod != beforeShortcut,
                "custom cycle shortcut did not apply immediately");
        require(client.key(context, true, 'J', 0x24, 0, 0, reply) &&
                    reply.consumed,
                "custom cycle release failed");
        require(client.key(context, false, VK_F1, 0x3b, 4, 0, reply) &&
                    reply.consumed && reply.inputMethod == "keyboard-us",
                "recorded scan-code shortcut failed");
        require(client.key(context, true, VK_F1, 0x3b, 0, 0, reply),
                "recorded scan-code release failed");
        custom = global.settings;
        custom.shortcuts = originalShortcuts;
        require(client.setGlobalSettings(custom, global) &&
                    global.error == SettingsError::None,
                "restore shortcuts failed");
        require(client.selectInputMethod(context, "pinyin", reply),
                "pinyin select failed");
        const auto originalPunctuation = punctuation(client, context);
        if (argc == 3 && std::string(argv[1]) == "--read-only-file") {
            require(
                originalPunctuation,
                "legacy Windows punctuation setting overrode addon default");
        }
        for (const auto mode : {"English", "Chinese"}) {
            const bool chinese = std::string(mode) == "Chinese";
            require(client.selectInputMethod(context, "pinyin", reply),
                    "punctuation menu method selection failed");
            punctuation(client, context, &chinese);
            for (const auto method : {"pinyin", "shuangpin"}) {
                require(client.selectInputMethod(context, method, reply),
                        "punctuation method selection failed");
                require(punctuation(client, context) == chinese,
                        "punctuation menu state is not shared");
                for (const auto c : {',', '.', ':', '!'}) {
                    const std::string expected = c == ','   ? "\uFF0C"
                                                 : c == '.' ? "\u3002"
                                                 : c == ':' ? "\uFF1A"
                                                            : "\uFF01";
                    const auto key = c == ','   ? VK_OEM_COMMA
                                     : c == '.' ? VK_OEM_PERIOD
                                     : c == ':' ? VK_OEM_1
                                                : int('1');
                    require(
                        client.key(context, false, key, 0,
                                   c == '!' || c == ':' ? 1 : 0, 0, reply, c) &&
                            reply.consumed &&
                            reply.commit ==
                                (chinese ? expected : std::string(1, c)),
                        ("idle punctuation conversion failed: " +
                         std::string(method) + " mode=" + mode + " key=" + c +
                         " consumed=" + std::to_string(reply.consumed) +
                         " commit=" + reply.commit +
                         " preedit=" + reply.preedit)
                            .c_str());
                }
                if (chinese) {
                    for (const auto c : {',', '.'}) {
                        require(
                            client.key(context, false, 'N', 0, 0, 0, reply) &&
                                reply.consumed &&
                                client.key(context, false, VK_RETURN, 0, 0, 0,
                                           reply) &&
                                reply.commit == "n",
                            "raw Latin commit failed");
                        const auto key =
                            c == ',' ? VK_OEM_COMMA : VK_OEM_PERIOD;
                        require(client.key(context, false, key, 0, 0, 0, reply,
                                           c) &&
                                    reply.consumed &&
                                    reply.commit == std::string(1, c),
                                "half-width punctuation after Latin was lost");
                        require(
                            client.key(context, true, key, 0, 0, 0, reply, c) &&
                                reply.commit.empty(),
                            "punctuation release committed text");
                        require(client.key(context, false, key, 0, 0, 0, reply,
                                           c) &&
                                    reply.consumed &&
                                    reply.commit ==
                                        (c == ',' ? "\uFF0C" : "\u3002"),
                                "second punctuation did not return to Chinese");
                    }
                    require(client.key(context, false, '1', 0, 0, 0, reply) &&
                                !reply.consumed && reply.commit.empty() &&
                                client.key(context, false, VK_OEM_PERIOD, 0, 0,
                                           0, reply, '.') &&
                                reply.consumed && reply.commit == ".",
                            "half-width punctuation after a digit was lost");
                }
                for (const auto modifiers : {2U, 4U, 8U}) {
                    require(client.key(context, false, VK_OEM_COMMA, 0,
                                       modifiers, 0, reply, ',') &&
                                !reply.consumed && reply.commit.empty(),
                            "punctuation shortcut was committed as text");
                }
            }
            const auto expectedPunctuation = chinese ? "\uFF0C" : ",";
            for (const auto method : {"wbx", "cangjie"}) {
                require(client.selectInputMethod(context, method, reply),
                        "table punctuation method selection failed");
                require(client.key(context, false, VK_OEM_COMMA, 0, 0, 0, reply,
                                   ',') &&
                            reply.consumed &&
                            reply.commit == expectedPunctuation,
                        "table punctuation conversion or pass-through failed");
            }
        }
        require(
            client.selectInputMethod(context, "keyboard-us", reply) &&
                client.key(context, false, VK_OEM_COMMA, 0, 0, 0, reply, ',') &&
                !reply.consumed && reply.commit.empty(),
            "keyboard punctuation was consumed by Pinyin fallback");
        require(
            client.getMethodConfig("pinyin", pinyin) &&
                client.setMethodConfig({"pinyin",
                                        pinyin.revision,
                                        {{"WindowsPunctuation", "English"}}},
                                       pinyin) &&
                pinyin.error == SettingsError::Invalid,
            "removed punctuation setting accepted");
        require(client.selectInputMethod(context, "pinyin", reply),
                "restore pinyin selection failed");
        MethodConfigReply chttrans;
        require(client.getAddonConfig("chttrans", chttrans) &&
                    chttrans.error == SettingsError::None,
                "chttrans addon config unavailable");
        const auto &engineOpt = option(chttrans, "Engine");
        require(engineOpt.value == "OpenCC" &&
                    std::any_of(engineOpt.choices.begin(),
                                engineOpt.choices.end(),
                                [](const auto &c) {
                                    return c.value == "OpenCC";
                                }),
                "chttrans OpenCC engine is not enabled by default");
        const auto &s2tOpt = option(chttrans, "OpenCCS2TProfile");
        const auto &t2sOpt = option(chttrans, "OpenCCT2SProfile");
        require(std::any_of(s2tOpt.choices.begin(), s2tOpt.choices.end(),
                            [](const auto &c) {
                                return c.value == "s2t.json";
                            }) &&
                    std::any_of(t2sOpt.choices.begin(), t2sOpt.choices.end(),
                                [](const auto &c) {
                                    return c.value == "t2s.json";
                                }),
                "OpenCC profiles were not discovered from deployed share/opencc");
        require(std::none_of(chttrans.options.begin(), chttrans.options.end(),
                             [](const auto &o) {
                                 return o.path == "Hotkey" ||
                                        o.path == "EnabledIM";
                             }),
                "internal chttrans options should not be exposed");
        require(client.setAddonConfig(
                    {"chttrans",
                     chttrans.revision,
                     {{"OpenCCS2TProfile", "s2t.json"}}},
                    chttrans) &&
                    chttrans.error == SettingsError::None &&
                    option(chttrans, "OpenCCS2TProfile").value == "s2t.json",
                "chttrans OpenCC profile update failed");
        require(client.setAddonConfig(
                    {"chttrans",
                     chttrans.revision,
                     {{"OpenCCS2TProfile", "default"}}},
                    chttrans) &&
                    chttrans.error == SettingsError::None &&
                    option(chttrans, "OpenCCS2TProfile").value == "default",
                "chttrans OpenCC profile restore failed");
        // Verify keyboard-us passes Ctrl+Shift+F through without consuming it.
        require(client.selectInputMethod(context, "keyboard-us", reply) &&
                    client.key(context, false, 'F', 0, 3, 0, reply) &&
                    !reply.consumed,
                "chttrans hotkey was consumed on keyboard-us");
        // Toggle Traditional Chinese on Pinyin via Ctrl+Shift+F and verify
        // preedit, candidates, and commit all convert via OpenCC (头发 -> 頭髮).
        require(client.selectInputMethod(context, "pinyin", reply) &&
                    client.key(context, false, 'F', 0, 3, 0, reply) &&
                    reply.consumed &&
                    client.key(context, true, 'F', 0, 0, 0, reply) &&
                    reply.consumed,
                "chttrans hotkey toggle on pinyin failed");
        for (const char ch : std::string_view("TOUFA")) {
            require(client.key(context, false, static_cast<uint32_t>(ch), 0, 0,
                               0, reply) &&
                        reply.consumed,
                    "pinyin traditional typing failed");
        }
        const std::string expectedTrad = "\xe9\xa0\xad\xe9\xab\xae"; // 頭髮
        require(!reply.candidates.empty() &&
                    reply.candidates.front().text == expectedTrad,
                ("chttrans outputFilter did not convert candidates via OpenCC: "
                 "first=" +
                 (reply.candidates.empty() ? std::string("<empty>")
                                           : reply.candidates.front().text))
                    .c_str());
        require(client.key(context, false, VK_SPACE, 0, 0, 0, reply) &&
                    reply.commit == expectedTrad,
                ("chttrans commitFilter did not commit OpenCC traditional "
                 "text: " +
                 reply.commit)
                    .c_str());
        // Verify preedit outputFilter when partially selected text contains Hanzi.
        for (const char ch : std::string_view("TOUFAWENTI")) {
            require(client.key(context, false, static_cast<uint32_t>(ch), 0, 0,
                               0, reply) &&
                        reply.consumed,
                    "pinyin traditional multi-word typing failed");
        }
        require(client.key(context, false, '2', 0, 0, 0, reply) &&
                    reply.consumed &&
                    reply.preedit.find(expectedTrad) != std::string::npos,
                ("chttrans outputFilter did not convert preedit: " +
                 reply.preedit)
                    .c_str());
        require(client.key(context, false, VK_ESCAPE, 0, 0, 0, reply) &&
                    reply.consumed && reply.preedit.empty(),
                "pinyin traditional preedit cancel failed");
        // Toggle back to Simplified Chinese.
        require(client.key(context, false, 'F', 0, 3, 0, reply) &&
                    reply.consumed &&
                    client.key(context, true, 'F', 0, 0, 0, reply) &&
                    reply.consumed,
                "chttrans hotkey restore on pinyin failed");
        if (argc == 3 && std::string(argv[1]) == "--read-only-file") {
            const auto file = std::filesystem::path(
                std::u8string(reinterpret_cast<const char8_t *>(argv[2])));
            const auto attributes = GetFileAttributesW(file.c_str());
            require(attributes != INVALID_FILE_ATTRIBUTES &&
                        SetFileAttributesW(
                            file.c_str(), attributes | FILE_ATTRIBUTE_READONLY),
                    "read-only settings setup failed");
            const auto revision = pinyin.revision;
            const auto pageSize = option(pinyin, "PageSize").value;
            const bool failed =
                client.setMethodConfig(
                    {"pinyin",
                     revision,
                     {{"PageSize", pageSize == "6" ? "7" : "6"}}},
                    pinyin) &&
                pinyin.error == SettingsError::SaveFailed;
            SetFileAttributesW(file.c_str(), attributes);
            require(failed && pinyin.revision == revision &&
                        option(pinyin, "PageSize").value == pageSize,
                    "storage failure changed engine state/revision");
            require(
                client.key(context, false, VK_OEM_COMMA, 0, 0, 0, reply, ',') &&
                    reply.consumed && reply.commit == "\uFF0C",
                "storage failure changed punctuation output");
        }
        punctuation(client, context, &originalPunctuation);
        candidate(client, context, "NIHAO", "\xe4\xbd\xa0\xe5\xa5\xbd");
        require(client.key(context, false, 'N', 0, 0, 0, reply) &&
                    !reply.preedit.empty(),
                "preedit setup failed");
        require(client.cycleInputMethod(context, reply) &&
                    reply.inputMethod == "shuangpin" && reply.preedit.empty() &&
                    reply.commit.empty(),
                "cycle leaked old composition");
        require(client.getMethodConfig("shuangpin", shuangpin),
                "profile config failed");
        require(client.setMethodConfig({"shuangpin",
                                        shuangpin.revision,
                                        {{"ShuangpinProfile", "Xiaohe"}}},
                                       shuangpin) &&
                    shuangpin.error == SettingsError::None,
                "profile apply failed");
        candidate(client, context, "NIHC", "\xe4\xbd\xa0\xe5\xa5\xbd");
        require(client.getMethodConfig("pinyin", pinyin),
                "pinyin config failed");
        const auto changedFuzzy = originalFuzzy == "True" ? "False" : "True";
        auto stale = pinyin.revision;
        require(
            client.setMethodConfig(
                {"pinyin", stale, {{"Fuzzy/IN_ING", changedFuzzy}}}, pinyin) &&
                pinyin.error == SettingsError::None,
            "fuzzy apply failed");
        require(client.getMethodConfig("shuangpin", shuangpin) &&
                    option(shuangpin, "Fuzzy/IN_ING").value == changedFuzzy,
                "shared pinyin config diverged");
        require(
            client.setMethodConfig(
                {"pinyin", stale, {{"Fuzzy/IN_ING", originalFuzzy}}}, pinyin) &&
                pinyin.error == SettingsError::Conflict,
            "stale config accepted");
        require(
            client.setMethodConfig(
                {"pinyin", pinyin.revision, {{"PageSize", "999"}}}, pinyin) &&
                pinyin.error == SettingsError::Invalid,
            "invalid config accepted");
        require(client.selectInputMethod(context, "wbx", reply) &&
                    reply.enabled && reply.iconLabel != "\xe6\x8b\xbc",
                "wubi select/icon failed");
        candidate(client, context, "WQ", "\xe4\xbd\xa0");
        require(client.getMethodConfig("wbx", wubi), "wubi config failed");
        require(client.setMethodConfig(
                    {"wbx", wubi.revision, {{"PageSize", "6"}}}, wubi) &&
                    wubi.error == SettingsError::None &&
                    option(wubi, "PageSize").value == "6",
                "table config apply failed");
        require(client.getInputMethods(catalog), "catalog refresh failed");
        next = catalog.selection;
        next.enabled = {"wbx"};
        require(client.setInputMethods(next, catalog) &&
                    catalog.error == SettingsError::None,
                "remove keyboard failed");
        require(client.setMode(context, false, reply) &&
                    reply.inputMethod == "wbx",
                "compartment enabled an unselected keyboard");
        auto empty = catalog.selection;
        empty.enabled.clear();
        require(client.setInputMethods(empty, catalog) &&
                    catalog.error == SettingsError::LastInputMethod &&
                    catalog.selection.enabled ==
                        std::vector<std::string>{"wbx"},
                "last method deletion accepted");
        next = catalog.selection;
        next.enabled = {"pinyin", "keyboard-us", "wbx"};
        require(client.setInputMethods(next, catalog) &&
                    catalog.error == SettingsError::None,
                "reorder failed");
        require(client.cycleInputMethod(context, reply) &&
                    reply.inputMethod == "pinyin",
                "reordered wrap failed");
        require(client.key(context, false, '2', 0, 6, 0, reply) &&
                    reply.consumed && reply.inputMethod == "keyboard-us",
                "quick switch did not follow reordered list");
        require(client.key(context, true, '2', 0, 0, 0, reply) &&
                    reply.consumed,
                "reordered quick switch release failed");
        require(client.key(context, false, '5', 0, 6, 0, reply) &&
                    !reply.consumed && reply.inputMethod == "keyboard-us",
                "missing quick switch was consumed");
        next = catalog.selection;
        next.enabled = {"keyboard-us"};
        require(client.setInputMethods(next, catalog) &&
                    catalog.error == SettingsError::None &&
                    client.poll(context, reply) &&
                    reply.inputMethod == "keyboard-us" && !reply.enabled &&
                    reply.preedit.empty(),
                "removed active method not reconciled");
        require(client.cycleInputMethod(context, reply) &&
                    reply.inputMethod == "keyboard-us",
                "single entry cycle failed");
        require(client.getMethodConfig("pinyin", pinyin) &&
                    client.setMethodConfig({"pinyin",
                                            pinyin.revision,
                                            {{"Fuzzy/IN_ING", originalFuzzy}}},
                                           pinyin) &&
                    pinyin.error == SettingsError::None,
                "fuzzy restore failed");
        require(client.getMethodConfig("shuangpin", shuangpin) &&
                    client.setMethodConfig(
                        {"shuangpin",
                         shuangpin.revision,
                         {{"ShuangpinProfile", originalProfile}}},
                        shuangpin) &&
                    shuangpin.error == SettingsError::None,
                "profile restore failed");
        require(
            client.getMethodConfig("wbx", wubi) &&
                client.setMethodConfig(
                    {"wbx", wubi.revision, {{"PageSize", originalPageSize}}},
                    wubi) &&
                wubi.error == SettingsError::None,
            "table restore failed");
        require(client.getInputMethods(catalog), "catalog restore read failed");
        next = catalog.selection;
        next.enabled = {"keyboard-us", "pinyin"};
        require(client.setInputMethods(next, catalog) &&
                    catalog.error == SettingsError::None,
                "default list restore failed");
        client.destroyContext(context);
        std::cout << "PASS: catalog, shared schemas/config, real "
                     "Pinyin/Shuangpin/Wubi commits, Ctrl+Space order/repeat, "
                     "deletion guard, revisions and active method removal\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
