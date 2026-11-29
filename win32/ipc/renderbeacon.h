#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace fcitx::win32::ipc {

// 12 solid 4x4 CSS-pixel opaque blocks at (0, 0) carry 36 bytes (3 bytes/block).
// Sampling the center of each scaled block avoids subpixel interpolation at any
// fractional DPI scale (100%, 125%, 150%, 175%, 200%, 300%).
constexpr uint32_t kBeaconBlockCount = 12;
constexpr uint32_t kBeaconBlockCssSize = 4;
constexpr uint32_t kBeaconStageTopCssPx = 16;

struct BeaconPayload {
    uint64_t generationLow48 = 0;
    uint32_t skinRevisionLow24 = 0;
    uint16_t cropX = 0;
    uint16_t cropY = 0;
    uint16_t cropW = 0;
    uint16_t cropH = 0;
    int16_t insetLeft = 0;
    int16_t insetTop = 0;
    int16_t insetRight = 0;
    int16_t insetBottom = 0;
    uint16_t dpi = 96;
    uint8_t flags = 0;
    bool operator==(const BeaconPayload &) const = default;
};

constexpr uint16_t beaconCrc16(const uint8_t *data, size_t length) {
    uint16_t crc = 0xffffU;
    for (size_t i = 0; i < length; ++i) {
        crc ^= static_cast<uint16_t>(data[i]) << 8;
        for (int b = 0; b < 8; ++b) {
            if (crc & 0x8000U)
                crc = static_cast<uint16_t>((crc << 1) ^ 0x1021U);
            else
                crc = static_cast<uint16_t>(crc << 1);
        }
    }
    return crc;
}

inline std::array<uint8_t, 36> encodeBeaconBytes(const BeaconPayload &p) {
    std::array<uint8_t, 36> b{};
    b[0] = 0x46; // 'F'
    b[1] = 0x53; // 'S'
    b[2] = 0x52; // 'R'
    for (int i = 0; i < 6; ++i)
        b[3 + i] = static_cast<uint8_t>((p.generationLow48 >> (i * 8)) & 0xffU);
    b[9] = static_cast<uint8_t>(p.skinRevisionLow24 & 0xffU);
    b[10] = static_cast<uint8_t>((p.skinRevisionLow24 >> 8) & 0xffU);
    b[11] = static_cast<uint8_t>((p.skinRevisionLow24 >> 16) & 0xffU);
    b[12] = static_cast<uint8_t>(p.cropX & 0xffU);
    b[13] = static_cast<uint8_t>((p.cropX >> 8) & 0xffU);
    b[14] = static_cast<uint8_t>(p.cropY & 0xffU);
    b[15] = static_cast<uint8_t>((p.cropY >> 8) & 0xffU);
    b[16] = static_cast<uint8_t>(p.cropW & 0xffU);
    b[17] = static_cast<uint8_t>((p.cropW >> 8) & 0xffU);
    b[18] = static_cast<uint8_t>(p.cropH & 0xffU);
    b[19] = static_cast<uint8_t>((p.cropH >> 8) & 0xffU);
    const auto uL = static_cast<uint16_t>(p.insetLeft);
    const auto uT = static_cast<uint16_t>(p.insetTop);
    const auto uR = static_cast<uint16_t>(p.insetRight);
    const auto uB = static_cast<uint16_t>(p.insetBottom);
    b[20] = static_cast<uint8_t>(uL & 0xffU);
    b[21] = static_cast<uint8_t>((uL >> 8) & 0xffU);
    b[22] = static_cast<uint8_t>(uT & 0xffU);
    b[23] = static_cast<uint8_t>((uT >> 8) & 0xffU);
    b[24] = static_cast<uint8_t>(uR & 0xffU);
    b[25] = static_cast<uint8_t>((uR >> 8) & 0xffU);
    b[26] = static_cast<uint8_t>(uB & 0xffU);
    b[27] = static_cast<uint8_t>((uB >> 8) & 0xffU);
    b[28] = static_cast<uint8_t>(p.dpi & 0xffU);
    b[29] = static_cast<uint8_t>((p.dpi >> 8) & 0xffU);
    b[30] = p.flags;
    const uint16_t crc = beaconCrc16(b.data(), 31);
    b[31] = static_cast<uint8_t>(crc & 0xffU);
    b[32] = static_cast<uint8_t>((crc >> 8) & 0xffU);
    b[33] = 0x52; // 'R'
    b[34] = 0x53; // 'S'
    b[35] = 0x46; // 'F'
    return b;
}

