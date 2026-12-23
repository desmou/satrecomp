// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of satrecomp: https://github.com/tmcleroy/satrecomp
// satrecomp port entry point: sets up the Saturn hardware, attaches the recompiled game code and runs it,
// either in a window (frontend_sdl.cpp) or headless for tests and tools.
#include "hud.h"
#include "pictures.h"
#include "port.h"
#include "settings_standard.h"

#include "png_write.h"
#include "hle_bios.h"
#ifdef SATRECOMP_OWN_MACHINE
#include "../machine/machine.h"
#else
#include "../sound/generator.h"
#include "../video/ymir_adapter.h"
#endif
#include "music.h"
#include "../video/gpu.h"
#include "../video/renderer.h"
#include "../recomp-common/arcade_screen.h"
#include "../recomp-common/borderless.h"
#include "game.h"
#include "lift.h"
#include "state.h"
#include "recomp.h"

#include "game_info.h" // generated from games/<id>/game.cfg
#ifndef GAME_DISCS
#define GAME_DISCS "" // (game.cfg's `discs`: a game of one disc has none)
#endif

#ifdef __ANDROID__
#include <SDL3/SDL_main.h> // (the game is a library whose SDL_main its activity calls: port/android.cpp)
#endif

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdlib>
#include <optional>
#include <map>
#include <array>
#include <unistd.h>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <cctype>
#include <sstream>

#ifndef SATRECOMP_OWN_MACHINE
// SATRECOMP_IO_STATS=1: which hardware the game's CPUs touch, and how often (large memories as one entry
// each, registers by address)
namespace {
    std::map<uint32_t, std::array<uint64_t, 2>> g_ioStats;
    void IoTrace(uint32_t address, uint32_t size, bool write) {
        uint32_t key = address;
        if (address < 0xFFFFFE00u) {
            key &= 0x07FFFFFFu;
            const uint32_t region = key >> 16;
            if (region >= 0x5A0 && region < 0x5B0) { // sound RAM
                key = 0x05A00000;
            } else if (region >= 0x5C0 && region < 0x5D0) { // VDP1 VRAM and framebuffer
                key = key & 0xFFF80000u;
            } else if (region >= 0x5E0 && region < 0x5F0) { // VDP2 VRAM
                key = 0x05E00000;
            } else if (region == 0x5F0) { // colour RAM
                key = 0x05F00000;
            } else if (region >= 0x180 && region < 0x200) { // backup memory
                key = 0x01800000;
            } else if (region >= 0x200 && region < 0x500) { // cartridge
                key = 0x02000000;
            }
        }
        g_ioStats[key & ~1u][write] += 1;
        (void)size;
    }
} // namespace
#endif


