// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of satrecomp: https://github.com/tmcleroy/satrecomp
// Windowed frontend: SDL3 window, audio and input around Port::RunFrame().
#include "bindings.h"
#include "game.h"
#include "hud.h"
#include "mono_sound.h"
#include "online.h"
#include "png_write.h"
#include "port.h"
#include "shading.h"
#include "touch.h"

#include "../recomp-common/arcade_screen.h"
#include "../recomp-common/borderless.h"
#include "../recomp-common/button_panel.h"
#include "../recomp-common/idle_cursor.h"
#include "../recomp-common/crt_picture.h"
#include "../recomp-common/gamepads.h"
#include "../recomp-common/menu_sdl.h"
#ifdef SATRECOMP_ICON
#include "../recomp-common/icon.h"
#include "icon_png.h" // (the game's icon: its repository's assets/icon)
#endif
#include "../video/gpu.h"
#include "../video/renderer.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace port {

namespace {

    struct Audio {
        SDL_AudioStream *stream = nullptr;
        std::vector<int16_t> pending; // samples produced during the current frame
    };

    // What each player's keys and gamepad buttons do: the player's choices (bindings.h; the launcher's
    // Controllers page), or the usual layout. Read once when the window opens; while playing only this table
    // is looked at.
    Bindings g_bindings = DefaultBindings();

    static_assert(kBoundActions[0].bit == kPadUp && kBoundActions[1].bit == kPadDown && kBoundActions[2].bit == kPadLeft &&
                  kBoundActions[3].bit == kPadRight && kBoundActions[4].bit == kPadStart && kBoundActions[5].bit == kPadA &&
                  kBoundActions[6].bit == kPadB && kBoundActions[7].bit == kPadC && kBoundActions[8].bit == kPadX &&
                  kBoundActions[9].bit == kPadY && kBoundActions[10].bit == kPadZ && kBoundActions[11].bit == kPadL &&
                  kBoundActions[12].bit == kPadR && kBoundActions[kQuitBound].bit == 0 &&
                  kQuitBound == kBoundActionCount - 1);

    bool ButtonBound(int button) {
        return PadInputBound(g_bindings, {button, -1});
    }

    // The menu's Set up buttons (recomp-common's button_panel.h): the Saturn pad's four directions, its two rows of
    // four buttons (X Y Z L over A B C R) and Start
    std::vector<recomp::sdl::ButtonStep> ButtonSetupSteps() {
        using recomp::sdl::PanelPlace;
        return {
            {0, "Up", "", PanelPlace::Up, 0},
            {1, "Down", "", PanelPlace::Down, 0},
            {2, "Left", "", PanelPlace::Left, 0},
            {3, "Right", "", PanelPlace::Right, 0},
            {8, "X", "X", PanelPlace::Button, 0},
            {9, "Y", "Y", PanelPlace::Button, 1},
            {10, "Z", "Z", PanelPlace::Button, 2},
            {11, "L", "L", PanelPlace::Button, 3},
            {5, "A", "A", PanelPlace::Button, 4},
            {6, "B", "B", PanelPlace::Button, 5},
            {7, "C", "C", PanelPlace::Button, 6},
            {12, "R", "R", PanelPlace::Button, 7},
            {4, "Start", "START", PanelPlace::Start, 0},
        };
    }

    // Some player has this key bound
    bool KeyBound(SDL_Scancode code) {
        for (int player = 0; player < kBoundPlayers; player++) {
            for (int action = 0; action < ActionCount(); action++) {
                if (g_bindings.key[player][action] == code) {
                    return true;
                }
            }
        }
        return false;
    }

    uint16_t ReadKeyboard(const bool *keys, int player) {
        uint16_t pad = 0;
        for (int action = 0; action < ActionCount(); action++) {
            const SDL_Scancode key = g_bindings.key[player][action];
            if (key != SDL_SCANCODE_UNKNOWN && keys[key]) {
                pad |= ActionBits(action);
            }
        }
        return pad;
    }

    uint16_t ReadGamepad(SDL_Gamepad *gp, int player) {
        uint16_t pad = 0;
        for (int action = 0; action < ActionCount(); action++) {
            const PadInput input = g_bindings.pad[player][action];
            if (recomp::PadInputHeld(gp, input)) {
                pad |= ActionBits(action);
            }
        }
        // (the left stick, but for a way of it given to something: recomp-common's bindings.h)
        const recomp::StickHeld stick = recomp::LeftStickHeld(gp, g_bindings, BindingTable(), player);
        if (stick.left) pad |= kPadLeft;
        if (stick.right) pad |= kPadRight;
        if (stick.up) pad |= kPadUp;
        if (stick.down) pad |= kPadDown;
        return pad;
    }

    // The Arcade monitor page (recomp-common's arcade_screen.h, as cps2recomp has it; port/main.cpp's crt_output and
    // crt_display, set on the launcher): the CRT output off, a TV or an arcade monitor, and which screen is the CRT.
    // All else follows: full screen on the CRT, in a mode Switchres makes at the Saturn's rate (Windows) or one the
    // system lists, the frames synced to the screen, the menu compact
    // Full screen as the Display page's "Full screen as" says (recomp-common's borderless.h): SDL's full screen, or a
    // window with no edges as large as the screen. Never on the CRT's own mode, which takes the screen over
    int CrtOutput();
    bool BorderlessFullScreen() {
#ifdef __ANDROID__
        return false;
#else
        return satrecomp::FeatureValue(recomp::sdl::kBorderlessFeature) == 1 && CrtOutput() == 0;
#endif
    }
    recomp::sdl::BorderlessWindow g_borderless;
    int CrtOutput() {
#ifdef __ANDROID__
        return 0;
#else
        return std::clamp(satrecomp::FeatureValue("crt_output"), 0, 2);
#endif
    }
    recomp::sdl::ArcadeChoices ArcadeChosen() {
        recomp::sdl::ArcadeChoices choices;
        choices.mode = recomp::sdl::CrtMode(CrtOutput());
        choices.screen = recomp::sdl::CrtScreen(satrecomp::FeatureValue("crt_display"), CrtOutput());
        choices.switchres = recomp::sdl::SwitchresBuilt() && CrtOutput() != 0;
        choices.monitor = recomp::sdl::CrtMonitorPreset(CrtOutput());
        choices.boardPace = false; // (synced to the screen in an arcade mode: at the Saturn's own rate where Switchres made it)
        return choices;
    }
    // The CRT's mode: 240 lines whatever the picture's, as a Saturn's signal is (its frame is 263 lines at 15.7 kHz in
    // every mode: a picture of 224 lines is that many of them in the middle, and a TV never changes mode for it), at
    // the rate of a frame of 263 lines at the dot clock's line rate (59.83 Hz with 352 dots a line, 59.76 with 320).
    // An interlaced or high-resolution picture goes on the same lines, so the CRT's mode is only made again when the
    // game changes its dot clock (recomp-common's ArcadeScreen::SetBoard)
    constexpr int kCrtLines = 240;
    constexpr int kCrtSettle = 30;   // (passes of the loop a new rate is kept before the mode is made again for it)
    constexpr uint64_t kCrtBoot = 300; // (and not in the game's first frames, while it sets up its video: five seconds)
    recomp::sdl::ArcadeBoard CrtBoard(const Port &port) {
        int columns = 320;
        double rate = 0;
        port.ScreenMode(columns, rate, true);
        return {columns, kCrtLines, rate};
    }
    // A picture made smaller (each pixel the average of those it covers): the menu drawn on the Saturn's own pixels on
    // a CRT, which a super resolution stretches as it does the game's
    void Shrink(std::vector<uint32_t> &pixels, uint32_t &width, uint32_t &height, uint32_t toWidth, uint32_t toHeight) {
        if (!width || !height || !toWidth || !toHeight || (toWidth >= width && toHeight >= height)) {
            return;
        }
        toWidth = std::min(toWidth, width);
        toHeight = std::min(toHeight, height);
        std::vector<uint32_t> out(static_cast<size_t>(toWidth) * toHeight);
        for (uint32_t y = 0; y < toHeight; y++) {
            const uint32_t y0 = y * height / toHeight, y1 = std::max(y0 + 1, (y + 1) * height / toHeight);
            for (uint32_t x = 0; x < toWidth; x++) {
                const uint32_t x0 = x * width / toWidth, x1 = std::max(x0 + 1, (x + 1) * width / toWidth);
                uint32_t sum[4] = {};
                for (uint32_t sy = y0; sy < y1; sy++) {
                    for (uint32_t sx = x0; sx < x1; sx++) {
                        const uint32_t p = pixels[static_cast<size_t>(sy) * width + sx];
                        for (int c = 0; c < 4; c++) {
                            sum[c] += (p >> (8 * c)) & 0xFF;
                        }
                    }
                }
                const uint32_t n = (y1 - y0) * (x1 - x0);
                uint32_t p = 0;
                for (int c = 0; c < 4; c++) {
                    p |= (sum[c] / n) << (8 * c);
                }
                out[static_cast<size_t>(y) * toWidth + x] = p;
            }
        }
        pixels = std::move(out);
        width = toWidth;
        height = toHeight;
    }

    // On Android, the GPU's picture drawn through a shader on a thread of its own: the wait for the GPU to finish
    // the frame, its pixels brought back, the preset's drawing and the window's swap, while the game goes on to its
    // next frame. Done in turn on one thread, a phone's CPU and GPU took a frame each after the other, not at the same
    // time as without a shader, and the frames did not keep up (Fighters Megamix on a Retroid Flip 2, with any shader).
    // Shown as soon as drawn, as before: no frame later. One frame at a time: Give waits for the one before, and so
    // does Wait, which is called before the window's OpenGL is used for anything else (Shading::HandOff).
#ifdef __ANDROID__
    constexpr bool kShadeOnThread = true;
#else
    constexpr bool kShadeOnThread = false; // (desktop OpenGL off the main thread is not for macOS's windows)
#endif
    class ShadeThread {
    public:
        ~ShadeThread() {
            {
                std::lock_guard hold(m_lock);
                m_quit = true;
            }
            m_changed.notify_all();
            if (m_thread.joinable()) {
                m_thread.join();
            }
        }
        void Wait() {
            std::unique_lock hold(m_lock);
            m_changed.wait(hold, [&] { return !m_busy; });
        }
        // The picture that `reading` is reading, shown at `where` through the preset
        void Give(Shading &shading, satrecomp::video::Gpu &gpu, const satrecomp::video::Gpu::Reading &reading, const SDL_FRect &where) {
            std::unique_lock hold(m_lock);
            m_changed.wait(hold, [&] { return !m_busy; });
            if (!m_thread.joinable()) {
                m_thread = std::thread([this] { Run(); });
            }
            m_shading = &shading;
            m_gpu = &gpu;
            m_reading = reading;
            m_where = where;
            m_busy = true;
            hold.unlock();
            m_changed.notify_all();
        }

    private:
        void Run() {
            std::unique_lock hold(m_lock);
            for (;;) {
                m_changed.wait(hold, [&] { return m_busy || m_quit; });
                if (m_quit) {
                    return;
                }
                hold.unlock();
                if (m_gpu->FinishRead(m_reading, m_pixels)) {
                    m_shading->Show(m_pixels.data(), static_cast<int>(m_reading.width), static_cast<int>(m_reading.height), m_where, true);
                }
                hold.lock();
                m_busy = false;
                m_changed.notify_all();
            }
        }
        std::thread m_thread;
        std::mutex m_lock;
        std::condition_variable m_changed;
        bool m_busy = false, m_quit = false;
        Shading *m_shading = nullptr;
        satrecomp::video::Gpu *m_gpu = nullptr;
        satrecomp::video::Gpu::Reading m_reading;
        SDL_FRect m_where{};
        std::vector<uint32_t> m_pixels;
    };

} // namespace