inline bool decodeBeaconBytes(const std::array<uint8_t, 36> &b,
                              BeaconPayload &out) {
    if (b[0] != 0x46 || b[1] != 0x53 || b[2] != 0x52 || b[33] != 0x52 ||
        b[34] != 0x53 || b[35] != 0x46) {
        return false;
    }
    const uint16_t expectedCrc =
        static_cast<uint16_t>(b[31]) | (static_cast<uint16_t>(b[32]) << 8);
    if (beaconCrc16(b.data(), 31) != expectedCrc)
        return false;

    BeaconPayload p;
    for (int i = 0; i < 6; ++i)
        p.generationLow48 |= static_cast<uint64_t>(b[3 + i]) << (i * 8);
    p.skinRevisionLow24 = static_cast<uint32_t>(b[9]) |
                          (static_cast<uint32_t>(b[10]) << 8) |
                          (static_cast<uint32_t>(b[11]) << 16);
    p.cropX =
        static_cast<uint16_t>(b[12]) | (static_cast<uint16_t>(b[13]) << 8);
    p.cropY =
        static_cast<uint16_t>(b[14]) | (static_cast<uint16_t>(b[15]) << 8);
    p.cropW =
        static_cast<uint16_t>(b[16]) | (static_cast<uint16_t>(b[17]) << 8);
    p.cropH =
        static_cast<uint16_t>(b[18]) | (static_cast<uint16_t>(b[19]) << 8);
    p.insetLeft = static_cast<int16_t>(static_cast<uint16_t>(b[20]) |
                                       (static_cast<uint16_t>(b[21]) << 8));
    p.insetTop = static_cast<int16_t>(static_cast<uint16_t>(b[22]) |
                                      (static_cast<uint16_t>(b[23]) << 8));
    p.insetRight = static_cast<int16_t>(static_cast<uint16_t>(b[24]) |
                                        (static_cast<uint16_t>(b[25]) << 8));
    p.insetBottom = static_cast<int16_t>(static_cast<uint16_t>(b[26]) |
                                         (static_cast<uint16_t>(b[27]) << 8));
    p.dpi = static_cast<uint16_t>(b[28]) | (static_cast<uint16_t>(b[29]) << 8);
    p.flags = b[30];
    if (p.cropW == 0 || p.cropH == 0 || p.dpi == 0)
        return false;
    out = p;
    return true;
}

// Extract the 12 beacon blocks from a BGRA8 row strip mapped from GPU staging.
inline bool decodeBeaconFromBgraStrip(const uint8_t *stripData,
                                      uint32_t stripStrideBytes,
                                      uint32_t stripWidthPx,
                                      uint32_t stripHeightPx, double dpiScale,
                                      BeaconPayload &out) {
    if (!stripData || dpiScale <= 0.25 || stripHeightPx == 0)
        return false;
    const auto sampleY =
        static_cast<uint32_t>(std::floor(2.0 * dpiScale));
    if (sampleY >= stripHeightPx)
        return false;
    const uint8_t *row =
        stripData + static_cast<size_t>(sampleY) * stripStrideBytes;
    std::array<uint8_t, 36> bytes{};
    for (uint32_t i = 0; i < kBeaconBlockCount; ++i) {
        const auto sampleX = static_cast<uint32_t>(
            std::floor((static_cast<double>(i * kBeaconBlockCssSize) + 2.0) *
                       dpiScale));
        if (sampleX >= stripWidthPx)
            return false;
        const uint8_t *px = row + static_cast<size_t>(sampleX) * 4U;
        // BGRA8: px[0]=B, px[1]=G, px[2]=R, px[3]=A (must be fully opaque 255).
        if (px[3] != 255)
            return false;
        bytes[i * 3 + 0] = px[2]; // R
        bytes[i * 3 + 1] = px[1]; // G
        bytes[i * 3 + 2] = px[0]; // B
    }
    return decodeBeaconBytes(bytes, out);
}

} // namespace fcitx::win32::ipc