namespace port {

bool Movie::Load(const std::string &path) {
    FILE *f = fopen(path.c_str(), "r");
    if (!f) {
        return false;
    }
    char line[256];
    // (a stick: `-`, the digital pad, or x y r l in two hex digits each)
    auto stick = [](const char *text) -> uint64_t {
        unsigned x, y, r, l;
        if (sscanf(text, "%2x%2x%2x%2x", &x, &y, &r, &l) != 4) {
            return 0;
        }
        return kStickOn | x | y << 8 | r << 16 | static_cast<uint64_t>(l) << 24;
    };
    while (fgets(line, sizeof(line), f)) {
        unsigned long long frame;
        unsigned p1 = 0, p2 = 0;
        char s1[16] = "", s2[16] = "";
        const int fields = line[0] == '#' ? 0 : sscanf(line, "%llu %x %x %15s %15s", &frame, &p1, &p2, s1, s2);
        if (fields < 2) {
            continue;
        }
        changes[frame] = {static_cast<uint16_t>(p1), static_cast<uint16_t>(p2)};
        if (fields >= 4) {
            sticks[frame] = {stick(s1), fields >= 5 ? stick(s2) : 0};
        }
    }
    fclose(f);
    return true;
}

bool Movie::Save(const std::string &path) const {
    FILE *f = fopen(path.c_str(), "w");
    if (!f) {
        return false;
    }
    auto stick = [](uint64_t value) {
        char text[16] = "-";
        if (value & kStickOn) {
            snprintf(text, sizeof(text), "%02x%02x%02x%02x", static_cast<unsigned>(value & 0xFF), static_cast<unsigned>(value >> 8 & 0xFF),
                     static_cast<unsigned>(value >> 16 & 0xFF), static_cast<unsigned>(value >> 24 & 0xFF));
        }
        return std::string(text);
    };
    if (sticks.empty()) {
        fprintf(f, "# satrecomp input movie: frame pad1 pad2 (pressed bits, hex)\n");
    } else {
        fprintf(f, "# satrecomp input movie: frame pad1 pad2 (pressed bits, hex) stick1 stick2 (the 3D Control Pad's analog mode: x y r "
                   "l, hex; - the digital pad)\n");
    }
    for (auto &[frame, pads] : changes) {
        fprintf(f, "%llu %04x %04x", static_cast<unsigned long long>(frame), pads.first, pads.second);
        if (!sticks.empty()) {
            const auto it = sticks.find(frame);
            const std::pair<uint64_t, uint64_t> both = it != sticks.end() ? it->second : std::pair<uint64_t, uint64_t>{0, 0};
            fprintf(f, " %s %s", stick(both.first).c_str(), stick(both.second).c_str());
        }
        fprintf(f, "\n");
    }
    fclose(f);
    return true;
}

static_assert(satrecomp::MotionName(0) >> 24 == satrecomp::video::Renderer::kMotionMark);

// Whether the game can be shown wider than 4:3 at all: not for one whose game.cfg says `widescreen = no` (a game
// whose scenes are pictures drawn beforehand, as wide as the hardware's picture: the sides would have nothing)
static bool WidescreenOffered() {
#ifdef GAME_WIDESCREEN
    return std::string(GAME_WIDESCREEN) != "no";
#else
    return true;
#endif
}

// A game for a PAL Saturn (game.cfg's video = pal): 50 frames a second, so the features' words give its rates
static bool PalGame() {
#ifdef GAME_VIDEO
    return std::string(GAME_VIDEO) == "pal";
#else
    return false;
#endif
}

// The port's own features, beside the game's: in the launcher's list (but for widescreen, whose switch is the
// launcher's own) and the menu, as the game's are
// (registered as before; settings_standard.cpp then gives each its tab, its name and its choices as the recomp
// launchers' standard has them, in the menu, the launcher and RecompLauncher alike)
static void RegisterPortFeatures() {
    satrecomp::Game &game = satrecomp::TheGame();
    game.features.push_back({"run_ahead", "Game", "Run-ahead",
                             "Shows the game a frame or two further on than it is, so that what you press is seen sooner (input lag "
                             "taken away). The game runs exactly as without it; it takes two or three times the processor.",
                             0, {"Off", "1 frame", "2 frames"}});
    if (!WidescreenOffered()) {
        // (no widescreen row: game.cfg's widescreen = no)
    } else if (game.wideExperimental) {
        game.features.push_back({"widescreen", "Display", "Widescreen (experimental)",
                                 game.wideHelp ? game.wideHelp
                                               : "16:9, with more of the stage at the sides. Experimental: parts of the game are "
                                                 "drawn wrongly or not in the middle with it. The launcher's switch changes with it.",
                                 satrecomp::kFeatureFirstPage});
    } else {
        game.features.push_back({"widescreen", "Display", "Widescreen",
                                 game.wideHelp ? game.wideHelp
                                               : "16:9: fights show more at the sides. The launcher's switch changes with it. Needs "
                                                 "high resolution.",
                                 satrecomp::kFeatureFirstPage});
    }
    if (game.zoomView) {
        game.features.push_back({"zoom", "Display", "Zoom",
                                 "Shows the game larger: the black frame the game draws round its films, rooms and scenes "
                                 "is cut away, as far as the picture's shape allows (at the sides in 4:3, nearly all of it "
                                 "in widescreen). Screens that draw over that frame are shown whole. With the GPU renderer."});
    }
    // (the Display page: how the picture is fitted to the window, video/gpu.h SetFit; the first choice of each
    // is how the port always drew it)
    game.features.push_back({"display_scaling", "Display", "Scaling",
                             "Sharp: as large as fits. Whole pixels: as tall as a whole number of the Saturn's lines fits, "
                             "a border round it. Smooth: with high resolution off, the Saturn's picture softened up to the "
                             "size (with it on, polygons are drawn at the window's size either way).",
                             0, {"Sharp", "Whole pixels", "Smooth"}});
    game.features.push_back({"display_shape", "Display", "Picture shape",
                             "4:3: as a television showed it (16:9 in widescreen). Square pixels: each pixel as wide as it "
                             "is tall, a little wider. Fill: the whole window or screen, stretched to it.",
                             0, {"4:3", "Square pixels", "Fill"}});
    // (display_vsync: frontend_sdl.cpp, presentMode. The frames are paced by the port either way; On only keeps a
    // picture from being shown part-way through the screen's refresh. Set on the launcher only: menu.cpp)
    game.features.push_back({"display_vsync", "Display", "VSync",
                             "Off: each picture is shown as soon as it is made, which can tear on some screens. On: each "
                             "picture waits for the screen's next refresh, with no tearing (the newest picture is shown, so "
                             "the game keeps its speed). With the GPU renderer; set on the launcher.",
                             0, {"Off", "On"}});
    // (mesh_transparency: video/gpu.h SetMeshBlend)
    game.features.push_back({"mesh_transparency", "Display", "Mesh as transparency",
                             "The Saturn draws some see-through things (shadows, glass, effects) as a checkerboard: every "
                             "other pixel, which a television of its time blurred together. On: each drawn whole at half "
                             "strength over what is behind it, as it looked then. With the GPU renderer."});
    // (in-between pictures: video/renderer.h SetBetween; shown by port/frontend_sdl.cpp. For a game whose sources
    // name what its sprites are: runtime/game.h, MotionName.)
    if (game.smoothMotion) {
        game.features.push_back({"smooth_motion", "Display", "Smooth motion",
                                 "For a screen of 120 Hz or more: pictures in between the game's own 60 a second, with what moves "
                                 "put part of the way back in them, so that scrolling goes in steps half (a third, a quarter) as "
                                 "large. The game itself runs as ever. Where the screen's rate is that many, the pictures keep "
                                 "time with the screen (the game a fraction of a percent faster or slower for it). Needs high "
                                 "resolution; the menu on the picture stops it while it shows.",
                                 0, {"Off", "120 a second", "180 a second", "240 a second"}});
    } else if (game.betweenRuns && PalGame()) {
        // (the same, for a game of a PAL Saturn's 50 frames a second: 60 and 120 do not go into those a whole number
        // of times, so the pictures go up at the rate's ticks, each the game's moment at its tick, SmoothTicksPerFrame)
        game.features.push_back({"smooth_motion", "Display", "Smooth motion",
                                 "For a screen of 60 Hz or 120 Hz: a picture at each of the screen's refreshes, drawn by the "
                                 "game itself with what moves part of the way between its own pictures, so that a game of 50 "
                                 "frames a second moves smoothly on it. The game itself runs as ever. What moves is shown "
                                 "two frames (1/25 s) later. Each picture is the game's frames run again, which takes the "
                                 "computer time: 120 needs a fast one. Where the screen's rate is the one chosen, the "
                                 "pictures keep time with the screen. Needs high resolution; not with run-ahead; the menu on "
                                 "the picture stops it while it shows.",
                                 0, {"Off", "60 a second", "120 a second"}});
    } else if (game.betweenRuns) {
        // (a game that draws its in-between pictures itself: Port::BetweenRunsBefore, BetweenRunsAfter. They can
        // make up to 7 a picture, 240 a second for a game of 30, but each costs about two frames' work again.)
        game.features.push_back({"smooth_motion", "Display", "Smooth motion",
                                 game.betweenRunsAbout
                                     ? game.betweenRunsAbout
                                     : "Pictures in between the game's own 30 a second in its 3D, drawn by the game itself with the "
                                       "camera part of the way, so that walking, turning and the camera's swings go smoothly: 60 a "
                                       "second, or 120 for a screen of 120 Hz or more. What moves by itself still moves at the game's "
                                       "own rate, and the game itself runs as ever. The newest picture is shown a frame (1/60 s) later. "
                                       "Each picture in between is the game's frames run again, which takes the computer time: 120 "
                                       "needs a fast one. Where the screen's rate is that many, the pictures keep time with the "
                                       "screen. Needs high resolution; not with run-ahead; the menu on the picture stops it while it "
                                       "shows.",
                                 0, {"Off", "60 a second", "120 a second"}});
    }
    // (fps_counter: port/frontend_sdl.cpp counts, port/hud.h SetHudCounter draws)
    game.features.push_back({"fps_counter", "Display", "FPS counter",
                             PalGame() ? "Rates over the last second in the picture's top left corner. FPS (amber): pictures sent "
                                         "to the screen. GAME (green): the Saturn's frames run, 50 at full speed (a PAL Saturn). "
                                         "NEW (blue, with the GPU renderer): how many of the pictures sent were new ones of the "
                                         "sprites and polygons, the game's own and smooth motion's in-between ones (a game that "
                                         "draws 25 a second: 25 without smooth motion, 60 or 120 with it while something moves). "
                                         "What the scroll screens alone change (a film, say) is not counted as new."
                                       : "Rates over the last second in the picture's top left corner. FPS (amber): pictures sent to "
                                         "the screen. GAME (green): the Saturn's frames run, 60 at full speed. NEW (blue, with the GPU "
                                         "renderer): how many of the pictures sent were new ones of the sprites and polygons, the "
                                         "game's own and smooth motion's in-between ones (a game that draws 30 a second: 30 without "
                                         "smooth motion, 60 or 120 with it while the camera moves). What the scroll screens alone "
                                         "change (a film, say) is not counted as new.",
                             0, {"Off", "On"}});
    // (display_shader: Port::ShaderPreset, shading.h; the presets are in shaders/ beside the program, kShaderPresets,
    // made with librashader by tools/librashader.sh)
    game.features.push_back({"display_shader", "Display", "Shader",
                             "The picture drawn through one of RetroArch's shaders, at the Saturn's own resolution. CRT Geom: a "
                             "curved television. CRT Lottes and CRT Guest: flat screens, sharp and bright. CRT Royale: the "
                             "closest to a real screen's glass and the slowest. CRT Light: lines and a faint mask, for a slow "
                             "computer. Scanlines: the lines alone, light, strong, as an OSSC draws them, or dark. xBRZ and "
                             "ScaleFX: the pixels' edges made smooth lines and curves. Your own: the first .slangp preset in "
                             "the shaders folder beside the game's settings. The picture's shape stays as set.",
                             0, {"Off", "CRT Geom", "CRT Lottes", "CRT Royale", "CRT Guest", "CRT Light", "Scanlines: light",
                                 "Scanlines: strong", "Scanlines: OSSC", "Scanlines: dark", "xBRZ", "ScaleFX", "Your own"}});
    // (custom_soundtrack: soundtrack.h; for a game whose sources name its music)
    if (!game.songs.empty()) {
        game.features.push_back({"custom_soundtrack", "Sound", "Custom soundtrack",
                                 "Your own music in place of the disc's: files named after the songs (the songs.txt in the "
                                 "folder lists them) in the folder chosen on the launcher's game page, or tracks of another "
                                 "disc named in its soundtrack.ini. The game's volume and fades apply to it.",
                                 satrecomp::kFeatureEnhanced});
    }
    // (rumble: runtime/game.h Rumble, given to the gamepads by frontend_sdl.cpp; for a game whose sources ask for it.
    // On unless the player turns it off, whatever the preset: its first choice, 0, is On, so that a settings.ini
    // without it, or a Pure preset, has it on)
    if (game.rumble) {
        game.features.push_back({"rumble", "Controls", "Rumble", game.rumble, 0, {"On", "Off"}});
    }
    // (analog_pad: frontend_sdl.cpp, Port::stick; Automatic unless chosen otherwise, as rumble is on: its first
    // choice, 0, is Automatic. The game's words say what it does with the stick, the port's what each choice gives it)
    if (game.analogPad) {
        static std::string analogText;
        analogText = std::string(game.analogPad) +
                     " Automatic: the 3D Control Pad while the stick is in use, and the Saturn's pad again once the d-pad or a "
                     "key for a direction is pressed. Saturn pad: the stick is the d-pad. 3D Control Pad: always the 3D "
                     "Control Pad in its analog mode; the d-pad and the keys for the directions push its stick all the way.";
        game.features.push_back({"analog_pad", "Controls", "Controller", analogText.c_str(), 0, {"Automatic", "Saturn pad", "3D Control Pad"}});
    }
    // (touch_controls: touch.h; the on-screen pad of a phone or a touch screen)
    game.features.push_back({"touch_controls", "Controls", "Touch controls",
                             "The on-screen buttons for a touch screen. Automatic: shown on a phone until a gamepad or a key "
                             "is used, and back when the screen is touched. On: always shown. Off: never; the screen's "
                             "touches are the mouse's, and a phone's Back key opens the menu.",
                             0, {"Automatic", "On", "Off"}});
    game.features.push_back({"window_size", "Display", "Window size",
                             "How large the window opens, in times 240 lines (it can be made any size by dragging its "
                             "edges; full screen is on the launcher's first page and F11).",
                             0, {"3x", "2x", "4x", "5x", "6x"}});
#ifndef __ANDROID__
    // (display_borderless: recomp-common's borderless.h; frontend_sdl.cpp's GoFullScreen. Set on the launcher only, as
    // the window's size is)
    static const std::string borderlessText = recomp::sdl::BorderlessDescription("F11 and Alt+Enter", true);
    game.features.push_back({recomp::sdl::kBorderlessFeature, "Display", recomp::sdl::kBorderlessName, borderlessText.c_str(), 0,
                             {std::begin(recomp::sdl::kBorderlessChoices), std::end(recomp::sdl::kBorderlessChoices)}});
    // (crt_output, crt_display: a TV or an arcade monitor of 15 kHz, as cps2recomp has them (frontend_sdl.cpp,
    // recomp-common's arcade_screen.h), set on the launcher only (LauncherFeatureList; the in-game menu leaves the
    // category out: menu.cpp), so a mode the monitor may not take is never chosen while playing. All else follows:
    // full screen on that screen in a mode of 240 lines at the Saturn's own rate, made by Switchres on Windows (else
    // one the system lists, else the desktop's own), the frames synced to the screen, the menu compact)
    game.features.push_back({"crt_output", "Arcade monitor", "CRT output",
                             "For a CRT of 15 kHz (CRT Emudriver on Windows, or a desktop at 15 kHz). The game goes full screen "
                             "on the CRT in 240 lines at the Saturn's own rate (59.83 Hz; 59.76 in its 320-dot modes), a picture "
                             "of 224 lines in the middle. On Windows the mode is made as the game starts, as GroovyMAME does; "
                             "elsewhere a mode the system lists, or the desktop's own. TV: a consumer TV's ranges. Arcade "
                             "monitor: a standard-resolution arcade monitor's. Set on the launcher.",
                             0, {std::begin(recomp::sdl::kCrtOutputNames), std::end(recomp::sdl::kCrtOutputNames)}});
    game.features.push_back({"crt_display", "Arcade monitor", "CRT screen", recomp::sdl::kCrtScreenDescription, 0,
                             {std::begin(recomp::sdl::kCrtScreenNames), std::end(recomp::sdl::kCrtScreenNames)}});
#endif
}

// The Display page's Shader's presets, in the order of its choices after Off (the folders and files of RetroArch's
// slang-shaders, copied to shaders/ beside the program by tools/shaders.py), and after them Your own
namespace {
    const char *const kShaderPresets[] = {
        "crt/crt-geom-mini.slangp", "crt/crt-lottes.slangp", "crt/crt-royale.slangp", "crt/crt-guest-advanced-fast.slangp",
        "crt/zfast-crt.slangp", "scanlines/scanline-fract.slangp", "pixel-art-scaling/sharp-bilinear-scanlines.slangp",
        "scanlines/ossc.slangp", "scanlines/integer-scaling-scanlines.slangp",
        "edge-smoothing/xbrz/xbrz-freescale-multipass.slangp", "edge-smoothing/scalefx/scalefx.slangp",
    };
    constexpr int kYourOwnShader = 1 + static_cast<int>(std::size(kShaderPresets));
} // namespace

std::string Port::ShaderPreset() const {
    if (!opt.shader.empty()) {
        return opt.shader;
    }
    const int value = ShaderChoice(); // (Scaling filter's: settings_standard.h)
    std::error_code error;
    if (value == kYourOwnShader) {
        // (the first .slangp, by name, in shaders/ beside settings.ini)
        if (opt.settingsPath.empty()) {
            return "";
        }
        std::vector<std::filesystem::path> found;
        for (const auto &entry : std::filesystem::directory_iterator(std::filesystem::path(opt.settingsPath).parent_path() / "shaders", error)) {
            if (entry.path().extension() == ".slangp") {
                found.push_back(entry.path());
            }
        }
        std::sort(found.begin(), found.end());
        return found.empty() ? "" : found.front().string();
    }
    if (value < 1 || value >= kYourOwnShader) {
        return "";
    }
    // (beside the program, or in a macOS app its Resources; SATRECOMP_SHADERS for another folder)
    if (const char *folder = getenv("SATRECOMP_SHADERS")) {
        return (std::filesystem::path(folder) / kShaderPresets[value - 1]).string();
    }
    const char *base = SDL_GetBasePath();
    const std::filesystem::path program = base ? std::filesystem::path(base) : std::filesystem::path(".");
    for (const std::filesystem::path &at : {program / "shaders", program / ".." / "Resources" / "shaders"}) {
        if (std::filesystem::exists(at / kShaderPresets[value - 1], error)) {
            return (at / kShaderPresets[value - 1]).string();
        }
    }
    return "";
}

static bool ReadFile(const std::string &path, std::vector<uint8_t> &out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    out.assign(std::istreambuf_iterator<char>(in), {});
    return true;
}

// The disc's files for the game's native file loading: the player's disc, and then a second disc of the game
// (--extra-disc) for the files that are not on the first (Fighting Vipers' Japanese disc carries a character that
// the American one does not). Only read, as the first. A second disc that cannot be read is said and left out.
// Widescreen: the game's splits for the frame about to run (Game::wideSplitsOn), whether it keeps to 4:3
// (Game::pillarbox), and whether a scene with no 3D floor is wide all the same (Game::wideScene)
uint32_t Port::SmoothPerFrame() const {
    const int value = std::max(satrecomp::FeatureValue("smooth_motion"), 0);
    if (satrecomp::TheGame().betweenRuns) {
        if (SmoothTicksPerFrame() > 0) {
            return 0; // (at the rate's ticks instead)
        }
        return satrecomp::FeatureValue("run_ahead") > 0 ? 0 : static_cast<uint32_t>(std::max(value - 1, 0)); // (BetweenRunsBefore)
    }
    return static_cast<uint32_t>(value);
}

double Port::SmoothTicksPerFrame() const {
    const int value = satrecomp::FeatureValue("smooth_motion");
    if (!satrecomp::TheGame().betweenRuns || value <= 0 || satrecomp::FeatureValue("run_ahead") > 0) {
        return 0;
    }
    int columns = 0;
    double rate = 0;
    ScreenMode(columns, rate, false);
    if (rate <= 0) {
        return 0;
    }
    // (60 a second for the first choice, 120 for the second; within a hundredth of a whole number a frame, as an
    // NTSC Saturn's 59.83 frames a second are, that many pictures a frame)
    const double perFrame = 60.0 * value / rate;
    return std::fabs(perFrame - std::round(perFrame)) < perFrame / 100 ? 0 : perFrame;
}

// (the first of the rate's ticks at or after the start of a frame run: tick n comes n / perFrame frames in)
static uint64_t FirstTick(uint64_t run, double perFrame) {
    return static_cast<uint64_t>(std::ceil(static_cast<double>(run) * perFrame - 1e-6));
}

uint32_t Port::SmoothTicks(uint64_t run) const {
    const double perFrame = SmoothTicksPerFrame();
    return perFrame > 0 ? static_cast<uint32_t>(FirstTick(run + 1, perFrame) - FirstTick(run, perFrame)) : 0;
}

void Port::SetWideSplitsOn() {
    if (videoRenderer) {
        videoRenderer->SetWideSplitsOn(!satrecomp::TheGame().wideSplitsOn || satrecomp::TheGame().wideSplitsOn());
        videoRenderer->SetPillarbox(satrecomp::TheGame().pillarbox && satrecomp::TheGame().pillarbox());
        videoRenderer->SetWideScene(satrecomp::TheGame().wideScene && satrecomp::TheGame().wideScene());
        videoRenderer->SetWideBlank(satrecomp::TheGame().wideBlank ? static_cast<uint32_t>(std::max(satrecomp::TheGame().wideBlank(), 0)) : 0);
        videoRenderer->SetWideViewClip(static_cast<uint32_t>(std::max(satrecomp::TheGame().wideViewClip, 0)));
        videoRenderer->SetBetween(gpu && !satrecomp::TheGame().betweenRuns ? SmoothPerFrame() : 0);
    }
}

DiscFiles &Port::CurrentDisc() {
    size_t in = 0;
#ifdef SATRECOMP_OWN_MACHINE
    in = saturn ? saturn->DiscIn() : 0;
#endif
    return *discs[std::min(in, discs.size() - 1)];
}

std::string Port::DiscName(int number) const {
    // (game.cfg's `discs`: the names by number, separated by commas)
    std::stringstream list(GAME_DISCS);
    std::string name;
    for (int n = 1; std::getline(list, name, ','); n++) {
        name.erase(0, name.find_first_not_of(' '));
        name.erase(name.find_last_not_of(' ') + 1);
        if (n == number && !name.empty()) {
            return name;
        }
    }
    return "Disc " + std::to_string(number);
}

int Port::DiscIndex(int number) const {
    for (size_t i = 0; i < discs.size(); i++) {
        if (discs[i]->DiscNumber() == number) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

bool Port::ChangeDiscTo(int number) {
#ifdef SATRECOMP_OWN_MACHINE
    const int index = DiscIndex(number);
    if (index < 0 || saturn->DiscChanging() || index == saturn->DiscIn()) {
        return false;
    }
    fprintf(stderr, "disc: %s in (frame %llu)\n", DiscName(number).c_str(), static_cast<unsigned long long>(frame));
    saturn->ChangeDisc(static_cast<uint8_t>(index));
    return true;
#else
    (void)number;
    return false;
#endif
}

void Port::FollowWantedDisc() {
#ifdef SATRECOMP_OWN_MACHINE
    // (tests: SATRECOMP_DISC_CHANGE=FRAME:NUMBER,...: that disc put in after that frame, as the menu's Change disc does)
    if (const char *changes = getenv("SATRECOMP_DISC_CHANGE")) {
        for (const char *at = changes; *at;) {
            char *end = nullptr;
            const unsigned long long when = strtoull(at, &end, 10);
            const int number = *end == ':' ? atoi(end + 1) : 0;
            if (when == frame && number > 0) {
                ChangeDiscTo(number);
            }
            at = strchr(at, ',');
            if (!at) {
                break;
            }
            at++;
        }
    }
    discNote.clear();
    const int wanted = satrecomp::TheGame().wantedDisc ? satrecomp::TheGame().wantedDisc() : 0;
    if (wanted <= 0) {
        wantedBefore = 0;
        return;
    }
    // (once for each time the game asks: a disc the player then puts in from the menu is theirs to choose)
    if (wanted == wantedBefore || saturn->DiscChanging()) {
        return;
    }
    if (CurrentDisc().DiscNumber() == wanted || ChangeDiscTo(wanted)) {
        wantedBefore = wanted;
    } else {
        discNote = "THE GAME ASKS FOR " + DiscName(wanted) + ", WHICH IT WAS NOT GIVEN: CHOOSE IT IN THE LAUNCHER";
        for (char &ch : discNote) {
            ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        }
        static int told = 0;
        if (told != wanted) {
            told = wanted;
            fprintf(stderr, "disc: the game asks for %s, which was not given (--disc)\n", DiscName(wanted).c_str());
        }
    }
#endif
}

bool Port::OpenDiscFiles() {
    discs.clear();
    std::vector<std::string> paths = opt.discPaths;
    paths.insert(paths.end(), opt.otherDiscPaths.begin(), opt.otherDiscPaths.end()); // (--other-disc: the same, after them)
    for (const std::string &path : paths) {
        if (path.empty()) {
            continue;
        }
        auto disc = std::make_unique<DiscFiles>();
        if (!disc->Open(path)) {
            fprintf(stderr, "Cannot read '%s' as a Saturn disc image%s\n", path.c_str(), discs.empty() ? "" : "; going on without it");
            if (discs.empty()) {
                return false;
            }
            continue;
        }
        if (!discs.empty() && DiscIndex(disc->DiscNumber()) >= 0) {
            fprintf(stderr, "'%s' is a disc given already (number %d); going on without it\n", path.c_str(), disc->DiscNumber());
            continue;
        }
        discs.push_back(std::move(disc));
    }
    if (discs.empty()) {
        return false;
    }
    satrecomp::SetDiscHooks({[this] {
#ifdef SATRECOMP_OWN_MACHINE
                                 if (saturn && saturn->DiscChanging()) {
                                     return 0;
                                 }
#endif
                                 return CurrentDisc().DiscNumber();
                             },
                             [this] {
                                 std::vector<int> given;
                                 for (const auto &disc : discs) {
                                     given.push_back(disc->DiscNumber());
                                 }
                                 return given;
                             },
                             [this](int number) { return ChangeDiscTo(number); }});
    satrecomp::SetDiscAsker([this](int number) { discAsked = number; });
    // (the menu's Change disc page: the disc in the drive first, then the others in their numbers' order)
    menu.discs = [this] {
        std::vector<std::pair<int, std::string>> list;
        const int in = CurrentDisc().DiscNumber();
        list.emplace_back(in, DiscName(in));
        std::vector<int> others;
        for (const auto &disc : discs) {
            if (disc->DiscNumber() != in) {
                others.push_back(disc->DiscNumber());
            }
        }
        std::sort(others.begin(), others.end());
        for (const int number : others) {
            list.emplace_back(number, DiscName(number));
        }
        return list;
    };
    haveExtraDisc = !opt.extraDiscPath.empty() && extraDiscFiles.Open(opt.extraDiscPath);
    if (!opt.extraDiscPath.empty() && !haveExtraDisc) {
        fprintf(stderr, "Cannot read '%s' as a Saturn disc image (the second disc); going on without it\n", opt.extraDiscPath.c_str());
    }
    satrecomp::SetDiscFileReader([this](const std::string &name, std::vector<uint8_t> &data) {
        return CurrentDisc().Read(name, data) || (haveExtraDisc && extraDiscFiles.Read(name, data));
    });
    satrecomp::SetExtraDiscFileReader([this](const std::string &name, std::vector<uint8_t> &data) {
        return haveExtraDisc && extraDiscFiles.Read(name, data);
    });
    satrecomp::SetDiscFileLister([this](bool extra) {
        return extra ? (haveExtraDisc ? extraDiscFiles.Names() : std::vector<std::string>{}) : CurrentDisc().Names();
    });
    return true;
}

#ifndef SATRECOMP_OWN_MACHINE
// Debugging aid (SATRECOMP_CD_TRACE=1): every CD block command and its response, with the frame number
struct CDTracer final : ymir::debug::ICDBlockTracer {
    const uint64_t *frame = nullptr;
    ymir::Saturn *saturn = nullptr;
    void ProcessCommand(uint16_t cr1, uint16_t cr2, uint16_t cr3, uint16_t cr4) final {
        fprintf(stderr, "cd %6llu cmd %04X %04X %04X %04X (HIRQ %04X)\n", static_cast<unsigned long long>(*frame), cr1,
                cr2, cr3, cr4, saturn->mainBus.Peek<uint16_t>(0x5890008));
        if (getenv("SATRECOMP_CD_CALLERS")) {
            // (who asked: the master CPU's PC and PR, and what on its stack looks like return addresses)
            auto &probe = saturn->masterSH2.GetProbe();
            fprintf(stderr, "cd        from PC %08X PR %08X stack:", probe.PC(), probe.PR());
            const uint32_t sp = probe.R()[15];
            for (uint32_t i = 0, shown = 0; i < 96 && shown < 10; i++) {
                const uint32_t v = saturn->mainBus.Peek<uint32_t>(sp + i * 4);
                if ((v & 0xFFF00001) == 0x06000000 && v >= 0x06004000) {
                    fprintf(stderr, " %08X", v);
                    shown++;
                }
            }
            fprintf(stderr, "\n");
        }
    }
    void ProcessCommandResponse(uint16_t cr1, uint16_t cr2, uint16_t cr3, uint16_t cr4) final {
        fprintf(stderr, "cd %6llu  -> %04X %04X %04X %04X\n", static_cast<unsigned long long>(*frame), cr1, cr2, cr3, cr4);
    }
};
static CDTracer g_cdTracer;

static uint32_t Peek32(ymir::Saturn &machine, uint32_t address) {
    return machine.mainBus.Peek<uint32_t>(address);
}

bool Port::Init() {
    saturn = std::make_unique<ymir::Saturn>();
    auto &sat = *saturn;

    // Tests (headless) run everything on one thread, so that every run is the same. Played in a window, the
    // video hardware renders on threads of its own (SATRECOMP_VIDEO_THREADS=0: don't).
    const char *videoThreads = getenv("SATRECOMP_VIDEO_THREADS");
    const bool threadedVideo = videoThreads ? atoi(videoThreads) != 0 : !opt.headless;
    sat.configuration.swRenderer.threadedVDP1 = threadedVideo;
    sat.configuration.swRenderer.threadedVDP2 = threadedVideo;
    sat.configuration.swRenderer.threadedDeinterlacer = threadedVideo;
    sat.configuration.rtc.mode = ymir::core::config::rtc::Mode::Virtual;
    sat.configuration.rtc.virtHardResetStrategy = ymir::core::config::rtc::HardResetStrategy::ResetToFixedTime;
    sat.configuration.NotifyObservers();

    // The disc's files, for starting it and for the game's native file loading
    if (!OpenDiscFiles()) {
        return false;
    }
    satrecomp::music::SetDisc({[this](int track) { return CurrentDisc().AudioSectors(track); },
                               [this](int track, uint32_t sector, uint8_t *out) { return CurrentDisc().ReadAudioSector(track, sector, out); }});
    satrecomp::SetDiscSectorReader([this](uint32_t frameAddress, uint8_t *out) { return CurrentDisc().ReadDataSector(frameAddress, out); });
    satrecomp::SetPadReader([this](int player) { return static_cast<uint16_t>(pad[player & 1].load() & 0xFFF8); });

    if (!opt.biosPath.empty()) {
        std::vector<uint8_t> bios;
        if (!ReadFile(opt.biosPath, bios) || bios.size() != ymir::sys::kIPLSize) {
            fprintf(stderr, "Cannot read the Saturn BIOS image (512 KiB) at '%s'\n", opt.biosPath.c_str());
            return false;
        }
        sat.LoadIPL(std::span<uint8_t, ymir::sys::kIPLSize>(bios.data(), ymir::sys::kIPLSize));
    } else {
        // No BIOS image: the native BIOS starts the disc (runtime/hle_bios.h)
        if (opt.cpuMode == "pure") {
            fprintf(stderr, "--cpu pure needs a BIOS image (--bios)\n");
            return false;
        }
        satrecomp::hle::BootImage image;
        image.ip = CurrentDisc().SystemArea();
        image.firstReadAddress = static_cast<uint32_t>((image.ip[0xF0] << 24) | (image.ip[0xF1] << 16) |
                                                       (image.ip[0xF2] << 8) | image.ip[0xF3]);
        if (!CurrentDisc().ReadFirstFile(image.firstRead)) {
            fprintf(stderr, "Cannot read the start-up program from the disc image '%s'\n", opt.discPath.c_str());
            return false;
        }
        satrecomp::hle::Install(sat, std::move(image));
    }

    // System settings already made (language English), so the BIOS goes straight to the disc
    ymir::smpc::PersistentSMPCData smpc{};
    smpc.STE = true;
    sat.SMPC.LoadPersistentData(smpc);

    if (opt.backupPath.empty()) {
        // The game always gets backup memory. Without --backup it is a fresh one that is thrown away at exit
        // (tests: every run starts the same).
        opt.backupPath = (std::filesystem::temp_directory_path() /
                          ("satrecomp-backup-" + std::to_string(static_cast<long long>(getpid())) + ".bin"))
                             .string();
        temporaryBackup = true;
    }
    {
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(opt.backupPath).parent_path(), ec);
        sat.LoadInternalBackupMemoryImage(opt.backupPath, false, ec);
        if (ec) {
            fprintf(stderr, "Backup memory '%s': %s\n", opt.backupPath.c_str(), ec.message().c_str());
        }
    }

    ymir::media::Disc disc;
    if (!ymir::media::LoadDisc(opt.discPath, disc, true, [](ymir::media::MessageType, std::string msg) {
            fprintf(stderr, "disc: %s\n", msg.c_str());
        })) {
        fprintf(stderr, "Cannot load the disc image '%s'\n", opt.discPath.c_str());
        return false;
    }
    sat.LoadDisc(std::move(disc));

    // The picture: satrecomp's renderer (video/renderer.h), unless SATRECOMP_VIDEO=reference asks for the
    // hardware model's own. Either way finished frames arrive here.
    const ymir::vdp::CBSoftwareFrameComplete onFrame{this, [](uint32_t *pixels, uint32_t width, uint32_t height, void *ctx) {
                                                         auto &p = *static_cast<Port *>(ctx);
                                                         std::lock_guard lock(p.fbMutex);
                                                         p.fb.assign(pixels, pixels + static_cast<size_t>(width) * height);
                                                         p.fbWidth = width;
                                                         p.fbHeight = height;
                                                         p.fbSerial++;
                                                     }};
    const char *video = getenv("SATRECOMP_VIDEO");
    if (video && std::string(video) == "reference") {
        sat.VDP.SetSoftwareRenderCallback(onFrame);
    } else {
        auto result = sat.VDP.UseExternalRenderer<satrecomp::video::YmirAdapter>(sat.VDP.GetState(), sat.VDP.vdp2DebugRenderOptions,
                                                                             sat.VDP.vdp2AccessPatternsConfig);
        if (!result) {
            fprintf(stderr, "Cannot set up the video renderer\n");
            return false;
        }
        videoAdapter = result.Value();
        videoRenderer = &videoAdapter->Core();
        auto &reference = videoAdapter->Reference();
        reference.EnableThreadedVDP1(threadedVideo);
        reference.EnableThreadedVDP2(threadedVideo);
        reference.EnableThreadedDeinterlacer(threadedVideo);
        // SATRECOMP_VIDEO=passthrough: every call handed to the reference; =check: the picture made here with
        // every layer and frame compared against the reference's; otherwise made here
        using Mode = satrecomp::video::Renderer::Mode;
        const std::string mode = video ? video : "";
        const bool useGpu = mode.empty() && (opt.video.empty() ? !opt.headless : opt.video == "gpu");
        if (useGpu) {
            // Drawn by the GPU: polygons at a multiple of the original resolution (video/gpu.h). The device
            // works without a window, so headless runs can draw (and save pictures) this way too.
            if (!SDL_Init(SDL_INIT_VIDEO)) {
                fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
                return false;
            }
            gpuDevice = satrecomp::video::CreateDevice(getenv("SATRECOMP_GPU_DEBUG") != nullptr);
            gpu = new satrecomp::video::Gpu;
            if (!gpuDevice || !gpu->Init(gpuDevice)) {
                fprintf(stderr, "No GPU renderer (%s): drawing in software\n", SDL_GetError());
                delete gpu;
                gpu = nullptr;
            }
        }
        if (gpu) {
            gpu->SetScale(opt.internalScale);
            gpu->SetOutputSize(opt.outputWidth ? opt.outputWidth : 704, opt.outputHeight);
            videoAdapter->SetMode(Mode::Gpu, onFrame);
            // SATRECOMP_GPU_CHECK=1 (with --internal-scale 1): the GPU's VDP1 framebuffer against the reference's
            const bool gpuCheck = getenv("SATRECOMP_GPU_CHECK") != nullptr;
            videoAdapter->SetGpuCheck(gpuCheck);
            // SATRECOMP_INTERLACE=1: an interlaced picture a field per frame, as the hardware gives it
            videoRenderer->SetBothFields(getenv("SATRECOMP_INTERLACE") == nullptr);
            // SATRECOMP_FLOOR=image: the rotation screen at the original resolution, drawn on the CPU
            videoRenderer->SetGpuFloor(!(getenv("SATRECOMP_FLOOR") && std::string(getenv("SATRECOMP_FLOOR")) == "image"));
            videoRenderer->SetGpuFrameCallback([this, gpuCheck](const satrecomp::video::Frame &frame) {
                gpu->Draw(frame);
                if (gpuCheck) {
                    std::vector<uint16_t> words;
                    uint32_t width = 0, height = 0;
                    if (gpu->ReadSprites(words, width, height)) {
                        videoRenderer->CompareSprites(words.data(), width, height);
                    }
                }
                if (opt.headless) {
                    // (no window: the picture is read back, for --shot-every and the state hash)
                    std::vector<uint32_t> pixels;
                    if (gpu->Read(pixels)) {
                        std::lock_guard lock(fbMutex);
                        fb.swap(pixels);
                        fbWidth = gpu->OutputWidth();
                        fbHeight = gpu->OutputHeight();
                        fbSerial++;
                    }
                }
            });
        } else {
            videoAdapter->SetMode(mode == "passthrough" ? Mode::Reference : mode == "check" ? Mode::Check : Mode::Software, onFrame);
        }
    }
    // The sound chip's samples: satrecomp's generator (sound/generator.h). SATRECOMP_SOUND=reference: the
    // hardware model's own; =check: both, every step compared
    if (const char *sound = getenv("SATRECOMP_SOUND"); !sound || std::string(sound) != "reference") {
        soundGenerator = new satrecomp::sound::Generator;
        soundGenerator->Install(sat.SCSP, sound && std::string(sound) == "check");
        // CD music the port plays itself (runtime/music.h) arrives at the chip's CD audio input
        soundGenerator->SetCdAudioSource(&satrecomp::music::Next);
    }
    sat.SCSP.SetSampleCallback({this, [](int16_t l, int16_t r, void *ctx) {
                                    auto &p = *static_cast<Port *>(ctx);
                                    // (a running hash of the sound output, part of the state hash)
                                    p.audioHash = (p.audioHash ^ static_cast<uint16_t>(l)) * 0x100000001b3ull;
                                    p.audioHash = (p.audioHash ^ static_cast<uint16_t>(r)) * 0x100000001b3ull;
                                    // (SATRECOMP_AUDIO_DUMP=path: every sample that goes out, 16-bit stereo, 44100 Hz)
                                    static FILE *dump = getenv("SATRECOMP_AUDIO_DUMP") ? fopen(getenv("SATRECOMP_AUDIO_DUMP"), "wb") : nullptr;
                                    if (dump) {
                                        const int16_t pair[2] = {l, r};
                                        fwrite(pair, sizeof(pair), 1, dump);
                                    }
                                    if (p.audioSink) {
                                        p.audioSink(l, r, p.audioCtx);
                                    }
                                }});

    using ymir::peripheral::PeripheralReport;
    auto &port1 = sat.SMPC.GetPeripheralPort1();
    auto &port2 = sat.SMPC.GetPeripheralPort2();
    port1.ConnectControlPad();
    port2.ConnectControlPad();
    port1.SetPeripheralReportCallback({this, [](PeripheralReport &report, void *ctx) {
                                           auto &p = *static_cast<Port *>(ctx);
                                           if (report.type == ymir::peripheral::PeripheralType::ControlPad) {
                                               report.report.controlPad.buttons =
                                                   static_cast<ymir::peripheral::Button>(~p.pad[0].load() & 0xFFF8);
                                           }
                                       }});
    port2.SetPeripheralReportCallback({this, [](PeripheralReport &report, void *ctx) {
                                           auto &p = *static_cast<Port *>(ctx);
                                           if (report.type == ymir::peripheral::PeripheralType::ControlPad) {
                                               report.report.controlPad.buttons =
                                                   static_cast<ymir::peripheral::Button>(~p.pad[1].load() & 0xFFF8);
                                           }
                                       }});

    sat.Reset(true);
    if (getenv("SATRECOMP_CD_TRACE")) {
        g_cdTracer.frame = &frame;
        g_cdTracer.saturn = &sat;
        sat.CDBlock.UseTracer(&g_cdTracer);
    }

    if (!opt.moviePlay.empty() && !playMovie.Load(opt.moviePlay)) {
        fprintf(stderr, "Cannot read the movie '%s'\n", opt.moviePlay.c_str());
        return false;
    }
    if (!opt.hashLog.empty()) {
        hashFile = fopen(opt.hashLog.c_str(), "w");
    }

    satrecomp::Options ro;
    ro.mode = opt.cpuMode == "interp"   ? satrecomp::Mode::Interpreter
              : opt.cpuMode == "recomp" ? satrecomp::Mode::Recompiled
              : opt.cpuMode == "free"   ? satrecomp::Mode::Free
                                        : satrecomp::Mode::Native;
    ro.recordPath = opt.recordBlocks;
    // Sync points: from the game's game.cfg (SATRECOMP_SYNC_POINTS overrides, for experiments)
    const char *sync = getenv("SATRECOMP_SYNC_POINTS");
    for (const char *v = sync ? sync : GAME_SYNC_POINTS; *v;) {
        char *end;
        ro.syncPoints.push_back(static_cast<uint32_t>(strtoul(v, &end, 16)));
        if (end == v) {
            break;
        }
        v = end;
        while (*v == ' ' || *v == ',') {
            v++;
        }
    }
    ro.stats = opt.stats;
    if (getenv("SATRECOMP_IO_STATS")) {
        ymir::sh2::g_satrecompIoTrace = IoTrace;
    }
    if (opt.cpuMode != "pure") {
        satrecomp::Attach(sat, ro);
        // The sound CPU's driver, recompiled (cycle exact in every mode; SATRECOMP_NO_M68K=1: interpreter)
        if (const char *check = getenv("SATRECOMP_M68K"); check && std::string(check) == "check" && soundGenerator) {
            soundGenerator->InstallCpuCheck();
        } else if (!getenv("SATRECOMP_NO_M68K")) {
            satrecomp::AttachM68K(sat, opt.recordBlocks.empty() ? "" : opt.recordBlocks + ".m68k", opt.stats);
        }
    }
    return true;
}

#else // SATRECOMP_OWN_MACHINE

namespace {
    // In-between runs (Port::BetweenRunsBefore, BetweenRunsAfter): the controls a frame is run with, as they were
    // when it started (while `latched`: a frame run again must see what it saw), and the last few frames' ones;
    // whether an in-between run is under way.
    struct BetweenRunning {
        bool latched = false, running = false;
        uint16_t pads[2] = {};
        uint16_t framePads[8][2] = {};
        // (where the frames that make the next picture are run again from, in a machine, a renderer and a slot of the
        // dispatcher's, and that frame (`from`: the frame the last picture was drawn in, or Game::betweenRunsLater
        // after it, `keepAt` till then); where the frame being run started, for the next; the frame the last picture
        // was drawn in)
        std::vector<uint8_t> state, next;
        std::optional<satrecomp::video::Renderer> renderer, nextRenderer;
        int slot = 1, nextSlot = 3;
        uint64_t frame = 0, from = 0, keepAt = UINT64_MAX, loads = 0, drawings = 0;
        bool held = false;
        // (BetweenRunsNow: runs still to be made for the picture drawn in the frame before `pendingFrame`, and
        // whether the game wanted them)
        bool pending = false, wanted = false;
        uint64_t pendingFrame = 0;
    } g_between;
    constexpr int kNowSlot = 2;
    constexpr uint64_t kBetweenFramesMost = 4; // (a picture made over more frames than these gets none in between)
    constexpr size_t kBetweenMost = 7;         // (Gpu::kMostBetween)
} // namespace

static uint32_t Peek32(satrecomp::Machine &machine, uint32_t address) {
    return machine.masterSH2.Read32(address);
}

// satrecomp's own machine (machine/machine.h): no hardware model, no BIOS image
bool Port::Init() {
    saturn = std::make_unique<satrecomp::Machine>();
    auto &sat = *saturn;
    satrecomp::RegisterGame(); // (the game's own sources: lifted routines, features, widescreen layout)
    RegisterPortFeatures();
    StandardSettings(satrecomp::TheGame());
    menu.settingsPath = opt.settingsPath;
    if (!WidescreenOffered() && opt.aspect > 1.34f) {
        fprintf(stderr, "widescreen: not for this game (its scenes are as wide as the hardware's picture): 4:3\n");
        opt.aspect = 4.0f / 3.0f;
    }
    // (settings.ini from before the standard's names made over first: settings_standard.h. Widescreen as settings.ini
    // has it, Aspect ratio, or as --widescreen says for this run)
    MoveOldSettings(opt.settingsPath, WidescreenOffered());
    satrecomp::LoadFeatures(opt.settingsPath, opt.features + (opt.zoom ? ",zoom" : "") + (opt.aspect > 1.34f ? ",widescreen" : ""));
    if (WideChosen() && opt.aspect <= 1.34f) {
        opt.aspect = 16.0f / 9.0f;
    }

    // The disc's files, for starting it and for the game's native file loading
    if (!OpenDiscFiles()) {
        return false;
    }
    satrecomp::music::SetDisc({[this](int track) { return CurrentDisc().AudioSectors(track); },
                               [this](int track, uint32_t sector, uint8_t *out) { return CurrentDisc().ReadAudioSector(track, sector, out); }});
    OpenSoundtrack();
    satrecomp::SetDiscSectorReader([this](uint32_t frameAddress, uint8_t *out) { return CurrentDisc().ReadDataSector(frameAddress, out); });
    satrecomp::SetPadReader([this](int player) {
        return static_cast<uint16_t>((g_between.latched ? g_between.pads[player & 1] : pad[player & 1].load()) & 0xFFF9);
    });
    {
        // (what the CD drive's table of contents says)
        // (each disc's: the first is in the drive at power on)
        std::vector<satrecomp::machine::Disc> tables;
        for (const auto &files : discs) {
            satrecomp::machine::Disc disc;
            for (const DiscImage::Track &t : files->Image().Tracks()) {
                disc.tracks.push_back({static_cast<uint8_t>(t.number), static_cast<uint8_t>(t.audio ? 0 : 4), t.startFAD});
            }
            disc.leadOutFAD = files->Image().LeadOutFAD();
            tables.push_back(disc);
        }
        sat.SetDiscs(std::move(tables));
    }
    sat.readPad = [this](int player) { return static_cast<uint16_t>(pad[player & 1].load() & 0xFFF9); }; // (kPadAbsent too)
    sat.readAnalog = [this](int player, uint32_t &axes) {
        const uint64_t value = stick[player & 1].load();
        axes = static_cast<uint32_t>(value);
        return satrecomp::TheGame().analogPad != nullptr && (value & kStickOn) != 0;
    };
#ifdef GAME_VIDEO
    // (a PAL game: game.cfg's video = pal)
    sat.SetPal(std::string(GAME_VIDEO) == "pal");
    satrecomp::SetPal(sat.Pal());
#endif

    // The native BIOS starts the disc (runtime/hle_bios.h)
    if (!opt.biosPath.empty()) {
        fprintf(stderr, "(--bios is not used: this build has its own start-up code)\n");
    }
    satrecomp::hle::BootImage image;
    image.ip = CurrentDisc().SystemArea();
    image.firstReadAddress = static_cast<uint32_t>((image.ip[0xF0] << 24) | (image.ip[0xF1] << 16) | (image.ip[0xF2] << 8) | image.ip[0xF3]);
    if (!CurrentDisc().ReadFirstFile(image.firstRead)) {
        fprintf(stderr, "Cannot read the start-up program from the disc image '%s'\n", opt.discPath.c_str());
        return false;
    }
    if (discs.size() > 1) {
        // (a game of several discs: a reset starts the disc in the drive, which the player may have changed)
        satrecomp::hle::SetBootReader([this](satrecomp::hle::BootImage &boot) {
            DiscFiles &disc = CurrentDisc();
            boot.ip = disc.SystemArea();
            if (boot.ip.size() < 0x100) {
                return false;
            }
            boot.firstReadAddress = static_cast<uint32_t>((boot.ip[0xF0] << 24) | (boot.ip[0xF1] << 16) | (boot.ip[0xF2] << 8) | boot.ip[0xF3]);
            return disc.ReadFirstFile(boot.firstRead);
        });
    }
    satrecomp::hle::Install(sat, std::move(image));

    if (opt.backupPath.empty()) {
        // The game always gets backup memory. Without --backup it is a fresh one that is thrown away at exit
        // (tests: every run starts the same).
        opt.backupPath = (std::filesystem::temp_directory_path() /
                          ("satrecomp-backup-" + std::to_string(static_cast<long long>(getpid())) + ".bin"))
                             .string();
        temporaryBackup = true;
    }
    {
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(opt.backupPath).parent_path(), ec);
        satrecomp::hle::OpenBackup(opt.backupPath);
    }

    // The picture: drawn by the GPU, or in software at the original resolution
    videoRenderer = &sat.Video();
    using Mode = satrecomp::video::Renderer::Mode;
    const auto onFrame = [this](uint32_t *pixels, uint32_t width, uint32_t height) {
        std::lock_guard lock(fbMutex);
        fb.assign(pixels, pixels + static_cast<size_t>(width) * height);
        fbWidth = width;
        fbHeight = height;
        fbSerial++;
    };
    const bool useGpu = opt.video.empty() ? !opt.headless : opt.video == "gpu";
    if (useGpu) {
        if (!SDL_Init(SDL_INIT_VIDEO)) {
            fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
            return false;
        }
        gpuDevice = satrecomp::video::CreateDevice(getenv("SATRECOMP_GPU_DEBUG") != nullptr);
        gpu = new satrecomp::video::Gpu;
        if (!gpuDevice || !gpu->Init(gpuDevice)) {
            fprintf(stderr, "No GPU renderer (%s): drawing in software\n", SDL_GetError());
            delete gpu;
            gpu = nullptr;
        }
    }
    if (gpu) {
        gpu->SetScale(opt.internalScale);
        ApplyWidescreen(opt.aspect > 1.34f);
        {
            std::vector<satrecomp::video::Renderer::WideSplit> splits;
            for (const satrecomp::WideSplit &split : satrecomp::TheGame().wideSplits) {
                splits.push_back({split.layer, split.rowFrom, split.rowTo, split.leftEnd, split.rightStart});
            }
            videoRenderer->SetWideSplits(std::move(splits));
        }
        videoRenderer->SetMode(Mode::Gpu, onFrame);
        videoRenderer->SetBothFields(getenv("SATRECOMP_INTERLACE") == nullptr);
        videoRenderer->SetGpuFloor(!(getenv("SATRECOMP_FLOOR") && std::string(getenv("SATRECOMP_FLOOR")) == "image"));
        // SATRECOMP_GPU_NO_READ=1: headless, the picture is drawn and not read back (so no pictures and a hash
        // without it): for timing the renderer as a window has it, where nothing waits for the GPU each frame
        static const bool noRead = getenv("SATRECOMP_GPU_NO_READ") != nullptr;
        videoRenderer->SetGpuFrameCallback([this](const satrecomp::video::Frame &frame) {
            if (g_between.running) {
                return; // (an in-between run's frames: only its drawing is wanted, taken from the renderer)
            }
            gpu->Draw(frame);
            if (opt.headless && !noRead) {
                // (no window: the picture is read back, for --shot-every and the state hash)
                std::vector<uint32_t> pixels;
                if (gpu->Read(pixels)) {
                    std::lock_guard lock(fbMutex);
                    fb.swap(pixels);
                    fbWidth = gpu->OutputWidth();
                    fbHeight = gpu->OutputHeight();
                    fbSerial++;
                }
            }
        });
    } else {
        videoRenderer->SetMode(Mode::Software, onFrame);
        // (no widescreen nor zoom in software: their rows would do nothing)
        auto &features = satrecomp::TheGame().features;
        features.erase(std::remove_if(features.begin(), features.end(),
                                      [](const satrecomp::Feature &f) {
                                          return !strcmp(f.name, "widescreen") || !strcmp(f.name, "smooth_motion") || !strcmp(f.name, "zoom");
                                      }),
                       features.end());
    }

    // Sound: the chip's samples, with CD music the port plays itself (runtime/music.h) at its CD audio input
    sat.Sound().cdAudioSource = &satrecomp::music::Next;
    sat.Sound().onSample = [this](int16_t l, int16_t r) {
        // (frames run ahead are taken back: their sound is not heard, and the hash is put back with the state)
        if (satrecomp::RunningAhead()) {
            return;
        }
        // (a running hash of the sound output, part of the state hash)
        audioHash = (audioHash ^ static_cast<uint16_t>(l)) * 0x100000001b3ull;
        audioHash = (audioHash ^ static_cast<uint16_t>(r)) * 0x100000001b3ull;
        // (SATRECOMP_AUDIO_DUMP=path: every sample that goes out, 16-bit stereo, 44100 Hz)
        static FILE *dump = getenv("SATRECOMP_AUDIO_DUMP") ? fopen(getenv("SATRECOMP_AUDIO_DUMP"), "wb") : nullptr;
        if (dump) {
            const int16_t sample[2] = {l, r};
            fwrite(sample, 2, 2, dump);
        }
        if (audioSink) {
            audioSink(l, r, audioCtx);
        }
    };

    sat.Reset(true);

    if (!opt.moviePlay.empty() && !playMovie.Load(opt.moviePlay)) {
        fprintf(stderr, "Cannot read the movie '%s'\n", opt.moviePlay.c_str());
        return false;
    }
    if (!opt.hashLog.empty()) {
        hashFile = fopen(opt.hashLog.c_str(), "w");
    }

    satrecomp::Options ro;
    ro.mode = satrecomp::Mode::Native;
    ro.recordPath = opt.recordBlocks;
#ifdef GAME_FINE_SLICES
    {
        unsigned lo = 0, hi = 0;
        if (sscanf(GAME_FINE_SLICES, "%x-%x", &lo, &hi) == 2) {
            sat.SetFineSlices(lo, hi);
        }
    }
#endif
    const char *sync = getenv("SATRECOMP_SYNC_POINTS");
    for (const char *v = sync ? sync : GAME_SYNC_POINTS; *v;) {
        char *end;
        ro.syncPoints.push_back(static_cast<uint32_t>(strtoul(v, &end, 16)));
        if (end == v) {
            break;
        }
        v = end;
        while (*v == ' ' || *v == ',') {
            v++;
        }
    }
    ro.stats = opt.stats;
    satrecomp::Attach(sat, ro);
    return true;
}

#endif // SATRECOMP_OWN_MACHINE

void Port::RunFrame() {
    // Debugging aid (SATRECOMP_PEEK=ADDR,ADDR,... hex): these longwords of memory, whenever one has changed
    // since the frame before
    static const char *peek = getenv("SATRECOMP_PEEK");
    if (peek) {
        static std::vector<uint32_t> addresses, last;
        if (addresses.empty()) {
            for (const char *at = peek; *at;) {
                addresses.push_back(static_cast<uint32_t>(strtoul(at, const_cast<char **>(&at), 16)));
                at += *at == ',';
            }
            last.assign(addresses.size(), 0xDEADBEEF);
        }
        bool changed = false;
        std::vector<uint32_t> now;
        for (size_t i = 0; i < addresses.size(); i++) {
            now.push_back(Peek32(*saturn, addresses[i]));
            changed = changed || now[i] != last[i];
        }
        if (changed) {
            fprintf(stderr, "peek %6llu:", static_cast<unsigned long long>(frame));
            for (uint32_t v : now) {
                fprintf(stderr, " %08X", v);
            }
            fprintf(stderr, "\n");
            last = now;
        }
    }
    if (!opt.moviePlay.empty()) {
        auto it = playMovie.changes.find(frame);
        if (it != playMovie.changes.end()) {
            pad[0] = it->second.first;
            pad[1] = it->second.second;
        }
        if (auto at = playMovie.sticks.find(frame); at != playMovie.sticks.end()) {
            stick[0] = at->second.first;
            stick[1] = at->second.second;
        }
    }
    if (opt.autoSeed && frame >= opt.autoFrom) {
        // Exploration: random input that changes a few times a second, with Start tapped now and then so the
        // game moves through its menus. Record it (--record) to get a movie that replays the same run.
        auto rnd = [&]() {
            autoState ^= autoState << 13;
            autoState ^= autoState >> 7;
            autoState ^= autoState << 17;
            return autoState;
        };
        if (autoState == 0) {
            autoState = opt.autoSeed * 0x9E3779B97F4A7C15ull | 1;
        }
        if (frame % 6 == 0) {
            for (int i = 0; i < 2; i++) {
                const uint64_t r = rnd();
                uint16_t state = 0;
                static const uint16_t kDirs[] = {0, 0, kPadLeft, kPadRight, kPadUp, kPadDown,
                                                 kPadLeft | kPadDown, kPadRight | kPadDown, kPadRight, kPadLeft};
                static const uint16_t kButtons[] = {kPadA, kPadB, kPadC, kPadX, kPadY, kPadZ, kPadL, kPadR};
                state |= kDirs[r % 10];
                if ((r >> 8) % 3) {
                    state |= kButtons[(r >> 16) % 8];
                }
                if ((r >> 24) % 4 == 0) {
                    state |= kButtons[(r >> 32) % 8];
                }
                // Player 1 taps Start about every two seconds; player 2 hardly ever (it would join the game)
                if ((r >> 40) % (i == 0 ? 20 : 2000) == 0) {
                    state |= kPadStart;
                }
                pad[i] = state;
            }
        }
    }
    if (!opt.movieRecord.empty()) {
        uint16_t now[2] = {pad[0].load(), pad[1].load()};
        const uint64_t sticks[2] = {stick[0].load(), stick[1].load()};
        if (frame == 0 || now[0] != lastRec[0] || now[1] != lastRec[1] || sticks[0] != lastStick[0] || sticks[1] != lastStick[1]) {
            recMovie.changes[frame] = {now[0], now[1]};
            // (the sticks on every line once one has been used: the lines before it get theirs when saved)
            if ((sticks[0] | sticks[1]) != 0 || !recMovie.sticks.empty()) {
                recMovie.sticks[frame] = {sticks[0], sticks[1]};
            }
            lastStick[0] = sticks[0];
            lastStick[1] = sticks[1];
            lastRec[0] = now[0];
            lastRec[1] = now[1];
        }
    }

    // (tests: --menu FRAME:KEYS[:shot.png]: the menu opened at that frame and those buttons pressed in it: u d l r a s b, q and e for the tab before and after, x for an option's default, h for a hotkey, k to give it F3 then, c to close the menu and
    // press F3 in the game, which says what it did on stderr)
    if (!menuTest.empty() && strtoull(menuTest.c_str(), nullptr, 10) == frame) {
        const size_t first = menuTest.find(':'), second = menuTest.find(':', first + 1);
        const std::string keys = menuTest.substr(first + 1, second == std::string::npos ? std::string::npos : second - first - 1);
        menu.Open(true);
        for (const char key : keys) {
            // (b: the menu's Back, as Backspace or a gamepad's B)
            if (key == 'h') {
                MenuAct(menu.Press(recomp::kMenuHotkey));
                continue;
            }
            if (key == 'k' || key == 'c') {
                SDL_Event f3{};
                f3.type = SDL_EVENT_KEY_DOWN;
                f3.key.scancode = SDL_SCANCODE_F3;
                if (key == 'k') {
                    menu.HotkeyListen(f3, [](recomp::Hotkey) { return std::string(); });
                } else {
                    menu.Close();
                    fprintf(stderr, "hotkey: %s\n", menu.HotkeyPress(f3).c_str());
                }
                continue;
            }
            if (key == 'b' || key == 'q' || key == 'e' || key == 'x') {
                MenuAct(menu.Press(key == 'b' ? recomp::kMenuBack : key == 'q' ? recomp::kMenuTabPrev : key == 'e' ? recomp::kMenuTabNext : recomp::kMenuDefault));
                continue;
            }
            const uint16_t button = key == 'u' ? kPadUp : key == 'd' ? kPadDown : key == 'l' ? kPadLeft : key == 'r' ? kPadRight : key == 'a' ? kPadA : key == 's' ? kPadStart : 0;
            MenuAct(menu.Buttons(button));
        }
        std::vector<uint32_t> pixels;
        uint32_t width = 0, height = 0;
        if (second != std::string::npos && menu.IsOpen() && MenuPicture(pixels, width, height)) {
            menu.Draw(pixels.data(), static_cast<int>(width), static_cast<int>(height));
            WritePng(menuTest.substr(second + 1).c_str(), pixels.data(), width, height);
        }
        menu.Close();
    }
    // (tests: --export-pictures FRAME[:FOLDER])
    if (!exportTest.empty() && strtoull(exportTest.c_str(), nullptr, 10) == frame) {
        const size_t colon = exportTest.find(':');
        std::string error;
        const int written = ExportPictures(colon == std::string::npos ? PicturesFolder() : exportTest.substr(colon + 1), error);
        fprintf(stderr, "export pictures: %s\n", written < 0 ? error.c_str() : (std::to_string(written) + " written").c_str());
    }
    // (tests: --reset-test SET:GO)
    if (!resetTest.empty()) {
        std::string error;
        if (frame == strtoull(resetTest.c_str(), nullptr, 10)) {
            SetResetPoint(error);
        } else if (frame == strtoull(resetTest.c_str() + resetTest.find(':') + 1, nullptr, 10) && !GoToResetPoint(error)) {
            fprintf(stderr, "reset point: %s\n", error.c_str());
        }
    }
    // (tests: --state-save FRAME:path, --state-load FRAME:path; several, separated by commas)
    for (const std::string *specs : {&opt.stateLoad, &opt.stateSave}) {
        std::stringstream list(*specs);
        std::string spec;
        while (std::getline(list, spec, ',')) {
            const size_t colon = spec.find(':');
            if (colon != std::string::npos && strtoull(spec.c_str(), nullptr, 10) == frame) {
                std::string error;
                const bool ok = specs == &opt.stateSave ? SaveState(spec.substr(colon + 1), error) : LoadState(spec.substr(colon + 1), error);
                if (!ok) {
                    fprintf(stderr, "state: %s\n", error.c_str());
                }
            }
        }
    }
    // (widescreen switched in the menu: from this frame on)
    if (gpu && WideChosen() != wideShown) {
        ApplyWidescreen(!wideShown);
    }
    if (gpu) {
        gpu->SetMeshBlend(satrecomp::FeatureOn("mesh_transparency"));
    }
#ifdef SATRECOMP_OWN_MACHINE
    if (frame == 0 && powerOn.empty()) {
        SaveStateData(powerOn);
    }
#endif
    SetWideSplitsOn();
    soundtrack.on = satrecomp::FeatureOn("custom_soundtrack"); // (switched in the menu: from this frame on)
#ifdef SATRECOMP_OWN_MACHINE
    BetweenRunsBefore();
#endif
    saturn->RunFrame();
    frame++;
    if (satrecomp::TheGame().frame) {
        satrecomp::TheGame().frame();
    }
#ifdef SATRECOMP_OWN_MACHINE
    BetweenRunsAfter();
    DiscAsked();
#endif
    UpdateZoom();
    UpdateHud();
    FollowWantedDisc();
#ifdef SATRECOMP_OWN_MACHINE
    // (debugging aid, SATRECOMP_RAM_TRACE=path:from:every: high work RAM appended to a file every so many frames)
    static const char *trace = getenv("SATRECOMP_RAM_TRACE");
    if (trace) {
        static FILE *file = nullptr;
        static unsigned long long from = 0, every = 1;
        if (!file) {
            const std::string spec = trace;
            const size_t colon = spec.find(':');
            file = fopen(spec.substr(0, colon).c_str(), "wb");
            sscanf(spec.c_str() + colon + 1, "%llu:%llu", &from, &every);
        }
        if (file && frame >= from && (frame - from) % every == 0) {
            fwrite(saturn->ramHigh, 1, satrecomp::Machine::kRamSize, file);
        }
    }
#endif
#ifndef SATRECOMP_OWN_MACHINE
    if (opt.videoStats) {
        VideoStatsFrame(*this);
    }
#endif
    if (const char *v = getenv("SATRECOMP_COUNT_FROM_FRAME"); v && frame == strtoull(v, nullptr, 10)) {
        satrecomp::ResetRunCounts();
    }

    if (opt.shotEvery && frame % opt.shotEvery == 0) {
        char path[1024];
        snprintf(path, sizeof(path), "%s%06llu.png", opt.shotPrefix.c_str(), static_cast<unsigned long long>(frame));
        SaveShot(path);
        // (the frame's in-between pictures, which come before it: ..._b1.png, ...)
        std::vector<uint32_t> between;
        for (uint32_t i = 0; gpu && i < gpu->Betweens() && gpu->ReadBetween(i, between); i++) {
            snprintf(path, sizeof(path), "%s%06llu_b%u.png", opt.shotPrefix.c_str(), static_cast<unsigned long long>(frame), i + 1);
            WritePng(path, between.data(), gpu->OutputWidth(), gpu->OutputHeight());
        }
    }
    if (hashFile) {
        fprintf(hashFile, "%llu %016llx\n", static_cast<unsigned long long>(frame),
                static_cast<unsigned long long>(StateHash()));
    }
    // (after the pictures and the hash: those are of the frame itself)
    RunAhead();
}

void Port::MenuAct(Menu::Action action) {
    if (action == Menu::Action::None) {
        return;
    }
    if (action == Menu::Action::Quit) {
        KeepPicture(); // (before the menu goes: the game's picture, not the menu's)
        quit = true;
        menu.Close();
        return;
    }
    if (action == Menu::Action::EditTouch) {
        editTouch = true; // (the frontend starts it: touch.h)
        menu.Close();
        return;
    }
    if (action == Menu::Action::CrtPicture) {
        // (the frontend shows the test grid: recomp-common's crt_picture.h; only on the mode Switchres made)
        if (recomp::sdl::SwitchresActive()) {
            crtPictureAsked = true;
        } else {
            menu.Note("Only with the CRT output on, in full screen on the CRT, on Windows.");
        }
        return;
    }
    if (action == Menu::Action::ChangeDisc) {
        // (the drive's tray opens and closes on the disc chosen; the game sees it next frame)
#ifdef SATRECOMP_OWN_MACHINE
        if (saturn->DiscChanging()) {
            menu.Note("The drive is still changing discs.");
            return;
        }
#endif
        if (ChangeDiscTo(menu.ChosenDisc())) {
            menu.Close();
        } else {
            menu.Note("That disc cannot be put in here.");
        }
        return;
    }
    if (action == Menu::Action::ResetOptions) {
        // (every feature as the launcher's Enhanced preset has it; the menu has put the speed back to full)
        satrecomp::ResetFeatures();
        menu.Note("Every option is back as it first was.");
        return;
    }
    if (action == Menu::Action::ExportPictures || action == Menu::Action::ShowPictures) {
        // (the menu stays open, its note saying what happened and where)
        const std::string folder = PicturesFolder();
        std::string error;
        if (action == Menu::Action::ShowPictures) {
            std::error_code fault;
            std::filesystem::create_directories(folder, fault);
            if (openFolder) {
                openFolder(folder);
            }
            menu.Note("Opened " + folder);
            return;
        }
        const int written = ExportPictures(folder, error);
        menu.Note(written < 0 ? error : "Wrote " + std::to_string(written) + " pictures to " + folder);
        return;
    }
    std::string error;
    const std::string path = StatePath(menu.Slot());
    const bool ok = action == Menu::Action::Save             ? SaveState(path, error)
                    : action == Menu::Action::Load           ? LoadState(path, error)
                    : action == Menu::Action::SetResetPoint  ? SetResetPoint(error)
                    : action == Menu::Action::GoToResetPoint ? GoToResetPoint(error)
                                                             : ResetGame(error);
    if (ok) {
        menu.Close();
    } else {
        menu.Note(error);
    }
}

void Port::ScreenMode(int &columns, double &rate, bool progressive) const {
    const uint32_t width = videoRenderer ? videoRenderer->PictureWidth() : 320;
    columns = static_cast<int>(width > 352 ? width / 2 : width);
#ifdef SATRECOMP_OWN_MACHINE
    rate = saturn->LineRate() / (progressive ? saturn->ProgressiveLines() : saturn->FrameLines());
#else
    // (the reference build: the line rate of the dot clock the picture's columns go with; frames of 263 lines)
    (void)progressive;
    rate = columns == 352 ? 28636364.0 / 1820 / 263 : 26846591.0 / 1708 / 263;
#endif
}

bool Port::Pal() const {
#ifdef SATRECOMP_OWN_MACHINE
    return saturn && saturn->Pal();
#else
    return false;
#endif
}

bool Port::MenuPicture(std::vector<uint32_t> &pixels, uint32_t &width, uint32_t &height) {
    if (gpu) {
        if (!gpu->Read(pixels)) {
            return false;
        }
        width = gpu->OutputWidth();
        height = gpu->OutputHeight();
        return true;
    }
    std::lock_guard lock(fbMutex);
    pixels = fb;
    width = fbWidth;
    height = fbHeight;
    return width && height;
}

// A custom soundtrack (soundtrack.h): the folder the launcher chose, or "soundtrack" beside settings.ini. Its songs
// are read whether the feature is on or not (it can be switched on in the menu), and play while it is.
void Port::OpenSoundtrack() {
    if (satrecomp::TheGame().songs.empty() && opt.soundtrack.empty()) {
        return;
    }
    std::string folder = opt.soundtrack;
    if (folder.empty() && !opt.settingsPath.empty()) {
        folder = (std::filesystem::path(opt.settingsPath).parent_path() / "soundtrack").string();
    }
    if (folder.empty()) {
        return;
    }
    if (const int found = soundtrack.Open(folder)) {
        fprintf(stderr, "soundtrack: %d %s from %s\n", found, found == 1 ? "song" : "songs", folder.c_str());
    }
    soundtrack.on = satrecomp::FeatureOn("custom_soundtrack");
    satrecomp::music::SetReplacement({[this](int track) { return soundtrack.Has(track); },
                                      [this](int track, uint64_t n, bool repeat, int16_t &left, int16_t &right) {
                                          return soundtrack.Sample(track, n, repeat, left, right);
                                      }});
}

std::string Port::StatePath(int slot) const {
    return (std::filesystem::path(opt.backupPath).parent_path() / ("state" + std::to_string(slot) + ".bin")).string();
}

#ifdef SATRECOMP_OWN_MACHINE
namespace {
    constexpr uint32_t kStateMagic = 0x53525354, kStateVersion = 9; // (9: the CD music's place for a custom soundtrack)
    constexpr uint32_t kStateDiscsMark = 0x44495343;                // (after the state: its discs by number)

