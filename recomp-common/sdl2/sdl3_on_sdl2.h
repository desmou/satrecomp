// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
// The arcade monitor's SDL 3 calls (arcade_sdl.h, arcade_screen.h/.cpp), on SDL 2, for a port that has not moved to
// SDL 3 (a port still on SDL 2). The three headers beside this one (sdl2/SDL3/SDL.h, SDL_stdinc.h, SDL_video.h) are
// what those files include as <SDL3/...>; a port with SDL 2 puts recomp-common/sdl2 on its include path (before
// anything that has SDL 3's) and compiles arcade_screen.cpp as it is. A port with SDL 3 never sees this.
//
// What differs, and how it is bridged:
//   - A display is a number from 1 in the order SDL 2 lists them (SDL 3's SDL_DisplayID; 1 is the main screen).
//   - SDL_DisplayMode: SDL 3's (a float refresh rate and its fraction, a pixel density), made from SDL 2's (a whole
//     number of hertz: a mode of 59.94 Hz is listed as 59 or 60; SDL 2 cannot name another). Its own type under the
//     name SDL_DisplayMode from here on, so use SDL 2's own mode functions before including this.
//   - Full screen: SDL 3's mode for the window (SDL_SetWindowFullscreenMode) is SDL 2's exclusive full screen
//     (SDL_WINDOW_FULLSCREEN with the window's display mode); with none, its desktop full screen. Kept for the one
//     window these ports have.
//   - SDL_GetTicksNS, SDL_DelayPrecise, SDL_SyncWindow, SDL_GetWindowSizeInPixels, SDL_GetDisplayForWindow: made from
//     SDL 2's counter, delay, event pump, renderer or drawable size, and window display index.
//   - Windows: SDL_GetWindowProperties and SDL_PROP_WINDOW_WIN32_HWND_POINTER give the window's HWND (SDL_syswm.h).
#pragma once

#include <SDL.h>
#include <SDL_syswm.h>

#include <cstdint>
#include <cstring>

typedef Uint32 SDL_DisplayID;
typedef SDL_DisplayMode Sdl2DisplayMode;

// SDL 3's mode, under SDL 3's name from here on
struct Sdl3DisplayMode {
    SDL_DisplayID displayID;
    Uint32 format;
    int w, h;
    float pixel_density;
    float refresh_rate;
    int refresh_rate_numerator, refresh_rate_denominator;
    Sdl2DisplayMode sdl2; // (what SDL 2 listed)
};
#define SDL_DisplayMode Sdl3DisplayMode

// the SDL 3 name of a display's centre: SDL 2's takes an index from 0
#undef SDL_WINDOWPOS_CENTERED_DISPLAY
#define SDL_WINDOWPOS_CENTERED_DISPLAY(X) (SDL_WINDOWPOS_CENTERED_MASK | static_cast<Uint32>((X)-1))

namespace sdl3on2 {
inline Sdl3DisplayMode Mode(SDL_DisplayID display, const Sdl2DisplayMode &from) {
    Sdl3DisplayMode mode{};
    mode.displayID = display;
    mode.format = from.format;
    mode.w = from.w;
    mode.h = from.h;
    mode.pixel_density = 1.0f; // (SDL 2's sizes are in points: the arcade modes are the ones a screen lists, 1:1)
    mode.refresh_rate = static_cast<float>(from.refresh_rate);
    mode.refresh_rate_numerator = from.refresh_rate;
    mode.refresh_rate_denominator = 1;
    mode.sdl2 = from;
    return mode;
}
// The window's own full screen mode, if it was given one (one window)
inline Sdl3DisplayMode &Chosen() {
    static Sdl3DisplayMode chosen;
    return chosen;
}
inline bool &HasChosen() {
    static bool has = false;
    return has;
}
} // namespace sdl3on2

