// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of satrecomp: https://github.com/tmcleroy/satrecomp
// Shared state between the port's entry point (main.cpp) and its frontends.
#pragma once

#include "backend.h" // (which machine: runtime/backend.h)

#include "disc_files.h"
#include "hle_bios.h"
#include "menu.h"
#include "soundtrack.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <mutex>
#include <functional>
#include <string>
#include <vector>

namespace satrecomp::sound {
class Generator;
}
namespace satrecomp::video {
class Renderer;
class YmirAdapter;
class Gpu;
} // namespace satrecomp::video
struct SDL_GPUDevice;

namespace port {

// Saturn control pad buttons, as bits that are 1 while pressed (the hardware report is inverted).
enum PadButton : uint16_t {
    kPadRight = 1u << 15,
    kPadLeft = 1u << 14,
    kPadDown = 1u << 13,
    kPadUp = 1u << 12,
    kPadStart = 1u << 11,
    kPadA = 1u << 10,
    kPadC = 1u << 9,
    kPadB = 1u << 8,
    kPadR = 1u << 7,
    kPadX = 1u << 6,
    kPadY = 1u << 5,
    kPadZ = 1u << 4,
    kPadL = 1u << 3,
    // (player 2's word alone, never a button: nothing is in port 2; Game::secondPortEmpty)
    kPadAbsent = 1u << 0,
};

struct Options {
    std::string biosPath;
    std::string discPath;     // the disc in the drive at power on (the first --disc)
    std::vector<std::string> discPaths; // every --disc: a game of several discs is given each the player has
    std::string extraDiscPath; // another disc of the game: files not on discPath are read from it (optional)
    // A game on several discs: its other discs (--other-disc, any number; empty ones left out), put in the drive when
    // the game asks for one, or from the menu's Change disc
    std::vector<std::string> otherDiscPaths;
    std::string soundtrack;   // a custom soundtrack's folder (soundtrack.h; none: "soundtrack" beside settings.ini)
    std::string backupPath;   // internal backup memory image (created when missing)
    std::string moviePlay;    // input movie to replay
    std::string movieRecord;  // input movie to write
    std::string shotPrefix;   // PNG prefix for --shot-every
    std::string hashLog;      // per-frame state hash log
    std::string recordBlocks; // block database to update (see runtime/recomp.h)
    std::string cpuMode = "native"; // native | free | recomp | interp | pure
    std::string video;        // gpu | software (default: gpu in a window, software headless)
    uint32_t internalScale = 0; // gpu: times the original resolution polygons are drawn at (0: as the window needs)
    uint32_t outputWidth = 0, outputHeight = 448; // gpu, headless: the picture's size (width 0: as its shape asks)
    float aspect = 4.0f / 3.0f; // the picture's shape; wider than 4:3 is widescreen (gpu only)
    std::string features;     // comma-separated feature names
    bool zoom = false;        // --zoom: the feature "zoom" on, whatever settings.ini and --features say
    std::string settingsPath; // settings.ini with the player's feature choices (written when one is changed in the game)
    std::string stateSave, stateLoad; // tests: "FRAME:path": save or load a state when that frame is reached
    std::string dumpRam;      // prefix: write <prefix>high.bin / low.bin (work RAM) at exit
    uint64_t frames = 0;      // stop after this many frames (0 = run until closed)
    uint64_t autoSeed = 0;    // nonzero: random input (exploration), seeded
    uint64_t autoFrom = 0;    // first frame of random input
    uint32_t shotEvery = 0;
    bool headless = false;
    bool fullscreen = false;
    bool mute = false;
    bool unthrottled = false;
    bool stats = false;
    bool videoStats = false;
    int scale = 0;            // the window's size in times 240 lines (0: as the Display page's Window size says)
    std::string shader;       // a shader preset to draw through, whatever the Display page says
};

// The 3D Control Pad's analog mode in a port (Game::analogPad): kStickOn and its stick and triggers as
// Machine::readAnalog gives them; 0 for the digital pad
constexpr uint64_t kStickOn = 1ull << 32;

// An input movie: pad states that change at given frame numbers. Text format, one change per line:
//   <frame> <pad1 hex> <pad2 hex> [<stick1> <stick2>]
// A stick is `-` for the digital pad, or the 3D Control Pad's analog mode: x, y, r and l, two hex digits each (a
// recording made with it in use has the two on every line; one without them is of the digital pad throughout).
struct Movie {
    std::map<uint64_t, std::pair<uint16_t, uint16_t>> changes;
    std::map<uint64_t, std::pair<uint64_t, uint64_t>> sticks; // (at the frames of changes, in a recording with them)
    bool Load(const std::string &path);
    bool Save(const std::string &path) const;
};

struct Port {
    Options opt;
    std::unique_ptr<satrecomp::Machine> saturn;