    // Everything a later moment depends on, in one order for writing and reading
    void StateOf(Port &port, satrecomp::Archive &ar) {
        port.saturn->Serialize(ar);
        satrecomp::hle::Serialize(ar);
        satrecomp::music::Serialize(ar);
        if (satrecomp::TheGame().state) {
            satrecomp::TheGame().state(ar);
        }
        ar.Pod(port.audioHash);
        ar.Mark(0x454E4453);
    }
} // namespace

void Port::RunAhead() {
    const int ahead = satrecomp::FeatureValue("run_ahead");
    // (nor while going on a frame at a time or slowed: there the frame shown is the frame)
    if (ahead <= 0 || stepping || !menu.FullSpeed() || !videoRenderer ||
        (satrecomp::TheGame().noRunAhead && satrecomp::TheGame().noRunAhead())) {
        return;
    }
    // What the frames run ahead change: what a save state holds; the renderer whole (a state leaves out what
    // goes from one frame to the next there, the frame being put together and the layers' pictures); the
    // GPU's copies of the VDP1's framebuffers; and what the dispatcher keeps about where the CPUs are
    static std::vector<uint8_t> kept;
    kept.clear();
    {
        satrecomp::Archive ar(kept, true);
        StateOf(*this, ar);
    }
    satrecomp::video::Renderer renderer = *videoRenderer;
    satrecomp::KeepDispatcher();
    if (gpu) {
        gpu->KeepSprites();
    }
    satrecomp::SetRunningAhead(true); // (no sound comes out of them: Init, onSample)
    for (int n = 0; n < ahead; n++) {
        SetWideSplitsOn();
        saturn->RunFrame();
        if (satrecomp::TheGame().frame) {
            satrecomp::TheGame().frame();
        }
    }
    UpdateZoom();
    UpdateHud(); // (the readout of the frame shown)
    {
        satrecomp::Archive ar(kept, false);
        StateOf(*this, ar);
    }
    *videoRenderer = std::move(renderer);
    satrecomp::PutDispatcherBack();
    if (gpu) {
        gpu->PutSpritesBack();
    }
    satrecomp::SetRunningAhead(false);
}

void Port::BetweenRunsBefore() {
    BetweenRunsNow(); // (those of the frame before, if the frontend left them)
    auto &game = satrecomp::TheGame();
    const int pictures = game.betweenRuns && gpu && videoRenderer ? satrecomp::FeatureValue("smooth_motion") : 0; // (a frame)
    // (nor while going on a frame at a time or at another speed, where none would be shown)
    const bool on = pictures > 0 && satrecomp::FeatureValue("run_ahead") <= 0 && !stepping && menu.FullSpeed();
    if (gpu) {
        // (at a rate's ticks: as many in-between pictures a frame as there can be ticks in it, and no picture of
        // the frame's own between them, SmoothTicksPerFrame)
        const double ticks = on ? SmoothTicksPerFrame() : 0;
        gpu->SetGameDrawn(on, on ? (ticks > 0 ? static_cast<uint32_t>(std::ceil(ticks)) : static_cast<uint32_t>(pictures - 1)) : 0, ticks > 0);
        gpu->SetBetweenFloor(on && game.betweenFloor);
    }
    satrecomp::SetFrameNumber(frame);
    g_between.latched = on;
    if (!on) {
        g_between.held = false;
        g_between.keepAt = UINT64_MAX;
        g_between.renderer.reset();
        g_between.nextRenderer.reset();
        g_between.state = {};
        g_between.next = {};
        return;
    }
    // (the controls for all of this frame, as it starts: kept for running it again)
    for (int i = 0; i < 2; i++) {
        g_between.pads[i] = g_between.framePads[frame % 8][i] = pad[i].load();
    }
    // (the machine where the frames that make the next picture start, if the VDP1 draws one in this frame)
    g_between.next.clear();
    {
        satrecomp::Archive ar(g_between.next, true);
        StateOf(*this, ar);
    }
    g_between.nextRenderer = *videoRenderer;
    satrecomp::KeepDispatcher(g_between.nextSlot);
    g_between.drawings = saturn->Vdp1Drawings();
    // (Game::betweenRunsLater: the frames that make the next picture are run again from this one)
    if (frame == g_between.keepAt) {
        std::swap(g_between.state, g_between.next);
        std::swap(g_between.renderer, g_between.nextRenderer);
        std::swap(g_between.slot, g_between.nextSlot);
        g_between.from = frame;
        g_between.keepAt = UINT64_MAX;
        g_between.loads = satrecomp::StateLoads();
        g_between.held = true;
    }
}

void Port::BetweenRunsAfter() {
    if (!g_between.latched) {
        return;
    }
    if (saturn->Vdp1Drawings() == g_between.drawings) {
        return; // (no new picture)
    }
    // (asked of every new picture as its frame ends, so the game can tell which camera is whose)
    g_between.wanted = satrecomp::TheGame().betweenRuns();
    g_between.pending = true;
    g_between.pendingFrame = frame;
    if (!betweenRunsLater) {
        BetweenRunsNow();
    }
}

void Port::BetweenRunsNow() {
    if (!g_between.pending) {
        return;
    }
    g_between.pending = false;
    // The VDP1 drew a new picture in the frame just run, made in the frames since the one before was drawn: they
    // are run again for each picture wanted between the two, and what the VDP1 draws is given to the GPU (before
    // the swap that shows the new picture). They are shown while it is on display, as many a frame as `pictures`
    // for as many frames as made it, its own the last. (None if a state was loaded since.)
    // At a rate's ticks instead (SmoothTicksPerFrame), the new picture is on display for as many frames as made
    // it, from the swap that shows it (in the next frame, or later: Gpu::DrawnSwapDelay, as the last time): a
    // picture for each tick in them, the game's moment as far from the picture before to the new one as the
    // tick is into those frames (0 at their start). So each tick shows the game's moment a
    // set time before it, the frames that made a picture later, and the moments go evenly with the ticks
    // whatever their rate is to the frames'. The new picture's own is not shown while those are.
    auto &game = satrecomp::TheGame();
    const uint64_t drawnIn = frame - 1, first = g_between.from, frames = drawnIn - g_between.frame;
    const uint64_t pictures = static_cast<uint64_t>(std::max(satrecomp::FeatureValue("smooth_motion"), 1));
    const double ticks = SmoothTicksPerFrame();
    std::vector<satrecomp::video::Drawing> drawings;
    std::vector<uint32_t> perFrame; // (at the ticks: how many of the drawings each of those frames shows)
    const bool wanted = g_between.wanted && frame == g_between.pendingFrame;
    if (g_between.held && frames >= 1 && frames <= kBetweenFramesMost && first <= drawnIn && g_between.loads == satrecomp::StateLoads() &&
        wanted) {
        const uint64_t shown = frames * pictures;
        const auto began = std::chrono::steady_clock::now();
        std::vector<double> fractions;
        if (ticks > 0) {
            const uint64_t shownFrom = drawnIn + (gpu ? gpu->DrawnSwapDelay() : 1);
            for (uint64_t run = shownFrom; run < shownFrom + frames; run++) {
                perFrame.push_back(SmoothTicks(run));
            }
            for (uint64_t tick = FirstTick(shownFrom, ticks); tick < FirstTick(shownFrom + frames, ticks); tick++) {
                const double at = static_cast<double>(tick) / ticks - static_cast<double>(shownFrom);
                fractions.push_back(std::clamp(at / static_cast<double>(frames), 0.0, 1.0));
            }
        } else {
            for (uint64_t n = 1; n < shown; n++) {
                fractions.push_back(static_cast<double>(n) / static_cast<double>(shown));
            }
        }
        // (what the runs change, as for run-ahead: put back after them)
        static std::vector<uint8_t> now;
        now.clear();
        {
            satrecomp::Archive ar(now, true);
            StateOf(*this, ar);
        }
        static std::optional<satrecomp::video::Renderer> nowRenderer;
        nowRenderer = *videoRenderer;
        satrecomp::KeepDispatcher(kNowSlot);
        const uint16_t pads[2] = {g_between.pads[0], g_between.pads[1]};
        satrecomp::SetRunningAhead(true); // (no sound comes out of them, nor anything else that happens once)
        g_between.running = true;
        for (size_t n = 0; n < fractions.size() && drawings.size() < kBetweenMost; n++) {
            {
                satrecomp::Archive ar(g_between.state, false);
                StateOf(*this, ar);
            }
            *videoRenderer = *g_between.renderer;
            videoRenderer->SetDrawingOnly(true); // (the VDP1's drawing is all that is wanted of these frames)
            satrecomp::PutDispatcherBack(g_between.slot);
            satrecomp::SetBetweenFraction(fractions[n]);
            for (uint64_t f = first; f <= drawnIn; f++) {
                g_between.pads[0] = g_between.framePads[f % 8][0];
                g_between.pads[1] = g_between.framePads[f % 8][1];
                satrecomp::SetFrameNumber(f);
                SetWideSplitsOn();
                if (f == drawnIn) {
                    saturn->RunToDraw(); // (as far as the drawing)
                    break;
                }
                saturn->RunFrame();
                if (game.frame) {
                    game.frame();
                }
            }
            satrecomp::video::Drawing drawing;
            if (!videoRenderer->TakeDrawing(drawing)) {
                break;
            }
            drawing.fraction = static_cast<float>(fractions[n]); // (how far it is from the picture before: the floor's, Game::betweenFloor)
            drawings.push_back(std::move(drawing));
        }
        satrecomp::SetBetweenFraction(-1);
        {
            satrecomp::Archive ar(now, false);
            StateOf(*this, ar);
        }
        *videoRenderer = *nowRenderer;
        satrecomp::PutDispatcherBack(kNowSlot);
        satrecomp::SetRunningAhead(false);
        satrecomp::SetFrameNumber(frame);
        g_between.running = false;
        g_between.pads[0] = pads[0];
        g_between.pads[1] = pads[1];
        // (with SATRECOMP_SPEED_LOG, as the frontend's speed: how long a picture's runs took, every 300 pictures)
        static const bool speedLog = getenv("SATRECOMP_SPEED_LOG") != nullptr;
        if (speedLog) {
            static uint64_t took = 0, longest = 0, runs = 0, counted = 0;
            const uint64_t these = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - began).count());
            took += these;
            longest = std::max(longest, these);
            runs += drawings.size();
            if (++counted == 300) {
                fprintf(stderr, "in-between runs: %.2f ms a picture (%.2f runs), the longest %.2f ms\n", static_cast<double>(took) / 300e6,
                        static_cast<double>(runs) / 300.0, static_cast<double>(longest) / 1e6);
                took = longest = runs = counted = 0;
            }
        }
    }
    if (gpu) {
        gpu->SetDrawings(std::move(drawings), std::move(perFrame));
    }
    // (the next picture's frames start where this frame did, or Game::betweenRunsLater frames after it:
    // BetweenRunsBefore)
    g_between.frame = drawnIn;
    if (game.betweenRunsLater > 0) {
        g_between.held = false;
        g_between.keepAt = drawnIn + game.betweenRunsLater;
        return;
    }
    std::swap(g_between.state, g_between.next);
    std::swap(g_between.renderer, g_between.nextRenderer);
    std::swap(g_between.slot, g_between.nextSlot);
    g_between.from = drawnIn;
    g_between.loads = satrecomp::StateLoads();
    g_between.held = true;
}

