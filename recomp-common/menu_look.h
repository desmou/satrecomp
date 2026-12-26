// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
//
// The tabbed menu's look (its window look and its CRT look: sizes, colours, the host's font or the dot font), shared
// with what draws over the game in the menu's place (button_panel.h) so that it looks like the menu. Header only.
#pragma once

#include "menu.h"
#include "menu_theme.h"
#include "text.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace recomp::menu_look {
using text::Canvas;
using text::Color;

inline uint32_t Packed(Color c) {
    return static_cast<uint32_t>(c.a) << 24 | static_cast<uint32_t>(c.b) << 16 | static_cast<uint32_t>(c.g) << 8 | c.r;
}

// A rectangle with its corners rounded by r
inline void FillRound(const Canvas &canvas, float x, float y, float w, float h, float r, Color c) {
    r = std::min({r, w / 2, h / 2});
    if (r < 1) {
        canvas.Fill(x, y, w, h, c);
        return;
    }
    const int rows = static_cast<int>(std::ceil(r));
    for (int i = 0; i < rows; i++) {
        const float dy = r - (i + 0.5f);
        const float inset = r - std::sqrt(std::max(r * r - dy * dy, 0.0f));
        canvas.Fill(std::round(x + inset), y + i, std::round(w - 2 * inset), 1, c);
        canvas.Fill(std::round(x + inset), y + h - i - 1, std::round(w - 2 * inset), 1, c);
    }
    canvas.Fill(x, y + rows, w, h - 2 * rows, c);
}

// A frame of thickness t inside the rectangle
inline void Ring(const Canvas &canvas, float x, float y, float w, float h, float t, Color c) {
    canvas.Fill(x, y, w, t, c);
    canvas.Fill(x, y + h - t, w, t, c);
    canvas.Fill(x, y + t, t, h - 2 * t, c);
    canvas.Fill(x + w - t, y + t, t, h - 2 * t, c);
}

