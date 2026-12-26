// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
// The frame time graph: how long this machine works on each frame, as bars against the time the game's own screen gives
// it, so how close it is to dropping frames shows before it drops any. A frame that takes 5 ms of 16.7 has room to
// spare; one near 16.7 has none. The bars are coloured by how high they reach: green to half the frame's time, through
// yellow at three quarters, to red at all of it, where a line is drawn. Each bar is the worst of kEvery frames.
//
// The time is the caller's to measure: the frame's work, without the waits for the screen or for the frame's turn (a
// frame rate cannot show this: it says 60 at 5 ms and at 16). It is the processor's: a graphics chip that falls behind
// is not in it, so a frame that came late although its work was in time is marked too, in red over the line.
//
// Drawn on 32-bit pixels, red in the low byte. No dependencies but text.h.
#pragma once

#include "overlay_text.h"
#include "text.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <string>

namespace recomp {

class FrameTimeGraph {
public:
    static constexpr int kEvery = 8;        // frames to a bar
    static constexpr int kMostBars = 240;   // (the last 32 seconds at 60 a second)
    static constexpr double kTop = 1.25;    // the graph's height, in frames' times: room over the line for those too long
    static constexpr int kPanelHeader = 11, kPanelPad = 4, kPanelGraph = 36;
    static constexpr int kPanelHeight = kPanelHeader + 2 * kPanelPad + kPanelGraph + 2 + text::kLineHeight;

    // A frame shown: `workMs` spent on it, `frameMs` the time the game's screen gives one, `gapMs` since the last was
    // shown (0: not known, or not at the game's pace). No work (0 or less), or a second and more: not a frame to
    // count (the pause, the menu, a stall as something loads). True if there is a new bar to draw.
    bool Frame(double workMs, double frameMs, double gapMs = 0) {
        if (!(workMs > 0) || workMs >= 1000 || !(frameMs > 0)) {
            m_count = 0;
            m_worst = 0;
            m_late = false;
            return false;
        }
        m_frameMs = frameMs;
        m_worst = std::max(m_worst, workMs);
        m_late |= gapMs > frameMs * 1.5 && gapMs < 1000;
        m_sum += workMs;
        if (++m_summed >= kMeanOf) {
            m_mean = m_sum / m_summed;
            m_sum = 0;
            m_summed = 0;
        } else if (m_mean <= 0) {
            m_mean = workMs; // (something to say until the first half second is over)
        }
        if (++m_count < kEvery) {
            return false;
        }
        m_bars.push_back({static_cast<float>(m_worst), m_late});
        if (m_bars.size() > static_cast<size_t>(kMostBars)) {
            m_bars.pop_front();
        }
        m_made++;
        m_count = 0;
        m_worst = 0;
        m_late = false;
        return true;
    }
    void Clear() {
        *this = FrameTimeGraph();
    }

    // How many bars were ever made: another number, another picture
    uint64_t Made() const {
        return m_made;
    }
    // The mean of the last half second counted, and the worst of the last `bars` bars, in ms (0: none yet)
    double MeanMs() const {
        return m_mean;
    }
    double WorstMs(int bars = kMostBars) const {
        float worst = 0;
        for (size_t i = From(bars); i < m_bars.size(); i++) {
            worst = std::max(worst, m_bars[i].ms);
        }
        return worst;
    }

    // The words under a graph of `bars` bars, as much as `chars` characters hold: "5.2/16.7 MS  MAX 7.1"
    std::string Words(int chars, int bars = kMostBars) const {
        char mean[40], most[40];
        snprintf(mean, sizeof mean, "%.1f/%.1f MS", m_mean, m_frameMs);
        snprintf(most, sizeof most, "  MAX %.1f", WorstMs(bars));
        std::string words = mean;
        if (static_cast<int>(words.size()) > chars) {
            snprintf(mean, sizeof mean, "%.1f MS", m_mean);
            words = mean;
        }
        if (static_cast<int>(words.size() + std::string(most).size()) <= chars) {
            words += most;
        }
        return words.substr(0, static_cast<size_t>(std::max(chars, 0)));
    }

    // The colour of a bar at `share` of the frame's time
    static uint32_t Colour(double share) {
        const double to = std::clamp((share - 0.5) / 0.25, 0.0, 2.0); // (0 green, 1 yellow, 2 red)
        const auto mix = [](double a, double b, double t) { return static_cast<uint32_t>(std::lround(a + (b - a) * t)); };
        const uint32_t r = to < 1 ? mix(64, 255, to) : mix(255, 240, to - 1);
        const uint32_t g = to < 1 ? mix(220, 210, to) : mix(210, 40, to - 1);
        const uint32_t b = to < 1 ? mix(96, 48, to) : mix(48, 40, to - 1);
        return 0xFF000000u | b << 16 | g << 8 | r;
    }