    // Latest finished frame (XBGR8888), written by the core's render callback
    std::mutex fbMutex;
    std::vector<uint32_t> fb;
    uint32_t fbWidth = 0, fbHeight = 0;
    uint64_t fbSerial = 0;

    // Pad states (pressed bits) for the current frame
    std::atomic<uint16_t> pad[2] = {0, 0};
    // The 3D Control Pad's analog mode (kStickOn and its stick and triggers), or 0 for the digital pad
    std::atomic<uint64_t> stick[2] = {0, 0};
    uint64_t frame = 0;

    Movie playMovie;
    Movie recMovie;
    uint16_t lastRec[2] = {0, 0};
    uint64_t lastStick[2] = {0, 0};
    uint64_t autoState = 0;

    // Audio sink, set by the frontend (called on the emulation thread for every 44.1 kHz stereo sample)
    void (*audioSink)(int16_t l, int16_t r, void *ctx) = nullptr;
    void *audioCtx = nullptr;

    FILE *hashFile = nullptr;
    bool temporaryBackup = false;
    uint64_t audioHash = 0xcbf29ce484222325ull; // of every sound sample so far
    // The discs (--disc, each that could be read), the first the one the game starts from. The one in the drive is the
    // machine's to say (it changes them, and a save state holds which); CurrentDisc is it.
    std::vector<std::unique_ptr<DiscFiles>> discs;
    DiscFiles &CurrentDisc();
    // A game of several discs: what each disc is called (game.cfg's `discs`, by number: "Disc 2"), the disc of a
    // number among `discs` (-1: not given), and changing to it (as the menu's Change disc does; ChangeDisc)
    std::string DiscName(int number) const;
    int DiscIndex(int number) const;
    bool ChangeDiscTo(int number);
    // After a frame: the disc the game asks for (Game::wantedDisc), changed to; or, when the player did not give it,
    // what to tell them (discNote: the window shows it while the game waits)
    void FollowWantedDisc();
    std::string discNote;
    int wantedBefore = 0; // (the disc the game last asked for and got: asked for again only after it stops asking)
    DiscFiles extraDiscFiles; // (--extra-disc: open when one was given and could be read)
    std::string noteAsked; // a note for the top of the picture, for a while (the frontend shows it, then clears it)
    // A game that asks for a disc and starts again from it (lift.h, AskForDisc): the disc asked for, put in at the end
    // of the frame and the console started from it (DiscAsked); the last one asked for that was not given (said once)
    int discAsked = 0, discMissing = 0;
    void DiscAsked();
    bool haveExtraDisc = false;
    Soundtrack soundtrack; // (a custom soundtrack: soundtrack.h)
    void OpenSoundtrack();
    bool OpenDiscFiles();
    void SetWideSplitsOn();
    satrecomp::video::YmirAdapter *videoAdapter = nullptr; // (owned by the video hardware)
    satrecomp::video::Renderer *videoRenderer = nullptr;   // (the adapter's)
    // Drawing by the GPU (video/gpu.h), when that is how the picture is made
    satrecomp::sound::Generator *soundGenerator = nullptr; // what makes the sound chip's samples (sound/generator.h)
    SDL_GPUDevice *gpuDevice = nullptr;
    satrecomp::video::Gpu *gpu = nullptr;

    // The in-game menu (menu.h). MenuAct does what a press in it asked for (save or load a state, in the
    // menu's slot) and closes it if that went well; MenuPicture gives the game's picture as it is shown, to
    // draw the menu over.
    Menu menu;
    void MenuAct(Menu::Action action);
    bool editTouch = false; // the player chose the menu's Edit touch layout (the frontend starts it)
    bool crtPictureAsked = false; // the player chose the menu's CRT picture (the frontend shows its test grid)
    // The picture as the Saturn sends it now, for the frames' pace and an arcade monitor (frontend_sdl.cpp): its
    // columns at low resolution (320 or 352: a high-resolution picture's halved), and the rate of its frames: with
    // `progressive`, of a frame of 263 lines (a CRT's mode is made at it, interlaced or not), else as they come now
    void ScreenMode(int &columns, double &rate, bool progressive) const;
    // A PAL game (game.cfg's video = pal): 50 frames a second of 313 lines, for a CRT's mode
    bool Pal() const;
    bool quit = false; // the player chose the menu's "Quit game": the run stops
    bool MenuPicture(std::vector<uint32_t> &pixels, uint32_t &width, uint32_t &height);
    std::string menuTest; // tests: "FRAME:KEYS[:shot.png]": open the menu at that frame and press (u d l r a s)