int RunWindowed(Port &port) {
    // Test aids, so that what only happens in a window can be tried with nothing shown (docs/FEATURES.md):
    //   SATRECOMP_WINDOW_HIDDEN=1          the window is made but not shown, and the program stays in the background
    //   SATRECOMP_WINDOW_KEYS=PASS:KEY,... on that pass of the loop below the key goes down as from the keyboard
    //                                      (F1 to F12, ESC, MINUS, EQUALS, P, O); or SHOT=path, the picture as it was
    //                                      last shown (the menu's, while it is open); or FEATURE=name=value, as the menu would set it; or
    //                                      MOUSE=XxY, CLICK=XxY, RIGHT=XxY: the mouse moved there (the window's points),
    //                                      and its left or right button pressed; or QUIT. With SATRECOMP_TOUCH_MOUSE set
    //                                      the mouse is a finger: DOWN=XxY, DRAG=XxY, UP=XxY; and TOUCHSHOT=path is the
    //                                      touch controls' picture alone
    //   SATRECOMP_WINDOW_LOG=1             a line whenever the game stops or goes on, or the speed or the note
    //                                      changes, and every 60 frames, with the time
    //   SATRECOMP_CRT_LOOK=1               the window drawn as on a CRT's mode (the picture filling it, the menu compact
    //                                      on the Saturn's own pixels), with no CRT: for SHOT
    const bool testHidden = getenv("SATRECOMP_WINDOW_HIDDEN") != nullptr, testLog = getenv("SATRECOMP_WINDOW_LOG") != nullptr;
    const bool testCrtLook = getenv("SATRECOMP_CRT_LOOK") != nullptr;
    struct TestStep {
        uint64_t pass;
        std::string what;
    };
    std::vector<TestStep> testSteps;
    if (const char *keys = getenv("SATRECOMP_WINDOW_KEYS")) {
        std::string list = keys;
        for (size_t at = 0; at < list.size();) {
            const size_t end = std::min(list.find(',', at), list.size()), colon = list.find(':', at);
            if (colon < end) {
                testSteps.push_back({strtoull(list.substr(at, colon - at).c_str(), nullptr, 10), list.substr(colon + 1, end - colon - 1)});
            }
            at = end + 1;
        }
    }
    if (testHidden) {
        SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");
    }
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD)) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    g_bindings = LoadBindings(port.opt.settingsPath);
    // (the controllers as the launcher has them: a layout set there with Set up buttons, and a generic one for what SDL
    // knows only as a joystick; recomp-common's gamepads.h)
    recomp::AddGamepadMappings(recomp::GamepadMappingFolders(port.opt.settingsPath));
    recomp::MapUnknownJoysticks();
    // (the Display page's Window size, in times 240 lines, unless --scale says)
    static const int kWindowTimes[] = {3, 2, 4, 5, 6};
    const int scale = port.opt.scale > 0 ? port.opt.scale : kWindowTimes[std::clamp(satrecomp::FeatureValue("window_size"), 0, 4)];
    // The picture is drawn by the GPU (video/gpu.h) into the window's swapchain, or in software and shown
    // through an SDL renderer; or, through a shader (the Display page's Shader: shading.h), in an OpenGL window
    // that the picture goes to at the Saturn's own size, drawn by the GPU without a window or in software
    // (as wide as the picture: 4:3, or wider in widescreen)
    const int windowWidth = port.gpu ? static_cast<int>(240.0f * static_cast<float>(scale) * port.gpu->Aspect() + 0.5f) : 320 * scale;
    SDL_Window *window = nullptr;
    SDL_Renderer *renderer = nullptr;
    Shading shading;
    ShadeThread shadeThread; // (Android's: kShadeOnThread. Before `shading` is gone, its thread is)
    shading.HandOff(kShadeOnThread);
    // The CRT (the Arcade monitor page): its mode for the Saturn's picture as it is now, and whether the window is in it
    // (before its first frames the game has the dot clock a reset gives, 320 dots a line, and the games so far take 352
    // in their first two seconds: the CRT's first mode at that rate, followed only after kCrtBoot, so as not to be made
    // again as the game starts; a game that keeps 320 has it made again then)
    recomp::sdl::ArcadeScreen arcade(port.frame == 0 ? recomp::sdl::ArcadeBoard{352, kCrtLines, 28636364.0 / 1820 / 263} : CrtBoard(port));
    bool onCrt = false;
    if (CrtOutput()) {
        const recomp::sdl::ArcadeBoard board = arcade.Board();
        fprintf(stderr, "crt: output %s on screen %s, a mode of %dx%d (super resolution) at %.3f Hz%s\n",
                recomp::sdl::kCrtOutputNames[CrtOutput()], recomp::sdl::kCrtScreenNames[std::clamp(satrecomp::FeatureValue("crt_display"), 0, 4)],
                recomp::sdl::kSuperColumns, board.lines, board.rate, recomp::sdl::SwitchresBuilt() ? ", made by Switchres" : "");
    }
    // The picture's shape as the Display page has it; on the CRT its mode's (video/gpu.h, kShapeCrt)
    auto shapeNow = [&]() {
        return onCrt ? satrecomp::video::kShapeCrt : satrecomp::FeatureValue("display_shape");
    };
    // How the picture waits for the screen: not at all, the frames paced here (the GPU's presenting at once, or the
    // newest frame at the next refresh where the display has no presenting at once, as Android's often has not); synced
    // to the screen on the CRT, a frame each refresh (ArcadeScreen::Paced)
    bool vsyncOn = false;
    auto presentMode = [&](bool vsync) {
        if (vsync || !port.gpu) {
            return SDL_GPU_PRESENTMODE_VSYNC;
        }
        return SDL_WindowSupportsGPUPresentMode(port.gpuDevice, window, SDL_GPU_PRESENTMODE_IMMEDIATE) ? SDL_GPU_PRESENTMODE_IMMEDIATE
               : SDL_WindowSupportsGPUPresentMode(port.gpuDevice, window, SDL_GPU_PRESENTMODE_MAILBOX) ? SDL_GPU_PRESENTMODE_MAILBOX
                                                                                                        : SDL_GPU_PRESENTMODE_VSYNC;
    };
    bool shaded = false;
    int shownShader = satrecomp::FeatureValue("display_shader");
    std::string preset = port.ShaderPreset();
    // Makes the window (`width` x `height`, with `flags`) for the way the picture is shown: shaded when there is a
    // preset and librashader can draw it, otherwise as always; false if it cannot be drawn to at all
    std::function<bool(int, int, SDL_WindowFlags)> openWindow = [&](int width, int height, SDL_WindowFlags flags) -> bool {
        std::string error;
        const bool shade = !preset.empty() && Shading::Available(error);
        if (!preset.empty() && !shade) {
            fprintf(stderr, "shader: %s\n", error.c_str());
        }
#ifdef __ANDROID__
        flags |= SDL_WINDOW_FULLSCREEN; // (a phone's whole screen, its bars hidden)
#endif
        flags |= SDL_WINDOW_RESIZABLE | (port.gpu || shade ? SDL_WINDOW_HIGH_PIXEL_DENSITY : 0) | (shade ? SDL_WINDOW_OPENGL : 0) |
                 (testHidden ? SDL_WINDOW_HIDDEN : 0);
        // (with the CRT output on, always full screen on the CRT, even with full screen off: a window there would be
        // larger than its few lines. Made a window on that screen, given its mode, then made full screen)
        const bool crt = CrtOutput() != 0;
        if (crt) {
            flags &= ~SDL_WINDOW_FULLSCREEN;
        }
        // (a borderless full screen: made a window, then made to cover the screen; Cover again where the window made
        // anew was borderless before)
        const bool borderless = !crt && (flags & SDL_WINDOW_FULLSCREEN) && (g_borderless.On() || BorderlessFullScreen());
        if (borderless) {
            flags &= ~SDL_WINDOW_FULLSCREEN;
        }
        window = SDL_CreateWindow("satrecomp", width, height, flags);
        if (!window) {
            fprintf(stderr, "SDL window: %s\n", SDL_GetError());
            return false;
        }
        vsyncOn = false;
        if (borderless) {
            if (g_borderless.On()) {
                recomp::sdl::BorderlessWindow::Cover(window, recomp::sdl::BorderlessWindow::DisplayOf(window));
            } else {
                g_borderless.Enter(window, recomp::sdl::BorderlessWindow::DisplayOf(window));
            }
        }
        if (crt) {
            recomp::sdl::CentreOnScreen(window, ArcadeChosen().screen);
            arcade.SetFullscreen(window, ArcadeChosen(), true);
            SDL_SetWindowFullscreen(window, true);
            SDL_SyncWindow(window);
        }
#ifdef SATRECOMP_ICON
        recomp::sdl::SetWindowIcon(window, kIconPng, kIconPngSize); // (the task bar's, the dock's, a Linux desktop's)
#endif
        shaded = false;
        if (shade) {
            if (shading.Open(window, error) && shading.Load(preset, error)) {
                shaded = true;
            } else {
                // (no shader after all: a window of the usual kind instead)
                fprintf(stderr, "shader: %s\n", error.c_str());
                shading.Close();
                SDL_DestroyWindow(window);
                window = nullptr;
                preset.clear();
                return openWindow(width, height, flags & ~SDL_WINDOW_OPENGL);
            }
            if (port.gpu) {
                port.gpu->SetNative(true);
            }
            return true;
        }
        if (port.gpu) {
            port.gpu->SetNative(false);
            if (!SDL_ClaimWindowForGPUDevice(port.gpuDevice, window)) {
                fprintf(stderr, "SDL window: %s\n", SDL_GetError());
                return false;
            }
            // (frames are paced here, to the Saturn's field rate; no waiting for the display on top of that: presentMode)
            SDL_SetGPUSwapchainParameters(port.gpuDevice, window, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, presentMode(false));
            int pixelsWide = 0, pixelsHigh = 0;
            SDL_GetWindowSizeInPixels(window, &pixelsWide, &pixelsHigh);
            port.gpu->SizeFor(pixelsWide, pixelsHigh);
            return true;
        }
        renderer = SDL_CreateRenderer(window, nullptr);
        if (!renderer) {
            fprintf(stderr, "SDL window: %s\n", SDL_GetError());
            return false;
        }
        SDL_SetRenderVSync(renderer, 0);
        return true;
    };
    auto closeWindow = [&]() {
        if (shaded) {
            shadeThread.Wait();
            shading.Close();
        } else if (port.gpu) {
            SDL_WaitForGPUIdle(port.gpuDevice);
            SDL_ReleaseWindowFromGPUDevice(port.gpuDevice, window);
        } else if (renderer) {
            SDL_DestroyRenderer(renderer);
        }
        renderer = nullptr;
        SDL_DestroyWindow(window);
        window = nullptr;
    };
    // (synced to the screen or not, whichever way the picture is shown)
    auto setVsync = [&](bool on) {
        if (on == vsyncOn || !window) {
            return;
        }
        vsyncOn = on;
        if (shaded) {
            shadeThread.Wait();
            shading.SetSwapInterval(on ? 1 : 0);
        } else if (port.gpu) {
            SDL_SetGPUSwapchainParameters(port.gpuDevice, window, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, presentMode(on));
        } else if (renderer) {
            SDL_SetRenderVSync(renderer, on ? 1 : 0);
        }
    };
    // Full screen (or a window again) the way chosen now: F11, Alt+Enter and a change of "Full screen as" (the arcade
    // monitor's mode given to the window or taken back with it, as it was before)
    auto goFullScreen = [&](bool full) {
        g_borderless.Go(window, full, BorderlessFullScreen(), recomp::sdl::BorderlessWindow::DisplayOf(window),
                        [&](SDL_Window *w, bool on) {
                            if (on || recomp::sdl::SwitchresActive()) {
                                arcade.SetFullscreen(w, ArcadeChosen(), on); // (a window again: the desktop's own mode back)
                            }
                        });
    };
    if (!openWindow(windowWidth, 240 * scale, port.opt.fullscreen ? SDL_WINDOW_FULLSCREEN : 0)) {
        return 1;
    }
    if (port.gpu) {
        port.gpu->SetFit(satrecomp::FeatureValue("display_scaling"), shapeNow());
    }

    // (--mute starts with no sound; the menu's Sound row switches it on, so the device is opened all the same)
    Audio audio;
    port.menu.muted = port.opt.mute;
    // (Show pictures folder: the folder as a file:// address, its bytes outside the plain ones as %XX)
    port.openFolder = [](const std::string &folder) {
        std::string url = "file://";
#ifdef _WIN32
        url += '/';
#endif
        for (const unsigned char c : folder) {
            const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '/' || c == '-' ||
                               c == '_' || c == '.' || c == '~' || c == ':';
            if (plain) {
                url += static_cast<char>(c);
            } else if (c == '\\') {
                url += '/';
            } else {
                static const char kHex[] = "0123456789ABCDEF";
                url += '%';
                url += kHex[c >> 4];
                url += kHex[c & 15];
            }
        }
        SDL_OpenURL(url.c_str());
    };
    bool silent = false;
    {
        const SDL_AudioSpec spec{SDL_AUDIO_S16, 2, 44100};
        audio.stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
        if (audio.stream) {
            SDL_ResumeAudioStreamDevice(audio.stream);
            port.audioCtx = &audio;
            port.audioSink = [](int16_t l, int16_t r, void *ctx) {
                auto &a = *static_cast<Audio *>(ctx);
                a.pending.push_back(l);
                a.pending.push_back(r);
            };
        } else {
            fprintf(stderr, "Audio: %s\n", SDL_GetError());
        }
    }

    std::vector<SDL_Gamepad *> gamepads; // (open, in the order they were connected)
    // Each player's gamepad: those the launcher's Controllers page gave a player, then the rest in the order they were
    // connected (recomp-common bindings.h: [controllers]); given out again when one comes or goes, not every frame
    const recomp::PadChoices padChoices = port.opt.settingsPath.empty() ? recomp::PadChoices{} : recomp::LoadPadChoices(port.opt.settingsPath);
    constexpr int kPlayers = 2;
    SDL_Gamepad *playerPads[recomp::kBindMaxPlayers] = {};
    bool padsDirty = true;
    SDL_Texture *texture = nullptr;
    uint32_t texW = 0, texH = 0;
    uint64_t shownSerial = 0;
    std::vector<uint32_t> frameCopy;
    std::vector<uint32_t> shadedPixels, softwareShown; // (the GPU's picture read back for a shader; the software one)

    // (a touch screen's controls: touch.h; their picture over the whole window, as it was last given)
    TouchControls touch;
    // The mouse pointer hidden while it is still (recomp-common's idle_cursor.h), and kept while something takes the mouse
    recomp::sdl::IdleMouse idleMouse;
    touch.SetFolder(port.opt.settingsPath);
    std::vector<uint32_t> touchPicture;
    int touchWidth = 0, touchHeight = 0;
    SDL_Texture *touchTexture = nullptr; // (the software picture's: the controls over it)
    bool touchGiven = false;             // (the GPU's or the shader's window has the controls as they are now)
    // Where the picture goes in the shader's window (on the CRT, a picture of the CPU's in place of the game's by its own
    // lines: the menu's, the CRT picture's grid)
    auto shadedWhere = [&](uint32_t width, uint32_t height, bool shade) {
        int wide = 0, high = 0;
        shading.Size(wide, high);
        return port.gpu && !(onCrt && !shade) ? port.gpu->Fit(wide, high)
                                              : satrecomp::video::FitPicture(wide, high, static_cast<float>(width), static_cast<float>(height), 4.0f / 3.0f,
                                                                             satrecomp::FeatureValue("display_scaling"), shapeNow());
    };
    // The picture shown in an OpenGL window through the preset (`shade` false: the menu, only fitted, smoothly)
    auto showShaded = [&](const uint32_t *pixels, uint32_t width, uint32_t height, bool shade) {
        shadeThread.Wait();
        shading.Show(pixels, static_cast<int>(width), static_cast<int>(height), shadedWhere(width, height, shade), shade);
    };
    // The software picture through the SDL renderer, fitted as the Display page says
    auto showSoftware = [&]() {
        if (!renderer) {
            return;
        }
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
        SDL_RenderClear(renderer);
        if (texture) {
            int wide = 0, high = 0;
            SDL_GetCurrentRenderOutputSize(renderer, &wide, &high);
            const int scaling = satrecomp::FeatureValue("display_scaling");
            SDL_SetTextureScaleMode(texture, scaling == 2 ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
            const SDL_FRect where = satrecomp::video::FitPicture(wide, high, static_cast<float>(texW), static_cast<float>(texH), 4.0f / 3.0f, scaling,
                                                                 shapeNow());
            SDL_RenderTexture(renderer, texture, nullptr, &where);
        }
        if (touchTexture) {
            SDL_RenderTexture(renderer, touchTexture, nullptr, nullptr);
        }
        SDL_RenderPresent(renderer);
    };
    shading.keepLast = !testSteps.empty(); // (for SATRECOMP_WINDOW_KEYS' SHOT)

    // The in-game menu, with the controls of the other ports (recomp-common/menu_sdl.h): opened and closed by Esc,
    // F1, Tab (unless the game has it), a gamepad's Guide, its left stick's click, or Start and Back (Select) together
    // (the game is left from its "Quit game"). While it is open the game stands still and the pad, the keys and the
    // mouse work the menu; buttons held as it closes do not reach the game until let go.
    uint16_t previousPad = 0, heldAtClose = 0;
    recomp::sdl::MenuChord chord;  // a gamepad's Start and Back together
    recomp::QuitPress quitPress;   // (Quit to launcher's key or button: nothing until chosen)
    recomp::MenuRepeat menuRepeat; // (the arrows held go on through the rows and the choices)
    std::vector<uint32_t> menuBase, menuPicture;
    uint32_t menuWidth = 0, menuHeight = 0;
    bool menuDirty = false;
    // (online: the match's menu on the readout: whether it is set there, and its picture with alpha as last drawn)
    bool matchPanel = false;
    std::vector<uint32_t> matchOver;
    int matchWidth = 0, matchHeight = 0;
    uint64_t matchSerial = 1, matchDrawn = 0;
    auto toggleMenu = [&]() {
        if (port.online) {
            // (online: the match's own menu, over the game, which goes on for both players: drawn on the readout below.
            // While the other player is looked for, opening it stops looking: the waiting screen)
            if (port.menu.IsOpen()) {
                port.menu.Close();
            } else {
                port.menu.OpenMatch();
            }
            menuDirty = true;
            return;
        }
        if (port.menu.IsOpen()) {
            port.menu.Close();
        } else if (port.MenuPicture(menuBase, menuWidth, menuHeight)) {
            if (onCrt) {
                // (on the CRT, on the Saturn's own pixels, its lines as shown: the letters stretched as the game's are)
                int columns = 320;
                double rate = 0;
                port.ScreenMode(columns, rate, true);
                Shrink(menuBase, menuWidth, menuHeight, static_cast<uint32_t>(columns), menuHeight > 300 ? menuHeight / 2 : menuHeight);
            } else {
                // (through a shader, or smoothed from a fixed resolution, the game is drawn smaller than it is shown: at the
                // Saturn's own size, or a few times it. The menu would be drawn that small too and blown up with it. So the
                // picture is first made as large as it is shown, each of its pixels a block, and the menu drawn on that at
                // the window's own pixels. The software picture is drawn at its own size whatever the window: left so.)
                SDL_FRect where{};
                int wide = 0, high = 0;
                if (shaded) {
                    shading.Size(wide, high);
                    where = port.gpu ? port.gpu->Fit(wide, high)
                                     : satrecomp::video::FitPicture(wide, high, static_cast<float>(menuWidth), static_cast<float>(menuHeight), 4.0f / 3.0f,
                                                                    satrecomp::FeatureValue("display_scaling"), shapeNow());
                } else if (port.gpu) {
                    SDL_GetWindowSizeInPixels(window, &wide, &high);
                    where = port.gpu->Fit(wide, high);
                }
                const uint32_t shownWidth = static_cast<uint32_t>(std::lround(where.w)), shownHeight = static_cast<uint32_t>(std::lround(where.h));
                if ((shaded || port.gpu) && shownWidth > menuWidth && shownHeight > menuHeight &&
                    menuBase.size() >= static_cast<size_t>(menuWidth) * menuHeight) {
                    std::vector<uint32_t> large(static_cast<size_t>(shownWidth) * shownHeight);
                    for (uint32_t y = 0; y < shownHeight; y++) {
                        const uint32_t *row = menuBase.data() + static_cast<size_t>(y * menuHeight / shownHeight) * menuWidth;
                        uint32_t *to = large.data() + static_cast<size_t>(y) * shownWidth;
                        for (uint32_t x = 0; x < shownWidth; x++) {
                            to[x] = row[x * menuWidth / shownWidth];
                        }
                    }
                    menuBase = std::move(large);
                    menuWidth = shownWidth;
                    menuHeight = shownHeight;
                }
            }
            port.menu.touchEditable = touch.CanEdit();
            port.menu.Open(true);
            menuDirty = true;
        }
    };
    // Where the menu's picture is in the window, in the window's pixels, as each way of showing it puts it there (for
    // the mouse): the GPU's (the swapchain's size), the software one (the SDL renderer's output, in the window's
    // points when the window has no high pixel density), or through a shader (the OpenGL window's pixels)
    auto menuPlace = [&]() {
        recomp::sdl::MenuPlace place;
        place.width = static_cast<int>(menuWidth);
        place.height = static_cast<int>(menuHeight);
        const int scaling = satrecomp::FeatureValue("display_scaling"), shape = shapeNow();
        SDL_FRect where{};
        int wide = 0, high = 0;
        if (shaded) {
            shading.Size(wide, high);
            where = port.gpu ? port.gpu->Fit(wide, high)
                             : satrecomp::video::FitPicture(wide, high, static_cast<float>(menuWidth), static_cast<float>(menuHeight), 4.0f / 3.0f, scaling, shape);
        } else if (port.gpu) {
            SDL_GetWindowSizeInPixels(window, &wide, &high);
            where = port.gpu->Fit(wide, high);
        } else if (renderer) {
            SDL_GetCurrentRenderOutputSize(renderer, &wide, &high);
            where = satrecomp::video::FitPicture(wide, high, static_cast<float>(texW), static_cast<float>(texH), 4.0f / 3.0f, scaling, shape);
            // (the renderer's output to the window's pixels, should they differ)
            int pixelsWide = 0, pixelsHigh = 0;
            SDL_GetWindowSizeInPixels(window, &pixelsWide, &pixelsHigh);
            if (wide > 0 && high > 0 && pixelsWide > 0 && pixelsHigh > 0) {
                const float sx = static_cast<float>(pixelsWide) / static_cast<float>(wide), sy = static_cast<float>(pixelsHigh) / static_cast<float>(high);
                where = {where.x * sx, where.y * sy, where.w * sx, where.h * sy};
            }
        }
        place.x = where.x;
        place.y = where.y;
        place.w = where.w;
        place.h = where.h;
        return place;
    };
    // For practice: the reset point (F2 sets it, F3 or the right stick's click goes back to it), the game
    // stopped (P, or F4) and gone on a frame at a time (O, or F8), and its speed (- and =, or the menu). A note at
    // the top says what was done, for a while. P and O are the game's when a player has them; O is the free
    // camera's (farther) while a game's free camera is on (Game::lookOn), F8 is the frame step's then.
    bool paused = false, stepFrame = false;
    int speedCredit = 0; // (the game's frames owed: Menu::Rate's frames each tick of the screen's, one run per `ticks`)
    auto pauseKey = [&](SDL_Scancode key) {
        return key == SDL_SCANCODE_F4 || (key == SDL_SCANCODE_P && !KeyBound(SDL_SCANCODE_P));
    };
    auto oSteps = [&]() {
        return !KeyBound(SDL_SCANCODE_O) && !(satrecomp::TheGame().lookOn && satrecomp::TheGame().lookOn());
    };
    auto stepKey = [&](SDL_Scancode key) {
        return key == SDL_SCANCODE_F8 || (key == SDL_SCANCODE_O && oSteps());
    };
    uint64_t noteUntil = 0;
    std::string noteShown;
    auto showNote = [&](const std::string &text) {
        noteShown = text;
        SetHudNote(text);
    };
    auto note = [&](const std::string &text) {
        showNote(text);
        noteUntil = SDL_GetTicksNS() + 1'500'000'000ull;
    };
    // Save state, Load state, the slot before and after: F5, F9, F6 and F7, or the player's keys and buttons (the Controllers
    // page's); the slot's words are the menu's
    recomp::StatePresses statePresses;
    auto stateKey = [&](unsigned press) {
        const int slot = port.menu.Slot();
        std::string error;
        if (press & recomp::kStateSave) {
            const bool saved = port.SaveState(port.StatePath(slot), error);
            port.menu.ForgetSlots(); // (the slot's words asked again)
            if (!saved) {
                fprintf(stderr, "state %d: %s\n", slot, error.c_str());
            }
            note(saved ? "STATE SAVED  SLOT " + std::to_string(slot) : "STATE NOT SAVED");
        } else if (press & recomp::kStateLoad) {
            const bool loaded = port.LoadState(port.StatePath(slot), error);
            if (!loaded) {
                fprintf(stderr, "state %d: %s\n", slot, error.c_str());
            }
            note(loaded ? "STATE LOADED  SLOT " + std::to_string(slot) : "NO STATE IN SLOT " + std::to_string(slot));
        } else if (press & (recomp::kStateSlotPrev | recomp::kStateSlotNext)) {
            port.menu.SetSlot(slot + (press & recomp::kStateSlotNext ? 1 : -1));
            std::string line = port.menu.SlotLine(port.menu.Slot());
            for (char &c : line) { // (the readout's writing has capitals alone)
                c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
            }
            note(line);
        }
    };
    auto resetPoint = [&](bool set) {
        std::string error;
        if (set ? port.SetResetPoint(error) : port.GoToResetPoint(error)) {
            note(set ? "RESET POINT SET" : "RESET");
        } else {
            note(error);
        }
    };
    auto speedNote = [&]() {
        return "SPEED " + port.menu.SpeedName();
    };

    // The controls laid out for the window as it is and the picture's place in it, and given to what shows them
    auto showTouch = [&]() {
        int wide = 0, high = 0;
        SDL_FRect where{};
        if (shaded) {
            shading.Size(wide, high);
        } else if (renderer) {
            SDL_GetCurrentRenderOutputSize(renderer, &wide, &high);
        } else {
            SDL_GetWindowSizeInPixels(window, &wide, &high);
        }
        if (port.gpu) {
            where = port.gpu->Fit(wide, high);
        } else {
            where = satrecomp::video::FitPicture(wide, high, texW ? static_cast<float>(texW) : 320.0f, texH ? static_cast<float>(texH) : 224.0f,
                                                 4.0f / 3.0f, satrecomp::FeatureValue("display_scaling"), shapeNow());
        }
        touch.Layout(wide, high, where);
        if (touch.TakePicture(touchPicture, touchWidth, touchHeight)) {
            touchGiven = false;
            if (touchTexture) {
                SDL_DestroyTexture(touchTexture);
                touchTexture = nullptr;
            }
        }
        if (!touchGiven) {
            touchGiven = true;
            const uint32_t *pixels = touchPicture.empty() ? nullptr : touchPicture.data();
            if (shaded) {
                shadeThread.Wait();
                shading.SetOverlay(pixels, touchWidth, touchHeight);
            } else if (port.gpu) {
                port.gpu->SetWindowLayer(pixels, static_cast<uint32_t>(touchWidth), static_cast<uint32_t>(touchHeight));
            }
        }
        if (renderer && !shaded && !port.gpu && !touchPicture.empty() && !touchTexture) {
            touchTexture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, touchWidth, touchHeight);
            if (touchTexture) {
                SDL_UpdateTexture(touchTexture, nullptr, touchPicture.data(), touchWidth * static_cast<int>(sizeof(uint32_t)));
                SDL_SetTextureBlendMode(touchTexture, SDL_BLENDMODE_BLEND_PREMULTIPLIED);
            }
        }
    };

    // (the time of a frame of the Saturn's as its picture is now: 59.83 a second, 59.94 interlaced, with 352 dots a
    // line; Port::ScreenMode)
    double frameNs = 1e9 / 59.8261;