void Port::ApplyWidescreen(bool on) {
    wideShown = on;
    if (!gpu || !videoRenderer) {
        return;
    }
    // So many more of the VDP1's pixels at each side (its 352 are a 4:3 picture's): 16:9, or the shape --aspect asked
    const float aspect = opt.aspect > 1.34f ? opt.aspect : 16.0f / 9.0f;
    const uint32_t extra = on ? static_cast<uint32_t>((352.0f * aspect * 0.75f - 352.0f) / 2.0f + 0.5f) : 0;
    satrecomp::SetPictureAspect(static_cast<float>(352 + 2 * extra) / 352.0f * 4.0f / 3.0f);
    gpu->SetAspect(extra ? (352.0f + 2.0f * extra) / 352.0f * 4.0f / 3.0f : 4.0f / 3.0f);
    gpu->SetOutputSize(opt.outputWidth ? opt.outputWidth : 704 + 4 * extra, opt.outputHeight);
    videoRenderer->SetWidescreen(extra);
}

void Port::SaveStateData(std::vector<uint8_t> &data) {
    data.clear();
    satrecomp::Archive ar(data, true);
    uint32_t header[2] = {kStateMagic, kStateVersion};
    ar.Pod(header);
    char game[32] = GAME_ID;
    ar.Pod(game);
    StateOf(*this, ar);
    // (then the numbers of the disc in the drive and of the one going in: the machine keeps their places in the list
    // of discs given, and the list may come in another order next time, the disc chosen first. A build from before
    // this reads no further.)
    int32_t numbers[2] = {discs[saturn->DiscIn()]->DiscNumber(), discs[saturn->DiscNext()]->DiscNumber()};
    ar.Mark(kStateDiscsMark);
    ar.Pod(numbers);
}