// Text in the host's font or the dot font: sizes are the dot font's dots (a capital is 7 of them)
struct Type {
    const Canvas &canvas;
    const recomp::MenuFont *font;
    float Width(const std::string &s, float dot) const {
        return font ? font->Width(s.c_str(), 7 * dot) : text::TextWidth(s.c_str(), dot);
    }
    void Draw(float x, float y, float dot, Color c, const std::string &s) const {
        if (font) {
            font->Draw(canvas.pixels, canvas.width, canvas.height, x, y, 7 * dot, Packed(c), s.c_str());
        } else {
            canvas.Chars(std::round(x), std::round(y), dot, s.c_str(), s.size(), c);
        }
    }
    // Lines of at most `width`, broken at spaces
    std::vector<std::string> Wrap(const std::string &s, float dot, float width) const {
        std::vector<std::string> lines;
        std::string line;
        size_t at = 0;
        while (at < s.size()) {
            size_t end = s.find(' ', at);
            if (end == std::string::npos) {
                end = s.size();
            }
            const std::string word = s.substr(at, end - at);
            const std::string longer = line.empty() ? word : line + " " + word;
            if (!line.empty() && Width(longer, dot) > width) {
                lines.push_back(line);
                line = word;
            } else {
                line = longer;
            }
            at = end + 1;
        }
        if (!line.empty()) {
            lines.push_back(line);
        }
        return lines;
    }
    // Cut short with ".." to fit `width`
    std::string Fit(std::string s, float dot, float width) const {
        if (Width(s, dot) <= width) {
            return s;
        }
        while (!s.empty() && Width(s + "..", dot) > width) {
            size_t end = s.size() - 1;
            while (end && (static_cast<unsigned char>(s[end]) & 0xC0) == 0x80) {
                --end;
            }
            s.resize(end);
        }
        return s + "..";
    }
    // Alpha-blend a scratch buffer into `canvas` at (dstX, dstY), clipped to canvas bounds
    void Composite(const std::vector<uint32_t> &buf, int bw, int bh, int dstX, int dstY) const {
        const int x0 = std::max(0, -dstX), y0 = std::max(0, -dstY);
        const int x1 = std::min(bw, canvas.width - dstX), y1 = std::min(bh, canvas.height - dstY);
        for (int py = y0; py < y1; py++) {
            uint32_t *dst = canvas.pixels + static_cast<size_t>(dstY + py) * canvas.width + dstX;
            const uint32_t *src = buf.data() + static_cast<size_t>(py) * bw;
            for (int px = x0; px < x1; px++) {
                const uint32_t s = src[px];
                const uint32_t a = s >> 24;
                if (!a) {
                    continue;
                }
                if (a == 255) {
                    dst[px] = s;
                    continue;
                }
                const uint32_t d = dst[px];
                const uint32_t inv = 255 - a;
                const uint32_t r = ((s & 0xFF) * a + (d & 0xFF) * inv) / 255;
                const uint32_t g = (((s >> 8) & 0xFF) * a + ((d >> 8) & 0xFF) * inv) / 255;
                const uint32_t b = (((s >> 16) & 0xFF) * a + ((d >> 16) & 0xFF) * inv) / 255;
                dst[px] = 0xFF000000u | (b << 16) | (g << 8) | r;
            }
        }
    }
    // Single-line text clipped to [x, x + maxWidth], horizontally scrolled by `elapsed` seconds when wider than
    // `maxWidth` (pauses at start and end so both ends are readable). Fits: drawn normally.
    void DrawMarquee(float x, float y, float maxWidth, float dot, Color c, const std::string &s, double elapsed, float speedPx = 0) const {
        if (maxWidth <= 0) {
            return;
        }
        const float full = Width(s, dot);
        if (full <= maxWidth) {
            Draw(x, y, dot, c, s);
            return;
        }
        const float overflow = full - maxWidth;
        const float speed = speedPx > 0 ? speedPx : std::max(24.0f, 22.0f * dot);
        constexpr double kPauseStart = 1.0, kPauseEnd = 1.0;
        const double travel = overflow / speed;
        const double cycle = kPauseStart + travel + kPauseEnd;
        const double t = elapsed > 0 ? std::fmod(elapsed, cycle) : 0.0;
        float offset = 0;
        if (t > kPauseStart) {
            offset = t < kPauseStart + travel ? static_cast<float>((t - kPauseStart) * speed) : overflow;
        }
        const int clipW = std::max(1, static_cast<int>(std::ceil(maxWidth)));
        const int padTop = std::max(2, static_cast<int>(std::ceil(3 * dot)));
        const int clipH = std::max(1, static_cast<int>(std::ceil(text::kLineHeight * dot)) + padTop + 2);
        std::vector<uint32_t> buf(static_cast<size_t>(clipW) * clipH, 0u);
        const Canvas sub{buf.data(), clipW, clipH};
        const Type subType{sub, font};
        subType.Draw(-offset, static_cast<float>(padTop), dot, c, s);
        Composite(buf, clipW, clipH, static_cast<int>(std::round(x)), static_cast<int>(std::round(y)) - padTop);
    }
    // Multi-line text clipped vertically to [y, y + maxHeight], scrolling smoothly from top to bottom when taller
    // than `maxHeight`. Returns true if the text overflowed (and therefore scrolls).
    bool DrawScrolledLines(float x, float y, float maxWidth, float maxHeight, float dot, float lineStep, Color c,
                           const std::vector<std::string> &lines, double elapsed, float speedPx = 0) const {
        if (lines.empty() || maxWidth <= 0 || maxHeight <= 0) {
            return false;
        }
        const float totalH = static_cast<float>(lines.size() - 1) * lineStep + text::kLineHeight * dot;
        if (totalH <= maxHeight) {
            float yy = y;
            for (const std::string &line : lines) {
                Draw(x, yy, dot, c, line);
                yy += lineStep;
            }
            return false;
        }
        const float overflow = totalH - maxHeight;
        const float speed = speedPx > 0 ? speedPx : std::max(14.0f, 10.0f * dot);
        constexpr double kPauseStart = 2.0, kPauseEnd = 1.5;
        const double travel = overflow / speed;
        const double cycle = kPauseStart + travel + kPauseEnd;
        const double t = elapsed > 0 ? std::fmod(elapsed, cycle) : 0.0;
        float offset = 0;
        if (t > kPauseStart) {
            offset = t < kPauseStart + travel ? static_cast<float>((t - kPauseStart) * speed) : overflow;
        }
        const int padTop = std::max(2, static_cast<int>(std::ceil(3 * dot)));
        const int clipW = std::max(1, static_cast<int>(std::ceil(maxWidth)));
        const int clipH = std::max(1, static_cast<int>(std::ceil(maxHeight))) + padTop;
        std::vector<uint32_t> buf(static_cast<size_t>(clipW) * clipH, 0u);
        const Canvas sub{buf.data(), clipW, clipH};
        const Type subType{sub, font};
        float yy = static_cast<float>(padTop) - offset;
        for (const std::string &line : lines) {
            if (yy + lineStep >= 0 && yy <= static_cast<float>(clipH) + 4 * dot) {
                subType.Draw(0, yy, dot, c, line);
            }
            yy += lineStep;
        }
        Composite(buf, clipW, clipH, static_cast<int>(std::round(x)), static_cast<int>(std::round(y)) - padTop);
        return true;
    }
};

