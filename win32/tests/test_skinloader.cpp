#include "../ipc/skinloader.h"
#include <cassert>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>
#include <windows.h>

using namespace fcitx::win32;

namespace {

void appendLe16(std::vector<uint8_t> &buf, uint16_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xff));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xff));
}

void appendLe32(std::vector<uint8_t> &buf, uint32_t v) {
    for (int i = 0; i < 4; ++i)
        buf.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xff));
}

struct ZipTestEntry {
    std::string name;
    std::string content;
    bool deflateRawBlock = false;
};

// Build a valid .zip archive in memory (supports Store method=0 and Deflate
// uncompressed block method=8) to test archive skin loading without external tools.
std::vector<uint8_t> makeTestZip(const std::vector<ZipTestEntry> &entries) {
    std::vector<uint8_t> out;
    struct CdRecord {
        std::string name;
        uint16_t method;
        uint32_t compSize;
        uint32_t uncompSize;
        uint32_t localOffset;
    };
    std::vector<CdRecord> cd;

    for (const auto &entry : entries) {
        const uint32_t localOffset = static_cast<uint32_t>(out.size());
        const uint16_t method = entry.deflateRawBlock ? 8 : 0;
        std::vector<uint8_t> payload;
        if (entry.deflateRawBlock) {
            payload.push_back(0x01); // BFINAL=1, BTYPE=00
            const uint16_t len = static_cast<uint16_t>(entry.content.size());
            appendLe16(payload, len);
            appendLe16(payload, static_cast<uint16_t>(~len));
            payload.insert(payload.end(), entry.content.begin(),
                           entry.content.end());
        } else {
            payload.assign(entry.content.begin(), entry.content.end());
        }

        appendLe32(out, 0x04034b50U);
        appendLe16(out, 20);
        appendLe16(out, 0);
        appendLe16(out, method);
        appendLe16(out, 0);
        appendLe16(out, 0);
        appendLe32(out, 0);
        appendLe32(out, static_cast<uint32_t>(payload.size()));
        appendLe32(out, static_cast<uint32_t>(entry.content.size()));
        appendLe16(out, static_cast<uint16_t>(entry.name.size()));
        appendLe16(out, 0);
        out.insert(out.end(), entry.name.begin(), entry.name.end());
        out.insert(out.end(), payload.begin(), payload.end());

        cd.push_back({entry.name, method, static_cast<uint32_t>(payload.size()),
                      static_cast<uint32_t>(entry.content.size()), localOffset});
    }

    const uint32_t cdOffset = static_cast<uint32_t>(out.size());
    for (const auto &rec : cd) {
        appendLe32(out, 0x02014b50U);
        appendLe16(out, 20);
        appendLe16(out, 20);
        appendLe16(out, 0);
        appendLe16(out, rec.method);
        appendLe16(out, 0);
        appendLe16(out, 0);
        appendLe32(out, 0);
        appendLe32(out, rec.compSize);
        appendLe32(out, rec.uncompSize);
        appendLe16(out, static_cast<uint16_t>(rec.name.size()));
        appendLe16(out, 0);
        appendLe16(out, 0);
        appendLe16(out, 0);
        appendLe16(out, 0);
        appendLe32(out, 0);
        appendLe32(out, rec.localOffset);
        out.insert(out.end(), rec.name.begin(), rec.name.end());
    }
    const uint32_t cdSize = static_cast<uint32_t>(out.size()) - cdOffset;
    appendLe32(out, 0x06054b50U);
    appendLe16(out, 0);
    appendLe16(out, 0);
    appendLe16(out, static_cast<uint16_t>(cd.size()));
    appendLe16(out, static_cast<uint16_t>(cd.size()));
    appendLe32(out, cdSize);
    appendLe32(out, cdOffset);
    appendLe16(out, 0);
    return out;
}

void writeText(const std::filesystem::path &path, const std::string &content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream f(path, std::ios::binary);
    f.write(content.data(), static_cast<std::streamsize>(content.size()));
}

void writeBytes(const std::filesystem::path &path,
                const std::vector<uint8_t> &content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream f(path, std::ios::binary);
    f.write(reinterpret_cast<const char *>(content.data()),
            static_cast<std::streamsize>(content.size()));
}

} // namespace

