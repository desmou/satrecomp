// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
// The rest of an arcade monitor (arcade_sdl.h is its modes and screen): a mode made at the board's exact rate with
// Switchres, the frames synced to the screen's refreshes, and a frame delay. The same in every arcade port (taken from
// cps2recomp's: its PRs #417 and #420).
//
//   Make the mode at the board's rate (Windows): with the Full screen resolution at the board's or Super, full screen has
//     Switchres (GroovyMAME's modeline generator, GPL-2.0-or-later, downloaded at build time: switchres.cmake) make that
//     mode at exactly the board's rate within the Monitor preset's ranges, switch the desktop to it, and go full screen
//     on that desktop; the desktop comes back at the end. On failure: the modes the system lists, as without it.
//   Keep the board's pace (off by default): off, in full screen at an arcade mode the frames are paced by the screen's
//     refreshes (VSync on, one frame a refresh), as a mode the system lists is seldom exactly the board's rate; on, by the
//     board's clock, as in a window. Online always the board's pace.
//   The frame delay (synced, where the system says when the screen refreshes: RefreshClock): each frame's controls read
//     and its picture made as late before the refresh it goes up at as its recent work and a margin allow.
//   The frame delay on the board's clock (VSync on, any screen faster than the board; full screen, or on macOS and Linux
//     in a window too; where the system says when the screen refreshes): the frames still the board's, each going up at the refresh it would
//     without it, only its start later, as late before that refresh as its work allows (frame_delay.h).
//     RECOMP_FRAME_DELAY=0 in the environment turns it off (the refreshes still followed, for the input lag readout).
//
// The port keeps the choices as features (arcade_sdl.h has their names and descriptions), and has one ArcadeScreen:
//   SetFullscreen when the window is made and when the choices change (Follow each frame does that), OnArcade for the
//   picture's place and the compact menu, Pace each frame (Paced says whether to pace by the screen; WorkDone just
//   before the picture is shown; Shown just after it, which waits as the frame delay says; on the board's clock instead,
//   BoardStart for when the next frame starts, and Handed just after the picture is shown), Menu while the in-game menu
//   is up, and Close at the end (the desktop's mode as it was). A board whose picture changes while playing (a console's
//   video mode: its lines, or its rate with its dot clock) says so with SetBoard.
//
// The port compiles arcade_screen.cpp, and on Windows links Switchres: include(recomp-common/switchres.cmake) and
// recomp_switchres(<target>).
#pragma once

#include "arcade_sdl.h"
#include "frame_delay.h"

#include <SDL3/SDL.h>

#include <cstdint>
#include <string>

