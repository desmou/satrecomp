// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
// The frame delay on the board's clock (arcade_screen.h's ArcadeScreen::BoardStart): with VSync on, on an ordinary
// screen, the frames are still the board's (its rate, so its speed, slowdown and timing), and each still goes up at the
// screen's refresh it goes up at without the delay; only its start (its controls read, its picture made) waits, until
// as late before that refresh as its recent work and a margin allow, instead of just after the frame before it. That
// takes up to a refresh of waiting for the screen out of the controls' lag, and changes nothing that is shown when.
//
// Only where the screen refreshes faster than the board makes frames (60 Hz and over for a 59.64 Hz board; 120 and
// 144 Hz too, where the wait taken out is at most their shorter refresh): one frame a refresh at most, never two for one.
// A screen at the board's rate or slower, or one whose refreshes follow the frames (a variable refresh screen's, whose
// refreshes come at the board's rate), is left as it was: no delay. The refreshes given must be the time a picture
// has to be handed over by to go up at them: a full screen's own (in a window, the system's compositor wants it
// earlier, by a time the refreshes don't say: on macOS, measured, about 5 ms before the display link's).
//
// Pure arithmetic on times in nanoseconds (no clock of its own, no SDL): tests/frame_delay_test.cpp.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace recomp {

class FrameDelay {
public:
    // The least margin before the refresh, and the most (after refreshes missed), in nanoseconds
    static constexpr double kLeastMargin = 1.5e6, kMostMargin = 6e6;

    // When the frame due at `due` on the board's clock is to start, it being `now`: `refresh` one refresh of the
    // screen's (any, past or to come) and `period` the time between them (0: the refreshes not known). `due` (or
    // `now`, if that is later) where there is no delay. The port waits until then (its work is measured from there)
    uint64_t Start(uint64_t due, uint64_t now, uint64_t refresh, double period, double frameNs) {
        const uint64_t base = std::max(due, now);
        m_began = base;
        m_aimed = 0;
        // (the screen as fast as the board or slower, or following its frames, or the work not measured yet, or too
        // long to leave room: as it was)
        if (period <= 0 || period > frameNs * 0.998 || m_work <= 0 || m_work + m_margin >= period * 0.9) {
            return base;
        }
        const double ahead = m_work + m_margin;
        // (the refresh this frame goes up at with no delay: the first after its work from `base`. Started later by as
        // much as leaves its work and the margin before it; where that is less than nothing, at `base`, as it was)
        uint64_t aimed = FirstAtOrAfter(base + static_cast<uint64_t>(m_work), refresh, period);
        // (never the refresh the frame before goes up at, or one before it: a frame waits behind the one before)
        if (m_lastUp && aimed < m_lastUp + static_cast<uint64_t>(period * 0.5)) {
            aimed = FirstAtOrAfter(m_lastUp + static_cast<uint64_t>(period * 0.5), refresh, period);
        }
        m_aimed = aimed;
        m_began = aimed > base + static_cast<uint64_t>(ahead) ? aimed - static_cast<uint64_t>(ahead) : base;
        return m_began;
    }
    // The frame's picture handed to the screen at `at`: its work measured, a refresh missed noted (the margin wider;
    // narrower again after a long while with none). The refresh it goes up at: the one aimed at, or where it was missed
    // or there was no delay, the next after `at` on the refreshes given (0: not known)
    uint64_t Handed(uint64_t at, uint64_t refresh, double period) {
        if (m_began && at > m_began && period > 0) {
            // (the longest of late, decaying by 2% a frame: a frame held up once is kept for a second or two)
            const double work = std::min(static_cast<double>(at - m_began), period);
            m_work = std::max(work, m_work * 0.98);
        }
        m_began = 0;
        const uint64_t aimed = m_aimed;
        m_aimed = 0;
        if (aimed) {
            if (at <= aimed) {
                if (++m_calm >= 600 && m_margin > kLeastMargin) {
                    m_margin = std::max(m_margin - 250000.0, kLeastMargin);
                    m_calm = 0;
                }
                m_lastUp = aimed;
                return aimed;
            }
            m_missed++;
            m_margin = std::min(m_margin + 500000.0, kMostMargin);
            m_calm = 0;
        }
        if (period <= 0) {
            m_lastUp = 0;
            return 0;
        }
        // (the next refresh after it, or the one after the frame before's: it waits behind that one)
        uint64_t up = FirstAtOrAfter(at + 1, refresh, period);
        if (m_lastUp && up < m_lastUp + static_cast<uint64_t>(period * 0.5)) {
            up = FirstAtOrAfter(m_lastUp + static_cast<uint64_t>(period * 0.5), refresh, period);
        }
        m_lastUp = up;
        return up;
    }
    // The frames' order broken (the menu up, fast forward, the clock lost): the next starts afresh
    void Reset() { m_aimed = m_lastUp = m_began = 0; }

    double Work() const { return m_work; }
    double Margin() const { return m_margin; }
    // Refreshes missed since the last call
    int TakeMissed() {
        const int missed = m_missed;
        m_missed = 0;
        return missed;
    }

    // The first refresh at or after `at`, the refreshes `period` apart through `refresh`
    static uint64_t FirstAtOrAfter(uint64_t at, uint64_t refresh, double period) {
        const double after = static_cast<double>(static_cast<int64_t>(at - refresh)); // (negative: `refresh` to come)
        return refresh + static_cast<uint64_t>(static_cast<int64_t>(std::ceil(after / period) * period));
    }

private:
    double m_work = 0, m_margin = kLeastMargin;
    uint64_t m_aimed = 0, m_lastUp = 0, m_began = 0; // (m_lastUp: the refresh the frame before goes up at)
    int m_missed = 0, m_calm = 0;
};

} // namespace recomp