// In capitals (the CRT look's): ASCII's letters and Latin-1's accented ones (UTF-8 C3 A0-BE, but for the sign of
// division, F7)
inline std::string Capitals(std::string s) {
    for (size_t i = 0; i < s.size(); i++) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c >= 'a' && c <= 'z') {
            s[i] = static_cast<char>(c - 'a' + 'A');
        } else if (c == 0xC3 && i + 1 < s.size()) {
            const unsigned char next = static_cast<unsigned char>(s[i + 1]);
            if (next >= 0xA0 && next <= 0xBE && next != 0xB7) {
                s[i + 1] = static_cast<char>(next - 0x20);
            }
            i++;
        }
    }
    return s;
}

// A look: its sizes and colours. Everything else is the same in both.
struct Look {
    bool crt;
    float u;          // a unit: a pixel of the window look at 720 lines, a board pixel of the CRT look
    float dot, small; // the dot font's dot for the rows and for the small text
    float rowHeight, headingHeight, barHeight, tabsHeight, footHeight;
    Color shade, panel, strip, line, textColor, dim, accent, onAccent, value, changed, danger, dangerFill, focusFill, pane;
    // (what stands on the panel: a command under the mouse, a switch that is off, a count's and a choice's ground, the row
    // chosen while the tabs or the commands are, a hotkey's box, the slot's arrows' boxes, a scroll bar's ground)
    Color hover, track, badge, selected, key, box, scroll;
    Color said, strong; // (a description, a title)
};

// The look in the colours the player chose (menu_theme.h). Standard: the look's own, untouched. The rows' words, the
// titles and the words on the accent are kept from vanishing into what they stand on, whatever was chosen, so that a
// menu can always be read well enough to put its colours right.
inline Look Themed(Look look) {
    if (theme::IsStandard()) {
        return look;
    }
    const theme::Colours &of = theme::Now();
    look.panel = of[theme::kBackground];
    look.panel.a = look.crt ? 255 : 246;
    look.strip = of[theme::kBars];
    look.pane = of[theme::kPane];
    look.line = of[theme::kLine];
    look.textColor = theme::Readable(of[theme::kText], look.panel, 2);
    look.strong = theme::Readable(of[theme::kTitle], look.pane, 2);
    look.said = of[theme::kDescription];
    look.dim = of[theme::kDim];
    look.value = of[theme::kValue];
    look.changed = of[theme::kChanged];
    look.accent = theme::Readable(of[theme::kAccent], look.panel, 1.5f);
    look.onAccent = theme::Readable(of[theme::kOnAccent], look.accent, 2);
    look.focusFill = look.crt ? look.accent : of[theme::kChosen];
    look.selected = theme::Mix(look.panel, of[theme::kChosen], 0.45f);
    look.selected.a = 255;
    look.hover = look.key = look.box = of[theme::kButton];
    look.track = of[theme::kSwitch];
    look.badge = of[theme::kBadge];
    look.danger = of[theme::kDanger];
    look.dangerFill = of[theme::kDangerFill];
    look.scroll = look.textColor;
    look.scroll.a = 28;
    return look;
}

