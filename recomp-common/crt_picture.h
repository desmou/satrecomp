// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
// The CRT picture's size and place, set on the CRT itself (as GroovyMAME's geometry is): a test grid in place of the
// game, its edges marked, the picture moved and made narrower or wider with the d-pad and the shoulders. Each change
// is Switchres's mode made again (arcade_screen.h's CrtGeometry, ArcadeScreen::SetGeometry), which takes a second or
// two, so it is made once the presses stop (kCrtSettleNs), the numbers on the grid changing at once. Kept for every
// port and game on the machine (SaveCrtGeometry); Cancel puts back what it was.
//
// The port opens it from its menu (a command, where the CRT output is on and Switchres made the mode), passes the
// player's presses to Press, calls Due each frame and gives what it returns to ArcadeScreen::SetGeometry, draws Draw
// in place of the game's picture (the board's size: it fills the screen as the game does) and runs no frame of the
// game while it is open. Header only.
#pragma once

#include "arcade_screen.h"
#include "text.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>

namespace recomp::sdl {

enum class CrtAction { Left, Right, Up, Down, Narrower, Wider, Reset, Keep, Cancel };
constexpr uint64_t kCrtSettleNs = 500000000; // (no press for half a second: the mode made with what is chosen)

class CrtPictureAdjust {
public:
    enum class Result { Open, Kept, Cancelled };

    void Start(const CrtGeometry &now) {
        m_open = true;
        m_was = m_now = m_applied = now;
        m_changedAt = 0;
    }
    bool IsOpen() const { return m_open; }
    const CrtGeometry &Now() const { return m_now; }
    const CrtGeometry &Was() const { return m_was; }

    // A press at `at` (SDL_GetTicksNS): Kept or Cancelled closes it (the port then saves Now, or makes the mode again
    // with Was, where Applied isn't it)
    Result Press(CrtAction action, uint64_t at) {
        if (!m_open) {
            return Result::Open;
        }
        CrtGeometry to = m_now;
        switch (action) {
        case CrtAction::Left: to.across--; break;
        case CrtAction::Right: to.across++; break;
        case CrtAction::Up: to.down--; break;
        case CrtAction::Down: to.down++; break;
        case CrtAction::Narrower: to.width--; break;
        case CrtAction::Wider: to.width++; break;
        case CrtAction::Reset: to = {}; break;
        case CrtAction::Keep: m_open = false; return Result::Kept;
        case CrtAction::Cancel: m_open = false; return Result::Cancelled;
        }
        to.width = std::clamp(to.width, -kCrtGeometrySteps, kCrtGeometrySteps);
        to.across = std::clamp(to.across, -kCrtGeometrySteps, kCrtGeometrySteps);
        to.down = std::clamp(to.down, -kCrtGeometrySteps, kCrtGeometrySteps);
        if (to != m_now) {
            m_now = to;
            m_changedAt = at ? at : 1;
        }
        return Result::Open;
    }
    // The geometry to make the mode with now: what is chosen, once the presses have stopped for kCrtSettleNs and it
    // isn't the one made last
    bool Due(uint64_t at, CrtGeometry &out) {
        if (!m_changedAt || at < m_changedAt + kCrtSettleNs || m_now == m_applied) {
            return false;
        }
        m_changedAt = 0;
        m_applied = m_now;
        out = m_now;
        return true;
    }
    const CrtGeometry &Applied() const { return m_applied; }
    // (a mode made with `geometry` by the port itself: Keep and Cancel know it)
    void Made(const CrtGeometry &geometry) { m_applied = geometry; }

    // The test grid and what to press, `width` x `height` (the board's), as the menu's pixels are
    void Draw(uint32_t *pixels, int width, int height) const {
        const text::Canvas canvas{pixels, width, height};
        canvas.Fill(0, 0, static_cast<float>(width), static_cast<float>(height), {0, 0, 0, 255});
        const text::Color grid{70, 70, 70, 255}, edge{255, 255, 255, 255}, mark{255, 60, 60, 255}, word{255, 255, 255, 255},
            dim{170, 170, 170, 255};
        for (int x = 16; x < width; x += 16) {
            canvas.Fill(static_cast<float>(x), 0, 1, static_cast<float>(height), grid);
        }
        for (int y = 16; y < height; y += 16) {
            canvas.Fill(0, static_cast<float>(y), static_cast<float>(width), 1, grid);
        }
        // (the picture's very edges, which should be just inside the tube's; and its middle)
        canvas.Fill(0, 0, static_cast<float>(width), 1, edge);
        canvas.Fill(0, static_cast<float>(height - 1), static_cast<float>(width), 1, edge);
        canvas.Fill(0, 0, 1, static_cast<float>(height), edge);
        canvas.Fill(static_cast<float>(width - 1), 0, 1, static_cast<float>(height), edge);
        for (int c = 0; c < 4; c++) {
            const float x = c & 1 ? static_cast<float>(width - 12) : 0.0f, y = c & 2 ? static_cast<float>(height - 12) : 0.0f;
            canvas.Fill(x, y, 12, 12, mark);
        }
        canvas.Fill(static_cast<float>(width / 2), static_cast<float>(height / 2 - 12), 1, 25, mark);
        canvas.Fill(static_cast<float>(width / 2 - 12), static_cast<float>(height / 2), 25, 1, mark);
        // (the words, in a black box above the middle)
        const std::string lines[] = {
            "CRT PICTURE",
            "Width " + Signed(m_now.width) + "   Across " + Signed(m_now.across) + "   Down " + Signed(m_now.down),
            "D-pad / arrows: move it",
            "LB RB / Q E: narrower, wider",
            "A / Enter: keep   B / Esc: cancel",
            "X / Delete: back to 0",
            "For every game on this computer",
        };
        const int count = static_cast<int>(sizeof lines / sizeof lines[0]);
        const float lineHeight = 11;
        float boxWidth = 0;
        for (const std::string &line : lines) {
            boxWidth = std::max(boxWidth, text::TextWidth(line.c_str(), 1));
        }
        boxWidth += 12;
        const float boxHeight = count * lineHeight + 8;
        const float bx = std::floor((width - boxWidth) / 2), by = std::max(20.0f, std::floor(height / 2.0f - 16 - boxHeight)); // (above the middle's cross)
        canvas.Fill(bx, by, boxWidth, boxHeight, {0, 0, 0, 255});
        for (int i = 0; i < count; i++) {
            const float w = text::TextWidth(lines[i].c_str(), 1);
            canvas.Text(std::floor((width - w) / 2), by + 4 + i * lineHeight, 1, static_cast<float>(width), i < 2 ? word : dim,
                        lines[i].c_str());
        }
    }

private:
    static std::string Signed(int value) {
        char said[8];
        snprintf(said, sizeof said, value > 0 ? "+%d" : "%d", value);
        return said;
    }
    bool m_open = false;
    CrtGeometry m_was, m_now, m_applied;
    uint64_t m_changedAt = 0;
};

} // namespace recomp::sdl
