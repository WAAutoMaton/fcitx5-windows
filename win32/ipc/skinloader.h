#pragma once

#include "protocol.h"
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace fcitx::win32::skin {

struct LoadedSkin {
    ipc::SkinInfo info;
    std::string styleJson; // Normalized STYLE_JSON for fcitx.setStyle(...)
    std::string userCss;   // Combined custom CSS served as __user__.css
    // Virtual relative path (lowercase normalized, e.g. "bg.png") -> bytes
    std::unordered_map<std::string, std::vector<uint8_t>> assets;
    std::string layoutOverride; // "", "horizontal", or "vertical"
};

std::filesystem::path defaultBuiltinSkinDirectory();
std::filesystem::path defaultUserSkinDirectory();

// Scan built-in and user skin directories (user overrides built-in on ID tie).
std::vector<ipc::SkinInfo>
discoverSkins(const std::filesystem::path &builtinDir,
              const std::filesystem::path &userDir,
              std::string_view activeSkinId);

// Load a specific skin by ID, falling back to macos-default (or synthetic
// default) if the requested skin is missing or invalid.
LoadedSkin loadSkin(const std::filesystem::path &builtinDir,
                    const std::filesystem::path &userDir,
                    std::string_view requestedSkinId,
                    bool *usedFallback = nullptr);

std::string guessMimeType(std::string_view path);
std::string sanitizeAssetPath(std::string_view rawPath);

} // namespace fcitx::win32::skin