inline SDL_DisplayID SDL_GetPrimaryDisplay() {
    return 1;
}
// The displays' ids, ended by 0, in a block SDL_free takes
inline SDL_DisplayID *SDL_GetDisplays(int *count) {
    const int n = SDL_GetNumVideoDisplays();
    SDL_DisplayID *all = static_cast<SDL_DisplayID *>(SDL_malloc(sizeof(SDL_DisplayID) * static_cast<size_t>(n > 0 ? n + 1 : 1)));
    if (!all) {
        if (count) {
            *count = 0;
        }
        return nullptr;
    }
    for (int i = 0; i < n; i++) {
        all[i] = static_cast<SDL_DisplayID>(i + 1);
    }
    all[n > 0 ? n : 0] = 0;
    if (count) {
        *count = n > 0 ? n : 0;
    }
    return all;
}
inline const SDL_DisplayMode *SDL_GetDesktopDisplayMode(SDL_DisplayID display) {
    static SDL_DisplayMode desktop[16];
    if (display < 1 || display > 16) {
        return nullptr;
    }
    Sdl2DisplayMode from{};
    if (SDL_GetDesktopDisplayMode(static_cast<int>(display) - 1, &from) != 0) {
        return nullptr;
    }
    desktop[display - 1] = sdl3on2::Mode(display, from);
    return &desktop[display - 1];
}
// The modes the display lists: an array of pointers to modes, in one block SDL_free takes
inline SDL_DisplayMode **SDL_GetFullscreenDisplayModes(SDL_DisplayID display, int *count) {
    const int n = display >= 1 ? SDL_GetNumDisplayModes(static_cast<int>(display) - 1) : 0;
    if (count) {
        *count = 0;
    }
    if (n <= 0) {
        return nullptr;
    }
    const size_t pointers = sizeof(SDL_DisplayMode *) * static_cast<size_t>(n + 1);
    char *block = static_cast<char *>(SDL_malloc(pointers + sizeof(SDL_DisplayMode) * static_cast<size_t>(n)));
    if (!block) {
        return nullptr;
    }
    SDL_DisplayMode **list = reinterpret_cast<SDL_DisplayMode **>(block);
    SDL_DisplayMode *modes = reinterpret_cast<SDL_DisplayMode *>(block + pointers);
    int made = 0;
    for (int i = 0; i < n; i++) {
        Sdl2DisplayMode from{};
        if (SDL_GetDisplayMode(static_cast<int>(display) - 1, i, &from) == 0) {
            modes[made] = sdl3on2::Mode(display, from);
            list[made] = &modes[made];
            made++;
        }
    }
    list[made] = nullptr;
    if (count) {
        *count = made;
    }
    return list;
}
inline bool SDL_GetDisplayBounds(SDL_DisplayID display, SDL_Rect *rect) {
    return display >= 1 && SDL_GetDisplayBounds(static_cast<int>(display) - 1, rect) == 0;
}
inline SDL_DisplayID SDL_GetDisplayForWindow(SDL_Window *window) {
    const int at = SDL_GetWindowDisplayIndex(window);
    return at < 0 ? 0 : static_cast<SDL_DisplayID>(at + 1);
}

// Full screen in a mode (exclusive), or the desktop's; nullptr: none of its own
inline bool SDL_SetWindowFullscreenMode(SDL_Window *window, const SDL_DisplayMode *mode) {
    sdl3on2::HasChosen() = mode != nullptr;
    if (!mode) {
        return SDL_SetWindowDisplayMode(window, nullptr) == 0;
    }
    sdl3on2::Chosen() = *mode;
    return SDL_SetWindowDisplayMode(window, &mode->sdl2) == 0;
}
inline const SDL_DisplayMode *SDL_GetWindowFullscreenMode(SDL_Window *) {
    return sdl3on2::HasChosen() ? &sdl3on2::Chosen() : nullptr;
}
inline bool SDL_SetWindowFullscreen(SDL_Window *window, bool full) {
    return SDL_SetWindowFullscreen(window, static_cast<Uint32>(full ? (sdl3on2::HasChosen() ? SDL_WINDOW_FULLSCREEN : SDL_WINDOW_FULLSCREEN_DESKTOP) : 0)) == 0;
}
// (SDL_WINDOW_FULLSCREEN is a bit of SDL 2's desktop full screen too)
inline void SDL_SyncWindow(SDL_Window *) {
    SDL_PumpEvents();
    SDL_Delay(20);
    SDL_PumpEvents();
}
inline void SDL_GetWindowSizeInPixels(SDL_Window *window, int *w, int *h) {
    SDL_Renderer *renderer = SDL_GetRenderer(window);
    if (!renderer || SDL_GetRendererOutputSize(renderer, w, h) != 0) {
        SDL_GetWindowSize(window, w, h);
    }
}

inline uint64_t SDL_GetTicksNS() {
    static const uint64_t start = SDL_GetPerformanceCounter();
    const uint64_t freq = SDL_GetPerformanceFrequency();
    const uint64_t now = SDL_GetPerformanceCounter() - start;
    return now / freq * 1000000000ull + now % freq * 1000000000ull / freq;
}
// The wait to within a fraction of a millisecond: the delay for most of it, the rest spent looking at the clock
inline void SDL_DelayPrecise(uint64_t ns) {
    const uint64_t end = SDL_GetTicksNS() + ns;
    if (ns > 2000000) {
        SDL_Delay(static_cast<Uint32>((ns - 2000000) / 1000000));
    }
    while (SDL_GetTicksNS() < end) {
    }
}

#ifdef _WIN32
typedef SDL_Window *SDL_PropertiesID; // (the window itself: what GetPointerProperty needs)
#define SDL_PROP_WINDOW_WIN32_HWND_POINTER "SDL.window.win32.hwnd"
inline SDL_PropertiesID SDL_GetWindowProperties(SDL_Window *window) {
    return window;
}
inline void *SDL_GetPointerProperty(SDL_PropertiesID window, const char *name, void *fallback) {
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (window && !std::strcmp(name, SDL_PROP_WINDOW_WIN32_HWND_POINTER) && SDL_GetWindowWMInfo(window, &info)) {
        return info.info.win.window;
    }
    return fallback;
}
#endif