namespace recomp::sdl {

// Switchres's monitor presets, in the order of the Monitor choice's names (arcade_sdl.h's kMonitorNames)
constexpr const char *kMonitorPresets[] = {"arcade_15", "generic_15", "ntsc", "pal", "arcade_15_25", "arcade_15_25_31", "arcade_31"};
constexpr int kMonitorPresetCount = sizeof kMonitorPresets / sizeof kMonitorPresets[0];

// A mode Switchres made and switched the desktop to
struct MadeMode {
    int width = 0, height = 0;
    double vfreq = 0, hfreq = 0; // (hertz)
    bool exact = false;          // its refresh is the one asked for (else the nearest the monitor's ranges allow)
};
// Whether this build has Switchres (Windows)
bool SwitchresBuilt();
// The desktop of the screen `screen` (0 the main one, then the order the system lists them) switched to a mode of
// `width` x `height` at `rate` hertz, made by Switchres for the monitor `monitor` (one of kMonitorPresets); false and
// `error` if it could not be. Never interlaced, unless `interlaced` (a board that sends its picture so: ArcadeBoard)
bool SwitchresMake(int screen, const char *monitor, int width, int height, double rate, MadeMode &made, std::string &error,
                   bool interlaced = false);
// The picture's size and place on a CRT, in steps either way of kCrtGeometrySteps: Switchres's geometry, the mode's own
// timings (the picture is never scaled): `width` 2% a step (h_size), `across` 2 of the board's columns a step to the
// right (h_shift), `down` a line a step (v_shift). A monitor's, so the machine's: one for every port and game
struct CrtGeometry {
    int width = 0, across = 0, down = 0;
    bool operator==(const CrtGeometry &other) const { return width == other.width && across == other.across && down == other.down; }
    bool operator!=(const CrtGeometry &other) const { return !(*this == other); }
};
constexpr int kCrtGeometrySteps = 10;
// The machine's (crt.ini in recomp's own folder: SDL_GetPrefPath("recomp", "CRT")); none: all 0
CrtGeometry LoadCrtGeometry();
void SaveCrtGeometry(const CrtGeometry &geometry);
// Switchres's values for it: h_size, and h_shift in the mode's columns (`columns` across for the board's `boardWidth`)
double CrtHSize(const CrtGeometry &geometry);
int CrtHShift(const CrtGeometry &geometry, int columns, int boardWidth);
// The geometry the next mode Switchres makes has
void SwitchresGeometry(const CrtGeometry &geometry, int columns, int boardWidth);
// The mode Switchres made, made again with the geometry given (SwitchresGeometry) while it is up: false and `error`
// if it could not be (it is then as it was, or the desktop's)
bool SwitchresAdjust(MadeMode &made, std::string &error);
// Whether the desktop is in a mode Switchres made
bool SwitchresActive();
// The desktop as it was, and Switchres's modes taken back
void SwitchresRestore();

// The screen's refreshes, as the system says they happen, on a thread of the system's (Windows:
// D3DKMTWaitForVerticalBlankEvent; macOS: a CVDisplayLink; Linux: the DRM device's vertical blank). Started for the
// screen a window is on; elsewhere (Android, the web), or where the system can't say, Next is never true. Each refresh is
// counted its lead earlier: the time a picture has to be handed over by, where a compositor takes it before the refresh
// (macOS about 5 ms, measured; Linux 3 ms, not measured yet; RECOMP_SCREEN_LEAD_MS in the environment sets it)
class RefreshClock {
public:
    RefreshClock() = default;
    RefreshClock(const RefreshClock &) = delete;
    RefreshClock &operator=(const RefreshClock &) = delete;
    ~RefreshClock();
    void Start(SDL_Window *window);
    void Stop();
    // The time (SDL_GetTicksNS) of the refresh that follows `when`, and the time between refreshes; false while the
    // clock has seen too few of them to say
    bool Next(uint64_t when, uint64_t &next, double &period) const;
    // The lead the refreshes are counted early by (ns; 0 when not started)
    double Lead() const;
    // Whether the refreshes are followed in a window too (the compositor's lead counted: macOS, Linux), or in full screen
    // only (Windows, whose compositor in a window takes the picture at a time the refreshes don't say)
    static bool FollowsWindows();

private:
    struct Impl;
    [[maybe_unused]] Impl *m_impl = nullptr;
};

// The player's Arcade monitor choices, as the port's features hold them now
struct ArcadeChoices {
    ArcadeMode mode = ArcadeMode::Off; // Full screen resolution
    int screen = 0;                    // Screen
    bool switchres = false;            // Make the mode at the board's rate (only where SwitchresBuilt)
    int monitor = 0;                   // Monitor (an index of kMonitorPresets)
    bool boardPace = false;            // Keep the board's pace
};

class ArcadeScreen {
public:
    explicit ArcadeScreen(const ArcadeBoard &board) : m_board(board) {}
    ArcadeScreen(const ArcadeScreen &) = delete;
    ArcadeScreen &operator=(const ArcadeScreen &) = delete;
    ~ArcadeScreen() { Close(); }

    // The window's full screen as chosen: with Make the mode at the board's rate and the window going full screen
    // (`full`), the desktop switched to Switchres's mode and the window full screen on that desktop; else the chosen
    // screen's listed arcade mode (arcade_sdl.h's SetFullscreenMode). Kept by the window for F11 and Alt+Enter too
    void SetFullscreen(SDL_Window *window, const ArcadeChoices &choices, bool full);
    // Each frame, with the choices as they are now: the window to the screen and mode chosen, where they changed (the
    // menu can put them back to off)
    void Follow(SDL_Window *window, const ArcadeChoices &choices);
    // Whether the window is full screen in an arcade mode: one it was given, or the desktop in the mode Switchres made
    bool OnArcade(SDL_Window *window) const;

