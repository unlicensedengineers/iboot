#pragma once

// The boot screen (Figma "Screens · Setup & sign-in", 01 Boot): the mark,
// a spinner under it and "Starting Zandex" near the bottom, on the dark
// (near black) or the light (the wallpaper's blue grey) background. iboot
// draws it while it reads the kernel and the INITRD; the kernel draws the
// same picture (so nothing moves) and turns the spinner as it starts; the
// desktop fades in over it. Light or dark is the firmware variable
// ZandexBootLook ("light" or "dark"), which the settings service sets when
// someone changes the mode, so the boot screen matches the desktop it leads
// to. Header-only and freestanding, for both. Positions follow the 900 px
// high design, scaled to the screen.

#include <iboot/splash_art.hpp>

namespace iboot {
namespace splash {

inline constexpr int kSpinnerRadius = 12;
inline constexpr int kSpinnerSize = 2 * kSpinnerRadius + 2;

struct Layout {
    int markX, markY;
    int spinX, spinY;     // the spinner's centre
    int startX, startY;   // "Starting Zandex"
};

inline Layout layout(int width, int height) {
    Layout l;
    l.markX = width / 2 - kMarkWidth / 2;
    l.markY = height * 404 / 900 - kMarkHeight / 2;
    l.spinX = width / 2;
    l.spinY = height * 488 / 900;
    l.startX = width / 2 - kStartWidth / 2;
    l.startY = height * 810 / 900 - kStartHeight / 2;
    return l;
}

// A 32-bit framebuffer: 0x00RRGGBB (`rgb` false, UEFI's BGR reserved) or
// 0x00BBGGRR (`rgb`, red in the low byte). `light`: the light boot screen.
struct Target {
    unsigned int* pixels;
    int width;
    int height;
    int pitch;      // in pixels
    bool rgb;
    bool light;
};

struct Rgb {
    int r, g, b;
};

// The design's colours: background, the mark, the text, the spinner and its track.
struct Look {
    Rgb background, mark, text, spin, track;
};
inline constexpr Look kDark{ { 0x04, 0x07, 0x0d }, { 0xee, 0xf1, 0xf6 }, { 0x9a, 0xa3, 0xb2 }, { 0x2d, 0x62, 0xf0 }, { 0x1b, 0x21, 0x30 } };
inline constexpr Look kLight{ { 0xdc, 0xe3, 0xee }, { 0x0b, 0x11, 0x1c }, { 0x3f, 0x47, 0x56 }, { 0x24, 0x57, 0xe6 }, { 0xc6, 0xce, 0xda } };
inline const Look& look(const Target& t) { return t.light ? kLight : kDark; }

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

inline void fill(const Target& t, int x, int y, int w, int h, const Rgb& c) { fill(t, x, y, w, h, c.r, c.g, c.b); }

// `from` mixed toward `to` by a / 255.
inline Rgb mix(const Rgb& from, const Rgb& to, int a) {
    return { from.r + (to.r - from.r) * a / 255, from.g + (to.g - from.g) * a / 255, from.b + (to.b - from.b) * a / 255 };
}

// A picture (white, premultiplied over black: its red is its coverage) in
// `ink` on the background, at (x, y).
inline void picture(const Target& t, const unsigned char* rgb, int w, int h, int x, int y, const Rgb& ink) {
    const Rgb& bg = look(t).background;
    for (int row = 0; row < h; ++row) {
        const int py = y + row;
        if (py < 0 || py >= t.height) continue;
        unsigned int* line = t.pixels + static_cast<long>(py) * t.pitch;
        for (int col = 0; col < w; ++col) {
            const int px = x + col;
            if (px < 0 || px >= t.width) continue;
            const int a = rgb[(static_cast<long>(row) * w + col) * 3];
            const Rgb c = mix(bg, ink, a);
            line[px] = pack(t, c.r, c.g, c.b);
        }
    }
}

// The angle of (dx, dy) in degrees, 0 straight up, clockwise (to about 5).
inline int angle_of(int dx, int dy) {
    const int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    const int lo = ax < ay ? ax : ay, hi = ax < ay ? ay : ax;
    int a = 0;
    if (hi) {
        static constexpr int kTan[10] = { 0, 9, 18, 27, 36, 47, 58, 70, 84, 100 };   // tan(5k degrees) x 100
        const int ratio = lo * 100 / hi;
        while (a < 9 && kTan[a + 1] <= ratio) ++a;
        a *= 5;
    }
    const int base = ax > ay ? 90 - a : a;
    if (dx >= 0 && dy < 0) return base;
    if (dx >= 0) return 180 - base;
    if (dy >= 0) return 180 + base;
    return 360 - base;
}

// The spinner: a ring, half of it in the accent, turned by `step` (0-1000:
// three turns over the boot). Its edges are smoothed by four samples a pixel.
inline void spinner(const Target& t, int step) {
    const Layout l = layout(t.width, t.height);
    const Look& k = look(t);
    const int start = (step * 3 * 360 / 1000) % 360;
    // In quarter pixels: the ring is 2.5 px wide inside a 12 px radius.
    const int outer = kSpinnerRadius * 4, inner = kSpinnerRadius * 4 - 10;
    for (int y = -kSpinnerRadius - 1; y <= kSpinnerRadius; ++y) {
        for (int x = -kSpinnerRadius - 1; x <= kSpinnerRadius; ++x) {
            int inside = 0;
            for (int s = 0; s < 4; ++s) {
                const int sx = x * 4 + 1 + (s & 1) * 2, sy = y * 4 + 1 + (s >> 1) * 2;
                const int d2 = sx * sx + sy * sy;
                if (d2 <= outer * outer && d2 >= inner * inner) ++inside;
            }
            int a = angle_of(x, y) - start;
            while (a < 0) a += 360;
            const Rgb ring = a < 180 ? k.spin : k.track;
            fill(t, l.spinX + x, l.spinY + y, 1, 1, mix(k.background, ring, inside * 255 / 4));
        }
    }
}

// The whole screen.
inline void draw(const Target& t, int step) {
    const Look& k = look(t);
    fill(t, 0, 0, t.width, t.height, k.background);
    const Layout l = layout(t.width, t.height);
    picture(t, kMarkPixels, kMarkWidth, kMarkHeight, l.markX, l.markY, k.mark);
    picture(t, kStartPixels, kStartWidth, kStartHeight, l.startX, l.startY, k.text);
    spinner(t, step);
}

// A number 0-100 and "%" from the digit strip (cells of equal width),
// centred on cx.
inline void percent(const Target& t, int value, int cx, int y, const Rgb& ink) {
    constexpr int cell = kDigitsWidth / 10;
    int digits[3];
    int n = 0;
    if (value < 0) value = 0;
    if (value >= 100) { digits[n++] = 1; digits[n++] = 0; digits[n++] = 0; }
    else if (value >= 10) { digits[n++] = value / 10; digits[n++] = value % 10; }
    else digits[n++] = value;
    const int w = n * cell + kPercentWidth;
    fill(t, cx - (3 * cell + kPercentWidth) / 2 - 2, y, 3 * cell + kPercentWidth + 4, kDigitsHeight, look(t).background);
    static unsigned char glyph[cell * kDigitsHeight * 3];
    for (int i = 0; i < n; ++i) {
        for (int row = 0; row < kDigitsHeight; ++row) {
            for (int col = 0; col < cell; ++col) {
                glyph[(row * cell + col) * 3] = kDigitsPixels[(static_cast<long>(row) * kDigitsWidth + digits[i] * cell + col) * 3];
            }
        }
        picture(t, glyph, cell, kDigitsHeight, cx - w / 2 + i * cell, y, ink);
    }
    picture(t, kPercentPixels, kPercentWidth, kPercentHeight, cx - w / 2 + n * cell, y, ink);
}

// Setup 12, "Installing update": the mark and spinner as at boot, the title
// with its percentage where "Starting Zandex" is and "Don't turn off your PC"
// under it. `whole`: everything, else only what moves.
inline void updating(const Target& t, int step, int value, bool whole) {
    const Look& k = look(t);
    const Layout l = layout(t.width, t.height);
    const int titleY = t.height * 790 / 900 - kUpdatingHeight / 2;
    const int cell = kDigitsWidth / 10;
    const int titleX = t.width / 2 - (kUpdatingWidth + 8 + 3 * cell + kPercentWidth) / 2;
    if (whole) {
        fill(t, 0, 0, t.width, t.height, k.background);
        picture(t, kMarkPixels, kMarkWidth, kMarkHeight, l.markX, l.markY, k.mark);
        picture(t, kUpdatingPixels, kUpdatingWidth, kUpdatingHeight, titleX, titleY, k.mark);
        picture(t, kKeepOnPixels, kKeepOnWidth, kKeepOnHeight, t.width / 2 - kKeepOnWidth / 2, titleY + 30, k.text);
    }
    percent(t, value, titleX + kUpdatingWidth + 8 + (3 * cell + kPercentWidth) / 2, titleY, k.text);
    spinner(t, step);
}

}  // namespace splash
}  // namespace iboot
