#include "skinloader.h"
#include <algorithm>
#include <array>
#include <boost/property_tree/ini_parser.hpp>
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <cctype>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <shlobj.h>
#include <sstream>
#include <windows.h>

namespace fcitx::win32::skin {
namespace {

namespace fs = std::filesystem;
using boost::property_tree::ptree;

constexpr size_t kMaxSkinConfigBytes = 512 * 1024;
constexpr size_t kMaxAssetBytes = 16 * 1024 * 1024;
constexpr size_t kMaxZipTotalBytes = 32 * 1024 * 1024;
constexpr size_t kMaxZipEntries = 256;

std::string pathToUtf8(const fs::path &path) {
    const auto u8 = path.generic_u8string();
    return {reinterpret_cast<const char *>(u8.data()), u8.size()};
}

std::string toLowerAscii(std::string_view input) {
    std::string out(input);
    for (char &c : out) {
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::string trimAscii(std::string_view s) {
    size_t start = 0;
    while (start < s.size() &&
           static_cast<unsigned char>(s[start]) <= 0x20)
        ++start;
    size_t end = s.size();
    while (end > start &&
           static_cast<unsigned char>(s[end - 1]) <= 0x20)
        --end;
    if (end - start >= 2 &&
        ((s[start] == '"' && s[end - 1] == '"') ||
         (s[start] == '\'' && s[end - 1] == '\''))) {
        return std::string(s.substr(start + 1, end - start - 2));
    }
    return std::string(s.substr(start, end - start));
}

bool readFileBytes(const fs::path &path, size_t maxBytes,
                   std::vector<uint8_t> &out) {
    HANDLE file =
        CreateFileW(path.c_str(), GENERIC_READ,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    struct Guard {
        HANDLE h;
        ~Guard() { CloseHandle(h); }
    } guard{file};
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 ||
        static_cast<uint64_t>(size.QuadPart) > maxBytes)
        return false;
    out.resize(static_cast<size_t>(size.QuadPart));
    if (out.empty())
        return true;
    DWORD read = 0;
    return ReadFile(file, out.data(), static_cast<DWORD>(out.size()), &read,
                    nullptr) &&
           read == out.size();
}

// Self-contained RFC 1951 DEFLATE decompressor for .zip skin archives.
class BitReader {
  public:
    BitReader(const uint8_t *data, size_t size) : data_(data), size_(size) {}

    bool readBits(unsigned count, uint32_t &out) {
        while (bitCount_ < count) {
            if (pos_ >= size_)
                return false;
            bitBuf_ |= static_cast<uint64_t>(data_[pos_++]) << bitCount_;
            bitCount_ += 8;
        }
        out = static_cast<uint32_t>(bitBuf_ & ((1ULL << count) - 1ULL));
        bitBuf_ >>= count;
        bitCount_ -= count;
        return true;
    }

    void alignByte() {
        const unsigned drop = bitCount_ & 7U;
        bitBuf_ >>= drop;
        bitCount_ -= drop;
    }

    bool readBytes(uint8_t *dst, size_t len) {
        alignByte();
        while (len > 0 && bitCount_ >= 8) {
            *dst++ = static_cast<uint8_t>(bitBuf_ & 0xffU);
            bitBuf_ >>= 8;
            bitCount_ -= 8;
            --len;
        }
        if (pos_ + len > size_)
            return false;
        if (len > 0) {
            std::memcpy(dst, data_ + pos_, len);
            pos_ += len;
        }
        return true;
    }

  private:
    const uint8_t *data_;
    size_t size_;
    size_t pos_ = 0;
    uint64_t bitBuf_ = 0;
    unsigned bitCount_ = 0;
};

struct HuffmanTable {
    static constexpr unsigned kMaxBits = 15;
    std::array<uint16_t, kMaxBits + 1> counts{};
    std::vector<uint16_t> symbols;

    bool build(const uint8_t *lengths, size_t numSymbols) {
        counts.fill(0);
        for (size_t i = 0; i < numSymbols; ++i) {
            if (lengths[i] > kMaxBits)
                return false;
            if (lengths[i] > 0)
                ++counts[lengths[i]];
        }
        uint32_t left = 1;
        for (unsigned bits = 1; bits <= kMaxBits; ++bits) {
            left <<= 1;
            if (left < counts[bits])
                return false;
            left -= counts[bits];
        }
        std::array<uint16_t, kMaxBits + 1> offsets{};
        uint16_t total = 0;
        for (unsigned bits = 1; bits <= kMaxBits; ++bits) {
            offsets[bits] = total;
            total = static_cast<uint16_t>(total + counts[bits]);
        }
        symbols.assign(total, 0);
        for (size_t i = 0; i < numSymbols; ++i) {
            const uint8_t len = lengths[i];
            if (len > 0)
                symbols[offsets[len]++] = static_cast<uint16_t>(i);
        }
        return true;
    }

    bool decode(BitReader &reader, uint16_t &symbol) const {
        int code = 0;
        int first = 0;
        int index = 0;
        for (unsigned bits = 1; bits <= kMaxBits; ++bits) {
            uint32_t bit = 0;
            if (!reader.readBits(1, bit))
                return false;
            code |= static_cast<int>(bit);
            const int count = counts[bits];
            if (code - count < first) {
                symbol = symbols[static_cast<size_t>(index + (code - first))];
                return true;
            }
            index += count;
            first = (first + count) << 1;
            code <<= 1;
        }
        return false;
    }
};

bool inflateRaw(const uint8_t *src, size_t srcLen, size_t expectedOut,
                std::vector<uint8_t> &out) {
    if (expectedOut > kMaxAssetBytes)
        return false;
    out.clear();
    out.reserve(expectedOut);
    BitReader reader(src, srcLen);

    static constexpr uint16_t kLenBase[29] = {
        3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
        31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static constexpr uint8_t kLenExtra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
        2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static constexpr uint16_t kDistBase[30] = {
        1,    2,    3,    4,    5,    7,    9,    13,    17,    25,
        33,   49,   65,   97,   129,  193,  257,  385,   513,   769,
        1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static constexpr uint8_t kDistExtra[30] = {
        0, 0, 0,  0,  1,  1,  2,  2,  3,  3,  4,  4,  5,  5,  6,
        6, 7, 7,  8,  8,  9,  9, 10, 10, 11, 11, 12, 12, 13, 13};
    static constexpr uint8_t kCodeOrder[19] = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

    uint32_t bfinal = 0;
    do {
        uint32_t btype = 0;
        if (!reader.readBits(1, bfinal) || !reader.readBits(2, btype))
            return false;
        if (btype == 0) {
            uint8_t hdr[4]{};
            if (!reader.readBytes(hdr, 4))
                return false;
            const uint16_t len =
                static_cast<uint16_t>(hdr[0]) |
                (static_cast<uint16_t>(hdr[1]) << 8);
            const uint16_t nlen =
                static_cast<uint16_t>(hdr[2]) |
                (static_cast<uint16_t>(hdr[3]) << 8);
            if (static_cast<uint16_t>(~len) != nlen ||
                out.size() + len > kMaxAssetBytes)
                return false;
            const size_t oldSize = out.size();
            out.resize(oldSize + len);
            if (!reader.readBytes(out.data() + oldSize, len))
                return false;
        } else if (btype == 1 || btype == 2) {
            HuffmanTable litLenTable, distTable;
            if (btype == 1) {
                std::array<uint8_t, 288> litLengths{};
                for (size_t i = 0; i <= 143; ++i)
                    litLengths[i] = 8;
                for (size_t i = 144; i <= 255; ++i)
                    litLengths[i] = 9;
                for (size_t i = 256; i <= 279; ++i)
                    litLengths[i] = 7;
                for (size_t i = 280; i <= 287; ++i)
                    litLengths[i] = 8;
                std::array<uint8_t, 32> distLengths{};
                distLengths.fill(5);
                if (!litLenTable.build(litLengths.data(), litLengths.size()) ||
                    !distTable.build(distLengths.data(), distLengths.size()))
                    return false;
            } else {
                uint32_t hlit = 0, hdist = 0, hclen = 0;
                if (!reader.readBits(5, hlit) || !reader.readBits(5, hdist) ||
                    !reader.readBits(4, hclen))
                    return false;
                hlit += 257;
                hdist += 1;
                hclen += 4;
                if (hlit > 286 || hdist > 30)
                    return false;
                std::array<uint8_t, 19> codeLengths{};
                for (uint32_t i = 0; i < hclen; ++i) {
                    uint32_t v = 0;
                    if (!reader.readBits(3, v))
                        return false;
                    codeLengths[kCodeOrder[i]] = static_cast<uint8_t>(v);
                }
                HuffmanTable codeTable;
                if (!codeTable.build(codeLengths.data(), codeLengths.size()))
                    return false;
                std::vector<uint8_t> lengths(hlit + hdist, 0);
                size_t idx = 0;
                while (idx < lengths.size()) {
                    uint16_t sym = 0;
                    if (!codeTable.decode(reader, sym))
                        return false;
                    if (sym < 16) {
                        lengths[idx++] = static_cast<uint8_t>(sym);
                    } else if (sym == 16) {
                        uint32_t rep = 0;
                        if (idx == 0 || !reader.readBits(2, rep))
                            return false;
                        rep += 3;
                        if (idx + rep > lengths.size())
                            return false;
                        const uint8_t prev = lengths[idx - 1];
                        for (uint32_t r = 0; r < rep; ++r)
                            lengths[idx++] = prev;
                    } else if (sym == 17 || sym == 18) {
                        uint32_t rep = 0;
                        if (!reader.readBits(sym == 17 ? 3 : 7, rep))
                            return false;
                        rep += (sym == 17 ? 3 : 11);
                        if (idx + rep > lengths.size())
                            return false;
                        idx += rep;
                    } else {
                        return false;
                    }
                }
                if (!litLenTable.build(lengths.data(), hlit) ||
                    !distTable.build(lengths.data() + hlit, hdist))
                    return false;
            }

            for (;;) {
                uint16_t sym = 0;
                if (!litLenTable.decode(reader, sym))
                    return false;
                if (sym < 256) {
                    if (out.size() + 1 > kMaxAssetBytes)
                        return false;
                    out.push_back(static_cast<uint8_t>(sym));
                } else if (sym == 256) {
                    break;
                } else if (sym <= 285) {
                    const unsigned lenIdx = sym - 257;
                    uint32_t extra = 0;
                    if (!reader.readBits(kLenExtra[lenIdx], extra))
                        return false;
                    const size_t length = kLenBase[lenIdx] + extra;
                    uint16_t distSym = 0;
                    if (!distTable.decode(reader, distSym) || distSym >= 30)
                        return false;
                    uint32_t distExtra = 0;
                    if (!reader.readBits(kDistExtra[distSym], distExtra))
                        return false;
                    const size_t distance = kDistBase[distSym] + distExtra;
                    if (distance == 0 || distance > out.size() ||
                        out.size() + length > kMaxAssetBytes)
                        return false;
                    for (size_t i = 0; i < length; ++i) {
                        out.push_back(out[out.size() - distance]);
                    }
                } else {
                    return false;
                }
            }
        } else {
            return false;
        }
    } while (!bfinal);

    return out.size() == expectedOut;
}

uint16_t readLe16(const uint8_t *p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t readLe32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

bool extractZipArchive(
    const std::vector<uint8_t> &zipBytes,
    std::unordered_map<std::string, std::vector<uint8_t>> &files,
    std::string &error) {
    if (zipBytes.size() < 22) {
        error = "invalid zip archive";
        return false;
    }
    const size_t minSearch =
        zipBytes.size() > 65557 ? zipBytes.size() - 65557 : 0;
    size_t eocd = zipBytes.size();
    for (size_t pos = zipBytes.size() - 22;; --pos) {
        if (readLe32(zipBytes.data() + pos) == 0x06054b50U) {
            eocd = pos;
            break;
        }
        if (pos == minSearch)
            break;
    }
    if (eocd == zipBytes.size()) {
        error = "missing zip central directory";
        return false;
    }
    const uint16_t totalEntries = readLe16(zipBytes.data() + eocd + 10);
    const uint32_t cdSize = readLe32(zipBytes.data() + eocd + 12);
    const uint32_t cdOffset = readLe32(zipBytes.data() + eocd + 16);
    if (totalEntries > kMaxZipEntries ||
        static_cast<uint64_t>(cdOffset) + cdSize > zipBytes.size()) {
        error = "zip archive exceeds limits";
        return false;
    }

    struct RawEntry {
        std::string path;
        std::vector<uint8_t> content;
    };
    std::vector<RawEntry> extracted;
    size_t totalUnpacked = 0;
    size_t cursor = cdOffset;
    for (uint16_t i = 0; i < totalEntries; ++i) {
        if (cursor + 46 > cdOffset + cdSize ||
            readLe32(zipBytes.data() + cursor) != 0x02014b50U) {
            error = "corrupted zip central header";
            return false;
        }
        const uint16_t method = readLe16(zipBytes.data() + cursor + 10);
        const uint32_t compSize = readLe32(zipBytes.data() + cursor + 20);
        const uint32_t uncompSize = readLe32(zipBytes.data() + cursor + 24);
        const uint16_t nameLen = readLe16(zipBytes.data() + cursor + 28);
        const uint16_t extraLen = readLe16(zipBytes.data() + cursor + 30);
        const uint16_t commentLen = readLe16(zipBytes.data() + cursor + 32);
        const uint32_t localOffset = readLe32(zipBytes.data() + cursor + 42);
        if (cursor + 46 + nameLen + extraLen + commentLen > cdOffset + cdSize) {
            error = "truncated zip entry";
            return false;
        }
        std::string rawName(
            reinterpret_cast<const char *>(zipBytes.data() + cursor + 46),
            nameLen);
        cursor += 46 + nameLen + extraLen + commentLen;

        if (rawName.empty() || rawName.back() == '/' || rawName.back() == '\\')
            continue;
        if (rawName.starts_with("__MACOSX/") ||
            rawName.find("/.DS_Store") != std::string::npos ||
            rawName == ".DS_Store")
            continue;

        const std::string clean = sanitizeAssetPath(rawName);
        if (clean.empty()) {
            error = "unsafe zip entry path";
            return false;
        }
        if (uncompSize > kMaxAssetBytes ||
            totalUnpacked + uncompSize > kMaxZipTotalBytes) {
            error = "zip unpacked size exceeds limit";
            return false;
        }
        if (static_cast<uint64_t>(localOffset) + 30 > zipBytes.size() ||
            readLe32(zipBytes.data() + localOffset) != 0x04034b50U) {
            error = "invalid zip local header";
            return false;
        }
        const uint16_t localNameLen =
            readLe16(zipBytes.data() + localOffset + 26);
        const uint16_t localExtraLen =
            readLe16(zipBytes.data() + localOffset + 28);
        const uint64_t dataOffset =
            static_cast<uint64_t>(localOffset) + 30 + localNameLen +
            localExtraLen;
        if (dataOffset + compSize > zipBytes.size()) {
            error = "truncated zip payload";
            return false;
        }
        std::vector<uint8_t> content;
        if (method == 0) {
            if (compSize != uncompSize) {
                error = "invalid stored zip size";
                return false;
            }
            content.assign(zipBytes.data() + dataOffset,
                           zipBytes.data() + dataOffset + compSize);
        } else if (method == 8) {
            if (!inflateRaw(zipBytes.data() + dataOffset, compSize, uncompSize,
                            content)) {
                error = "failed to inflate zip entry";
                return false;
            }
        } else {
            error = "unsupported zip compression method";
            return false;
        }
        totalUnpacked += content.size();
        extracted.push_back({std::move(clean), std::move(content)});
    }

    // Strip a single common top-level folder if every entry shares one.
    std::string commonPrefix;
    bool stripPrefix = !extracted.empty();
    for (const auto &item : extracted) {
        const auto slash = item.path.find('/');
        if (slash == std::string::npos) {
            stripPrefix = false;
            break;
        }
        const auto first = item.path.substr(0, slash + 1);
        if (commonPrefix.empty())
            commonPrefix = first;
        else if (commonPrefix != first) {
            stripPrefix = false;
            break;
        }
    }
    for (auto &item : extracted) {
        std::string key =
            stripPrefix ? item.path.substr(commonPrefix.size()) : item.path;
        if (!key.empty())
            files[toLowerAscii(key)] = std::move(item.content);
    }
    return true;
}

ptree defaultStyleTree() {
    ptree root;
    root.put("Basic.DefaultTheme", "macOS 26");

    auto fillMode = [](ptree &m) {
        m.put("OverrideDefault", "False");
        m.put("HighlightColor", "");
        m.put("HighlightHoverColor", "");
        m.put("HighlightTextColor", "#ffffff");
        m.put("HighlightTextPressColor", "#ffffff");
        m.put("HighlightLabelColor", "#ffffff");
        m.put("HighlightCommentColor", "#ffffff");
        m.put("HighlightMarkColor", "#ffffff");
        m.put("PanelColor", "rgba(247, 247, 247, 0.92)");
        m.put("TextColor", "#1f1f1f");
        m.put("LabelColor", "#767676");
        m.put("CommentColor", "#767676");
        m.put("PagingButtonColor", "#555555");
        m.put("DisabledPagingButtonColor", "#c8c8c8");
        m.put("AuxColor", "#1f1f1f");
        m.put("PreeditColorPreCaret", "#1f1f1f");
        m.put("PreeditColorCaret", "#0078d4");
        m.put("PreeditColorPostCaret", "#1f1f1f");
        m.put("BorderColor", "rgba(0, 0, 0, 0.14)");
        m.put("DividerColor", "rgba(0, 0, 0, 0.08)");
    };
    ptree light, dark;
    fillMode(light);
    fillMode(dark);
    dark.put("SameWithLightMode", "False");
    dark.put("PanelColor", "rgba(40, 40, 40, 0.92)");
    dark.put("TextColor", "#f3f3f3");
    dark.put("LabelColor", "#a8a8a8");
    dark.put("CommentColor", "#a8a8a8");
    dark.put("PagingButtonColor", "#e0e0e0");
    dark.put("DisabledPagingButtonColor", "#606060");
    dark.put("AuxColor", "#f3f3f3");
    dark.put("PreeditColorPreCaret", "#f3f3f3");
    dark.put("PreeditColorCaret", "#4cc2ff");
    dark.put("PreeditColorPostCaret", "#f3f3f3");
    dark.put("BorderColor", "rgba(255, 255, 255, 0.14)");
    dark.put("DividerColor", "rgba(255, 255, 255, 0.10)");
    root.add_child("LightMode", light);
    root.add_child("DarkMode", dark);

    root.put("Typography.VerticalCommentsAlignRight", "True");
    root.put("Typography.PagingButtonsStyle", "Arrow");

    root.put("ScrollMode.MaxRowCount", "6");
    root.put("ScrollMode.MaxColumnCount", "6");
    root.put("ScrollMode.ShowScrollBar", "True");
    root.put("ScrollMode.Animation", "False");

    root.put("Background.ImageUrl", "");
    root.put("Background.KeepPanelColorWhenHasImage", "False");
    root.put("Background.Blur", "False");
    root.put("Background.BlurRadius", "0");
    root.put("Background.Shadow", "True");

    auto defaultFonts = []() {
        ptree f;
        f.put("0", "Segoe UI");
        f.put("1", "Microsoft YaHei UI");
        f.put("2", "sans-serif");
        return f;
    };
    root.add_child("Font.TextFontFamily", defaultFonts());
    root.put("Font.TextFontSize", "16");
    root.put("Font.TextFontWeight", "400");
    root.add_child("Font.LabelFontFamily", defaultFonts());
    root.put("Font.LabelFontSize", "13");
    root.put("Font.LabelFontWeight", "400");
    root.add_child("Font.CommentFontFamily", defaultFonts());
    root.put("Font.CommentFontSize", "12");
    root.put("Font.CommentFontWeight", "400");
    root.add_child("Font.PreeditFontFamily", defaultFonts());
    root.put("Font.PreeditFontSize", "16");
    root.put("Font.PreeditFontWeight", "400");

    root.put("Caret.Style", "Static");
    root.put("Caret.Text", "");

    root.put("Highlight.MarkStyle", "None");
    root.put("Highlight.MarkText", "");
    root.put("Highlight.HoverBehavior", "None");

    root.put("Size.OverrideDefault", "False");
    root.put("Size.BorderWidth", "1");
    root.put("Size.BorderRadius", "10");
    root.put("Size.Margin", "4");
    root.put("Size.HighlightRadius", "6");
    root.put("Size.TopPadding", "5");
    root.put("Size.RightPadding", "9");
    root.put("Size.BottomPadding", "5");
    root.put("Size.LeftPadding", "9");
    root.put("Size.LabelTextGap", "6");
    root.put("Size.VerticalMinWidth", "180");
    root.put("Size.ScrollCellWidth", "65");
    root.put("Size.HorizontalDividerWidth", "0");

    root.put("Advanced.UserCss", "");
    return root;
}

std::string normalizeBool(std::string_view raw, std::string_view fallback) {
    const auto lower = toLowerAscii(trimAscii(raw));
    if (lower == "true" || lower == "1" || lower == "yes" || lower == "system")
        return "True";
    if (lower == "false" || lower == "0" || lower == "no" || lower == "none")
        return "False";
    return std::string(fallback);
}

std::string rewriteSkinUrl(std::string_view rawUrl) {
    auto trimmed = trimAscii(rawUrl);
    if (trimmed.empty())
        return {};
    const auto lower = toLowerAscii(trimmed);
    if (lower.starts_with("data:"))
        return trimmed;
    if (lower.starts_with("http://") || lower.starts_with("https://") ||
        lower.starts_with("ws://") || lower.starts_with("wss://") ||
        lower.starts_with("//")) {
        // Block external network URLs for privacy.
        return {};
    }
    if (lower.starts_with("fcitx://"))
        trimmed = trimmed.substr(8);
    const auto clean = sanitizeAssetPath(trimmed);
    if (clean.empty())
        return {};
    return "https://skin.fcitx.local/" + toLowerAscii(clean);
}

void mergeIniIntoStyle(const ptree &ini, ptree &style, LoadedSkin &out) {
    if (auto meta = ini.get_child_optional("Metadata")) {
        if (auto name = meta->get_optional<std::string>("Name"))
            out.info.name = trimAscii(*name);
        if (auto author = meta->get_optional<std::string>("Author"))
            out.info.author = trimAscii(*author);
        if (auto desc = meta->get_optional<std::string>("Description"))
            out.info.description = trimAscii(*desc);
    }

    auto copyKey = [&](const ptree &section, const char *key,
                       const std::string &dstPath, bool isBool = false) {
        if (auto val = section.get_optional<std::string>(key)) {
            if (isBool)
                style.put(dstPath,
                          normalizeBool(*val, style.get<std::string>(dstPath)));
            else
                style.put(dstPath, trimAscii(*val));
        }
    };

    if (auto basic = ini.get_child_optional("Basic")) {
        copyKey(*basic, "DefaultTheme", "Basic.DefaultTheme");
    }

    const char *colorKeys[] = {
        "HighlightColor",          "HighlightHoverColor",
        "HighlightTextColor",      "HighlightTextPressColor",
        "HighlightLabelColor",     "HighlightCommentColor",
        "HighlightMarkColor",      "PanelColor",
        "TextColor",               "LabelColor",
        "CommentColor",            "PagingButtonColor",
        "DisabledPagingButtonColor", "AuxColor",
        "PreeditColorPreCaret",    "PreeditColorCaret",
        "PreeditColorPostCaret",   "BorderColor",
        "DividerColor"};

    bool lightOverride = false;
    bool darkOverride = false;
    bool darkSame = false;

    if (auto light = ini.get_child_optional("LightMode")) {
        copyKey(*light, "OverrideDefault", "LightMode.OverrideDefault", true);
        lightOverride =
            style.get<std::string>("LightMode.OverrideDefault") == "True";
        for (const char *k : colorKeys)
            copyKey(*light, k, std::string("LightMode.") + k);
    }
    if (auto dark = ini.get_child_optional("DarkMode")) {
        copyKey(*dark, "OverrideDefault", "DarkMode.OverrideDefault", true);
        copyKey(*dark, "SameWithLightMode", "DarkMode.SameWithLightMode", true);
        darkOverride =
            style.get<std::string>("DarkMode.OverrideDefault") == "True";
        darkSame =
            style.get<std::string>("DarkMode.SameWithLightMode") == "True";
        for (const char *k : colorKeys)
            copyKey(*dark, k, std::string("DarkMode.") + k);
    }
    out.info.supportsLightDark =
        (!lightOverride && !darkOverride) ||
        (lightOverride && darkOverride && !darkSame);

    if (auto typo = ini.get_child_optional("Typography")) {
        copyKey(*typo, "VerticalCommentsAlignRight",
                "Typography.VerticalCommentsAlignRight", true);
        copyKey(*typo, "PagingButtonsStyle", "Typography.PagingButtonsStyle");
        if (auto layout = typo->get_optional<std::string>("Layout")) {
            const auto l = toLowerAscii(trimAscii(*layout));
            if (l == "horizontal" || l == "vertical")
                out.layoutOverride = l;
        }
    }
    if (auto scroll = ini.get_child_optional("ScrollMode")) {
        copyKey(*scroll, "MaxRowCount", "ScrollMode.MaxRowCount");
        copyKey(*scroll, "MaxColumnCount", "ScrollMode.MaxColumnCount");
        copyKey(*scroll, "ShowScrollBar", "ScrollMode.ShowScrollBar", true);
        copyKey(*scroll, "Animation", "ScrollMode.Animation", true);
    }
    if (auto bg = ini.get_child_optional("Background")) {
        if (auto img = bg->get_optional<std::string>("ImageUrl"))
            style.put("Background.ImageUrl", rewriteSkinUrl(*img));
        copyKey(*bg, "KeepPanelColorWhenHasImage",
                "Background.KeepPanelColorWhenHasImage", true);
        if (auto blur = bg->get_optional<std::string>("Blur")) {
            const auto b = toLowerAscii(trimAscii(*blur));
            // Offscreen layered rendering cannot blur desktop windows behind it;
            // keep subtle opacity fallback instead of transparent knockout.
            style.put("Background.Blur",
                      (b == "true" || b == "blur") ? "True" : "False");
        }
        copyKey(*bg, "BlurRadius", "Background.BlurRadius");
        copyKey(*bg, "Shadow", "Background.Shadow", true);
    }
    if (auto font = ini.get_child_optional("Font")) {
        for (const char *prefix :
             {"Text", "Label", "Comment", "Preedit"}) {
            const std::string sizeKey = std::string(prefix) + "FontSize";
            const std::string weightKey = std::string(prefix) + "FontWeight";
            const std::string famKey = std::string(prefix) + "FontFamily";
            copyKey(*font, sizeKey.c_str(), "Font." + sizeKey);
            copyKey(*font, weightKey.c_str(), "Font." + weightKey);
            if (auto famStr = font->get_optional<std::string>(famKey)) {
                const auto trimmed = trimAscii(*famStr);
                if (!trimmed.empty()) {
                    ptree fam;
                    fam.put("0", trimmed);
                    fam.put("1", "Segoe UI");
                    fam.put("2", "Microsoft YaHei UI");
                    fam.put("3", "sans-serif");
                    style.put_child("Font." + famKey, fam);
                }
            }
        }
    }
    for (const char *prefix : {"Text", "Label", "Comment", "Preedit"}) {
        const std::string secName = std::string("Font/") + prefix + "FontFamily";
        if (auto famSec = ini.get_child_optional(secName)) {
            ptree fam;
            for (const auto &[k, v] : *famSec)
                fam.put(k, trimAscii(v.get_value<std::string>()));
            if (!fam.empty())
                style.put_child(std::string("Font.") + prefix + "FontFamily",
                                fam);
        }
    }
    if (auto caret = ini.get_child_optional("Caret")) {
        // Keep static caret in offscreen mode to avoid idle 500ms repaints.
        if (auto st = caret->get_optional<std::string>("Style")) {
            const auto v = trimAscii(*st);
            style.put("Caret.Style", v == "Text" ? "Text" : "Static");
        }
        copyKey(*caret, "Text", "Caret.Text");
    }
    if (auto hl = ini.get_child_optional("Highlight")) {
        copyKey(*hl, "MarkStyle", "Highlight.MarkStyle");
        copyKey(*hl, "MarkText", "Highlight.MarkText");
        copyKey(*hl, "HoverBehavior", "Highlight.HoverBehavior");
    }
    if (auto sz = ini.get_child_optional("Size")) {
        copyKey(*sz, "OverrideDefault", "Size.OverrideDefault", true);
        for (const char *k :
             {"BorderWidth", "BorderRadius", "Margin", "HighlightRadius",
              "TopPadding", "RightPadding", "BottomPadding", "LeftPadding",
              "LabelTextGap", "VerticalMinWidth", "ScrollCellWidth",
              "HorizontalDividerWidth"}) {
            copyKey(*sz, k, std::string("Size.") + k);
        }
    }
    if (auto adv = ini.get_child_optional("Advanced")) {
        if (auto cssRef = adv->get_optional<std::string>("UserCss")) {
            const auto clean = sanitizeAssetPath(trimAscii(*cssRef));
            if (!clean.empty()) {
                const auto it = out.assets.find(toLowerAscii(clean));
                if (it != out.assets.end()) {
                    out.userCss.append(
                        reinterpret_cast<const char *>(it->second.data()),
                        it->second.size());
                    out.userCss.push_back('\n');
                }
            }
        }
    }
}

bool hasRecognizedMacosIniSection(const ptree &ini) {
    for (const char *sec :
         {"Basic", "LightMode", "DarkMode", "Typography", "ScrollMode",
          "Background", "Font", "Caret", "Highlight", "Size", "Advanced"}) {
        if (ini.get_child_optional(sec))
            return true;
    }
    return false;
}

void mergeJsonTree(const ptree &src, ptree &dst) {
    if (src.empty()) {
        dst.put_value(src.get_value<std::string>());
        return;
    }
    for (const auto &[key, child] : src) {
        if (child.empty()) {
            dst.put(ptree::path_type(key, '\0'),
                    child.get_value<std::string>());
        } else {
            ptree sub;
            if (auto existing =
                    dst.get_child_optional(ptree::path_type(key, '\0'))) {
                sub = *existing;
            }
            mergeJsonTree(child, sub);
            dst.put_child(ptree::path_type(key, '\0'), sub);
        }
    }
}

std::string sanitizeCssExternalUrls(std::string_view css) {
    // Rewrite or strip external http(s):// URLs inside url(...) while keeping
    // relative skin assets and data: URIs intact.
    std::string out;
    out.reserve(css.size());
    size_t pos = 0;
    const std::string lower = toLowerAscii(css);
    while (pos < css.size()) {
        if (lower.compare(pos, 7, "http://") == 0 ||
            lower.compare(pos, 8, "https://") == 0) {
            out += "about:blank";
            while (pos < css.size() && css[pos] != ')' && css[pos] != '"' &&
                   css[pos] != '\'' &&
                   static_cast<unsigned char>(css[pos]) > 0x20) {
                ++pos;
            }
            continue;
        }
        out.push_back(css[pos++]);
    }
    return out;
}

std::string serializeStyleJson(const ptree &style) {
    std::ostringstream oss;
    boost::property_tree::write_json(oss, style, false);
    const std::string raw = oss.str();
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\\' && i + 1 < raw.size() && raw[i + 1] == '/') {
            out.push_back('/');
            ++i;
            continue;
        }
        out.push_back(raw[i]);
    }
    return out;
}

bool parseSkinFromAssets(
    const std::string &id, ipc::SkinSource source,
    std::unordered_map<std::string, std::vector<uint8_t>> &&assets,
    LoadedSkin &out) {
    out = {};
    out.info.id = id;
    out.info.name = id;
    out.info.source = source;
    out.info.status = ipc::SkinStatus::Invalid;
    out.assets = std::move(assets);

    ptree style = defaultStyleTree();
    bool recognized = false;

    const std::string idConf = toLowerAscii(id) + ".conf";
    const std::string idJson = toLowerAscii(id) + ".json";
    std::string confKey;
    for (const auto &candidate :
         {std::string("theme.conf"), idConf, std::string("skin.conf")}) {
        if (out.assets.contains(candidate)) {
            confKey = candidate;
            break;
        }
    }
    if (confKey.empty()) {
        for (const auto &[k, _] : out.assets) {
            if (k.find('/') == std::string::npos && k.ends_with(".conf")) {
                confKey = k;
                break;
            }
        }
    }

    if (!confKey.empty()) {
        const auto &bytes = out.assets.at(confKey);
        if (bytes.size() > kMaxSkinConfigBytes) {
            out.info.error = "skin configuration too large";
            return false;
        }
        try {
            std::istringstream iss(std::string(
                reinterpret_cast<const char *>(bytes.data()), bytes.size()));
            ptree ini;
            boost::property_tree::read_ini(iss, ini);
            if (!hasRecognizedMacosIniSection(ini)) {
                out.info.error = "unsupported .conf skin format";
                return false;
            }
            mergeIniIntoStyle(ini, style, out);
            recognized = true;
        } catch (...) {
            out.info.error = "invalid INI syntax";
            return false;
        }
    }

    std::string jsonKey;
    for (const auto &candidate :
         {std::string("style.json"), std::string("theme.json"), idJson,
          std::string("manifest.json")}) {
        if (out.assets.contains(candidate)) {
            jsonKey = candidate;
            break;
        }
    }
    if (!jsonKey.empty()) {
        const auto &bytes = out.assets.at(jsonKey);
        if (bytes.size() > kMaxSkinConfigBytes) {
            out.info.error = "skin JSON too large";
            return false;
        }
        try {
            std::istringstream iss(std::string(
                reinterpret_cast<const char *>(bytes.data()), bytes.size()));
            ptree json;
            boost::property_tree::read_json(iss, json);
            if (auto name = json.get_optional<std::string>("Metadata.Name"))
                out.info.name = trimAscii(*name);
            else if (auto name2 = json.get_optional<std::string>("name"))
                out.info.name = trimAscii(*name2);
            if (auto author = json.get_optional<std::string>("Metadata.Author"))
                out.info.author = trimAscii(*author);
            else if (auto author2 = json.get_optional<std::string>("author"))
                out.info.author = trimAscii(*author2);
            if (auto desc =
                    json.get_optional<std::string>("Metadata.Description"))
                out.info.description = trimAscii(*desc);
            else if (auto desc2 = json.get_optional<std::string>("description"))
                out.info.description = trimAscii(*desc2);

            const ptree &styleNode =
                json.get_child_optional("style") ? json.get_child("style") : json;
            if (styleNode.get_child_optional("LightMode") ||
                styleNode.get_child_optional("DarkMode") ||
                styleNode.get_child_optional("Basic") ||
                styleNode.get_child_optional("Size") ||
                styleNode.get_child_optional("Font")) {
                mergeJsonTree(styleNode, style);
                if (auto img = style.get_optional<std::string>(
                        "Background.ImageUrl")) {
                    style.put("Background.ImageUrl", rewriteSkinUrl(*img));
                }
                style.put("Caret.Style",
                          style.get<std::string>("Caret.Style", "Static") ==
                                  "Text"
                              ? "Text"
                              : "Static");
                const bool lightOv =
                    style.get<std::string>("LightMode.OverrideDefault",
                                           "False") == "True";
                const bool darkOv =
                    style.get<std::string>("DarkMode.OverrideDefault",
                                           "False") == "True";
                const bool darkSame =
                    style.get<std::string>("DarkMode.SameWithLightMode",
                                           "False") == "True";
                out.info.supportsLightDark =
                    (!lightOv && !darkOv) || (lightOv && darkOv && !darkSame);
                recognized = true;
            } else if (jsonKey != "manifest.json") {
                out.info.error = "unrecognized JSON skin schema";
                return false;
            } else if (json.get_optional<std::string>("name") ||
                       json.get_optional<std::string>("css")) {
                if (auto cssFile = json.get_optional<std::string>("css")) {
                    const auto clean = sanitizeAssetPath(trimAscii(*cssFile));
                    const auto it = out.assets.find(toLowerAscii(clean));
                    if (it != out.assets.end()) {
                        out.userCss.append(
                            reinterpret_cast<const char *>(it->second.data()),
                            it->second.size());
                        out.userCss.push_back('\n');
                        recognized = true;
                    }
                }
            }
        } catch (...) {
            out.info.error = "invalid JSON syntax";
            return false;
        }
    }

    for (const char *cssName : {"user.css", "style.css"}) {
        const auto it = out.assets.find(cssName);
        if (it != out.assets.end()) {
            if (it->second.size() > kMaxSkinConfigBytes) {
                out.info.error = "CSS file too large";
                return false;
            }
            out.userCss.append(
                reinterpret_cast<const char *>(it->second.data()),
                it->second.size());
            out.userCss.push_back('\n');
            recognized = true;
        }
    }

    if (!recognized) {
        out.info.error = "missing skin configuration (.conf, .json or .css)";
        return false;
    }

    if (!out.userCss.empty()) {
        out.userCss = sanitizeCssExternalUrls(out.userCss);
        const uint8_t *raw =
            reinterpret_cast<const uint8_t *>(out.userCss.data());
        out.assets["__user__.css"] =
            std::vector<uint8_t>(raw, raw + out.userCss.size());
        style.put("Advanced.UserCss", "https://skin.fcitx.local/__user__.css");
    } else {
        style.put("Advanced.UserCss", "");
    }

    if (!recognized)
        return false;
    if (out.info.supportsLightDark == false && out.assets.size() == 1 &&
        out.assets.contains("__user__.css")) {
        out.info.supportsLightDark =
            out.userCss.find("fcitx-dark") != std::string::npos;
    }

    out.styleJson = serializeStyleJson(style);
    out.info.status = ipc::SkinStatus::Valid;
    out.info.error.clear();
    return true;
}

bool loadSkinCandidateFromPath(const fs::path &entryPath, const std::string &id,
                               ipc::SkinSource source, LoadedSkin &out) {
    std::error_code ec;
    if (fs::is_directory(entryPath, ec)) {
        std::unordered_map<std::string, std::vector<uint8_t>> assets;
        size_t totalBytes = 0;
        size_t count = 0;
        for (fs::recursive_directory_iterator
                 it(entryPath, fs::directory_options::skip_permission_denied,
                    ec),
             end;
             !ec && it != end; it.increment(ec)) {
            if (it.depth() > 4) {
                it.disable_recursion_pending();
                continue;
            }
            std::error_code stEc;
            if (!it->is_regular_file(stEc))
                continue;
            if (++count > kMaxZipEntries) {
                out.info = {id, id, {}, {}, source, ipc::SkinStatus::Invalid,
                            false, "too many files in skin directory"};
                return false;
            }
            const auto rel = fs::relative(it->path(), entryPath, stEc);
            if (stEc)
                continue;
            const auto clean = sanitizeAssetPath(pathToUtf8(rel));
            if (clean.empty())
                continue;
            std::vector<uint8_t> bytes;
            if (!readFileBytes(it->path(), kMaxAssetBytes, bytes))
                continue;
            totalBytes += bytes.size();
            if (totalBytes > kMaxZipTotalBytes) {
                out.info = {id, id, {}, {}, source, ipc::SkinStatus::Invalid,
                            false, "skin directory exceeds size limit"};
                return false;
            }
            assets[toLowerAscii(clean)] = std::move(bytes);
        }
        return parseSkinFromAssets(id, source, std::move(assets), out);
    }

    if (fs::is_regular_file(entryPath, ec)) {
        const auto ext = toLowerAscii(pathToUtf8(entryPath.extension()));
        if (ext == ".zip") {
            std::vector<uint8_t> zipBytes;
            if (!readFileBytes(entryPath, kMaxZipTotalBytes, zipBytes)) {
                out.info = {id, id, {}, {}, source, ipc::SkinStatus::Invalid,
                            false, "cannot read .zip skin archive"};
                return false;
            }
            std::unordered_map<std::string, std::vector<uint8_t>> assets;
            std::string err;
            if (!extractZipArchive(zipBytes, assets, err)) {
                out.info = {id, id, {}, {}, source, ipc::SkinStatus::Invalid,
                            false, err};
                return false;
            }
            return parseSkinFromAssets(id, source, std::move(assets), out);
        }
        if (ext == ".conf" || ext == ".json" || ext == ".css") {
            std::vector<uint8_t> bytes;
            if (!readFileBytes(entryPath, kMaxSkinConfigBytes, bytes)) {
                out.info = {id, id, {}, {}, source, ipc::SkinStatus::Invalid,
                            false, "cannot read skin file"};
                return false;
            }
            std::unordered_map<std::string, std::vector<uint8_t>> assets;
            const std::string key = ext == ".conf"   ? "theme.conf"
                                    : ext == ".json" ? "style.json"
                                                     : "user.css";
            assets[key] = std::move(bytes);
            return parseSkinFromAssets(id, source, std::move(assets), out);
        }
    }
    return false;
}

struct CandidateEntry {
    std::string id;
    fs::path path;
    ipc::SkinSource source;
    int priority = 0; // Directory (3) > .zip (2) > single file (1)
};

void collectDirectoryCandidates(
    const fs::path &dir, ipc::SkinSource source,
    std::map<std::string, CandidateEntry, std::less<>> &entries) {
    if (dir.empty())
        return;
    std::error_code ec;
    if (!fs::is_directory(dir, ec))
        return;
    for (fs::directory_iterator
             it(dir, fs::directory_options::skip_permission_denied, ec),
         end;
         !ec && it != end; it.increment(ec)) {
        std::error_code stEc;
        const auto &p = it->path();
        std::string id;
        int priority = 0;
        if (it->is_directory(stEc)) {
            id = pathToUtf8(p.filename());
            priority = 3;
        } else if (it->is_regular_file(stEc)) {
            const auto ext = toLowerAscii(pathToUtf8(p.extension()));
            if (ext == ".zip") {
                id = pathToUtf8(p.stem());
                priority = 2;
            } else if (ext == ".conf" || ext == ".json" || ext == ".css") {
                id = pathToUtf8(p.stem());
                priority = 1;
            }
        }
        if (!priority || !ipc::validSkinId(id))
            continue;
        auto existing = entries.find(id);
        if (existing == entries.end() ||
            (source == ipc::SkinSource::User &&
             existing->second.source == ipc::SkinSource::Builtin) ||
            (existing->second.source == source &&
             priority > existing->second.priority)) {
            entries[id] = {id, p, source, priority};
        }
    }
}

LoadedSkin syntheticFallbackSkin() {
    LoadedSkin skin;
    skin.info.id = std::string(ipc::kDefaultSkinId);
    skin.info.name = "Windows 11 Fluent";
    skin.info.author = "Fcitx5";
    skin.info.description = "Built-in adaptive WebView skin";
    skin.info.source = ipc::SkinSource::Builtin;
    skin.info.status = ipc::SkinStatus::Valid;
    skin.info.supportsLightDark = true;
    skin.styleJson = serializeStyleJson(defaultStyleTree());
    return skin;
}

} // namespace

std::string sanitizeAssetPath(std::string_view rawPath) {
    if (const auto q = rawPath.find('?'); q != std::string_view::npos)
        rawPath = rawPath.substr(0, q);
    if (const auto h = rawPath.find('#'); h != std::string_view::npos)
        rawPath = rawPath.substr(0, h);

    std::string normalized;
    normalized.reserve(rawPath.size());
    for (size_t i = 0; i < rawPath.size(); ++i) {
        char c = rawPath[i];
        if (c == '%' && i + 2 < rawPath.size()) {
            auto hexVal = [](char h) -> int {
                if (h >= '0' && h <= '9')
                    return h - '0';
                if (h >= 'a' && h <= 'f')
                    return h - 'a' + 10;
                if (h >= 'A' && h <= 'F')
                    return h - 'A' + 10;
                return -1;
            };
            const int hi = hexVal(rawPath[i + 1]);
            const int lo = hexVal(rawPath[i + 2]);
            if (hi >= 0 && lo >= 0) {
                c = static_cast<char>((hi << 4) | lo);
                i += 2;
            }
        }
        if (c == '\\')
            c = '/';
        if (static_cast<unsigned char>(c) < 0x20 || c == ':' || c == '*' ||
            c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
            return {};
        normalized.push_back(c);
    }
    while (!normalized.empty() && normalized.front() == '/')
        normalized.erase(normalized.begin());
    while (normalized.starts_with("./"))
        normalized.erase(0, 2);
    if (normalized.empty() || normalized == "." || normalized == "..")
        return {};
    size_t start = 0;
    std::string clean;
    while (start <= normalized.size()) {
        const auto slash = normalized.find('/', start);
        const auto seg =
            normalized.substr(start, slash == std::string::npos
                                         ? std::string::npos
                                         : slash - start);
        if (seg.empty() || seg == ".") {
            if (slash == std::string::npos)
                break;
            start = slash + 1;
            continue;
        }
        if (seg == "..")
            return {};
        if (!clean.empty())
            clean.push_back('/');
        clean += seg;
        if (slash == std::string::npos)
            break;
        start = slash + 1;
    }
    return clean;
}

std::string guessMimeType(std::string_view path) {
    const auto lower = toLowerAscii(path);
    if (lower.ends_with(".html") || lower.ends_with(".htm"))
        return "text/html; charset=utf-8";
    if (lower.ends_with(".css"))
        return "text/css; charset=utf-8";
    if (lower.ends_with(".js") || lower.ends_with(".mjs"))
        return "text/javascript; charset=utf-8";
    if (lower.ends_with(".json"))
        return "application/json; charset=utf-8";
    if (lower.ends_with(".svg"))
        return "image/svg+xml";
    if (lower.ends_with(".png"))
        return "image/png";
    if (lower.ends_with(".jpg") || lower.ends_with(".jpeg"))
        return "image/jpeg";
    if (lower.ends_with(".webp"))
        return "image/webp";
    if (lower.ends_with(".gif"))
        return "image/gif";
    if (lower.ends_with(".woff2"))
        return "font/woff2";
    if (lower.ends_with(".woff"))
        return "font/woff";
    if (lower.ends_with(".ttf"))
        return "font/ttf";
    if (lower.ends_with(".otf"))
        return "font/otf";
    return "application/octet-stream";
}

fs::path defaultBuiltinSkinDirectory() {
    std::wstring modulePath(32768, L'\0');
    const auto len = GetModuleFileNameW(nullptr, modulePath.data(),
                                        static_cast<DWORD>(modulePath.size()));
    if (!len || len >= modulePath.size())
        return {};
    modulePath.resize(len);
    return fs::path(modulePath).parent_path().parent_path() / "share" /
           "fcitx5" / "skins";
}

fs::path defaultUserSkinDirectory() {
#ifdef FCITX5_UI_TEST
    wchar_t testRoot[32768]{};
    const DWORD testLen = GetEnvironmentVariableW(
        L"FCITX5_TEST_USER_ROOT", testRoot,
        static_cast<DWORD>(std::size(testRoot)));
    if (testLen > 0 && testLen < std::size(testRoot)) {
        return fs::path(testRoot) / "roaming" / "Fcitx5" / "skins";
    }
#endif
    PWSTR roaming = nullptr;
    const auto hr = SHGetKnownFolderPath(FOLDERID_RoamingAppData,
                                         KF_FLAG_DONT_VERIFY, nullptr, &roaming);
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> guard(roaming,
                                                             &CoTaskMemFree);
    if (FAILED(hr) || !roaming)
        return {};
    return fs::path(roaming) / "Fcitx5" / "skins";
}

std::vector<ipc::SkinInfo> discoverSkins(const fs::path &builtinDir,
                                         const fs::path &userDir,
                                         std::string_view activeSkinId) {
    std::map<std::string, CandidateEntry, std::less<>> entries;
    collectDirectoryCandidates(builtinDir, ipc::SkinSource::Builtin, entries);
    collectDirectoryCandidates(userDir, ipc::SkinSource::User, entries);

    std::vector<ipc::SkinInfo> result;
    bool hasDefault = false;
    for (const auto &[id, entry] : entries) {
        LoadedSkin loaded;
        loadSkinCandidateFromPath(entry.path, id, entry.source, loaded);
        if (loaded.info.status == ipc::SkinStatus::Valid &&
            loaded.info.id == activeSkinId) {
            loaded.info.status = ipc::SkinStatus::Active;
        }
        if (id == ipc::kDefaultSkinId)
            hasDefault = true;
        result.push_back(std::move(loaded.info));
    }
    if (!hasDefault) {
        auto fallback = syntheticFallbackSkin().info;
        if (fallback.id == activeSkinId)
            fallback.status = ipc::SkinStatus::Active;
        result.insert(result.begin(), std::move(fallback));
    }
    return result;
}

LoadedSkin loadSkin(const fs::path &builtinDir, const fs::path &userDir,
                    std::string_view requestedSkinId, bool *usedFallback) {
    if (usedFallback)
        *usedFallback = false;
    std::map<std::string, CandidateEntry, std::less<>> entries;
    collectDirectoryCandidates(builtinDir, ipc::SkinSource::Builtin, entries);
    collectDirectoryCandidates(userDir, ipc::SkinSource::User, entries);

    if (ipc::validSkinId(requestedSkinId)) {
        auto it = entries.find(std::string(requestedSkinId));
        if (it != entries.end()) {
            LoadedSkin skin;
            if (loadSkinCandidateFromPath(it->second.path, it->second.id,
                                          it->second.source, skin)) {
                skin.info.status = ipc::SkinStatus::Active;
                return skin;
            }
        }
    }

    if (usedFallback && requestedSkinId != ipc::kDefaultSkinId)
        *usedFallback = true;

    auto defIt = entries.find(std::string(ipc::kDefaultSkinId));
    if (defIt != entries.end()) {
        LoadedSkin skin;
        if (loadSkinCandidateFromPath(defIt->second.path, defIt->second.id,
                                      defIt->second.source, skin)) {
            skin.info.status = ipc::SkinStatus::Active;
            return skin;
        }
    }
    if (usedFallback)
        *usedFallback = true;
    auto fallback = syntheticFallbackSkin();
    fallback.info.status = ipc::SkinStatus::Active;
    return fallback;
}

} // namespace fcitx::win32::skin