int main(int argc, char **argv) {
    if (argc == 3 && std::string_view(argv[1]) == "--verify-builtin-dir") {
        const std::string_view raw(argv[2]);
        const std::filesystem::path dir(std::u8string_view(
            reinterpret_cast<const char8_t *>(raw.data()), raw.size()));
        const auto skins = skin::discoverSkins(dir, {}, ipc::kDefaultSkinId);
        assert(!skins.empty());
        for (const auto &info : skins) {
            assert(info.status == ipc::SkinStatus::Valid ||
                   info.status == ipc::SkinStatus::Active);
            assert(info.supportsLightDark);
            bool usedFallback = false;
            const auto loaded = skin::loadSkin(dir, {}, info.id, &usedFallback);
            assert(!usedFallback && loaded.info.id == info.id &&
                   !loaded.styleJson.empty());
        }
        return 0;
    }

    assert(skin::sanitizeAssetPath("bg.png") == "bg.png");
    assert(skin::sanitizeAssetPath("./images\\bg.png?r=123") == "images/bg.png");
    assert(skin::sanitizeAssetPath("../secret.txt").empty());
    assert(skin::sanitizeAssetPath("a/../../secret.txt").empty());
    assert(skin::sanitizeAssetPath("C:/Windows/win.ini").empty());
    assert(skin::guessMimeType("panel.svg") == "image/svg+xml");
    assert(skin::guessMimeType("user.CSS") == "text/css; charset=utf-8");

    const auto root =
        std::filesystem::temp_directory_path() /
        (L"fcitx5-skin-test-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
         std::to_wstring(GetTickCount64()));
    const auto builtinDir = root / "builtin";
    const auto userDir = root / "user";
    std::filesystem::create_directories(builtinDir);
    std::filesystem::create_directories(userDir);

    // 1. Built-in Windows 11 Fluent .conf skin
    writeText(builtinDir / "win11-fluent.conf",
              "[Metadata]\nName=Windows 11 Fluent\nAuthor=Fcitx5\n"
              "[LightMode]\nOverrideDefault=True\nPanelColor=#f9f9f9\n"
              "[DarkMode]\nOverrideDefault=True\nSameWithLightMode=False\n"
              "PanelColor=#2c2c2c\n[Size]\nOverrideDefault=True\nBorderRadius=8\n");

    // 2. fcitx5-theme-collection style .conf without [Metadata] and with # comments
    writeText(userDir / "Matcha.conf",
              "[LightMode]\n# 覆盖默认值\nOverrideDefault=True\n"
              "# 高亮颜色\nHighlightColor=#6b8e23\n"
              "PanelColor=#f4f8f0\n"
              "[DarkMode]\n# 与浅色模式相同\nOverrideDefault=True\n"
              "SameWithLightMode=False\n"
              "PanelColor=#1b2418\n"
              "[Typography]\nLayout=Horizontal\n"
              "[Background]\nImageUrl=https://evil.example/leak.png\n"
              "Blur=System\n"
              "[Caret]\nStyle=Blink\n");

    // 3. fcitx5-js JSON + custom CSS directory skin (with external URL scrub)
    writeText(userDir / "js-custom" / "style.json",
              R"({"Metadata":{"Name":"JS Custom","Author":"Tester"},)"
              R"("Size":{"OverrideDefault":"True","BorderRadius":"16"},)"
              R"("Background":{"ImageUrl":"fcitx://bg.png"}})");
    writeText(userDir / "js-custom" / "user.css",
              "div#fcitx-theme .fcitx-panel { border-radius: 16px; "
              "background-image: url(https://evil.example/spy.png); }");
    writeText(userDir / "js-custom" / "bg.png", "PNGDATA");

    // 4. .zip skin archive (deflated raw block + nested folder)
    const auto zipData = makeTestZip(
        {{"zipped-skin/theme.conf",
          "[Metadata]\nName=Zipped Skin\n[LightMode]\nOverrideDefault=True\n"
          "PanelColor=#abcdef\n[DarkMode]\nOverrideDefault=True\n"
          "SameWithLightMode=True\n",
          true},
         {"zipped-skin/user.css", ".fcitx-text { font-weight: 600; }", true}});
    writeBytes(userDir / "zipped-skin.zip", zipData);

    // 5. Zip with path traversal must be rejected as Invalid
    const auto unsafeZip =
        makeTestZip({{"../escape.conf", "[LightMode]\nOverrideDefault=True\n",
                      false}});
    writeBytes(userDir / "unsafe-zip.zip", unsafeZip);

    // 6. Broken .conf skin
    writeText(userDir / "broken.conf", "[UnrelatedSection]\nFoo=Bar\n");

    const auto list = skin::discoverSkins(builtinDir, userDir, "js-custom");
    bool sawDefault = false, sawMatcha = false, sawJs = false,
         sawZip = false, sawUnsafe = false, sawBroken = false;
    for (const auto &item : list) {
        if (item.id == "win11-fluent") {
            sawDefault = true;
            assert(item.source == ipc::SkinSource::Builtin &&
                   item.status == ipc::SkinStatus::Valid &&
                   item.supportsLightDark);
        } else if (item.id == "Matcha") {
            sawMatcha = true;
            assert(item.source == ipc::SkinSource::User &&
                   item.status == ipc::SkinStatus::Valid &&
                   item.supportsLightDark);
        } else if (item.id == "js-custom") {
            sawJs = true;
            assert(item.name == "JS Custom" &&
                   item.status == ipc::SkinStatus::Active);
        } else if (item.id == "zipped-skin") {
            sawZip = true;
            assert(item.name == "Zipped Skin" &&
                   item.status == ipc::SkinStatus::Valid &&
                   !item.supportsLightDark);
        } else if (item.id == "unsafe-zip") {
            sawUnsafe = true;
            assert(item.status == ipc::SkinStatus::Invalid);
        } else if (item.id == "broken") {
            sawBroken = true;
            assert(item.status == ipc::SkinStatus::Invalid);
        }
    }
    assert(sawDefault && sawMatcha && sawJs && sawZip && sawUnsafe && sawBroken);

    bool fallback = false;
    const auto loadedJs =
        skin::loadSkin(builtinDir, userDir, "js-custom", &fallback);
    assert(!fallback && loadedJs.info.id == "js-custom");
    assert(loadedJs.styleJson.find("https://skin.fcitx.local/bg.png") !=
           std::string::npos);
    assert(loadedJs.styleJson.find("https://skin.fcitx.local/__user__.css") !=
           std::string::npos);
    // External URLs inside user.css must be neutralized.
    assert(loadedJs.userCss.find("evil.example") == std::string::npos);
    assert(loadedJs.assets.contains("bg.png") &&
           loadedJs.assets.contains("__user__.css"));

    // External URL in Matcha Background.ImageUrl must be stripped.
    const auto loadedMatcha =
        skin::loadSkin(builtinDir, userDir, "Matcha", &fallback);
    assert(!fallback &&
           loadedMatcha.styleJson.find("evil.example") == std::string::npos);

    const auto loadedZip =
        skin::loadSkin(builtinDir, userDir, "zipped-skin", &fallback);
    assert(!fallback && loadedZip.info.name == "Zipped Skin" &&
           loadedZip.userCss.find("font-weight: 600") != std::string::npos);

    // Unspecified or invalid skin falls back cleanly to win11-fluent.
    const auto loadedEmpty =
        skin::loadSkin(builtinDir, userDir, "", &fallback);
    assert(fallback && loadedEmpty.info.id == "win11-fluent");

    const auto loadedFallback =
        skin::loadSkin(builtinDir, userDir, "broken", &fallback);
    assert(fallback && loadedFallback.info.id == "win11-fluent");

    // Empty directories synthesize default win11-fluent metadata.
    const auto emptyDir = root / "empty";
    std::filesystem::create_directories(emptyDir);
    const auto synthList =
        skin::discoverSkins(emptyDir, emptyDir, ipc::kDefaultSkinId);
    assert(synthList.size() == 1 && synthList[0].id == "win11-fluent" &&
           synthList[0].name == "Windows 11 Fluent" &&
           synthList[0].status == ipc::SkinStatus::Active);

    std::filesystem::remove_all(root);
    return 0;
}