bool Port::SetResetPoint(std::string &) {
    SaveStateData(resetPoint);
    return true;
}
bool Port::ResetGame(std::string &error) {
    if (powerOn.empty()) {
        error = "The game cannot be reset yet.";
        return false;
    }
    // (a game of several discs: the disc in the drive stays in and is the one started, as with a Saturn's reset
    // button; the power-on state is from before the machine's first instruction, so the start-up image is read then)
    const uint8_t inDrive = saturn->DiscIn();
    if (!LoadStateData(powerOn, error)) {
        return false;
    }
    if (discs.size() > 1) {
        saturn->PutDiscIn(inDrive);
    }
    return true;
}
void Port::DiscAsked() {
    if (!discAsked) {
        return;
    }
    const int number = discAsked;
    discAsked = 0;
    const int index = DiscIndex(number);
    if (index < 0) {
        if (number != discMissing) {
            discMissing = number;
            fprintf(stderr, "satrecomp: the game asks for %s, which it was not given\n", DiscName(number).c_str());
            noteAsked = "The game asks for " + DiscName(number) + ", which it was not given: quit, and start it with that disc too.";
        }
        return;
    }
    // (that disc in, at once, and the console started from it as at power on, as a player changes the disc and resets;
    // the save memory stays as it is, and Reset game starts this disc from now on)
    fprintf(stderr, "satrecomp: the game asked for %s: it is in, and the console starts again\n", DiscName(number).c_str());
    noteAsked = DiscName(number);
    for (char &ch : noteAsked) {
        ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    }
    saturn->PutDiscIn(static_cast<uint8_t>(index));
    DiscFiles &disc = CurrentDisc();
    satrecomp::hle::BootImage image;
    image.ip = disc.SystemArea();
    image.firstReadAddress = static_cast<uint32_t>((image.ip[0xF0] << 24) | (image.ip[0xF1] << 16) | (image.ip[0xF2] << 8) | image.ip[0xF3]);
    if (!disc.ReadFirstFile(image.firstRead)) {
        noteAsked = "The disc in the drive cannot be read.";
        return;
    }
    satrecomp::music::Stop();
    satrecomp::hle::Install(*saturn, std::move(image));
    saturn->Reset(true);
    satrecomp::StateLoaded(); // (what the dispatcher keeps of where the CPUs were, and the code it has checked)
    powerOn.clear();
    SaveStateData(powerOn);
}
bool Port::GoToResetPoint(std::string &error) {
    if (resetPoint.empty()) {
        error = "No reset point has been set.";
        return false;
    }
    return LoadStateData(resetPoint, error);
}

