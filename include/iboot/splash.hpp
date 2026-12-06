#pragma once

// The boot screen (Figma "09 · Boot & onboarding", 09a): black, the
// InstantOS mark, the wordmark and a slim progress bar. iboot draws it and
// fills the bar's first fifth while it reads the kernel and the INITRD; the
// kernel draws the same picture (so nothing moves) and fills the rest as it
// starts; the desktop fades in over it. Header-only and freestanding, for
// both. Positions follow the 1000 px high design, scaled to the screen.

#include <iboot/splash_art.hpp>

namespace iboot {
namespace splash {

inline constexpr int kBarWidth = 220;
inline constexpr int kBarHeight = 4;

// The bar's colours (Zandex dark: line/quiet and action/edge).
inline constexpr int kTrackR = 0x1b, kTrackG = 0x21, kTrackB = 0x30;
inline constexpr int kFillR = 0x3a, kFillG = 0x6c, kFillB = 0xf0;

struct Layout {
    int markX, markY;
    int wordX, wordY;
    int barX, barY;
};

inline Layout layout(int width, int height) {
    Layout l;
    l.markX = width / 2 - kMarkWidth / 2;
    l.markY = height * 380 / 1000;
    l.wordX = width / 2 - kWordWidth / 2;
    l.wordY = l.markY + kMarkHeight + 29;
    l.barX = width / 2 - kBarWidth / 2;
    l.barY = height * 620 / 1000;
    return l;
}

// A 32-bit framebuffer: 0x00RRGGBB (`rgb` false, UEFI's BGR reserved) or
// 0x00BBGGRR (`rgb`, red in the low byte).
struct Target {
    unsigned int* pixels;
    int width;
    int height;
    int pitch;      // in pixels
    bool rgb;
};

inline unsigned int pack(const Target& t, int r, int g, int b) {
    return t.rgb ? (static_cast<unsigned int>(b) << 16 | static_cast<unsigned int>(g) << 8 | static_cast<unsigned int>(r))
                 : (static_cast<unsigned int>(r) << 16 | static_cast<unsigned int>(g) << 8 | static_cast<unsigned int>(b));
}

inline void fill(const Target& t, int x, int y, int w, int h, int r, int g, int b) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > t.width) w = t.width - x;
    if (y + h > t.height) h = t.height - y;
    if (w <= 0 || h <= 0) return;
    const unsigned int v = pack(t, r, g, b);
    for (int row = 0; row < h; ++row) {
        unsigned int* p = t.pixels + static_cast<long>(y + row) * t.pitch + x;
        for (int col = 0; col < w; ++col) p[col] = v;
    }
}

// A picture (premultiplied over black) at (x, y), at `opacity` / 256.
inline void picture(const Target& t, const unsigned char* rgb, int w, int h, int x, int y, int opacity = 256) {
    for (int row = 0; row < h; ++row) {
        const int py = y + row;
        if (py < 0 || py >= t.height) continue;
        unsigned int* line = t.pixels + static_cast<long>(py) * t.pitch;
        for (int col = 0; col < w; ++col) {
            const int px = x + col;
            if (px < 0 || px >= t.width) continue;
            const unsigned char* s = rgb + (static_cast<long>(row) * w + col) * 3;
            line[px] = pack(t, s[0] * opacity >> 8, s[1] * opacity >> 8, s[2] * opacity >> 8);
        }
    }
}

// The bar at `permille` (0-1000); its ends are rounded by half-lit corners.
inline void bar(const Target& t, int permille) {
    const Layout l = layout(t.width, t.height);
    if (permille < 0) permille = 0;
    if (permille > 1000) permille = 1000;
    const int filled = kBarWidth * permille / 1000;
    for (int col = 0; col < kBarWidth; ++col) {
        const bool lit = col < filled;
        const int r = lit ? kFillR : kTrackR, g = lit ? kFillG : kTrackG, b = lit ? kFillB : kTrackB;
        const bool end = col == 0 || col == kBarWidth - 1 || (lit && col == filled - 1 && filled < kBarWidth);
        for (int row = 0; row < kBarHeight; ++row) {
            const bool corner = end && (row == 0 || row == kBarHeight - 1);
            fill(t, l.barX + col, l.barY + row, 1, 1, corner ? r / 2 : r, corner ? g / 2 : g, corner ? b / 2 : b);
        }
    }
}

// The whole screen: black, the mark, the wordmark, the bar.
inline void draw(const Target& t, int permille) {
    fill(t, 0, 0, t.width, t.height, 0, 0, 0);
    const Layout l = layout(t.width, t.height);
    picture(t, kMarkPixels, kMarkWidth, kMarkHeight, l.markX, l.markY);
    picture(t, kWordPixels, kWordWidth, kWordHeight, l.wordX, l.wordY);
    bar(t, permille);
}

}  // namespace splash
}  // namespace iboot
