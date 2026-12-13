#pragma once

// Troubleshoot (plans/update-service.md, step 4): the menu iboot shows when
// F9 is pressed as Zandex starts, or by itself when an update was installed
// and the new version has not started twice. Drawn over the boot screen with
// its look; header-only and freestanding, like splash.hpp.

#include <iboot/splash.hpp>

namespace iboot {
namespace troubleshoot {

enum Item { Continue, GoBack, Safe, Log, Firmware, Restart, kItemCount };

struct State {
    int selected = Continue;
    bool previous = false;   // a previous version is kept (Go back works)
    bool firmware = false;   // the firmware can be asked to open its settings
    int countdown = -1;      // seconds until Go back by itself, or -1
};

inline bool enabled(const State& s, int item) {
    return (item != GoBack || s.previous) && (item != Firmware || s.firmware);
}

inline constexpr int kRowHeight = 44;
inline constexpr int kWidth = 460;

// A whole number in the digit strip's cells from x; its width.
inline int number(const splash::Target& t, int value, int x, int y, const splash::Rgb& ink) {
    using namespace splash;
    constexpr int cell = kDigitsWidth / 10;
    int digits[10], n = 0;
    do { digits[n++] = value % 10; value /= 10; } while (value && n < 10);
    static unsigned char glyph[cell * kDigitsHeight * 3];
    for (int i = 0; i < n; ++i) {
        const int d = digits[n - 1 - i];
        for (int row = 0; row < kDigitsHeight; ++row)
            for (int col = 0; col < cell; ++col)
                glyph[(row * cell + col) * 3] = kDigitsPixels[(static_cast<long>(row) * kDigitsWidth + d * cell + col) * 3];
        picture(t, glyph, cell, kDigitsHeight, x + i * cell, y, ink);
    }
    return n * cell;
}

inline void draw(const splash::Target& t, const State& s) {
    using namespace splash;
    const Look& k = look(t);
    fill(t, 0, 0, t.width, t.height, k.background);
    const int x = t.width / 2 - kWidth / 2;
    const int rows = kItemCount * kRowHeight;
    int y = t.height / 2 - (rows + 90) / 2;
    if (y < 16) y = 16;
    picture(t, kTsTitlePixels, kTsTitleWidth, kTsTitleHeight, x, y, k.mark);
    picture(t, kTsSubPixels, kTsSubWidth, kTsSubHeight, x, y + 36, k.text);
    y += 80;
    struct Art { const unsigned char* pixels; int w, h; };
    const Art art[kItemCount] = {
        {kTsContinuePixels, kTsContinueWidth, kTsContinueHeight},
        {kTsGoBackPixels, kTsGoBackWidth, kTsGoBackHeight},
        {kTsSafePixels, kTsSafeWidth, kTsSafeHeight},
        {kTsLogPixels, kTsLogWidth, kTsLogHeight},
        {kTsFirmwarePixels, kTsFirmwareWidth, kTsFirmwareHeight},
        {kTsRestartPixels, kTsRestartWidth, kTsRestartHeight},
    };
    for (int i = 0; i < kItemCount; ++i) {
        const int ry = y + i * kRowHeight;
        const bool on = enabled(s, i);
        if (i == s.selected) {
            fill(t, x, ry, kWidth, kRowHeight - 4, k.track);
            fill(t, x, ry, 3, kRowHeight - 4, k.spin);
        }
        const Rgb ink = on ? k.mark : mix(k.background, k.text, 120);
        if (i == s.selected) {
            // picture() mixes from the background colour: draw on the
            // highlight by mixing from it instead
            const int ty = ry + (kRowHeight - 4 - art[i].h) / 2;
            for (int py = 0; py < art[i].h; ++py) {
                for (int px = 0; px < art[i].w; ++px) {
                    const int a = art[i].pixels[(static_cast<long>(py) * art[i].w + px) * 3];
                    if (!a) continue;
                    fill(t, x + 20 + px, ty + py, 1, 1, mix(k.track, ink, a));
                }
            }
        } else {
            picture(t, art[i].pixels, art[i].w, art[i].h, x + 20, ry + (kRowHeight - 4 - art[i].h) / 2, ink);
        }
        if (i == GoBack && !s.previous) {
            picture(t, kTsNoPrevPixels, kTsNoPrevWidth, kTsNoPrevHeight, x + kWidth - kTsNoPrevWidth - 16,
                    ry + (kRowHeight - 4 - kTsNoPrevHeight) / 2, k.text);
        }
    }
    y += rows + 16;
    if (s.countdown >= 0) {
        constexpr int cell = kDigitsWidth / 10;
        const int digits = s.countdown >= 10 ? 2 : 1;
        const int w = kTsFailedWidth + 6 + digits * cell + kTsSecondsWidth;
        const int cx = t.width / 2 - w / 2;
        picture(t, kTsFailedPixels, kTsFailedWidth, kTsFailedHeight, cx, y, k.text);
        const int nw = number(t, s.countdown, cx + kTsFailedWidth + 6, y - 1, k.mark);
        picture(t, kTsSecondsPixels, kTsSecondsWidth, kTsSecondsHeight, cx + kTsFailedWidth + 6 + nw, y, k.text);
    }
    picture(t, kTsKeysPixels, kTsKeysWidth, kTsKeysHeight, t.width / 2 - kTsKeysWidth / 2, t.height * 850 / 900, k.text);
}

}  // namespace troubleshoot
}  // namespace iboot