#ifdef __ANDROID__
    const bool speedLog = true;
#else
    const bool speedLog = getenv("SATRECOMP_SPEED_LOG") != nullptr;
#endif
    uint64_t speedFrom = SDL_GetTicksNS(), speedPass = speedFrom, speedLongest = 0, speedFrame = 0;
    uint64_t nextFrame = SDL_GetTicksNS();
    recomp::FrameTimeGraph frameTime; // (the Frame time graph: recomp-common/frame_time.h)
    uint64_t frameTimeAt = 0;         // (when the last frame counted was done)
    bool running = true;
    // The CRT picture (the menu's command: recomp-common's crt_picture.h): a test grid in place of the game, which
    // doesn't run meanwhile; the player's presses its own
    recomp::sdl::CrtPictureAdjust crtPicture;
    // The menu's Set up buttons (recomp-common's button_panel.h): over the menu, which stays open, every key and
    // gamepad event its until it closes; what it sets goes into the bindings at once and into settings.ini
    recomp::sdl::ButtonSetup buttonSetup;
    auto buttonSetupEvent = [&](const SDL_Event &ev) {
        switch (ev.type) {
        case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP: case SDL_EVENT_TEXT_INPUT:
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN: case SDL_EVENT_GAMEPAD_BUTTON_UP: case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        case SDL_EVENT_MOUSE_MOTION: case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP: case SDL_EVENT_MOUSE_WHEEL:
            break;
        default:
            return false; // (a window's, a gamepad coming or going, quitting: as always)
        }
        const recomp::sdl::MenuPlace place = menuPlace();
        const recomp::sdl::ButtonSetup::Result result = buttonSetup.Event(ev, window, &place);
        menuDirty = true;
        if (result == recomp::sdl::ButtonSetup::Result::Done) {
            const bool gamepad = buttonSetup.Gamepad();
            const auto changed = recomp::sdl::ApplyButtonSetup(g_bindings, BindingTable(), buttonSetup.Player(), gamepad, buttonSetup.Given());
            if (!changed.empty() && !port.opt.settingsPath.empty()) {
                recomp::Ini file(port.opt.settingsPath);
                file.load();
                for (const auto &[player, action] : changed) {
                    file.set(recomp::BindingSection(gamepad, player), BindingTable().actions[action].name,
                             gamepad ? recomp::PadText(g_bindings.pad[player][action]) : recomp::KeyText(g_bindings.key[player][action]));
                }
                file.save();
            }
            port.menu.Note(recomp::i18n::Tr(changed.empty() ? "Your buttons are as they were." : "Your buttons are set."));
        }
        return true;
    };
    std::vector<uint32_t> crtGrid;
    auto crtPress = [&](recomp::sdl::CrtAction action) {
        using Result = recomp::sdl::CrtPictureAdjust::Result;
        const Result result = crtPicture.Press(action, SDL_GetTicksNS());
        if (result == Result::Kept) {
            recomp::sdl::SaveCrtGeometry(crtPicture.Now());
            if (crtPicture.Applied() != crtPicture.Now()) {
                arcade.SetGeometry(crtPicture.Now());
            }
        } else if (result == Result::Cancelled && crtPicture.Applied() != crtPicture.Was()) {
            arcade.SetGeometry(crtPicture.Was());
        }
        if (result != Result::Open) {
            nextFrame = SDL_GetTicksNS();
            arcade.Menu(); // (its time not the game's)
        }
    };
    // (an event of the CRT picture's: true where it took it)
    auto crtEvent = [&](const SDL_Event &ev) {
        using recomp::sdl::CrtAction;
        if (ev.type == SDL_EVENT_KEY_DOWN) {
            switch (ev.key.scancode) {
            case SDL_SCANCODE_LEFT: crtPress(CrtAction::Left); break;
            case SDL_SCANCODE_RIGHT: crtPress(CrtAction::Right); break;
            case SDL_SCANCODE_UP: crtPress(CrtAction::Up); break;
            case SDL_SCANCODE_DOWN: crtPress(CrtAction::Down); break;
            case SDL_SCANCODE_Q: crtPress(CrtAction::Narrower); break;
            case SDL_SCANCODE_E: crtPress(CrtAction::Wider); break;
            case SDL_SCANCODE_DELETE: case SDL_SCANCODE_BACKSPACE: crtPress(CrtAction::Reset); break;
            case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: if (!ev.key.repeat) crtPress(CrtAction::Keep); break;
            case SDL_SCANCODE_ESCAPE: if (!ev.key.repeat) crtPress(CrtAction::Cancel); break;
            default: break;
            }
            return true;
        }
        if (ev.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
            switch (ev.gbutton.button) {
            case SDL_GAMEPAD_BUTTON_DPAD_LEFT: crtPress(CrtAction::Left); break;
            case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: crtPress(CrtAction::Right); break;
            case SDL_GAMEPAD_BUTTON_DPAD_UP: crtPress(CrtAction::Up); break;
            case SDL_GAMEPAD_BUTTON_DPAD_DOWN: crtPress(CrtAction::Down); break;
            case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: crtPress(CrtAction::Narrower); break;
            case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: crtPress(CrtAction::Wider); break;
            case SDL_GAMEPAD_BUTTON_WEST: crtPress(CrtAction::Reset); break;
            case SDL_GAMEPAD_BUTTON_SOUTH: crtPress(CrtAction::Keep); break;
            case SDL_GAMEPAD_BUTTON_EAST: case SDL_GAMEPAD_BUTTON_BACK: crtPress(CrtAction::Cancel); break;
            default: break;
            }
            return true;
        }
        return ev.type == SDL_EVENT_KEY_UP || ev.type == SDL_EVENT_GAMEPAD_BUTTON_UP || ev.type == SDL_EVENT_GAMEPAD_AXIS_MOTION ||
               ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN || ev.type == SDL_EVENT_MOUSE_BUTTON_UP || ev.type == SDL_EVENT_TEXT_INPUT;
    };
    // Online play (online.h): the other player looked for first, with the window up (the waiting screen below)
    if (port.online) {
        port.online->game.hashFile = port.hashFile; // (--hash-log: each frame's hash once both players' controls are known)
    }
    if (port.online && !port.online->Start()) {
        fprintf(stderr, "online: %s\n", port.online->why.c_str());
        if (!testHidden) {
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, port.online->gameName.c_str(), port.online->why.c_str(), window);
        }
        port.quit = true;
    }
    std::vector<uint32_t> waitPicture;
    uint64_t pass = 0, loggedFrame = ~0ull;
    const uint64_t startedAt = SDL_GetTicksNS();
    std::string logged;
    while (running && !port.quit && (port.opt.frames == 0 || port.frame < port.opt.frames)) {
        SDL_Event ev;
        pass++;
        idleMouse.Frame(port.menu.IsOpen() || crtPicture.IsOpen() || buttonSetup.IsOpen());
        // The Display page as it is now (the menu may change it): the shader, for which the window is made again when it
        // goes from none to one or back (an OpenGL window, or the GPU's); the picture's fit, below
        if (const int shader = satrecomp::FeatureValue("display_shader"); shader != shownShader) {
            shownShader = shader;
            const std::string wanted = port.ShaderPreset();
            if (wanted != preset) {
                std::string error;
                if (shaded && !wanted.empty()) {
                    shadeThread.Wait();
                    if (shading.Load(wanted, error)) {
                        preset = wanted;
                    } else {
                        fprintf(stderr, "shader: %s\n", error.c_str());
                    }
                } else {
                    int wide = 0, high = 0;
                    SDL_GetWindowSize(window, &wide, &high);
                    const SDL_WindowFlags full = g_borderless.IsFullScreen(window) ? SDL_WINDOW_FULLSCREEN : 0;
                    if (texture) {
                        SDL_DestroyTexture(texture);
                        texture = nullptr;
                    }
                    if (touchTexture) {
                        SDL_DestroyTexture(touchTexture);
                        touchTexture = nullptr;
                    }
                    touchGiven = false;
                    closeWindow();
                    preset = wanted;
                    if (!openWindow(wide, high, full)) {
                        break;
                    }
                    shownSerial = 0;
                    menuDirty = true;
                }
            }
        }
        // The Saturn's picture as it is now: the frames' pace, and the CRT's mode made again where the game changed its
        // dot clock (ArcadeScreen::SetBoard); on the CRT's mode, the picture fills it (kShapeCrt), the frames are synced
        // to the screen (ArcadeScreen::Paced: VSync on, Shown below) and the menu is compact
        {
            int columns = 320;
            double rate = 0;
            port.ScreenMode(columns, rate, false);
            if (rate > 30.0 && rate < 90.0) {
                frameNs = 1e9 / rate;
            }
        }
        if (CrtOutput() && window) {
            // (and in the log, as it changes)
            static uint32_t loggedWidth = 0, loggedHeight = 0;
            static double loggedRate = 0;
            const uint32_t width = port.videoRenderer ? port.videoRenderer->PictureWidth() : 0, height = port.videoRenderer ? port.videoRenderer->PictureHeight() : 0;
            if (width != loggedWidth || height != loggedHeight || frameNs != loggedRate) {
                loggedWidth = width;
                loggedHeight = height;
                loggedRate = frameNs;
                fprintf(stderr, "crt: the Saturn's picture is %ux%u at %.3f frames a second (frame %llu); the CRT's mode at %.3f Hz\n", width, height,
                        1e9 / frameNs, static_cast<unsigned long long>(port.frame), CrtBoard(port).rate);
            }
            // (a change of the rate kept half a second before the mode is made again: as the game changes its dot clock
            // the display's registers can take another frame to follow, which gives a frame of a rate no mode is for)
            const recomp::sdl::ArcadeBoard now = CrtBoard(port);
            static recomp::sdl::ArcadeBoard pending = now;
            static int pendingFrames = 0;
            if (now.rate != pending.rate) {
                pending = now;
                pendingFrames = 0;
            } else if (pendingFrames < kCrtSettle) {
                pendingFrames++;
            }
            if (now.rate == arcade.Board().rate) {
                arcade.SetBoard(window, now); // (the columns)
            } else if (pendingFrames >= kCrtSettle && port.frame >= kCrtBoot) {
                const bool made = arcade.SetBoard(window, now);
                fprintf(stderr, "crt: the CRT's mode for %.3f Hz from frame %llu%s\n", now.rate, static_cast<unsigned long long>(port.frame),
                        made ? ": made again" : " (not on the CRT's mode: none made)");
            }
        }
        onCrt = arcade.OnArcade(window) || testCrtLook;
        const bool syncScreen = arcade.Paced(window, ArcadeChosen(), false);
        setVsync(syncScreen);
        if (port.gpu) {
            port.gpu->SetFit(satrecomp::FeatureValue("display_scaling"), shapeNow()); // (the Display page's, as the menu may change it)
        }
        if (onCrt != port.menu.Compact()) {
            port.menu.SetCompact(onCrt);
            menuDirty = true;
        }
        for (const TestStep &step : testSteps) {
            if (step.pass != pass) {
                continue;
            }
            static const struct {
                const char *name;
                SDL_Scancode code;
            } kKeys[] = {{"P", SDL_SCANCODE_P}, {"O", SDL_SCANCODE_O}, {"ESC", SDL_SCANCODE_ESCAPE}, {"MINUS", SDL_SCANCODE_MINUS}, {"EQUALS", SDL_SCANCODE_EQUALS}, {"F1", SDL_SCANCODE_F1}, {"F2", SDL_SCANCODE_F2},
                         {"F3", SDL_SCANCODE_F3},  {"F4", SDL_SCANCODE_F4},       {"F5", SDL_SCANCODE_F5},         {"F6", SDL_SCANCODE_F6}, {"F7", SDL_SCANCODE_F7},
                         {"F8", SDL_SCANCODE_F8},  {"F9", SDL_SCANCODE_F9},       {"F10", SDL_SCANCODE_F10},       {"F11", SDL_SCANCODE_F11}, {"F12", SDL_SCANCODE_F12},
                         {"UP", SDL_SCANCODE_UP},  {"DOWN", SDL_SCANCODE_DOWN},   {"LEFT", SDL_SCANCODE_LEFT},     {"RIGHT", SDL_SCANCODE_RIGHT},
                         {"RETURN", SDL_SCANCODE_RETURN}, {"BACKSPACE", SDL_SCANCODE_BACKSPACE}, {"Q", SDL_SCANCODE_Q}, {"E", SDL_SCANCODE_E}};
            if (step.what == "QUIT") {
                running = false;
            } else if (step.what.rfind("MOUSE=", 0) == 0 || step.what.rfind("CLICK=", 0) == 0 || step.what.rfind("RIGHT=", 0) == 0) {
                // (the mouse moved to X Y in the window's points, MOUSE=XxY; and its left or right button pressed there)
                float x = 0, y = 0;
                sscanf(step.what.c_str() + 6, "%fx%f", &x, &y);
                SDL_Event mouse{};
                mouse.type = SDL_EVENT_MOUSE_MOTION;
                mouse.motion.x = x;
                mouse.motion.y = y;
                SDL_PushEvent(&mouse);
                if (step.what[0] != 'M') {
                    mouse = {};
                    mouse.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
                    mouse.button.button = step.what[0] == 'C' ? SDL_BUTTON_LEFT : SDL_BUTTON_RIGHT;
                    mouse.button.down = true;
                    mouse.button.x = x;
                    mouse.button.y = y;
                    SDL_PushEvent(&mouse);
                }
            } else if (step.what.rfind("DOWN=", 0) == 0 || step.what.rfind("DRAG=", 0) == 0 || step.what.rfind("UP=", 0) == 0) {
                // (with SATRECOMP_TOUCH_MOUSE: a finger down, moved or up at X Y in the window's points)
                const size_t at = step.what.find('=') + 1;
                float x = 0, y = 0;
                sscanf(step.what.c_str() + at, "%fx%f", &x, &y);
                SDL_Event mouse{};
                if (step.what[0] == 'D' && step.what[1] == 'R') {
                    mouse.type = SDL_EVENT_MOUSE_MOTION;
                    mouse.motion.state = SDL_BUTTON_LMASK;
                    mouse.motion.x = x;
                    mouse.motion.y = y;
                } else {
                    mouse.type = step.what[0] == 'D' ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
                    mouse.button.button = SDL_BUTTON_LEFT;
                    mouse.button.down = step.what[0] == 'D';
                    mouse.button.x = x;
                    mouse.button.y = y;
                }
                SDL_PushEvent(&mouse);
            } else if (step.what == "EDITTOUCH") {
                port.editTouch = true; // (as the menu's Edit touch layout)
            } else if (step.what.rfind("TOUCHSHOT=", 0) == 0) {
                // (the touch controls' picture alone, over grey, as it was last given)
                if (!touchPicture.empty()) {
                    std::vector<uint32_t> over(touchPicture.size());
                    for (size_t i = 0; i < over.size(); i++) {
                        const uint32_t t = touchPicture[i], keep = 255 - (t >> 24);
                        uint32_t out = 0xFF000000u;
                        for (int shift = 0; shift < 24; shift += 8) {
                            out |= std::min<uint32_t>(((t >> shift) & 0xFF) + 90 * keep / 255, 255) << shift;
                        }
                        over[i] = out;
                    }
                    WritePng(step.what.substr(10).c_str(), over.data(), static_cast<uint32_t>(touchWidth), static_cast<uint32_t>(touchHeight));
                }
            } else if (step.what.rfind("FEATURE=", 0) == 0) {
                const size_t equals = step.what.find('=', 8);
                if (equals != std::string::npos) {
                    satrecomp::SetFeatureValue(step.what.substr(8, equals - 8).c_str(), atoi(step.what.c_str() + equals + 1));
                }
            } else if (step.what.rfind("SHOT=", 0) == 0) {
                // (shaded: what the preset drew, as the window shows it)
                std::vector<uint32_t> drawn;
                int drawnWidth = 0, drawnHeight = 0;
                if (port.menu.IsOpen() && !menuPicture.empty()) {
                    // (the menu open: the menu's picture, as it was last drawn)
                    WritePng(step.what.substr(5).c_str(), menuPicture.data(), menuWidth, menuHeight);
                } else if (shaded && (shadeThread.Wait(), shading.ReadBack(drawn, drawnWidth, drawnHeight))) {
                    WritePng(step.what.substr(5).c_str(), drawn.data(), static_cast<uint32_t>(drawnWidth), static_cast<uint32_t>(drawnHeight));
                } else {
                    port.SaveShot(step.what.substr(5));
                }
            }
            if (step.what.rfind("MENUKEYS=", 0) == 0) {
                // (the menu's own buttons pressed in turn, as the keys and a gamepad give them: u d l r up, down, left,
                // right; a confirm; b back; q e the tab before and after)
                for (const char key : step.what.substr(9)) {
                    const unsigned bit = key == 'u' ? recomp::kMenuUp : key == 'd' ? recomp::kMenuDown : key == 'l' ? recomp::kMenuLeft
                                       : key == 'r' ? recomp::kMenuRight : key == 'a' ? recomp::kMenuConfirm : key == 'b' ? recomp::kMenuBack
                                       : key == 'q' ? recomp::kMenuTabPrev : key == 'e' ? recomp::kMenuTabNext : 0u;
                    if (bit && port.menu.IsOpen()) {
                        port.MenuAct(port.menu.Press(bit));
                        menuDirty = true;
                    }
                }
            } else if (step.what.rfind("MENUSHOT=", 0) == 0) {
                // (the picture as shown, the readout and an online match's menu over it)
                port.SaveShot(step.what.substr(9));
            }
            for (const auto &key : kKeys) {
                if (step.what == key.name) {
                    SDL_Event press{};
                    press.type = SDL_EVENT_KEY_DOWN;
                    press.key.scancode = key.code;
                    SDL_PushEvent(&press);
                }
            }
        }
        if (testLog) {
            const std::string now = std::string(port.menu.IsOpen() ? "menu" : paused ? "stopped" : "running") + " speed " + port.menu.SpeedName() + " slot " +
                                    std::to_string(port.menu.Slot()) + " note \"" + noteShown + "\"";
            if (now != logged || (port.frame % 60 == 0 && port.frame != loggedFrame)) {
                logged = now;
                loggedFrame = port.frame;
                fprintf(stderr, "window: pass %llu frame %llu at %.0f ms: %s\n", static_cast<unsigned long long>(pass), static_cast<unsigned long long>(port.frame),
                        static_cast<double>(SDL_GetTicksNS() - startedAt) / 1e6, now.c_str());
            }
        }
        while (SDL_PollEvent(&ev)) {
            idleMouse.Event(ev);
            if (crtPicture.IsOpen() && crtEvent(ev)) {
                continue;
            }
            if (buttonSetup.IsOpen() && buttonSetupEvent(ev)) {
                continue;
            }
            if (touch.Event(ev) || ((!port.menu.IsOpen() || touch.Editing()) && touch.MouseEvent(ev, window))) {
                continue; // (a finger's: the touch controls')
            }
            // Hotkeys (recomp-common/hotkey.h): while the menu asks for one (H or Y on an option's row), the key or button
            // pressed is the answer, any but those that play the game; in the game, a hotkey steps its option and says
            // what it is now
            if (port.menu.HotkeyListen(ev, [&](recomp::Hotkey hotkey) -> std::string {
                    if (hotkey.key != SDL_SCANCODE_UNKNOWN && KeyBound(hotkey.key)) {
                        return "That key plays the game.";
                    }
                    if (hotkey.button != SDL_GAMEPAD_BUTTON_INVALID && ButtonBound(hotkey.button)) {
                        return "That button plays the game.";
                    }
                    return "";
                })) {
                menuDirty = true;
                continue;
            }
            if (!port.menu.IsOpen()) {
                if (std::string said = port.menu.HotkeyPress(ev); !said.empty()) {
                    for (char &c : said) { // (in capitals, as the rest said at the bottom)
                        c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
                    }
                    note(said);
                    continue;
                }
            }
            // The menu's colour wheel: the keys typed on it, and a theme's file dropped on the menu (menu_sdl.h's MouseEvent)
            if (port.menu.IsOpen() && !port.menu.MatchOpen() && (ev.type == SDL_EVENT_KEY_DOWN || ev.type == SDL_EVENT_DROP_FILE)) {
                recomp::Menu::Chosen chosen;
                if (recomp::sdl::MouseEvent(ev, window, menuPlace(), port.menu.Shared(), chosen)) {
                    menuDirty = true;
                    continue;
                }
            }
            switch (ev.type) {
            case SDL_EVENT_QUIT:
                port.KeepPicture(); // (the launcher's tile of the game: its last picture)
                running = false;
                break;
            case SDL_EVENT_MOUSE_MOTION:
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
            case SDL_EVENT_MOUSE_WHEEL:
                if (port.menu.IsOpen() && !port.menu.MatchOpen()) { // (the match's menu: the keys and the gamepad)
                    recomp::Menu::Chosen chosen;
                    if (recomp::sdl::MouseEvent(ev, window, menuPlace(), port.menu.Shared(), chosen)) {
                        port.MenuAct(port.menu.ActionOf(chosen));
                        menuDirty = true;
                        if (!port.menu.IsOpen()) {
                            heldAtClose = previousPad;
                        }
                    }
                }
                break;
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: touchGiven = false; break; // (the controls laid out again)
            case SDL_EVENT_KEY_DOWN:
                // (Esc, F1, Tab, a phone's Back: recomp::sdl::MenuKey)
                if (recomp::sdl::MenuKey(ev.key.scancode, !KeyBound(SDL_SCANCODE_TAB)) && !ev.key.repeat) {
                    if (touch.Editing()) {
                        touch.EditDone(); // (Esc or a phone's Back: Done, as it keeps the layout)
                    } else {
                        toggleMenu();
                    }
                } else if (ev.key.scancode == SDL_SCANCODE_F5 || ev.key.scancode == SDL_SCANCODE_F9) {
                    // F5 keeps the game in the slot, F9 goes back to it; F6 / F7: the slot before, the next
                    if (!port.menu.IsOpen() && !port.online) {
                        stateKey(ev.key.scancode == SDL_SCANCODE_F5 ? recomp::kStateSave : recomp::kStateLoad);
                    }
                } else if (ev.key.scancode == SDL_SCANCODE_F2 || ev.key.scancode == SDL_SCANCODE_F3) {
                    if (!port.menu.IsOpen() && !port.online) {
                        resetPoint(ev.key.scancode == SDL_SCANCODE_F2);
                    }
                } else if (pauseKey(ev.key.scancode)) {
                    if (!ev.key.repeat && !port.menu.IsOpen() && !port.online) { // (a match is never stopped)
                        paused = !paused;
                    }
                } else if (stepKey(ev.key.scancode)) {
                    if (!port.menu.IsOpen() && !port.online) {
                        paused = true;
                        stepFrame = true;
                    }
                } else if ((ev.key.scancode == SDL_SCANCODE_MINUS || ev.key.scancode == SDL_SCANCODE_EQUALS) && !port.online) {
                    port.menu.Faster(ev.key.scancode == SDL_SCANCODE_MINUS ? -1 : 1);
                    note(speedNote());
                    menuDirty = true;
                } else if (ev.key.scancode == SDL_SCANCODE_F12 && !ev.key.repeat) {
                    if (!port.menu.IsOpen()) {
                        note(port.Screenshot());
                    }
                } else if (ev.key.scancode == SDL_SCANCODE_F6 || ev.key.scancode == SDL_SCANCODE_F7) {
                    if (port.menu.IsOpen()) {
                        port.menu.SetSlot(port.menu.Slot() + (ev.key.scancode == SDL_SCANCODE_F7 ? 1 : -1));
                        menuDirty = true;
                    } else if (!port.online) {
                        stateKey(ev.key.scancode == SDL_SCANCODE_F7 ? recomp::kStateSlotNext : recomp::kStateSlotPrev);
                    }
                } else if (ev.key.scancode == SDL_SCANCODE_F11 ||
                           (ev.key.scancode == SDL_SCANCODE_RETURN && (ev.key.mod & SDL_KMOD_ALT))) {
                    goFullScreen(!g_borderless.IsFullScreen(window));
                }
                break;
            case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
                if (ButtonBound(ev.gbutton.button)) {
                    // (a button given to the game does only that)
                } else if (recomp::sdl::MenuButton(static_cast<SDL_GamepadButton>(ev.gbutton.button))) {
                    toggleMenu();
                } else if (ev.gbutton.button == SDL_GAMEPAD_BUTTON_RIGHT_STICK && !port.menu.IsOpen() && !port.online) {
                    resetPoint(port.resetPoint.empty()); // (the first click sets it)
                }
                break;
            case SDL_EVENT_JOYSTICK_ADDED:
            case SDL_EVENT_GAMEPAD_ADDED: {
                // (a joystick SDL has no mapping for is given a generic one: a gamepad from now on, and maybe told of twice)
                const SDL_JoystickID id = ev.type == SDL_EVENT_GAMEPAD_ADDED ? ev.gdevice.which : ev.jdevice.which;
                if ((ev.type == SDL_EVENT_JOYSTICK_ADDED && !recomp::MapUnknownJoystick(id) && !SDL_IsGamepad(id)) || SDL_GetGamepadFromID(id)) {
                    break;
                }
                if (SDL_Gamepad *gp = SDL_OpenGamepad(id)) {
                    gamepads.push_back(gp);
                    padsDirty = true;
                }
                break;
            }
            case SDL_EVENT_GAMEPAD_REMOVED:
                for (auto it = gamepads.begin(); it != gamepads.end(); ++it) {
                    if (SDL_GetGamepadID(*it) == ev.gdevice.which) {
                        SDL_CloseGamepad(*it);
                        gamepads.erase(it);
                        padsDirty = true;
                        break;
                    }
                }
                break;
            default: break;
            }
        }

        if (port.opt.moviePlay.empty()) {
            // Keyboard and player 1's gamepad are player 1; player 2's gamepad is player 2 (who has keys only if
            // some were chosen). Which gamepad is whose: playerPads (the launcher's Controllers page, or the order
            // they were connected); one that plays nobody (Not used, or a third) plays nothing.
            uint16_t pads[kPlayers] = {0, 0};
            const bool *keys = SDL_GetKeyboardState(nullptr);
            if (!(SDL_GetModState() & SDL_KMOD_ALT)) {
                pads[0] |= ReadKeyboard(keys, 0);
                pads[1] |= ReadKeyboard(keys, 1);
            }
            if (padsDirty) {
                recomp::AssignPads(padChoices, gamepads.data(), static_cast<int>(gamepads.size()), kPlayers, playerPads);
                padsDirty = false;
            }
            for (int i = 0; i < kPlayers; i++) {
                if (playerPads[i]) {
                    pads[i] |= ReadGamepad(playerPads[i], i);
                }
            }
            // (and the touch screen's, player 1's; its Menu button opens and closes the menu)
            touch.SetMode(satrecomp::FeatureValue("touch_controls"));
            pads[0] |= touch.Read(port.menu.IsOpen());
            if (touch.TakeMenuPress()) {
                toggleMenu();
            }
            if (touch.TakeEscPress() && !port.menu.IsOpen()) {
                toggleMenu(); // (shut: Esc opens it; open: it is the menu's back, touch.Menu)
            }
            uint16_t pressed = pads[0] & ~previousPad;
            previousPad = pads[0];
            // Quit to launcher, a key or button of the Controllers page's (nothing until chosen): quits as the
            // menu's Quit game does
            if (!buttonSetup.IsOpen() && quitPress.Step(recomp::QuitHeld(g_bindings, BindingTable(), keys, SDL_SCANCODE_COUNT, playerPads))) {
                port.KeepPicture(); // (the launcher's tile of the game: its last picture)
                port.quit = true;
            }
            // Save state, Load state, the slot before and after, the player's keys or buttons (nothing until chosen):
            // not with the menu open (it has its own rows)
            if (const unsigned statePress = statePresses.Step(g_bindings, BindingTable(), keys, SDL_SCANCODE_COUNT, playerPads);
                statePress && !port.menu.IsOpen() && !port.online) {
                stateKey(statePress);
            }
            // Start and Back (Select) held together, on a player's gamepad, whatever they do in the game: the menu.
            // The second of the two to go down is not also a press in the menu (Start chooses a row there), and
            // neither reaches the game until let go.
            if (!buttonSetup.IsOpen() && chord.Step(playerPads, kPlayers)) {
                toggleMenu();
                pressed = 0;
                heldAtClose = previousPad;
            }
            // The menu's buttons are the same whatever the game's are set to: the arrows, the d-pad and the
            // left stick (and the game's own directions); Space, Enter and A choose; Backspace and B go back.
            // Held, the arrows go on (MenuRepeat), counted from when the menu opened.
            unsigned menuHeld = recomp::sdl::MenuHeld(keys, gamepads.data(), static_cast<int>(gamepads.size()));
            menuHeld |= (previousPad & kPadUp) ? recomp::kMenuUp : 0;
            menuHeld |= (previousPad & kPadDown) ? recomp::kMenuDown : 0;
            menuHeld |= (previousPad & kPadLeft) ? recomp::kMenuLeft : 0;
            menuHeld |= (previousPad & kPadRight) ? recomp::kMenuRight : 0;
            menuHeld |= touch.Menu(); // (the touch screen's)
            unsigned menuPressed = 0;
            if (port.menu.IsOpen() && !buttonSetup.IsOpen()) {
                menuPressed = menuRepeat.Step(menuHeld);
            } else {
                // (what is held as it opens is not a press)
                menuRepeat.m_held = menuHeld;
                menuRepeat.m_frames = 0;
            }
            if (chord.held) {
                menuPressed = 0;
            }
            if (port.menu.IsOpen()) {
                if (!buttonSetup.IsOpen()) {
                    if (menuPressed) {
                        port.MenuAct(port.menu.Press(menuPressed));
                        menuDirty = true;
                    } else if (pressed) {
                        port.menu.Note(""); // (a press of something else still takes the note away)
                        menuDirty = true;
                    }
                }
                if (!port.menu.IsOpen()) {
                    heldAtClose = pads[0];
                }
                pads[0] = pads[1] = 0;
            }
            // (the look controls, for a game's free camera: runtime/game.h, Look)
            satrecomp::LookInput look;
            if (!port.menu.IsOpen()) {
                auto key = [&](SDL_Scancode code) {
                    return keys[code] && !KeyBound(code) ? 1.0f : 0.0f;
                };
                look.x = key(SDL_SCANCODE_L) - key(SDL_SCANCODE_J);
                look.y = key(SDL_SCANCODE_K) - key(SDL_SCANCODE_I);
                look.zoom = key(SDL_SCANCODE_U) - key(SDL_SCANCODE_O);
                for (SDL_Gamepad *gamepad : gamepads) {
                    auto axis = [&](SDL_GamepadAxis which) {
                        const float at = SDL_GetGamepadAxis(gamepad, which) / 32767.0f;
                        return std::fabs(at) < 0.2f ? 0.0f : at;
                    };
                    look.x = std::clamp(look.x + axis(SDL_GAMEPAD_AXIS_RIGHTX), -1.0f, 1.0f);
                    look.y = std::clamp(look.y + axis(SDL_GAMEPAD_AXIS_RIGHTY), -1.0f, 1.0f);
                }
            }
            satrecomp::Look() = look;
            heldAtClose &= pads[0];
            port.pad[0] = pads[0] & ~heldAtClose;
            port.pad[1] = pads[1];
        }

        if (audio.stream && silent != port.menu.muted) {
            silent = port.menu.muted;
            SDL_SetAudioStreamGain(audio.stream, silent ? 0.0f : 1.0f);
        }
        if (port.editTouch) {
            port.editTouch = false;
            touch.EditStart(); // (the game stands still while the layout is edited)
        }
        // The CRT picture asked for in the menu: the menu closed, the grid in place of the game (which doesn't run), the
        // mode's whole height
        if (port.crtPictureAsked) {
            port.crtPictureAsked = false;
            if (port.menu.IsOpen()) {
                port.menu.Close();
            }
            crtPicture.Start(arcade.Geometry());
        }
        // Set up buttons asked for in the menu: over it, the menu open beneath (the game stands still)
        if (port.buttonSetupAsked) {
            port.buttonSetupAsked = false;
            if (!port.online) {
                if (!port.menu.IsOpen()) {
                    toggleMenu();
                }
                if (padsDirty) {
                    recomp::AssignPads(padChoices, gamepads.data(), static_cast<int>(gamepads.size()), kPlayers, playerPads);
                    padsDirty = false;
                }
                auto playerOf = [&](SDL_JoystickID id) {
                    for (int p = 0; p < kPlayers; p++) {
                        if (playerPads[p] && SDL_GetGamepadID(playerPads[p]) == id) {
                            return p;
                        }
                    }
                    return -1;
                };
                buttonSetup.Start(
                    ButtonSetupSteps(), kPlayers, playerOf,
                    [&](int player, bool gamepad, int action) {
                        return gamepad
                                   ? recomp::sdl::PanelInput{g_bindings.pad[player][action].button, g_bindings.pad[player][action].axis, SDL_SCANCODE_UNKNOWN}
                                   : recomp::sdl::PanelInput{-1, -1, g_bindings.key[player][action]};
                    },
                    recomp::sdl::PanelLayout{4, 2});
            }
        }
        if (buttonSetup.IsOpen() && (!port.menu.IsOpen() || port.online)) {
            buttonSetup = recomp::sdl::ButtonSetup();
        }
        // (a picture of the CPU's in place of the game's, whichever way the picture is shown: the menu's, the grid)
        auto showInstead = [&](const uint32_t *pixels, uint32_t width, uint32_t height) {
            if (port.gpu && !shaded) {
                port.gpu->SetOverlay(pixels, width, height);
            } else if (renderer && !shaded) {
                if (!texture || texW != width || texH != height) {
                    if (texture) {
                        SDL_DestroyTexture(texture);
                    }
                    texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_XBGR8888, SDL_TEXTUREACCESS_STREAMING, static_cast<int>(width), static_cast<int>(height));
                    texW = width;
                    texH = height;
                }
                if (texture) {
                    SDL_UpdateTexture(texture, nullptr, pixels, static_cast<int>(width * sizeof(uint32_t)));
                }
            }
        };
        // Online play: while the other player is looked for, a black picture with what is being waited for (Esc stops)
        if (port.online && port.online->state != 1) {
            Online &match = *port.online;
            if (port.menu.IsOpen()) {
                port.menu.Close();
                match.state = -2; // (Esc: no match, and nothing to say)
            }
            match.Wait();
            if (match.state < 0) {
                if (match.state == -1) {
                    fprintf(stderr, "online: %s\n", match.why.c_str());
                    if (!testHidden) {
                        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, match.gameName.c_str(), match.why.c_str(), window);
                    }
                }
                port.quit = true;
                continue;
            }
            if (match.state == 0) {
                const std::vector<std::string> text = match.WaitingText();
                std::vector<satrecomp::HudLine> lines;
                for (size_t i = 0; i < text.size(); i++) {
                    lines.push_back({0.5f, 0.40f + 0.07f * static_cast<float>(i), 0, text[i]});
                }
                SetHudPortLines(lines);
                waitPicture.assign(640 * 480, 0xFF000000u);
                DrawHud(waitPicture.data(), 640, 480);
                SetHudPortLines({});
                showInstead(waitPicture.data(), 640, 480);
                if (shaded) {
                    showShaded(waitPicture.data(), 640, 480, false);
                } else if (port.gpu) {
                    port.gpu->Present(window);
                } else {
                    showSoftware();
                }
                shownSerial = 0;
                SDL_Delay(16);
                nextFrame = SDL_GetTicksNS();
                arcade.Menu();
                continue;
            }
            if (port.gpu) {
                port.gpu->ClearOverlay(); // (the match is on: the game's picture from its first frame)
            }
            fprintf(stderr, "online: the match is on: %s against %s\n", match.net->Name(match.net->Local()).c_str(),
                    match.net->Name(1 - match.net->Local()).c_str());
        }
        if (crtPicture.IsOpen()) {
            recomp::sdl::CrtGeometry due;
            if (crtPicture.Due(SDL_GetTicksNS(), due)) {
                arcade.SetGeometry(due);
            }
            int columns = 320;
            double rate = 0;
            port.ScreenMode(columns, rate, true);
            crtGrid.assign(static_cast<size_t>(columns) * kCrtLines, 0);
            crtPicture.Draw(crtGrid.data(), columns, kCrtLines);
            showInstead(crtGrid.data(), static_cast<uint32_t>(columns), kCrtLines);
            if (shaded) {
                showShaded(crtGrid.data(), static_cast<uint32_t>(columns), kCrtLines, false);
            } else if (port.gpu) {
                port.gpu->Present(window);
            } else {
                showSoftware();
            }
            shownSerial = 0; // (the game's picture put back after it)
            menuDirty = true;
            SDL_Delay(8);
            nextFrame = SDL_GetTicksNS();
            arcade.Menu();
            continue;
        }
        // Online, the match's menu is drawn over the game, which goes on: on the readout (hud.h), as its last panel. The
        // menu is drawn over black and over white, the two telling each pixel's alpha, again when it changes
        if (port.menu.MatchOpen() != matchPanel) {
            matchPanel = port.menu.MatchOpen();
            if (matchPanel) {
                SetHudPanel([&](uint32_t *pixels, int width, int height) {
                    const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height);
                    if (width != matchWidth || height != matchHeight || matchDrawn != matchSerial) {
                        matchWidth = width;
                        matchHeight = height;
                        matchDrawn = matchSerial;
                        matchOver.assign(count, 0xFF000000u);
                        std::vector<uint32_t> white(count, 0xFFFFFFFFu);
                        port.menu.Draw(matchOver.data(), width, height);
                        port.menu.Draw(white.data(), width, height);
                        for (size_t i = 0; i < count; i++) {
                            const uint32_t black = matchOver[i], through = ((white[i] >> 8) & 0xFF) - std::min((white[i] >> 8) & 0xFF, (black >> 8) & 0xFF);
                            const uint32_t alpha = 255 - std::min(255u, through);
                            uint32_t straight = 0;
                            for (int shift = 0; shift < 24; shift += 8) {
                                const uint32_t c = (black >> shift) & 0xFF; // (over black: the colour times its alpha)
                                straight |= (alpha ? std::min(255u, c * 255 / alpha) : 0) << shift;
                            }
                            matchOver[i] = (alpha << 24) | straight;
                        }
                    }
                    for (size_t i = 0; i < count; i++) {
                        // (over what is there, as the readout's own pixels go: hud.cpp, Layer::Put)
                        const uint32_t over = matchOver[i], a = over >> 24;
                        if (!a) {
                            continue;
                        }
                        const uint32_t under = pixels[i], underAlpha = under >> 24, alpha = a + underAlpha * (255 - a) / 255;
                        uint32_t out = alpha << 24;
                        for (int shift = 0; shift < 24; shift += 8) {
                            const uint32_t o = (over >> shift) & 0xFF, u = (under >> shift) & 0xFF;
                            out |= ((o * a + u * underAlpha * (255 - a) / 255) / alpha) << shift;
                        }
                        pixels[i] = out;
                    }
                });
            } else {
                SetHudPanel({});
            }
        }
        if (matchPanel && menuDirty) {
            menuDirty = false;
            matchSerial++;
            HudPanelChanged();
        }
        if (port.menu.IsOpen() && !port.menu.MatchOpen()) {
            // The game's picture as it was, with the menu (or Set up buttons) over it
            if (buttonSetup.IsOpen()) {
                // (drawn each frame: what is held lights up)
                menuPicture = menuBase;
                buttonSetup.Draw(menuPicture.data(), static_cast<int>(menuWidth), static_cast<int>(menuHeight), SDL_GetTicks(), port.menu.Compact());
                showInstead(menuPicture.data(), menuWidth, menuHeight);
                menuDirty = true; // (the menu again once it closes)
            } else if (menuDirty) {
                menuDirty = false;
                menuPicture = menuBase;
                port.menu.Draw(menuPicture.data(), static_cast<int>(menuWidth), static_cast<int>(menuHeight));
                showInstead(menuPicture.data(), menuWidth, menuHeight);
            }
            showTouch();
            if (shaded) {
                showShaded(menuPicture.data(), menuWidth, menuHeight, false);
            } else if (port.gpu) {
                port.gpu->Present(window);
            } else {
                showSoftware();
            }
            SDL_Delay(16); // (about the screen's rate: MenuRepeat counts these)
            nextFrame = SDL_GetTicksNS();
            arcade.Menu(); // (the menu's time is not the game's: the rates measured, and the frame delay's last frame, start again)
            continue;
        }
        if (port.gpu) {
            port.gpu->ClearOverlay();
        }
        shownSerial = port.gpu ? shownSerial : 0; // (the software picture is put back after a menu)

        if (noteUntil && SDL_GetTicksNS() > noteUntil) {
            noteUntil = 0;
        }
        if (!noteUntil) { // (nothing just done to tell of: how things stand)
            const std::string step = oSteps() ? "O" : "F8", go = KeyBound(SDL_SCANCODE_P) ? "F4" : "P";
            showNote(paused ? "PAUSED  " + step + ": A FRAME ON  " + go + ": GO ON" : !port.menu.FullSpeed() ? speedNote() : "");
        }
        // (how many of the game's frames this tick of the screen's: one, stopped none or the one stepped, slowed
        // one every so many ticks, faster several)
        int runs = 0;
        if (touch.Editing()) {
            runs = 0;
            speedCredit = 0;
        } else if (paused) {
            runs = stepFrame ? 1 : 0;
            speedCredit = 0;
        } else {
            const recomp::layout::Speed rate = port.menu.Rate();
            speedCredit += rate.frames;
            while (speedCredit >= rate.ticks) {
                speedCredit -= rate.ticks;
                runs++;
            }
        }
        const bool atPace = runs == 1 && !paused && port.menu.FullSpeed() && !port.opt.unthrottled; // (a frame to count: Frame time graph)
        const uint64_t workFrom = SDL_GetTicksNS();
        stepFrame = false;
        port.stepping = paused; // (a frame at a time: no run-ahead)
        if (port.online) {
            // Online: the frame as the match has it (both players' controls; a rollback first when a guess was wrong)
            Netplay &net = *port.online->net;
            if (!net.ended.empty()) {
                fprintf(stderr, "online: %s\n", net.ended.c_str());
                if (!testHidden) {
                    SDL_ShowSimpleMessageBox(net.failed ? SDL_MESSAGEBOX_WARNING : SDL_MESSAGEBOX_INFORMATION, port.online->gameName.c_str(),
                                             net.ended.c_str(), window);
                }
                port.KeepPicture();
                port.quit = true;
                continue;
            }
            if (port.opt.frames && port.frame >= port.opt.frames) {
                port.quit = true; // (--frames, for tests: the match left there)
                continue;
            }
            if (!net.Ready(port.frame)) {
                SDL_Delay(1); // (waiting for the other player's controls, or for their side to catch up)
                continue;
            }
            // (this side's player: player 1's keys and gamepad, and player 2's gamepad; with --movie, for tests, the movie's
            // column of this side's player, as headless; nothing while the match's menu is open)
            uint16_t mine = static_cast<uint16_t>(port.pad[0] | port.pad[1]);
            if (!port.playMovie.changes.empty()) {
                const auto it = port.playMovie.changes.upper_bound(port.frame);
                const std::pair<uint16_t, uint16_t> both = it == port.playMovie.changes.begin() ? std::pair<uint16_t, uint16_t>{0, 0} : std::prev(it)->second;
                mine = port.menu.IsOpen() ? 0 : net.Local() == 0 ? both.first : both.second;
            }
            net.Frame(port.online->game, mine);
            runs = 1;
            SetHudPortLines(port.online->Readout());
            if (port.frame % 60 == 0 && window) {
                // (the window's title: the two players, the ping and the delay)
                const std::string one = net.Name(0).empty() ? "Player 1" : net.Name(0), two = net.Name(1).empty() ? "Player 2" : net.Name(1);
                const std::string title = port.online->gameName + " - online: " + one + " vs " + two + ", ping " + std::to_string(net.Ping()) +
                                          " ms, delay " + std::to_string(net.Delay()) + (net.Relayed() ? ", relay" : "");
                SDL_SetWindowTitle(window, title.c_str());
            }
        } else {
            for (int run = 0; run < runs && !port.quit && (port.opt.frames == 0 || port.frame < port.opt.frames); run++) {
                port.RunFrame();
            }
        }
        if (runs == 0 || !port.menu.FullSpeed()) {
            audio.pending.clear(); // (no sound slowed or faster)
        }

        if (audio.stream && !audio.pending.empty()) {
            // Drop audio rather than fall behind when running unthrottled
            if (!port.opt.unthrottled || SDL_GetAudioStreamQueued(audio.stream) < 44100 * 4 / 5) {
                if (satrecomp::FeatureOn("mono_sound")) {
                    MixToMono(audio.pending.data(), audio.pending.size() / 2);
                }
                SDL_PutAudioStreamData(audio.stream, audio.pending.data(),
                                       static_cast<int>(audio.pending.size() * sizeof(int16_t)));
            }
        }
        audio.pending.clear();

        // (the Frame time graph: the frame's work, not the picture's showing, whose waits are the screen's)
        {
            const uint64_t now = SDL_GetTicksNS();
            frameTime.Frame(atPace ? static_cast<double>(now - workFrom) / 1e6 : 0, static_cast<double>(frameNs) / 1e6,
                            atPace && frameTimeAt ? static_cast<double>(now - frameTimeAt) / 1e6 : 0);
            frameTimeAt = atPace ? now : 0;
            SetHudFrameTime(satrecomp::FeatureOn("frame_time_graph") ? &frameTime : nullptr);
        }
        arcade.WorkDone(); // (the frame run; drawing it and showing it are below)
        if (port.gpu) {
            // (a window, not full screen or maximized, takes the picture's shape again when that changes:
            // widescreen switched on or off in the menu)
            static float shownAspect = port.gpu->Aspect();
            if (shownAspect != port.gpu->Aspect()) {
                shownAspect = port.gpu->Aspect();
                if (!g_borderless.IsFullScreen(window) && !(SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED)) {
                    int windowW = 0, windowH = 0;
                    SDL_GetWindowSize(window, &windowW, &windowH);
                    SDL_SetWindowSize(window, static_cast<int>(static_cast<float>(windowH) * shownAspect + 0.5f), windowH);
                }
            }
            port.UpdateHud(); // (the note may have changed while the game stands still)
            showTouch();
            if (shaded) {
                // (the picture at the Saturn's own size, with the readout, read back and drawn through the preset)
                port.gpu->SizeFor(0, 0);
                if (kShadeOnThread) {
                    satrecomp::video::Gpu::Reading reading;
                    shadeThread.Wait(); // (the frame before shown: its read buffer free again)
                    if (port.gpu->StartRead(reading)) {
                        shadeThread.Give(shading, *port.gpu, reading, shadedWhere(reading.width, reading.height, true));
                    }
                } else if (port.gpu->ReadShown(shadedPixels)) {
                    showShaded(shadedPixels.data(), port.gpu->OutputWidth(), port.gpu->OutputHeight(), true);
                }
            } else {
                port.gpu->Present(window);
            }
        } else {
            showTouch();
            {
                std::lock_guard lock(port.fbMutex);
                static uint64_t hudSerial = 0;
                if ((port.fbSerial != shownSerial || hudSerial != HudShownSerial()) && port.fbWidth && port.fbHeight) {
                    shownSerial = port.fbSerial;
                    hudSerial = HudShownSerial();
                    if (!shaded && (!texture || texW != port.fbWidth || texH != port.fbHeight)) {
                        if (texture) {
                            SDL_DestroyTexture(texture);
                        }
                        texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_XBGR8888, SDL_TEXTUREACCESS_STREAMING, port.fbWidth, port.fbHeight);
                    }
                    texW = port.fbWidth;
                    texH = port.fbHeight;
                    softwareShown = port.fb;
                    DrawHud(softwareShown.data(), static_cast<int>(texW), static_cast<int>(texH));
                    if (!shaded) {
                        SDL_UpdateTexture(texture, nullptr, softwareShown.data(), static_cast<int>(texW * sizeof(uint32_t)));
                    }
                }
            }
            if (shaded) {
                if (!softwareShown.empty()) {
                    showShaded(softwareShown.data(), texW, texH, true);
                }
            } else {
                showSoftware();
            }
        }

        // (how fast it runs, a line every ten seconds in the log: on Android, where a phone may not keep up, or
        // with SATRECOMP_SPEED_LOG; the frames run against the Saturn's, and the longest pass)
        if (speedLog) {
            const uint64_t now = SDL_GetTicksNS();
            speedLongest = std::max(speedLongest, now - speedPass);
            speedPass = now;
            if (now - speedFrom >= 10'000'000'000ull) {
                const double seconds = static_cast<double>(now - speedFrom) / 1e9;
                const double rate = static_cast<double>(port.frame - speedFrame) / seconds;
                fprintf(stderr, "speed: %.1f frames a second (%.0f%% of the Saturn's), longest pass %.1f ms\n", rate, rate * frameNs / 1e7,
                        static_cast<double>(speedLongest) / 1e6);
                speedFrom = now;
                speedFrame = port.frame;
                speedLongest = 0;
            }
        }