    // The graph alone, a column a bar, the newest at the right, in the box x, y, w, h of a picture width x height
    void Draw(uint32_t *pixels, int width, int height, int x, int y, int w, int h) const {
        const Picture to{pixels, width, height};
        to.Box(x, y, w, h, 0xFF301E14u);
        const auto rows = [h](double share) { return Rows(share, h); };
        const int line = y + h - rows(1);
        to.Box(x, y + h - rows(0.5), w, 1, 0xFF4A3426u);
        const int n = static_cast<int>(m_bars.size());
        for (int col = std::max(w - n, 0); col < w; col++) {
            const Bar &bar = m_bars[static_cast<size_t>(n - w + col)];
            const int high = std::max(rows(bar.ms / m_frameMs), 1);
            for (int row = 0; row < high; row++) {
                to.Box(x + col, y + h - 1 - row, 1, 1, Colour((row + 0.5) / h * kTop));
            }
            if (bar.late) {
                to.Box(x + col, y, 1, line - y, 0xFF2828F0u);
            }
        }
        to.Box(x, line, w, 1, 0xFFE8E0D8u);
    }

    // The whole panel, `w` wide and kPanelHeight high, framed as the ports' other panels beside the picture: its title,
    // the graph and the words
    void DrawPanel(uint32_t *pixels, int width, int height, int x, int y, int w, const char *title = "FRAME TIME") const {
        const Picture to{pixels, width, height};
        to.Box(x - 1, y - 1, w + 2, kPanelHeight + 2, 0xFF6A5A48u);
        to.Box(x, y, w, kPanelHeight, 0xFF180F0Au);
        to.Box(x, y, w, kPanelHeader, 0xFF583C24u);
        const int inside = w - 2 * kPanelPad, top = y + kPanelHeader + kPanelPad;
        const text::Canvas canvas{pixels, width, height};
        const std::string name = std::string(title).substr(0, static_cast<size_t>(std::max((w - 3) / text::kCharWidth, 0)));
        canvas.Chars(static_cast<float>(x + 3), static_cast<float>(y + 2), 1, name.c_str(), name.size(), {232, 224, 216, 255});
        Draw(pixels, width, height, x + kPanelPad, top, inside, kPanelGraph);
        const std::string words = Words(inside / text::kCharWidth, inside);
        canvas.Chars(static_cast<float>(x + kPanelPad), static_cast<float>(top + kPanelGraph + 2), 1, words.c_str(), words.size(), {255, 255, 255, 255});
    }

    // The small one, kSmallWidth x kSmallHeight, for a corner of the game's own picture (240 lines or so), under an FPS
    // counter: the graph and, under it, the words in the overlay's smallest size (overlay_text.h), no title. `panel`, `ink`: how solid the box behind and what
    // is on it are (a port's overlay opacity)
    static constexpr int kSmallWidth = 64, kSmallHeight = 31;
    void DrawSmall(const text::Canvas &canvas, float x, float y, uint8_t panel = 220, uint8_t ink = 255) const {
        constexpr int kWide = kSmallWidth - 4, kHigh = 18;
        const auto colour = [ink](uint32_t c) {
            return text::Color{static_cast<uint8_t>(c), static_cast<uint8_t>(c >> 8), static_cast<uint8_t>(c >> 16), ink};
        };
        canvas.Fill(x, y, kSmallWidth, kSmallHeight, {20, 22, 30, panel});
        const float foot = y + 2 + kHigh;
        const int line = Rows(1, kHigh), n = static_cast<int>(m_bars.size());
        for (int col = std::max(kWide - n, 0); col < kWide; col++) {
            const Bar &bar = m_bars[static_cast<size_t>(n - kWide + col)];
            const int high = std::max(Rows(bar.ms / m_frameMs, kHigh), 1);
            for (int row = 0; row < high; row++) {
                if (row != line - 1) {
                    canvas.Fill(x + 2 + col, foot - 1 - row, 1, 1, colour(Colour((row + 0.5) / kHigh * kTop)));
                }
            }
            if (bar.late && high < kHigh) {
                const int from = std::max(high, line);
                canvas.Fill(x + 2 + col, y + 2, 1, static_cast<float>(kHigh - from), colour(0xFF2828F0u));
            }
        }
        canvas.Fill(x + 2, foot - line, kWide, 1, colour(0xFFE8E0D8u));
        overlay::Draw(canvas, x + 2, foot + 1, overlay::Size::Small, colour(0xFFFFFFFFu), Words(kWide / overlay::CharWidth(overlay::Size::Small), kWide));
    }

private:
    // The rows `share` of the frame's time takes in a graph h high
    static int Rows(double share, int h) {
        return std::clamp(static_cast<int>(std::lround(share / kTop * h)), 0, h);
    }
    static constexpr int kMeanOf = 30;
    struct Bar {
        float ms;
        bool late;
    };
    struct Picture {
        uint32_t *pixels;
        int width, height;
        void Box(int x, int y, int w, int h, uint32_t colour) const {
            for (int py = std::max(y, 0); py < std::min(y + h, height); py++) {
                for (int px = std::max(x, 0); px < std::min(x + w, width); px++) {
                    pixels[static_cast<size_t>(py) * static_cast<size_t>(width) + static_cast<size_t>(px)] = colour;
                }
            }
        }
    };
    size_t From(int bars) const {
        const size_t most = static_cast<size_t>(std::max(bars, 0));
        return m_bars.size() > most ? m_bars.size() - most : 0;
    }
    std::deque<Bar> m_bars;
    double m_frameMs = 1000.0 / 60, m_worst = 0, m_sum = 0, m_mean = 0;
    int m_count = 0, m_summed = 0;
    bool m_late = false;
    uint64_t m_made = 0;
};

} // namespace recomp
