// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
// The mouse pointer hidden while it is still, as a video player does: in the game it goes after two seconds without
// moving, and comes back as soon as the mouse moves, clicks or scrolls. While the in-game menu is open (it takes the
// mouse) it stays, and so it does for whatever else the port wants it for (`keep`).
//
// IdleCursor is the rule alone, with the time given (no SDL, for a port on anything). IdleMouse is it on SDL 3: the port
// keeps one, hands it every event (Event) and once a frame says whether the pointer must stay (Frame); it shows and
// hides SDL's cursor only when that changes. A touch screen's taps (SDL_TOUCH_MOUSEID) never bring it back.
//
// The player can have it hidden all the time instead (the launcher's Controllers page, [launcher] hide_pointer = 1,
// given to the games in RECOMP_HIDE_POINTER = 1, as on an arcade cabinet): then moving the mouse does not bring it
// back, and it shows only while `keep` says (the in-game menu open).
//
// Header only.
#pragma once

#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace recomp {

// Whether the player wants the pointer hidden in the game whatever the mouse does (RECOMP_HIDE_POINTER = "1")
inline bool ParseHidePointer(const char *value) {
    return value && std::strcmp(value, "1") == 0;
}

inline bool HidePointerFromEnvironment() {
    return ParseHidePointer(std::getenv("RECOMP_HIDE_POINTER"));
}

class IdleCursor {
public:
    static constexpr uint64_t kHideAfterMs = 2000;

    explicit IdleCursor(uint64_t hide_after_ms = kHideAfterMs, bool always = false) : m_after(hide_after_ms), m_always(always) {}

    // The mouse moved, clicked or scrolled at `now_ms`
    void Woke(uint64_t now_ms) {
        m_last = now_ms;
        m_seen = true;
    }
    // Whether the pointer is shown at `now_ms`; `keep` (the menu open, say) shows it whatever the time. Until the mouse
    // is first used, time runs from the first question.
    bool Shown(uint64_t now_ms, bool keep) {
        if (!m_seen) {
            Woke(now_ms);
        }
        if (keep) {
            m_last = now_ms; // (the full time again once the menu closes)
            return true;
        }
        return !m_always && now_ms - m_last < m_after;
    }

    // Hidden whatever the mouse does (but kept)
    bool Always() const { return m_always; }

private:
    uint64_t m_after;
    bool m_always; // (hidden whatever the mouse does, unless kept)
    uint64_t m_last = 0;
    bool m_seen = false;
};

} // namespace recomp

#if defined(__has_include)
#if __has_include(<SDL3/SDL_events.h>) && __has_include(<SDL3/SDL_mouse.h>) && __has_include(<SDL3/SDL_timer.h>)
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_mouse.h>
#include <SDL3/SDL_timer.h>

#define RECOMP_IDLE_MOUSE 1 // (IdleMouse is here)

namespace recomp::sdl {

class IdleMouse {
public:
    explicit IdleMouse(uint64_t hide_after_ms = IdleCursor::kHideAfterMs, bool always = HidePointerFromEnvironment())
        : m_rule(hide_after_ms, always) {}

    // Every SDL event; true for the mouse's own (moved, clicked, scrolled), which bring the pointer back
    bool Event(const SDL_Event &event) {
        switch (event.type) {
        case SDL_EVENT_MOUSE_MOTION:
            if (event.motion.which == SDL_TOUCH_MOUSEID) {
                return false;
            }
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (event.button.which == SDL_TOUCH_MOUSEID) {
                return false;
            }
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            if (event.wheel.which == SDL_TOUCH_MOUSEID) {
                return false;
            }
            break;
        default:
            return false;
        }
        m_rule.Woke(SDL_GetTicks());
        if (!m_rule.Always()) {
            Apply(true);
        }
        return true;
    }

    // Once a frame: `keep` true while the pointer must stay (the in-game menu open, the game using the mouse)
    void Frame(bool keep) { Apply(m_rule.Shown(SDL_GetTicks(), keep)); }

    // Whether the pointer is shown now (as last set here)
    bool Shown() const { return m_shown; }

private:
    void Apply(bool shown) {
        if (shown == m_shown) {
            return;
        }
        m_shown = shown;
        if (shown) {
            SDL_ShowCursor();
        } else {
            SDL_HideCursor();
        }
    }

    IdleCursor m_rule;
    bool m_shown = true;
};

} // namespace recomp::sdl
#endif
#endif