#ifndef __ANDROID__
        // The Display page's Full screen as changed (the menu cannot, but a settings file can): full screen the other way
        if (window) {
            static bool shownBorderless = BorderlessFullScreen();
            if (BorderlessFullScreen() != shownBorderless) {
                const bool full = g_borderless.IsFullScreen(window);
                goFullScreen(false);
                goFullScreen(full);
                shownBorderless = BorderlessFullScreen();
            }
        }
#endif
        if (syncScreen && !port.opt.unthrottled) {
            // (synced to the screen: the picture just shown waited for its refresh; the frame delay waits before the next)
            nextFrame = arcade.Shown();
        } else if (!port.opt.unthrottled) {
            arcade.BoardPace(onCrt); // (on the CRT's mode, the rate as measured goes in the log)
            nextFrame += static_cast<uint64_t>(frameNs);
            const uint64_t now = SDL_GetTicksNS();
            if (now < nextFrame) {
                SDL_DelayPrecise(nextFrame - now);
            } else if (now - nextFrame > 100'000'000ull) {
                nextFrame = now; // fell far behind (paused, moved window): don't try to catch up
            }
        }
    }

    if (port.online && port.online->net) {
        port.online->net->Report(true);
        port.online->net->Leave(); // (the other side told)
    }
    if (port.online) {
        port.online->game.hashFile = nullptr;
    }
    port.audioSink = nullptr;
    if (audio.stream) {
        SDL_DestroyAudioStream(audio.stream);
    }
    for (auto *gp : gamepads) {
        SDL_CloseGamepad(gp);
    }
    if (texture) {
        SDL_DestroyTexture(texture);
    }
    if (touchTexture) {
        SDL_DestroyTexture(touchTexture);
    }
    closeWindow();
    arcade.Close(); // (the refresh clock stopped, the desktop's mode as it was)
    return 0;
}

} // namespace port
