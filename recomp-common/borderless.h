// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
// Full screen as a borderless window: the Display page's "Full screen as" (feature `display_borderless`). Full screen:
// SDL's own, the game takes the screen over. Borderless window: a window with no edges as large as the screen, for
// what needs the game in a window (HDR made by the graphics card, as NVIDIA RTX HDR; overlays and recorders; switching
// to other windows at once). Where and how large the window was before is kept, to put it back. (sf3comp's, its issue
// #20, made shared.)
//
// The port keeps one BorderlessWindow beside its window, asks it IsFullScreen (never SDL_WINDOW_FULLSCREEN alone: a
// borderless window has no such flag), and goes full screen and back with Go, from the launcher's Full screen, F11 and
// Alt+Enter alike, so all of them go to whichever is chosen. When the choice changes while the window is full screen,
// Go(window, false) and Go(window, true) again. A port with an arcade monitor's full screen resolutions (arcade_sdl.h)
// passes Go an `exclusive` that gives the window its mode (ArcadeScreen::SetFullscreen) and never chooses borderless
// with one of those: they always take the screen over.
//
// Header only, SDL 3 (or SDL 2 with recomp-common/sdl2 on the include path, as the arcade files take it).
#pragma once

#include <SDL3/SDL_video.h>

#include <cstdio>
#include <string>

namespace recomp::sdl {

constexpr const char *kBorderlessFeature = "display_borderless";
constexpr const char *kBorderlessName = "Full screen as";
constexpr const char *kBorderlessChoices[] = {"Full screen", "Borderless window"};
// The feature's description: `keys` is how the port goes full screen while playing ("F11 and Alt+Enter"), `arcade`
// whether it has an arcade monitor's full screen resolutions
inline std::string BorderlessDescription(const char *keys = "F11 and Alt+Enter", bool arcade = false) {
    std::string text = "Full screen: the game takes the screen over. Borderless window: a window with no edges as large as the "
                       "screen, in its place, for what needs the game in a window: HDR made by the graphics card (NVIDIA RTX HDR), "
                       "overlays and recorders, switching to other windows at once. The launcher's Full screen";
    text += keys && *keys ? std::string(", ") + keys : std::string();
    text += " go to whichever is chosen.";
    if (arcade) {
        text += " Not with the Arcade monitor's full screen resolutions, which always take the screen over.";
    }
    return text;
}

class BorderlessWindow {
public:
    // Whether the window is borderless now
    bool On() const { return m_on; }
    // Whether the window is full screen, either way
    bool IsFullScreen(SDL_Window *window) const {
        return window && ((SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) || m_on);
    }

    // The window made edgeless and as large as the screen `display`, all of it (again: a window made anew while
    // borderless, for or without a shader, say)
    static void Cover(SDL_Window *window, SDL_DisplayID display) {
        SDL_Rect bounds{};
        if (!Bounds(display, bounds)) {
            fprintf(stderr, "borderless window: %s\n", SDL_GetError());
            return;
        }
        Bordered(window, false);
        SDL_SetWindowPosition(window, bounds.x, bounds.y);
        SDL_SetWindowSize(window, bounds.w, bounds.h);
        SDL_SyncWindow(window);
    }
    // Borderless from a window: where it was and how large kept, then the screen covered
    void Enter(SDL_Window *window, SDL_DisplayID display) {
        m_maximized = SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED;
        if (m_maximized) {
            SDL_RestoreWindow(window);
            SDL_SyncWindow(window);
        }
        SDL_GetWindowPosition(window, &m_x, &m_y);
        SDL_GetWindowSize(window, &m_width, &m_height);
        m_on = true;
        Cover(window, display);
    }
    // A window again, where it was and as large (nothing if it isn't borderless)
    void Leave(SDL_Window *window) {
        if (!m_on) {
            return;
        }
        m_on = false;
        Bordered(window, true);
        SDL_SetWindowSize(window, m_width, m_height);
        SDL_SetWindowPosition(window, m_x, m_y);
        if (m_maximized) {
            SDL_MaximizeWindow(window);
        }
        SDL_SyncWindow(window);
    }

    // Full screen (`full`) or a window again, full screen the way chosen now (`borderless`) on the screen `display`; a
    // full screen of the other way becomes this one. `exclusive(window, full)` is called just before SDL's full screen
    // is entered (true) and just after it is left (false): an arcade mode given or taken back
    template <typename Exclusive>
    void Go(SDL_Window *window, bool full, bool borderless, SDL_DisplayID display, Exclusive &&exclusive) {
        if (!window || (full == IsFullScreen(window) && (!full || borderless == m_on))) {
            return;
        }
        if (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) {
            SDL_SetWindowFullscreen(window, false);
            SDL_SyncWindow(window);
            exclusive(window, false);
        }
        Leave(window);
        if (!full) {
            return;
        }
        if (borderless) {
            Enter(window, display);
        } else {
            exclusive(window, true);
            SDL_SetWindowFullscreen(window, true);
        }
    }
    void Go(SDL_Window *window, bool full, bool borderless, SDL_DisplayID display) {
        Go(window, full, borderless, display, [](SDL_Window *, bool) {});
    }
    // The screen the window is on now (where Cover goes when the port has no choice of screen)
    static SDL_DisplayID DisplayOf(SDL_Window *window) {
        const SDL_DisplayID display = window ? SDL_GetDisplayForWindow(window) : 0;
        return display ? display : SDL_GetPrimaryDisplay();
    }

private:
    static bool Bounds(SDL_DisplayID display, SDL_Rect &bounds) { return SDL_GetDisplayBounds(display, &bounds); }
#if SDL_MAJOR_VERSION == 2 // (recomp-common/sdl2: SDL 2's own, which takes an SDL_bool)
    static void Bordered(SDL_Window *window, bool bordered) { SDL_SetWindowBordered(window, bordered ? SDL_TRUE : SDL_FALSE); }
#else
    static void Bordered(SDL_Window *window, bool bordered) { SDL_SetWindowBordered(window, bordered); }
#endif
    bool m_on = false, m_maximized = false;
    int m_x = 0, m_y = 0, m_width = 0, m_height = 0;
};

} // namespace recomp::sdl