// A look's colours as a theme's (Standard's in the CRT look, to change or to write to a file)
inline theme::Colours ColoursOf(const Look &look) {
    theme::Colours c = {{look.accent, look.panel, look.textColor, look.strong, look.said, look.dim, look.value, look.changed, look.onAccent,
                         look.focusFill, look.strip, look.pane, look.line, look.hover, look.track, look.badge, look.danger, look.dangerFill}};
    for (Color &one : c) {
        one.a = 255;
    }
    return c;
}

inline Look WindowLook(int width, int height) {
    // (as the height allows, and no larger than a narrow width allows: a stood-up picture's narrow one)
    const float u = std::max(std::min(height / 720.0f, width / 800.0f), 0.5f);
    Look look{};
    look.crt = false;
    look.u = u;
    look.dot = std::max(1.0f, std::round(2 * u));
    look.small = look.dot;
    look.rowHeight = 38 * u;
    look.headingHeight = 30 * u;
    look.barHeight = 60 * u;
    look.tabsHeight = 48 * u;
    look.footHeight = 40 * u;
    look.shade = {7, 9, 12, 170};
    look.panel = {13, 16, 22, 246};
    look.strip = {15, 19, 26, 255};
    look.line = {37, 44, 56, 255};
    look.textColor = {232, 236, 242, 255};
    look.dim = {141, 151, 168, 255};
    look.accent = {124, 196, 255, 255};
    look.onAccent = {8, 17, 28, 255};
    look.value = {159, 211, 255, 255};
    look.changed = {124, 196, 255, 255};
    look.danger = {240, 176, 168, 255};
    look.dangerFill = {92, 38, 36, 255};
    look.focusFill = {26, 36, 49, 255};
    look.pane = {15, 19, 26, 255};
    look.hover = {34, 42, 55, 255};
    look.track = {42, 49, 64, 255};
    look.badge = {29, 51, 71, 255};
    look.selected = {20, 26, 35, 255};
    look.key = {30, 37, 49, 255};
    look.box = {48, 58, 74, 255};
    look.scroll = {255, 255, 255, 24};
    look.said = {184, 194, 210, 255};
    look.strong = {255, 255, 255, 255};
    return Themed(look);
}

inline Look CrtLook(int width, int height) {
    // (whole board pixels: a 224 or 240 line screen has 1, a picture made twice the board's 2; a stood-up
    // picture's narrow width counts too)
    const float u = std::max(1.0f, std::floor(std::min(height / 224.0f, width / 288.0f)));
    Look look{};
    look.crt = true;
    look.u = u;
    look.dot = u;
    look.small = u;
    look.rowHeight = 11 * u;
    look.headingHeight = 9 * u;
    look.barHeight = 14 * u;
    look.tabsHeight = 16 * u;
    look.footHeight = 13 * u;
    look.shade = {0, 0, 0, 110};
    look.panel = {16, 24, 74, 255}; // (navy: a white field blooms on a CRT)
    look.strip = {27, 38, 104, 255};
    look.line = {44, 58, 150, 255};
    look.textColor = {244, 244, 244, 255};
    look.dim = {143, 155, 214, 255};
    look.accent = {255, 210, 63, 255};
    look.onAccent = {16, 24, 74, 255};
    look.value = {127, 227, 255, 255};
    look.changed = {255, 210, 63, 255};
    look.danger = {255, 154, 138, 255};
    look.dangerFill = {150, 40, 32, 255};
    look.focusFill = {255, 210, 63, 255};
    look.pane = {16, 24, 74, 255};
    look.hover = look.track = look.badge = look.selected = look.key = {27, 38, 104, 255};
    look.box = {48, 58, 74, 255};
    look.scroll = {255, 255, 255, 24};
    look.said = {215, 220, 245, 255};
    look.strong = {255, 255, 255, 255};
    return Themed(look);
}

} // namespace recomp::menu_look