    // Whether this frame is paced by the screen (full screen at an arcade mode, Keep the board's pace off, not online):
    // the port then turns VSync on and calls Shown instead of keeping its own frame timer. Starts and stops the refresh
    // clock as it changes
    // Otherwise, with `vsync` (the port's own VSync on, its pictures shown at the screen's refreshes) and the window
    // full screen, the frames on the board's clock get a frame delay of their own: BoardStart and Handed
    bool Paced(SDL_Window *window, const ArcadeChoices &choices, bool online, bool vsync = false);
    // Not synced, on the board's clock, the next frame due at `due` and the time `now`: when it starts. `due` itself;
    // but with Paced's `vsync`, full screen and the screen's refreshes known, as late as the frame delay allows before
    // the refresh it goes up at (never before `due`, never so late that it goes up at a later refresh)
    uint64_t BoardStart(uint64_t due, uint64_t now);
    // Not synced, just after the picture is handed to the screen: where BoardStart's frame delay can be (Paced's
    // `vsync`, full screen), the time of the refresh it goes up at (0 if the refreshes aren't known). For the port's
    // input lag readout
    uint64_t Handed();
    // This frame's work done (the game run; its picture about to be drawn and shown). The frame delay measures up to here
    void WorkDone();
    // Synced, just after the picture is shown: waits as the frame delay says (or, where the refreshes aren't known, no
    // sooner than nine tenths of a board's frame after the last). Returns the time the next frame starts
    uint64_t Shown();
    // Not synced, on the board's clock: in an arcade mode, the rate as measured goes in the log
    void BoardPace(bool arcade);
    // The in-game menu up: its time is not the game's (the rates measured, and the frame delay's last frame, start again)
    void Menu();
    // The end: the refresh clock stopped, the desktop's mode as it was
    void Close();
    // The CRT picture's size and place (the machine's, LoadCrtGeometry, at the start): kept for the modes made from
    // now, and the mode Switchres made now made again with it. Returns whether it took effect on the screen
    bool SetGeometry(const CrtGeometry &geometry);
    const CrtGeometry &Geometry() const { return m_geometry; }
    // The board's picture as it is now, where it changes while playing (a console's video mode): kept for the modes made
    // from now, the frame delay and the log. Where the window is full screen in an arcade mode no longer the board's
    // (ArcadeModeOutdated: other lines, or another rate), its mode made again for the board as it is now, as the window
    // was given it (SetFullscreen's choices): out of full screen and back, as Follow does, so a CRT shows nothing for a
    // moment. Returns whether the mode was made again
    bool SetBoard(SDL_Window *window, const ArcadeBoard &board);
    const ArcadeBoard &Board() const { return m_board; }

private:
    ArcadeBoard m_board;
    ArcadeChoices m_chosen; // (SetFullscreen's last choices: SetBoard makes the mode again with them)
    CrtGeometry m_geometry = LoadCrtGeometry();
    int m_columns = 0; // (the columns of the mode Switchres made)
    // (Follow's last choices)
    bool m_started = false;
    ArcadeChoices m_followed;
    // (Paced's refresh clock, and the window size it was started at)
    RefreshClock m_clock;
    bool m_clockOn = false;
    int m_clockWidth = 0, m_clockHeight = 0;
    SDL_DisplayID m_clockDisplay = 0;
    // (the frame delay on the board's clock: Paced's `vsync`, full screen)
    bool m_boardClock = false;
    recomp::FrameDelay m_boardDelay;
    uint64_t m_boardSince = 0; // (its log's: the measuring's start, the frames and the delays since)
    int m_boardFrames = 0;
    double m_boardDelaySum = 0;
    // (the frame delay, in nanoseconds)
    uint64_t m_syncLast = 0, m_syncSince = 0; // (the last frame's time, the measuring's start)
    int m_syncFrames = 0;
    double m_work = 0, m_margin = 1.5e6, m_delaySum = 0;
    uint64_t m_aimed = 0;   // (the refresh the frame being made was to be ready for)
    uint64_t m_workEnd = 0; // (when this frame's work was done: the wait for the screen not counted)
    int m_missed = 0, m_calm = 0;
    // (the board's pace in an arcade mode: the rate as measured, for the log)
    uint64_t m_paceSince = 0;
    int m_paceFrames = 0;
};

} // namespace recomp::sdl