bool Port::SaveState(const std::string &path, std::string &error) {
    std::vector<uint8_t> data;
    SaveStateData(data);
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(data.size()));
    if (!file) {
        error = "The state could not be written.";
        return false;
    }
    return true;
}

bool Port::LoadState(const std::string &path, std::string &error) {
    std::vector<uint8_t> data;
    if (!ReadFile(path, data)) {
        error = "There is no state in this slot.";
        return false;
    }
    return LoadStateData(data, error);
}

bool Port::LoadStateData(const std::vector<uint8_t> &stored, std::string &error) {
    std::vector<uint8_t> data = stored;
    // (read into the machine only once it is known to be whole: the state as it is now is kept to go back to)
    std::vector<uint8_t> before;
    {
        satrecomp::Archive keep(before, true);
        StateOf(*this, keep);
    }
    satrecomp::Archive ar(data, false);
    uint32_t header[2] = {};
    ar.Pod(header);
    char game[32] = {};
    ar.Pod(game);
    bool ok = ar.Ok() && header[0] == kStateMagic && header[1] == kStateVersion && strncmp(game, GAME_ID, sizeof(game)) == 0;
    if (ok) {
        StateOf(*this, ar);
        ok = ar.Ok();
        // (the discs by number, put back where they are in this list; a state from before has them by place)
        int missing = 0;
        if (ok && ar.More()) {
            int32_t numbers[2] = {};
            ar.Mark(kStateDiscsMark);
            ar.Pod(numbers);
            const int in = DiscIndex(numbers[0]), next = DiscIndex(numbers[1]);
            if (!ar.Ok()) {
                ok = false;
            } else if (in < 0 || next < 0) {
                missing = in < 0 ? numbers[0] : numbers[1];
            } else {
                saturn->PlaceDiscs(static_cast<uint8_t>(in), static_cast<uint8_t>(next));
            }
        }
        if (!ok || missing) {
            satrecomp::Archive back(before, false);
            StateOf(*this, back);
        }
        if (missing) {
            error = "This state was saved with " + DiscName(missing) + ", which was not given.";
            return false;
        }
    }
    if (!ok) {
        error = "This state is from another version of the game program.";
        return false;
    }
    satrecomp::StateLoaded();
    satrecomp::CountStateLoad();
    return true;
}