    // The readout (hud.h) as the GPU renderer shows it: made anew when what it shows or the picture's size
    // changes
    void UpdateHud();
    // Zoom (Game::zoomView, the Display page's "zoom"): the part of the picture shown for the frame just run, as
    // fractions of the picture's width and height (x, y, w, h; w 1: all of it), given to the GPU renderer, and to
    // a shader's window by the frontend
    float zoom[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    void UpdateZoom();
    bool Init();
    // Applies movie input for this frame, runs it, then writes screenshots and hashes as configured.
    void RunFrame();
    // Run-ahead (the port's "run_ahead" feature: off, 1 or 2 frames): after the frame, the next ones are run
    // on the controls as they are and their picture shown; then the game is put back as it was after the
    // frame. So it goes on exactly as without it, and a press is seen a frame or two sooner. Not while the
    // frontend goes on a frame at a time (`stepping`), nor slowed, nor when the game says not.
    void RunAhead();
    bool stepping = false;
    // Smooth motion drawn by the game itself (runtime/game.h, Game::betweenRuns): after a frame in which the VDP1
    // drew a new picture, the frames that made it are run again from a copy of the machine taken before the frame
    // the one before was drawn in (Before: a copy before every frame), once for each picture wanted in between,
    // and what the VDP1 then draws goes to the GPU (Gpu::SetDrawings); the game is put back as it was. The frames
    // are run on the controls they had: while this is on, a frame's controls are those as it starts. Not with
    // run-ahead (each would show the other's frames).
    void BetweenRunsBefore();
    void BetweenRunsAfter();
    // ... The runs for the picture drawn in the frame just run, if any are still to be made: at once after the
    // frame, or where `betweenRunsLater` is set, when the frontend calls this (in time with the screen, after the
    // frame's first picture went up, so that its work and theirs fall in different refreshes), and at the latest
    // as the next frame starts. The game asks for them as the frame ends either way, and what they make is the
    // same: the machine is put back after them.
    void BetweenRunsNow();
    bool betweenRunsLater = false;
    // How many in-between pictures each frame shows before its own (smooth_motion: for a game that draws them
    // itself, one less than its pictures a frame; none at a rate of its own, below)
    uint32_t SmoothPerFrame() const;
    // Smooth motion drawn by the game itself at a rate of its own: where the machine's frames do not go a whole
    // number of times into the rate chosen (60 or 120 a second, and a PAL Saturn's 50 frames a second), the
    // pictures go up at the rate's ticks instead, each the game's moment at its tick: SmoothTicksPerFrame, the
    // rate's ticks to a frame (0: none, a whole number of pictures a frame as above); SmoothTicks, how many of the
    // ticks fall in a frame run (its number, as `frame` was when it began), 1 or 2 at 60, 2 or 3 at 120
    double SmoothTicksPerFrame() const;
    uint32_t SmoothTicks(uint64_t run) const;
    // Widescreen switched while playing (the port's "widescreen" feature, which the menu changes): the
    // picture's shape and how much more the renderer draws at the sides. GPU only.
    void ApplyWidescreen(bool on);
    bool wideShown = false;
    void Shutdown();
    void SaveShot(const std::string &path);
    // F12: the picture as the window shows it (but the menu) to screenshots/ beside settings.ini, named after the
    // game and the time; what to tell the player
    std::string Screenshot();
    // The picture as it is, for the launcher's tile of the game (picture.png in the game's folder): on quitting
    void KeepPicture();
    // Save states: the whole game as it is between two frames, to a file and back. False (and why, in
    // `error`) if that did not work; a failed load leaves the game as it was.
    bool SaveState(const std::string &path, std::string &error);
    void SaveStateData(std::vector<uint8_t> &data);
    bool LoadStateData(const std::vector<uint8_t> &data, std::string &error);
    // The reset point: a state kept in memory to go back to at a press, for practising a situation
    std::vector<uint8_t> resetPoint;
    // The game as it was switched on (a state taken before its first frame): the menu's Reset game goes back to
    // it. The save memory is not part of a state, so the player's saves stay as they are.
    std::vector<uint8_t> powerOn;
    bool ResetGame(std::string &error);
    bool SetResetPoint(std::string &error);
    bool GoToResetPoint(std::string &error);
    std::string resetTest; // tests: "SET:GO": the reset point set at one frame and gone back to at another
    std::string exportTest; // tests: "FRAME[:FOLDER]": Export pictures at that frame (to that folder)
    // Shows a folder in the system's file manager (the frontend's; nothing without a window)
    std::function<void(const std::string &folder)> openFolder;
    bool LoadState(const std::string &path, std::string &error);
    // Where slot n's state is kept (beside the save memory)
    std::string StatePath(int slot) const;
    // The Display page's Shader: the preset to draw through (a .slangp file), or "" for none (port/shading.h)
    std::string ShaderPreset() const;
    uint64_t StateHash();
};

// Debugging aid (--video-stats): see video_stats.cpp
void VideoStatsFrame(Port &port);
void VideoStatsReport();

// Windowed frontend (SDL3). Returns the process exit code.
int RunWindowed(Port &port);

#ifdef __ANDROID__
// Android (port/android.cpp): the game's folder and log, which its activity says, before anything else
void StartOnAndroid();
#endif

} // namespace port
