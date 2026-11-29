#include "../ipc/renderbeacon.h"
#include <cassert>
#include <cmath>
#include <vector>

using namespace fcitx::win32::ipc;

int main() {
    BeaconPayload src;
    src.generationLow48 = 0x123456789abcULL;
    src.skinRevisionLow24 = 0x556677U;
    src.cropX = 12;
    src.cropY = 24;
    src.cropW = 420;
    src.cropH = 68;
    src.insetLeft = 25;
    src.insetTop = 25;
    src.insetRight = 25;
    src.insetBottom = 30;
    src.dpi = 144;
    src.flags = 1;

    const auto encoded = encodeBeaconBytes(src);
    BeaconPayload decoded;
    assert(decodeBeaconBytes(encoded, decoded) && decoded == src);

    auto corrupted = encoded;
    corrupted[16] ^= 0x01;
    assert(!decodeBeaconBytes(corrupted, decoded));

    // Verify subpixel-safe center sampling across 100%, 125%, 150%, 175%, 200%, 300% DPI.
    for (uint16_t dpi : {uint16_t(96), uint16_t(120), uint16_t(144),
                         uint16_t(168), uint16_t(192), uint16_t(288)}) {
        BeaconPayload p = src;
        p.dpi = dpi;
        const auto bytes = encodeBeaconBytes(p);
        const double scale = static_cast<double>(dpi) / 96.0;
        const uint32_t stripW = 256;
        const uint32_t stripH = 24;
        std::vector<uint8_t> strip(stripW * stripH * 4, 0);

        for (uint32_t block = 0; block < kBeaconBlockCount; ++block) {
            const uint8_t r = bytes[block * 3 + 0];
            const uint8_t g = bytes[block * 3 + 1];
            const uint8_t b = bytes[block * 3 + 2];
            const uint32_t x0 = static_cast<uint32_t>(
                std::floor(static_cast<double>(block * 4) * scale));
            const uint32_t x1 = static_cast<uint32_t>(
                std::ceil(static_cast<double>((block + 1) * 4) * scale));
            const uint32_t y1 =
                static_cast<uint32_t>(std::ceil(4.0 * scale));
            for (uint32_t y = 0; y < y1 && y < stripH; ++y) {
                for (uint32_t x = x0; x < x1 && x < stripW; ++x) {
                    uint8_t *px = strip.data() + (y * stripW + x) * 4;
                    px[0] = b;
                    px[1] = g;
                    px[2] = r;
                    px[3] = 255;
                }
            }
        }

        BeaconPayload out;
        assert(decodeBeaconFromBgraStrip(strip.data(), stripW * 4, stripW,
                                         stripH, scale, out) &&
               out == p);
    }
    return 0;
}