#else
void Port::RunAhead() {}
void Port::ApplyWidescreen(bool on) {
    wideShown = on;
}
bool Port::SaveState(const std::string &, std::string &error) {
    error = "The reference build has no save states.";
    return false;
}
bool Port::LoadState(const std::string &, std::string &error) {
    error = "The reference build has no save states.";
    return false;
}
void Port::SaveStateData(std::vector<uint8_t> &) {}
bool Port::LoadStateData(const std::vector<uint8_t> &, std::string &error) {
    error = "The reference build has no save states.";
    return false;
}
bool Port::SetResetPoint(std::string &error) {
    error = "The reference build has no save states.";
    return false;
}
bool Port::GoToResetPoint(std::string &error) {
    error = "The reference build has no save states.";
    return false;
}
bool Port::ResetGame(std::string &error) {
    error = "The reference build has no save states.";
    return false;
}
void Port::DiscAsked() {}
#endif

void Port::UpdateHud() {
    if (!gpu) {
        return;
    }
    static uint64_t serial = ~0ull;
    static uint32_t outputWidth = 0, outputHeight = 0;
    static float zoomDrawn[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    if (serial == HudShownSerial() && outputWidth == gpu->OutputWidth() && outputHeight == gpu->OutputHeight() &&
        std::equal(zoom, zoom + 4, zoomDrawn)) {
        return;
    }
    std::copy_n(zoom, 4, zoomDrawn);
    serial = HudShownSerial();
    outputWidth = gpu->OutputWidth();
    outputHeight = gpu->OutputHeight();
    if (!HudShows() || !outputWidth || !outputHeight) {
        gpu->ClearHudLayer();
        return;
    }
    // (at most 720 lines: it is sent to the GPU whenever it changes, and is stretched over the picture)
    const uint32_t height = std::min<uint32_t>(outputHeight, 720), width = std::max<uint32_t>(outputWidth * height / outputHeight, 1);
    static std::vector<uint32_t> layer;
    layer.assign(static_cast<size_t>(width) * height, 0);
    if (gpu->Zoomed()) {
        // (zoomed: drawn into the part of the picture shown, so it is where and as large as it would be unzoomed)
        const uint32_t x = static_cast<uint32_t>(zoom[0] * width), y = static_cast<uint32_t>(zoom[1] * height);
        const uint32_t w = std::min(std::max<uint32_t>(static_cast<uint32_t>(zoom[2] * width), 1), width - x);
        const uint32_t h = std::min(std::max<uint32_t>(static_cast<uint32_t>(zoom[3] * height), 1), height - y);
        static std::vector<uint32_t> part;
        part.assign(static_cast<size_t>(w) * h, 0);
        DrawHud(part.data(), static_cast<int>(w), static_cast<int>(h));
        for (uint32_t row = 0; row < h; row++) {
            std::copy_n(part.data() + static_cast<size_t>(row) * w, w, layer.data() + static_cast<size_t>(y + row) * width + x);
        }
    } else {
        DrawHud(layer.data(), static_cast<int>(width), static_cast<int>(height));
    }
    gpu->SetHudLayer(layer.data(), width, height);
}

void Port::UpdateZoom() {
    float shown[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    const satrecomp::Game &game = satrecomp::TheGame();
    int x = 0, y = 0, w = 0, h = 0;
    if (gpu && game.zoomView && game.zoomAcross > 0 && satrecomp::FeatureOn("zoom") && gpu->PictureWidth() && gpu->PictureHeight() &&
        game.zoomView(x, y, w, h) && w > 0 && h > 0) {
        // (the part, in the picture's own columns and lines: its 4:3 part is in the middle of a wider one, and a
        // high-resolution picture has two of each to the game's one)
        const float across = static_cast<float>(gpu->PictureWidth()), down = static_cast<float>(gpu->PictureHeight());
        const float fourThree = across * (4.0f / 3.0f) / gpu->Aspect();
        const float columns = fourThree / static_cast<float>(game.zoomAcross);
        const float lines = down >= 400.0f ? 2.0f : 1.0f;
        if (std::fabs(columns - std::round(columns)) < 0.02f && std::round(columns) >= 1.0f) {
            const float left = (across - fourThree) / 2.0f + static_cast<float>(x) * std::round(columns);
            const float top = static_cast<float>(y) * lines, partWide = static_cast<float>(w) * std::round(columns),
                        partHigh = static_cast<float>(h) * lines;
            // (as large as fits at the picture's shape: the part's centre in the middle, but never past the picture's edges)
            const float times = std::min(across / partWide, down / partHigh);
            if (times > 1.01f) {
                const float viewWide = across / times, viewHigh = down / times;
                const float viewX = std::clamp(left + partWide / 2.0f - viewWide / 2.0f, 0.0f, across - viewWide);
                const float viewY = std::clamp(top + partHigh / 2.0f - viewHigh / 2.0f, 0.0f, down - viewHigh);
                shown[0] = viewX / across;
                shown[1] = viewY / down;
                shown[2] = viewWide / across;
                shown[3] = viewHigh / down;
            }
        }
    }
    std::copy_n(shown, 4, zoom);
    if (gpu) {
        gpu->SetZoom(zoom[0], zoom[1], zoom[2], zoom[3]);
    }
}

void Port::SaveShot(const std::string &path) {
    if (gpu) {
        // (as the window shows it: with the readout blended in by the GPU)
        std::vector<uint32_t> shown;
        if (gpu->ReadShown(shown)) {
            const uint32_t width = gpu->OutputWidth(), height = gpu->OutputHeight();
            if (gpu->Zoomed() && width && height) {
                // (zoomed: the part shown, Port::zoom)
                const uint32_t x = std::min(static_cast<uint32_t>(zoom[0] * width + 0.5f), width - 1);
                const uint32_t y = std::min(static_cast<uint32_t>(zoom[1] * height + 0.5f), height - 1);
                const uint32_t w = std::clamp<uint32_t>(static_cast<uint32_t>(zoom[2] * width + 0.5f), 1, width - x);
                const uint32_t h = std::clamp<uint32_t>(static_cast<uint32_t>(zoom[3] * height + 0.5f), 1, height - y);
                std::vector<uint32_t> part(static_cast<size_t>(w) * h);
                for (uint32_t row = 0; row < h; row++) {
                    std::copy_n(shown.data() + static_cast<size_t>(y + row) * width + x, w, part.data() + static_cast<size_t>(row) * w);
                }
                WritePng(path.c_str(), part.data(), w, h);
                return;
            }
            WritePng(path.c_str(), shown.data(), width, height);
            return;
        }
    }
    std::lock_guard lock(fbMutex);
    if (fbWidth && fbHeight) {
        std::vector<uint32_t> shown = fb; // (with the readout, as the window shows it)
        DrawHud(shown.data(), static_cast<int>(fbWidth), static_cast<int>(fbHeight));
        WritePng(path.c_str(), shown.data(), fbWidth, fbHeight);
    }
}

void Port::KeepPicture() {
    // (a run of a few seconds at least, in a window: not a test's, nor a start that went straight back out)
    const std::string path = satrecomp::DataFilePath("picture.png");
    if (opt.headless || frame < 600 || path.empty()) {
        return;
    }
    SaveShot(path);
}

std::string Port::Screenshot() {
    std::string folder = satrecomp::DataFilePath("screenshots");
    if (folder.empty()) {
        folder = (std::filesystem::current_path() / "screenshots").string();
    }
    std::error_code fault;
    std::filesystem::create_directories(folder, fault);
    char stamp[32] = "";
    const std::time_t now = std::time(nullptr);
    if (const std::tm *local = std::localtime(&now)) {
        std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H.%M.%S", local);
    }
    // (another in the same second: a number after it)
    std::string name = std::string(GAME_ID " ") + stamp;
    for (int n = 2; std::filesystem::exists(std::filesystem::path(folder) / (name + ".png")); n++) {
        name = std::string(GAME_ID " ") + stamp + " " + std::to_string(n);
    }
    const std::string path = (std::filesystem::path(folder) / (name + ".png")).string();
    SaveShot(path);
    if (!std::filesystem::exists(path)) {
        fprintf(stderr, "screenshot: could not write %s\n", path.c_str());
        return "SCREENSHOT NOT SAVED";
    }
    fprintf(stderr, "screenshot: %s\n", path.c_str());
    return "SCREENSHOT SAVED";
}

static uint64_t Fnv(uint64_t h, const void *data, size_t size) {
    // FNV-1a over 64-bit words (sizes here are multiples of 8, apart from the tail)
    const uint8_t *p = static_cast<const uint8_t *>(data);
    size_t i = 0;
    for (; i + 8 <= size; i += 8) {
        uint64_t v;
        memcpy(&v, p + i, 8);
        h = (h ^ v) * 0x100000001b3ull;
    }
    for (; i < size; i++) {
        h = (h ^ p[i]) * 0x100000001b3ull;
    }
    return h;
}

uint64_t Port::StateHash() {
    auto &sat = *saturn;
    uint64_t h = 0xcbf29ce484222325ull;
#ifdef SATRECOMP_OWN_MACHINE
    h = Fnv(h, sat.ramHigh, satrecomp::Machine::kRamSize);
    h = Fnv(h, sat.ramLow, satrecomp::Machine::kRamSize);
    for (auto *cpu : {&sat.masterSH2, &sat.slaveSH2}) {
        h = Fnv(h, cpu->R.data(), sizeof(uint32_t) * 16);
        uint32_t regs[2] = {cpu->PC, cpu->PR};
        h = Fnv(h, regs, sizeof(regs));
    }
#else
    h = Fnv(h, sat.mem.WRAMHigh.data(), sat.mem.WRAMHigh.size());
    h = Fnv(h, sat.mem.WRAMLow.data(), sat.mem.WRAMLow.size());
    for (auto *cpu : {&sat.masterSH2, &sat.slaveSH2}) {
        auto &probe = cpu->GetProbe();
        h = Fnv(h, probe.R().data(), sizeof(uint32_t) * 16);
        uint32_t regs[2] = {probe.PC(), probe.PR()};
        h = Fnv(h, regs, sizeof(regs));
    }
#endif
    // (SATRECOMP_HASH_NO_PICTURE=1: leave the picture out, e.g. to compare runs with threaded video, where a
    // frame's picture arrives a little later)
    if (!getenv("SATRECOMP_HASH_NO_PICTURE")) {
        std::lock_guard lock(fbMutex);
        h = Fnv(h, fb.data(), fb.size() * sizeof(uint32_t));
    }
    h = Fnv(h, &audioHash, sizeof(audioHash));
    return h;
}

void Port::Shutdown() {
#ifdef SATRECOMP_OWN_MACHINE
    if (opt.stats) {
        // What the game asked of the system manager and the CD drive
        fprintf(stderr, "hardware: SMPC commands:");
        for (unsigned i = 0; i < 256; i++) {
            if (saturn->smpcCommands[i]) {
                fprintf(stderr, " %02X x%llu", i, static_cast<unsigned long long>(saturn->smpcCommands[i]));
            }
        }
        fprintf(stderr, "; CD drive commands:");
        for (unsigned i = 0; i < 256; i++) {
            if (saturn->cdCommands[i]) {
                fprintf(stderr, " %02X x%llu", i, static_cast<unsigned long long>(saturn->cdCommands[i]));
            }
        }
        fprintf(stderr, "\n");
    }
#else
    if (!g_ioStats.empty()) {
        fprintf(stderr, "hardware accesses (address: reads, writes):\n");
        for (const auto &[address, counts] : g_ioStats) {
            fprintf(stderr, "  %08X: %llu, %llu\n", address, static_cast<unsigned long long>(counts[0]), static_cast<unsigned long long>(counts[1]));
        }
    }
    if (opt.videoStats) {
        VideoStatsReport();
    }
    if (opt.stats) {
        // What the game asked of the hardware that is still the model's: commands to the SMPC (the chip
        // behind the controller ports, the clock and the reset logic), instructions run by the SCU's DSP
        fprintf(stderr, "hardware: SMPC commands:");
        for (unsigned i = 0; i < 256; i++) {
            if (ymir::smpc::g_satrecompCommands[i]) {
                fprintf(stderr, " %02X x%llu", i, static_cast<unsigned long long>(ymir::smpc::g_satrecompCommands[i]));
            }
        }
        fprintf(stderr, "; SCU DSP instructions: %llu\n", static_cast<unsigned long long>(ymir::scu::g_satrecompDspSteps));
    }
#endif
    if (videoRenderer) {
        videoRenderer->Report();
    }
#ifndef SATRECOMP_OWN_MACHINE
    if (soundGenerator) {
        soundGenerator->Report();
    }
#endif
    if (gpu) {
        gpu->Shutdown();
        delete gpu;
        gpu = nullptr;
    }
    if (gpuDevice) {
        SDL_DestroyGPUDevice(gpuDevice);
        gpuDevice = nullptr;
    }
    SDL_Quit();
    satrecomp::Finish();
#ifndef SATRECOMP_OWN_MACHINE
    satrecomp::FinishM68K();
#endif
    if (temporaryBackup) {
        std::error_code ec;
        std::filesystem::remove(opt.backupPath, ec);
    }
    if (!opt.dumpRam.empty()) {
#ifdef SATRECOMP_OWN_MACHINE
        std::ofstream(opt.dumpRam + "high.bin", std::ios::binary)
            .write(reinterpret_cast<const char *>(saturn->ramHigh), satrecomp::Machine::kRamSize);
        std::ofstream(opt.dumpRam + "low.bin", std::ios::binary)
            .write(reinterpret_cast<const char *>(saturn->ramLow), satrecomp::Machine::kRamSize);
        std::ofstream(opt.dumpRam + "sound.bin", std::ios::binary).write(reinterpret_cast<const char *>(saturn->SoundRam()), 0x80000);
        for (auto *cpu : {&saturn->masterSH2, &saturn->slaveSH2}) {
            fprintf(stderr, "%s PC=%08X PR=%08X R:", cpu->IsMaster() ? "master" : "slave ", cpu->PC, cpu->PR);
            for (uint32_t r : cpu->R) {
                fprintf(stderr, " %08X", r);
            }
            fprintf(stderr, "\n");
        }
#else
        std::ofstream(opt.dumpRam + "high.bin", std::ios::binary)
            .write(reinterpret_cast<const char *>(saturn->mem.WRAMHigh.data()), saturn->mem.WRAMHigh.size());
        std::ofstream(opt.dumpRam + "low.bin", std::ios::binary)
            .write(reinterpret_cast<const char *>(saturn->mem.WRAMLow.data()), saturn->mem.WRAMLow.size());
        std::ofstream(opt.dumpRam + "sound.bin", std::ios::binary).write(reinterpret_cast<const char *>(saturn->SCSP.GetWRAMData()), 0x80000);
        for (auto *cpu : {&saturn->masterSH2, &saturn->slaveSH2}) {
            auto &probe = cpu->GetProbe();
            fprintf(stderr, "%s PC=%08X PR=%08X R:", cpu->IsMaster() ? "master" : "slave ", probe.PC(), probe.PR());
            for (uint32_t r : probe.R()) {
                fprintf(stderr, " %08X", r);
            }
            fprintf(stderr, "\n");
        }
#endif
    }
    if (!opt.movieRecord.empty()) {
        recMovie.Save(opt.movieRecord);
    }
    if (hashFile) {
        fclose(hashFile);
        hashFile = nullptr;
    }
}

} // namespace port

static void Usage(const char *argv0) {
    fprintf(stderr,
            "Usage: %s --disc GAME.chd|GAME.cue|GAME.iso [--disc ANOTHER ...] [options]\n"
            "  --bios BIOS.bin        start through a Saturn BIOS image instead of the native BIOS\n"
            "  --disc GAME.cue        (again) another disc of a game of several: changed to when the game asks for it\n"
            "  --extra-disc GAME.cue  another disc of the game: files not on --disc are read from it\n"
            "  --other-disc GAME.cue  a game on several discs: another of them, put in when the game asks for it or from\n"
            "                         the menu (Change disc); any number of times\n"
            "  --soundtrack DIR       a custom soundtrack's folder (its songs.txt names the files; port/soundtrack.h)\n"
            "  --list-songs           the songs a custom soundtrack's files are named for: name, track, what it is\n"
            "  --backup PATH          internal backup memory image (saves)\n"
            "  --cpu MODE             native (default) | free | recomp | interp | pure\n"
            "                         native: satrecomp's own translation of the game code, free running\n"
            "                         free:   the interpreter run the same way (exact reference for native)\n"
            "                         recomp: cycle-exact recompiled blocks (the interpreter's handlers)\n"
            "                         interp: the interpreter by blocks (exact reference for recomp)\n"
            "                         pure:   the unmodified interpreter, instruction by instruction\n"
            "  --export-pictures FRAME[:FOLDER]  write the game's pictures (the menu's Export pictures) at that frame\n"
            "  --dump-decode PATH     write the SH-2 opcode decode table (used by tools/recomp.py) and exit\n"
            "  --record-blocks PATH   add every newly reached code block to this block database\n"
            "  --features A,B         enable optional features (--list-features lists them; -NAME: off)\n"
            "  --settings PATH        settings.ini with the player's feature choices\n"
            "  --fullscreen --scale N --mute --unthrottled\n"
            "  --shader FILE          draw through that RetroArch shader preset (.slangp), whatever the Display page says\n"
            "  --video MODE           gpu (default in a window): polygons drawn by the GPU at high resolution\n"
            "                         software (default headless): the original resolution, exact\n"
            "  --internal-scale N     gpu: draw polygons at N times the original resolution (default: to fit the window)\n"
            "  --widescreen           gpu: a 16:9 picture: fights show more at the sides (--aspect W:H: another shape)\n"
            "  --zoom                 gpu: Zoom on (a game that offers it): its black frame cut away\n"
            "  --output WxH           gpu, headless: the size of the picture (default 704x448)\n"
            "  --headless --frames N  run without a window for N frames\n"
            "  --shot-every N:PREFIX  write PREFIX<frame>.png every N frames\n"
            "  --hash-log PATH        write a state hash per frame\n"
            "  --movie PATH           replay an input movie\n"
            "  --record PATH          record an input movie\n"
            "  --auto SEED[:FROM]     random input from frame FROM on (exploration)\n"
            "  --dump-ram PREFIX      write work RAM (PREFIXhigh.bin, PREFIXlow.bin), sound RAM (PREFIXsound.bin) and CPU registers at exit\n"
            "  --video-stats          print what the game asked of the video hardware, at exit\n"
            "  --stats                print recompiled/interpreted statistics at exit\n",
            argv0);
}

// For the launcher: one optional feature per line (recomp-common/settings.h), but those whose switch is on the
// launcher's first page (game.h, kFeatureFirstPage)
static std::string LauncherFeatureList() {
    satrecomp::RegisterGame();
    port::RegisterPortFeatures();
    port::StandardSettings(satrecomp::TheGame());
    std::vector<recomp::FeatureInfo> list = satrecomp::FeatureList();
    list.erase(std::remove_if(list.begin(), list.end(), [](const recomp::FeatureInfo &f) { return f.flags & satrecomp::kFeatureFirstPage; }), list.end());
    // (what the launcher shows, all else being the in-game menu's alone: what has to be set before the game starts,
    // recomp-common settings.h's kFeatureLauncher: launcher/src/description.cpp)
    for (recomp::FeatureInfo &f : list) {
        if (f.name == "window_size" || f.name == "window_mode" || f.name == "display_vsync" || f.name == "crt_output" ||
            f.name == "crt_display") {
            f.flags |= recomp::kFeatureLauncher;
        }
    }
    return recomp::FeatureListText(list);
}

#ifdef __ANDROID__
// For the launcher, which has no game program to run with --list-features there: it opens the game's library and
// asks it (recomp-common/launcher/src/game_process.cpp). The text is the caller's to free.
extern "C" __attribute__((visibility("default"))) char *RecompListFeatures() {
    return strdup(LauncherFeatureList().c_str());
}
#endif

int main(int argc, char **argv) {
#ifdef __ANDROID__
    port::StartOnAndroid();
#endif
    port::Port p;
    auto &o = p.opt;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) {
                Usage(argv[0]);
                exit(2);
            }
            return argv[++i];
        };
        if (a == "--bios") {
            o.biosPath = next();
        } else if (a == "--disc") {
            o.discPaths.push_back(next());
            o.discPath = o.discPaths.front();
        } else if (a == "--extra-disc") {
            o.extraDiscPath = next();
        } else if (a == "--other-disc") {
            o.otherDiscPaths.push_back(next());
        } else if (a == "--soundtrack") {
            o.soundtrack = next();
        } else if (a == "--list-songs") {
            satrecomp::RegisterGame();
            fputs(port::Soundtrack::SongList().c_str(), stdout);
            return 0;
        } else if (a == "--backup") {
            o.backupPath = next();
        } else if (a == "--cpu") {
            o.cpuMode = next();
        } else if (a == "--list-features") {
            fputs(LauncherFeatureList().c_str(), stdout);
            return 0;
        } else if (a == "--menu") {
            p.menuTest = next();
        } else if (a == "--state-save") {
            o.stateSave = next();
        } else if (a == "--state-load") {
            o.stateLoad = next();
        } else if (a == "--settings") {
            o.settingsPath = next();
        } else if (a == "--dump-decode") {
            return satrecomp::DumpDecodeTable(next()) ? 0 : 1;
        } else if (a == "--record-blocks") {
            o.recordBlocks = next();
        } else if (a == "--reset-test") {
            p.resetTest = next();
        } else if (a == "--export-pictures") {
            p.exportTest = next();
        } else if (a == "--features") {
            o.features = next();
        } else if (a == "--fullscreen") {
            o.fullscreen = true;
        } else if (a == "--scale") {
            o.scale = atoi(next().c_str());
        } else if (a == "--shader") {
            p.opt.shader = next();
        } else if (a == "--video") {
            p.opt.video = next();
        } else if (a == "--internal-scale") {
            p.opt.internalScale = static_cast<uint32_t>(atoi(next().c_str()));
        } else if (a == "--widescreen") {
            p.opt.aspect = 16.0f / 9.0f;
        } else if (a == "--zoom") {
            o.zoom = true;
        } else if (a == "--aspect") {
            unsigned w = 0, h = 0;
            if (sscanf(next().c_str(), "%u:%u", &w, &h) == 2 && w && h) {
                p.opt.aspect = static_cast<float>(w) / static_cast<float>(h);
            }
        } else if (a == "--output") {
            unsigned w = 0, h = 0;
            if (sscanf(next().c_str(), "%ux%u", &w, &h) == 2 && w && h) {
                p.opt.outputWidth = w;
                p.opt.outputHeight = h;
            }
        } else if (a == "--mute") {
            o.mute = true;
        } else if (a == "--unthrottled") {
            o.unthrottled = true;
        } else if (a == "--headless") {
            o.headless = true;
        } else if (a == "--frames") {
            o.frames = strtoull(next().c_str(), nullptr, 10);
        } else if (a == "--shot-every") {
            std::string v = next();
            auto colon = v.find(':');
            o.shotEvery = atoi(v.substr(0, colon).c_str());
            o.shotPrefix = colon == std::string::npos ? "shot_" : v.substr(colon + 1);
        } else if (a == "--hash-log") {
            o.hashLog = next();
        } else if (a == "--movie") {
            o.moviePlay = next();
        } else if (a == "--record") {
            o.movieRecord = next();
        } else if (a == "--auto") {
            std::string v = next();
            auto colon = v.find(':');
            o.autoSeed = strtoull(v.substr(0, colon).c_str(), nullptr, 10);
            o.autoFrom = colon == std::string::npos ? 0 : strtoull(v.substr(colon + 1).c_str(), nullptr, 10);
        } else if (a == "--dump-ram") {
            o.dumpRam = next();
        } else if (a == "--video-stats") {
            o.videoStats = true;
        } else if (a == "--stats") {
            o.stats = true;
        } else {
            Usage(argv[0]);
            return 2;
        }
    }
    if (o.discPath.empty()) {
        Usage(argv[0]);
        return 2;
    }
    if (!p.Init()) {
        return 1;
    }

    int rc = 0;
    if (o.headless) {
        for (uint64_t f = 0; (o.frames == 0 || f < o.frames) && !p.quit; f++) {
            p.RunFrame();
        }
    } else {
        rc = port::RunWindowed(p);
    }
    p.Shutdown();
    return rc;
}
