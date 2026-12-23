// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of satrecomp: https://github.com/tmcleroy/satrecomp
// Windowed frontend: SDL3 window, audio and input around Port::RunFrame().
#include "bindings.h"
#include "game.h"
#include "hud.h"
#include "png_write.h"
#include "port.h"
#include "settings_standard.h"
#include "shading.h"
#include "touch.h"

#include "../recomp-common/arcade_screen.h"
#include "../recomp-common/borderless.h"
#include "../recomp-common/crt_picture.h"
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
#include <cstdlib>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace port {

namespace {

// Waits for the screen's next refresh, where the system has a way to (Windows: its compositor's, DwmFlush in
// dwmapi.dll, looked up when first wanted). False where it has none, or it did not wait.
bool WaitForRefresh() {
#ifdef _WIN32
    typedef long(__stdcall * Flush)(void);
    static SDL_SharedObject *library = SDL_LoadObject("dwmapi.dll");
    static const Flush flush = library ? reinterpret_cast<Flush>(SDL_LoadFunction(library, "DwmFlush")) : nullptr;
    return flush && flush() >= 0;
#else
    return false;
#endif
}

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
                  kBoundActions[12].bit == kPadR);

    bool ButtonBound(int button) {
        return PadInputBound(g_bindings, {button, -1});
    }

    // The keyboard as the Saturn Twin Stick, player 1's (runtime/game.h, Game::twinStick), to match the gamepad's
    // (ReadTwinStick): the left lever on W A S D, its trigger E (L) and button Q (R); the right lever on I J K L (up
    // Y, left X, down B, right Z), its trigger U (A) and button O (C); Return Start. Meanwhile player 1's own keys
    // are not looked at, and these count as bound (so O and P, say, are the game's, not the frame step's)
    struct TwinKey {
        SDL_Scancode key;
        uint16_t bit;
    };
    constexpr TwinKey kTwinKeys[] = {
        {SDL_SCANCODE_W, kPadUp}, {SDL_SCANCODE_S, kPadDown}, {SDL_SCANCODE_A, kPadLeft}, {SDL_SCANCODE_D, kPadRight},
        {SDL_SCANCODE_E, kPadL},  {SDL_SCANCODE_Q, kPadR},    {SDL_SCANCODE_I, kPadY},    {SDL_SCANCODE_K, kPadB},
        {SDL_SCANCODE_J, kPadX},  {SDL_SCANCODE_L, kPadZ},    {SDL_SCANCODE_U, kPadA},    {SDL_SCANCODE_O, kPadC},
        {SDL_SCANCODE_RETURN, kPadStart},
    };
    bool TwinKeys() {
        const satrecomp::Game &game = satrecomp::TheGame();
        return game.twinStick && game.twinStick(0);
    }
    uint16_t ReadTwinKeys(const bool *keys) {
        uint16_t pad = 0;
        for (const TwinKey &twin : kTwinKeys) {
            if (keys[twin.key]) {
                pad |= twin.bit;
            }
        }
        return pad;
    }

    // Some player has this key bound
    bool KeyBound(SDL_Scancode code) {
        if (TwinKeys()) {
            for (const TwinKey &twin : kTwinKeys) {
                if (twin.key == code) {
                    return true;
                }
            }
        }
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
        const int kDead = 16000; // how far a stick or a trigger must go to count
        uint16_t pad = 0;
        for (int action = 0; action < ActionCount(); action++) {
            const PadInput input = g_bindings.pad[player][action];
            if ((input.button >= 0 && SDL_GetGamepadButton(gp, static_cast<SDL_GamepadButton>(input.button))) ||
                (input.axis >= 0 && SDL_GetGamepadAxis(gp, static_cast<SDL_GamepadAxis>(input.axis)) > kDead)) {
                pad |= ActionBits(action);
            }
        }
        const int x = SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTX);
        const int y = SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTY);
        if (x < -kDead) pad |= kPadLeft;
        if (x > kDead) pad |= kPadRight;
        if (y < -kDead) pad |= kPadUp;
        if (y > kDead) pad |= kPadDown;
        return pad;
    }

    // The 3D Control Pad's analog mode (Game::analogPad, the Controller feature): the stick and triggers as the
    // machine takes them (Port::stick), while the left stick is in use. The pad's mode switch, as it were: the stick
    // pushed past kStickUsed turns the analog mode on, and it stays on until the stick has been let go for kStickRest
    // ms or the d-pad (or a key for a direction) is pressed, which a game in analog mode leaves aside.
    struct StickMode {
        bool on = false;
        uint64_t lastUsed = 0; // (SDL_GetTicks)
    };
    // `always` (the 3D Control Pad chosen, not Automatic): in analog mode whatever is pressed, and with the stick at
    // rest the d-pad's and the keys' directions (`directions`) push it all the way. `gp` may then be none (keys alone).
    uint64_t ReadStick(SDL_Gamepad *gp, StickMode &mode, bool digitalDirections, uint16_t pad, bool always = false,
                       uint16_t directions = 0) {
        constexpr int kStickUsed = 9000, kStickInner = 4000;
        constexpr uint64_t kStickRest = 600;
        int x = gp ? SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTX) : 0, y = gp ? SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTY) : 0;
        if (always && std::abs(x) <= kStickInner && std::abs(y) <= kStickInner && directions) {
            x = (directions & kPadLeft) ? -32767 : (directions & kPadRight) ? 32767 : 0;
            y = (directions & kPadUp) ? -32767 : (directions & kPadDown) ? 32767 : 0;
        }
        const uint64_t now = SDL_GetTicks();
        if (std::abs(x) > kStickUsed || std::abs(y) > kStickUsed) {
            mode.on = true;
            mode.lastUsed = now;
        } else if (mode.on && now - mode.lastUsed > kStickRest) {
            mode.on = false;
        }
        if (digitalDirections) {
            mode.on = false;
        }
        if (always) {
            mode.on = true;
        }
        if (!mode.on) {
            return 0;
        }
        // (the stick from its middle out, with a little left at rest: 0x80 in the middle, 0 and 0xFF at the edges)
        const float fx = x / 32767.0f, fy = y / 32767.0f;
        const float length = std::min(1.0f, std::sqrt(fx * fx + fy * fy));
        const float inner = kStickInner / 32767.0f;
        const float scale = length <= inner ? 0.0f : (length - inner) / (1.0f - inner) / std::max(length, 1e-6f);
        // (a stick that is pushed is never exactly in the middle on either axis, as a real pad's is not: a game may
        // take an axis at 0x80 for a stick at rest, as Deep Fear does)
        auto axis = [&](float v) {
            const int at = std::clamp(static_cast<int>(std::lround(128.0f + v * 127.5f)), 0, 255);
            return static_cast<uint64_t>(at == 0x80 && scale > 0.0f ? 0x81 : at);
        };
        // (a trigger as far as it is pressed, or all the way while the pad's L or R is held, by whatever it is bound to)
        auto trigger = [&](SDL_GamepadAxis which, bool pressed) {
            return pressed ? 0xFFull : gp ? static_cast<uint64_t>(std::clamp(SDL_GetGamepadAxis(gp, which) * 255 / 32767, 0, 255)) : 0ull;
        };
        return kStickOn | axis(fx * scale) | axis(fy * scale) << 8 | trigger(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, (pad & kPadR) != 0) << 16 |
               trigger(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, (pad & kPadL) != 0) << 24;
    }

    // A gamepad as the Saturn Twin Stick (runtime/game.h, Game::twinStick): the left stick (or the d-pad) the left
    // lever, the right stick the right lever (up Y, down B, left X, right Z), the triggers the levers' triggers
    // (L, A) and the shoulder buttons their buttons (R, C), Start Start. The player's own button choices are not
    // looked at: the Twin Stick has no others
    uint16_t ReadTwinStick(SDL_Gamepad *gp) {
        const int kDead = 16000;
        auto button = [&](SDL_GamepadButton b) { return SDL_GetGamepadButton(gp, b); };
        auto axis = [&](SDL_GamepadAxis a) { return static_cast<int>(SDL_GetGamepadAxis(gp, a)); };
        uint16_t pad = 0;
        if (axis(SDL_GAMEPAD_AXIS_LEFTX) < -kDead || button(SDL_GAMEPAD_BUTTON_DPAD_LEFT)) pad |= kPadLeft;
        if (axis(SDL_GAMEPAD_AXIS_LEFTX) > kDead || button(SDL_GAMEPAD_BUTTON_DPAD_RIGHT)) pad |= kPadRight;
        if (axis(SDL_GAMEPAD_AXIS_LEFTY) < -kDead || button(SDL_GAMEPAD_BUTTON_DPAD_UP)) pad |= kPadUp;
        if (axis(SDL_GAMEPAD_AXIS_LEFTY) > kDead || button(SDL_GAMEPAD_BUTTON_DPAD_DOWN)) pad |= kPadDown;
        if (axis(SDL_GAMEPAD_AXIS_RIGHTX) < -kDead) pad |= kPadX;
        if (axis(SDL_GAMEPAD_AXIS_RIGHTX) > kDead) pad |= kPadZ;
        if (axis(SDL_GAMEPAD_AXIS_RIGHTY) < -kDead) pad |= kPadY;
        if (axis(SDL_GAMEPAD_AXIS_RIGHTY) > kDead) pad |= kPadB;
        if (axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > kDead) pad |= kPadL;
        if (button(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER)) pad |= kPadR;
        if (axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > kDead) pad |= kPadA;
        if (button(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)) pad |= kPadC;
        if (button(SDL_GAMEPAD_BUTTON_START)) pad |= kPadStart;
        return pad;
    }

    // Whether player 2 has keys of their own (bindings.h: none unless some were chosen)
    bool HasKeys(int player) {
        for (int action = 0; action < ActionCount(); action++) {
            if (g_bindings.key[player][action] != SDL_SCANCODE_UNKNOWN) {
                return true;
            }
        }
        return false;
    }

    // The Arcade monitor page (recomp-common's arcade_screen.h, as cps2recomp has it; port/main.cpp's crt_output and
    // crt_display, set on the launcher): the CRT output off, a TV or an arcade monitor, and which screen is the CRT.
    // All else follows: full screen on the CRT, in a mode Switchres makes at the Saturn's rate (Windows) or one the
    // system lists, the frames synced to the screen, the menu compact
    // Full screen as Window mode says (Fullscreen or Borderless: recomp-common's borderless.h): SDL's full screen, or a
    // window with no edges as large as the screen. Never on the CRT's own mode, which takes the screen over
    int CrtOutput();
    bool BorderlessFullScreen() {
#ifdef __ANDROID__
        return false;
#else
        return WindowMode() == 2 && CrtOutput() == 0; // (Window mode's Borderless)
#endif
    }
    recomp::sdl::BorderlessWindow g_borderless;
    int CrtOutput() {
#ifdef __ANDROID__
        return 0;
#else
        static const int chosen = std::clamp(satrecomp::FeatureValue("crt_output"), 0, 2); // (as the game started: NextStart)
        return chosen;
#endif
    }
    int CrtScreenChosen() {
        static const int chosen = std::clamp(satrecomp::FeatureValue("crt_display"), 0, 4); // (as the game started: NextStart)
        return chosen;
    }
    recomp::sdl::ArcadeChoices ArcadeChosen() {
        recomp::sdl::ArcadeChoices choices;
        choices.mode = recomp::sdl::CrtMode(CrtOutput());
        choices.screen = recomp::sdl::CrtScreen(CrtScreenChosen(), CrtOutput());
        choices.switchres = recomp::sdl::SwitchresBuilt() && CrtOutput() != 0;
        choices.monitor = recomp::sdl::CrtMonitorPreset(CrtOutput());
        choices.boardPace = false; // (synced to the screen in an arcade mode: at the Saturn's own rate where Switchres made it)
        return choices;
    }
    // The CRT's mode: 240 lines whatever the picture's, as a Saturn's signal is (its frame is 263 lines at 15.7 kHz in
    // every mode: a picture of 224 lines is that many of them in the middle, and a TV never changes mode for it), at
    // the rate of a frame of 263 lines at the dot clock's line rate (59.83 Hz with 352 dots a line, 59.76 with 320).
    // A PAL game's: 288 lines, at the rate of a frame of 313 lines at 15,625 Hz (49.92 Hz).
    // An interlaced or high-resolution picture goes on the same lines, so the CRT's mode is only made again when the
    // game changes its dot clock (recomp-common's ArcadeScreen::SetBoard)
    constexpr int kCrtLines = 240, kCrtLinesPal = 288;
    int CrtLines(const Port &port) {
        return port.Pal() ? kCrtLinesPal : kCrtLines;
    }
    constexpr int kCrtSettle = 30;   // (passes of the loop a new rate is kept before the mode is made again for it)
    constexpr uint64_t kCrtBoot = 300; // (and not in the game's first frames, while it sets up its video: five seconds)
    recomp::sdl::ArcadeBoard CrtBoard(const Port &port) {
        int columns = 320;
        double rate = 0;
        port.ScreenMode(columns, rate, true);
        return {columns, CrtLines(port), rate};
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
    // Zoom through a shader (Port::zoom: fractions of the picture) as Shading::Show takes it: the part, in the pixels
    // of a picture `width` by `height`; none (w 0) when it is the whole picture
    constexpr float kWhole[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    Zoomed ZoomedOf(const float *zoom, uint32_t width, uint32_t height) {
        Zoomed zoomed{};
        if (zoom[2] < 1.0f && zoom[3] < 1.0f) {
            zoomed.view = {zoom[0] * static_cast<float>(width), zoom[1] * static_cast<float>(height), zoom[2] * static_cast<float>(width),
                           zoom[3] * static_cast<float>(height)};
        }
        return zoomed;
    }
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
        void Give(Shading &shading, satrecomp::video::Gpu &gpu, const satrecomp::video::Gpu::Reading &reading, const SDL_FRect &where,
                  const float *zoom) {
            std::unique_lock hold(m_lock);
            m_changed.wait(hold, [&] { return !m_busy; });
            if (!m_thread.joinable()) {
                m_thread = std::thread([this] { Run(); });
            }
            m_shading = &shading;
            m_gpu = &gpu;
            m_reading = reading;
            m_where = where;
            std::copy_n(zoom, 4, m_zoom);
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
                    const port::Zoomed zoomed = ZoomedOf(m_zoom, m_reading.width, m_reading.height);
                    m_shading->Show(m_pixels.data(), static_cast<int>(m_reading.width), static_cast<int>(m_reading.height), m_where, true,
                                    zoomed.view.w > 0.0f ? &zoomed : nullptr);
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
        float m_zoom[4] = {0.0f, 0.0f, 1.0f, 1.0f};
        std::vector<uint32_t> m_pixels;
    };

} // namespace

int RunWindowed(Port &port) {
    // Test aids, so that what only happens in a window can be tried with nothing shown (docs/FEATURES.md):
    //   SATRECOMP_WINDOW_HIDDEN=1          the window is made but not shown, and the program stays in the background
    //   SATRECOMP_WINDOW_KEYS=PASS:KEY,... on that pass of the loop below the key goes down as from the keyboard
    //                                      (F1 to F12, ESC, MINUS, EQUALS, P, O); or SHOT=path, the picture as it was
    //                                      last shown (the menu's, while it is open); or BETWEEN=path, the first in-between
    //                                      picture of the frame before, as it was shown; or FEATURE=name=value, as the menu would set it; or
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
    recomp::sdl::ArcadeScreen arcade(port.frame == 0 ? (port.Pal() ? recomp::sdl::ArcadeBoard{352, kCrtLinesPal, 28437500.0 / 1820 / 313}
                                                                    : recomp::sdl::ArcadeBoard{352, kCrtLines, 28636364.0 / 1820 / 263})
                                                     : CrtBoard(port));
    bool onCrt = false;
    if (CrtOutput()) {
        const recomp::sdl::ArcadeBoard board = arcade.Board();
        fprintf(stderr, "crt: output %s on screen %s, a mode of %dx%d (super resolution) at %.3f Hz%s\n",
                recomp::sdl::kCrtOutputNames[CrtOutput()], recomp::sdl::kCrtScreenNames[CrtScreenChosen()],
                recomp::sdl::kSuperColumns, board.lines, board.rate, recomp::sdl::SwitchresBuilt() ? ", made by Switchres" : "");
    }
    // The picture's shape as the Display page has it; on the CRT its mode's (video/gpu.h, kShapeCrt)
    auto shapeNow = [&]() {
        return onCrt ? satrecomp::video::kShapeCrt : FitShape();
    };
    // How the picture waits for the screen: not at all, the frames paced here (the GPU's presenting at once, or the
    // newest frame at the next refresh where the display has no presenting at once, as Android's often has not); synced
    // to the screen on the CRT, a frame each refresh (ArcadeScreen::Paced). With VSync on (display_vsync, the launcher's),
    // the newest frame at the next refresh where the display can (mailbox): no tearing, and still paced here.
    bool vsyncOn = false;
    auto presentMode = [&](bool vsync) {
        if (vsync || !port.gpu) {
            return SDL_GPU_PRESENTMODE_VSYNC;
        }
        if (satrecomp::FeatureValue("display_vsync") == 1 &&
            SDL_WindowSupportsGPUPresentMode(port.gpuDevice, window, SDL_GPU_PRESENTMODE_MAILBOX)) {
            return SDL_GPU_PRESENTMODE_MAILBOX;
        }
        return SDL_WindowSupportsGPUPresentMode(port.gpuDevice, window, SDL_GPU_PRESENTMODE_IMMEDIATE) ? SDL_GPU_PRESENTMODE_IMMEDIATE
               : SDL_WindowSupportsGPUPresentMode(port.gpuDevice, window, SDL_GPU_PRESENTMODE_MAILBOX) ? SDL_GPU_PRESENTMODE_MAILBOX
                                                                                                        : SDL_GPU_PRESENTMODE_VSYNC;
    };
    bool shaded = false;
    int shownShader = ShaderChoice();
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
    // Full screen (or a window again) the way chosen now: F11, Alt+Enter and a change of Window mode (the arcade
    // monitor's mode given to the window or taken back with it, as it was before)
    auto goFullScreen = [&](bool full) {
        g_borderless.Go(window, full, BorderlessFullScreen(), recomp::sdl::BorderlessWindow::DisplayOf(window),
                        [&](SDL_Window *w, bool on) {
                            if (on || recomp::sdl::SwitchresActive()) {
                                arcade.SetFullscreen(w, ArcadeChosen(), on); // (a window again: the desktop's own mode back)
                            }
                        });
    };
    if (!openWindow(windowWidth, 240 * scale, port.opt.fullscreen || WindowMode() != 0 ? SDL_WINDOW_FULLSCREEN : 0)) {
        return 1;
    }
    // (Window mode as last shown, and the full screen F11 goes back to: Fullscreen, or Borderless when it was last)
    int shownMode = WindowMode(), fullKind = WindowMode() == 2 ? 2 : 1;
    int shownVsync = satrecomp::FeatureValue("display_vsync");
    if (port.gpu) {
        port.gpu->SetFit(FitScaling(), shapeNow());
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
    // (each player's gamepad's rumble still going: until when, and how strong, low and high together)
    Uint64 rumbleUntil[kPlayers] = {};
    float rumbleStrength[kPlayers] = {};
    SDL_Texture *texture = nullptr;
    uint32_t texW = 0, texH = 0;
    uint64_t shownSerial = 0;
    std::vector<uint32_t> frameCopy;
    std::vector<uint32_t> shadedPixels, softwareShown; // (the GPU's picture read back for a shader; the software one)

    // (a touch screen's controls: touch.h; their picture over the whole window, as it was last given)
    TouchControls touch;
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
                                                                             FitScaling(), shapeNow());
    };
    // The picture shown in an OpenGL window through the preset (`shade` false: the menu, only fitted, smoothly;
    // `zoomed`: the GPU's picture, zoomed as the port says, Port::zoom)
    auto showShaded = [&](const uint32_t *pixels, uint32_t width, uint32_t height, bool shade, bool zoomed = false) {
        shadeThread.Wait();
        const port::Zoomed part = ZoomedOf(port.zoom, width, height);
        shading.Show(pixels, static_cast<int>(width), static_cast<int>(height), shadedWhere(width, height, shade), shade,
                     zoomed && shade && !onCrt && part.view.w > 0.0f ? &part : nullptr);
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
            const int scaling = FitScaling();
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
    StickMode stickModes[kPlayers];
    recomp::sdl::MenuChord chord;  // a gamepad's Start and Back together
    recomp::MenuRepeat menuRepeat; // (the arrows held go on through the rows and the choices)
    std::vector<uint32_t> menuBase, menuPicture;
    uint32_t menuWidth = 0, menuHeight = 0;
    bool menuDirty = false;
    auto toggleMenu = [&]() {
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
                                                                    FitScaling(), shapeNow());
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
        const int scaling = FitScaling(), shape = shapeNow();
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
    auto quickState = [&](bool save) {
        std::string error;
        const std::string path = port.StatePath(port.menu.Slot());
        if (!(save ? port.SaveState(path, error) : port.LoadState(path, error))) {
            fprintf(stderr, "state %d: %s\n", port.menu.Slot(), error.c_str());
        }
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
    auto note = [&](const std::string &text, uint64_t seconds = 1) {
        showNote(text);
        noteUntil = SDL_GetTicksNS() + seconds * 1'000'000'000ull + 500'000'000ull;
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
                                                 4.0f / 3.0f, FitScaling(), shapeNow());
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
    uint64_t picturesShown = 0; // (sent to the screen: for the FPS counter)
    uint64_t nextFrame = SDL_GetTicksNS();
    bool running = true;
    // The CRT picture (the menu's command: recomp-common's crt_picture.h): a test grid in place of the game, which
    // doesn't run meanwhile; the player's presses its own
    recomp::sdl::CrtPictureAdjust crtPicture;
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
    uint64_t pass = 0, loggedFrame = ~0ull;
    const uint64_t startedAt = SDL_GetTicksNS();
    std::string logged;
    while (running && !port.quit && (port.opt.frames == 0 || port.frame < port.opt.frames)) {
        SDL_Event ev;
        pass++;
        // The Display page as it is now (the menu may change it): the shader, for which the window is made again when it
        // goes from none to one or back (an OpenGL window, or the GPU's); the picture's fit, below
        if (const int shader = ShaderChoice(); shader != shownShader) {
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
        // Smooth motion (the Display page; video/gpu.h, Betweens): so many pictures in between of each frame. On a
        // screen that shows that many pictures a second (within a hundredth: 120 Hz for one in between), each
        // picture waits for its refresh and the screen sets the pace, the game with it and the sound at the
        // game's speed. (The screen's rate is asked for twice a second: the window may be moved to another.)
        const uint32_t smooth = port.gpu && !shaded && !syncScreen ? port.SmoothPerFrame() : 0;
        // (or at a rate's ticks, so many to a frame: 60 or 120 a second for a game of 50 frames, port.h
        // SmoothTicksPerFrame; in time with the screen where that is its rate, as above)
        const double ticks = port.gpu && !shaded && !syncScreen ? port.SmoothTicksPerFrame() : 0;
        static double screenRate = 0;
        static uint64_t screenAsked = 0;
        if ((smooth || ticks > 0) && (screenAsked == 0 || SDL_GetTicksNS() - screenAsked > 500'000'000ull)) {
            screenAsked = SDL_GetTicksNS();
            const SDL_DisplayMode *mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window));
            screenRate = mode ? mode->refresh_rate : 0;
            if (const char *v = getenv("SATRECOMP_SCREEN_RATE")) {
                screenRate = atof(v); // (for tests)
            }
        }
        const double smoothRate = (ticks > 0 ? ticks : smooth + 1) * 1e9 / frameNs;
        const bool smoothSync = (smooth || ticks > 0) && !port.opt.unthrottled && std::fabs(screenRate - smoothRate) < smoothRate / 100;
        setVsync(syncScreen || smoothSync);
        // (in time with the screen, a picture goes up at each refresh the system tells of (WaitForRefresh): then
        // none waits behind another, and each is seen a refresh or two after it is made. That is so while the
        // refreshes told of are the screen's: of every 240, at least half as far apart as its rate says,
        // within 15% (a frame that took long is some further apart). Where they are not (another screen's,
        // or no way to wait for one) the pictures wait for the screen in the GPU's queue instead, which
        // holds several, each as many refreshes late: the end of this loop.)
        static bool byRefresh = false;
        static uint64_t refreshAt = 0, refreshes = 0, refreshesRight = 0;
        static const bool noRefresh = getenv("SATRECOMP_NO_REFRESH_WAIT") != nullptr; // (for tests: the queue)
        const auto nextRefresh = [&] {
            if (!WaitForRefresh()) {
                byRefresh = false;
                return;
            }
            const uint64_t now = SDL_GetTicksNS();
            if (refreshAt) {
                refreshesRight += std::fabs(static_cast<double>(now - refreshAt) * screenRate / 1e9 - 1) < 0.15;
                if (++refreshes == 240) {
                    if (refreshesRight < 120) {
                        fprintf(stderr, "smooth motion: the refreshes told of are not the screen's (%u of 240 as far apart as %.2f Hz): "
                                        "the pictures wait in the queue\n",
                                static_cast<unsigned>(refreshesRight), screenRate);
                        byRefresh = false;
                    }
                    refreshes = refreshesRight = 0;
                }
            }
            refreshAt = now;
        };
        {
            static bool synced = false;
            static double ratio = 1;
            const double wanted = smoothSync ? screenRate / smoothRate : 1;
            if (audio.stream && wanted != ratio) {
                SDL_SetAudioStreamFrequencyRatio(audio.stream, static_cast<float>(wanted));
                ratio = wanted;
            }
            if (smoothSync != synced) {
                synced = smoothSync;
                byRefresh = smoothSync && !noRefresh;
                refreshAt = refreshes = refreshesRight = 0;
                SDL_SetGPUAllowedFramesInFlight(port.gpuDevice, smoothSync ? 1 : 2); // (no pictures queued up: sooner seen)
                if (smoothSync && ticks > 0) {
                    fprintf(stderr, "smooth motion: %.0f pictures a second, in time with the screen (%.2f Hz; the game at %.2f%% of its speed)\n",
                            smoothRate, screenRate, 100 * screenRate / smoothRate);
                } else {
                    fprintf(stderr, smoothSync ? "smooth motion: %u pictures a frame, in time with the screen (%.2f Hz; the game at %.2f%% of its speed)\n"
                                               : "smooth motion: not in time with the screen\n",
                            smooth + 1, screenRate, 100 * screenRate / smoothRate);
                }
            }
        }
        if (port.gpu) {
            port.gpu->SetFit(FitScaling(), shapeNow()); // (the Display page's, as the menu may change it)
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
                         {"F8", SDL_SCANCODE_F8},  {"F9", SDL_SCANCODE_F9},       {"F10", SDL_SCANCODE_F10},       {"F11", SDL_SCANCODE_F11}, {"F12", SDL_SCANCODE_F12}};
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
            } else if (step.what.rfind("BETWEEN=", 0) == 0) {
                // (the first in-between picture of the frame drawn last, as it was shown: with the readout)
                std::vector<uint32_t> between;
                if (port.gpu && port.gpu->ReadBetween(0, between)) {
                    WritePng(step.what.substr(8).c_str(), between.data(), port.gpu->OutputWidth(), port.gpu->OutputHeight());
                }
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
            if (crtPicture.IsOpen() && crtEvent(ev)) {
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
            switch (ev.type) {
            case SDL_EVENT_QUIT:
                port.KeepPicture(); // (the launcher's tile of the game: its last picture)
                running = false;
                break;
            case SDL_EVENT_MOUSE_MOTION:
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
            case SDL_EVENT_MOUSE_WHEEL:
                if (port.menu.IsOpen()) {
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
                    if (!port.menu.IsOpen()) {
                        quickState(ev.key.scancode == SDL_SCANCODE_F5);
                    }
                } else if (ev.key.scancode == SDL_SCANCODE_F2 || ev.key.scancode == SDL_SCANCODE_F3) {
                    if (!port.menu.IsOpen()) {
                        resetPoint(ev.key.scancode == SDL_SCANCODE_F2);
                    }
                } else if (pauseKey(ev.key.scancode)) {
                    if (!ev.key.repeat && !port.menu.IsOpen()) {
                        paused = !paused;
                    }
                } else if (stepKey(ev.key.scancode)) {
                    if (!port.menu.IsOpen()) {
                        paused = true;
                        stepFrame = true;
                    }
                } else if (ev.key.scancode == SDL_SCANCODE_MINUS || ev.key.scancode == SDL_SCANCODE_EQUALS) {
                    port.menu.Faster(ev.key.scancode == SDL_SCANCODE_MINUS ? -1 : 1);
                    note(speedNote());
                    menuDirty = true;
                } else if (ev.key.scancode == SDL_SCANCODE_F12 && !ev.key.repeat) {
                    if (!port.menu.IsOpen()) {
                        note(port.Screenshot());
                    }
                } else if (ev.key.scancode == SDL_SCANCODE_F6 || ev.key.scancode == SDL_SCANCODE_F7) {
                    port.menu.SetSlot(port.menu.Slot() + (ev.key.scancode == SDL_SCANCODE_F7 ? 1 : -1));
                    menuDirty = true;
                } else if (ev.key.scancode == SDL_SCANCODE_F11 ||
                           (ev.key.scancode == SDL_SCANCODE_RETURN && (ev.key.mod & SDL_KMOD_ALT))) {
                    // (Window mode changes with it, and is kept: a window, or the full screen it was last)
                    const bool full = !g_borderless.IsFullScreen(window);
                    shownMode = full ? fullKind : 0;
                    satrecomp::SetFeatureValue("window_mode", shownMode);
                    goFullScreen(full);
                    static const char *const kModes[] = {"Windowed", "Fullscreen", "Borderless"};
                    note(std::string("Window mode: ") + kModes[shownMode]);
                }
                break;
            case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
                if (ButtonBound(ev.gbutton.button)) {
                    // (a button given to the game does only that)
                } else if (recomp::sdl::MenuButton(static_cast<SDL_GamepadButton>(ev.gbutton.button))) {
                    toggleMenu();
                } else if (ev.gbutton.button == SDL_GAMEPAD_BUTTON_RIGHT_STICK && !port.menu.IsOpen()) {
                    resetPoint(port.resetPoint.empty()); // (the first click sets it)
                }
                break;
            case SDL_EVENT_GAMEPAD_ADDED:
                if (SDL_Gamepad *gp = SDL_OpenGamepad(ev.gdevice.which)) {
                    gamepads.push_back(gp);
                    padsDirty = true;
                }
                break;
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
                pads[0] |= TwinKeys() ? ReadTwinKeys(keys) : ReadKeyboard(keys, 0);
                pads[1] |= ReadKeyboard(keys, 1);
            }
            constexpr uint16_t kDirections = kPadUp | kPadDown | kPadLeft | kPadRight;
            const uint16_t keyDirections[kPlayers] = {static_cast<uint16_t>(pads[0] & kDirections),
                                                      static_cast<uint16_t>(pads[1] & kDirections)};
            if (padsDirty) {
                recomp::AssignPads(padChoices, gamepads.data(), static_cast<int>(gamepads.size()), kPlayers, playerPads);
                padsDirty = false;
            }
            const satrecomp::Game &game = satrecomp::TheGame();
            for (int i = 0; i < kPlayers; i++) {
                if (playerPads[i]) {
                    pads[i] |= game.twinStick && game.twinStick(i) ? ReadTwinStick(playerPads[i]) : ReadGamepad(playerPads[i], i);
                }
            }
            // (the 3D Control Pad's analog mode while a player's stick is in use; the d-pad's buttons and the keys for
            // the directions turn it off)
            uint64_t sticks[kPlayers] = {0, 0};
            // (the Controller choice: 0 Automatic, 1 the Saturn's pad, 2 the 3D Control Pad always)
            const int controller = satrecomp::TheGame().analogPad != nullptr ? satrecomp::FeatureValue("analog_pad") : 1;
            if (controller == 0 || controller == 2) {
                for (int i = 0; i < kPlayers; i++) {
                    SDL_Gamepad *gp = playerPads[i];
                    const auto held = [&](SDL_GamepadButton button) { return gp && SDL_GetGamepadButton(gp, button); };
                    const uint16_t dpad = (held(SDL_GAMEPAD_BUTTON_DPAD_UP) ? kPadUp : 0) | (held(SDL_GAMEPAD_BUTTON_DPAD_DOWN) ? kPadDown : 0) |
                                          (held(SDL_GAMEPAD_BUTTON_DPAD_LEFT) ? kPadLeft : 0) | (held(SDL_GAMEPAD_BUTTON_DPAD_RIGHT) ? kPadRight : 0);
                    if (controller == 2) {
                        // (the keys alone too: player 1's, or player 2's if any were chosen)
                        if (gp || i == 0 || keyDirections[i]) {
                            sticks[i] = ReadStick(gp, stickModes[i], false, pads[i], true, static_cast<uint16_t>(dpad | keyDirections[i]));
                        }
                    } else if (gp) {
                        sticks[i] = ReadStick(gp, stickModes[i], dpad != 0 || keyDirections[i] != 0, pads[i]);
                    }
                }
            }
            // (port 2 empty while nobody plays player 2, for a game that wants that: Game::secondPortEmpty)
            if (game.secondPortEmpty && !playerPads[1] && !HasKeys(1)) {
                pads[1] = kPadAbsent;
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
            // Start and Back (Select) held together, on a player's gamepad, whatever they do in the game: the menu.
            // The second of the two to go down is not also a press in the menu (Start chooses a row there), and
            // neither reaches the game until let go.
            if (chord.Step(playerPads, kPlayers)) {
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
            if (port.menu.IsOpen()) {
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
                if (menuPressed) {
                    port.MenuAct(port.menu.Press(menuPressed));
                    menuDirty = true;
                } else if (pressed) {
                    port.menu.Note(""); // (a press of something else still takes the note away)
                    menuDirty = true;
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
            // (not while the menu is open: the game then has the digital pad, nothing pressed)
            port.stick[0] = port.menu.IsOpen() ? 0 : sticks[0];
            port.stick[1] = port.menu.IsOpen() ? 0 : sticks[1];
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
        if (crtPicture.IsOpen()) {
            recomp::sdl::CrtGeometry due;
            if (crtPicture.Due(SDL_GetTicksNS(), due)) {
                arcade.SetGeometry(due);
            }
            int columns = 320;
            double rate = 0;
            port.ScreenMode(columns, rate, true);
            const int crtLines = CrtLines(port);
            crtGrid.assign(static_cast<size_t>(columns) * crtLines, 0);
            crtPicture.Draw(crtGrid.data(), columns, crtLines);
            showInstead(crtGrid.data(), static_cast<uint32_t>(columns), crtLines);
            if (shaded) {
                showShaded(crtGrid.data(), static_cast<uint32_t>(columns), crtLines, false);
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
        if (port.menu.IsOpen()) {
            // The game's picture as it was, with the menu over it
            if (menuDirty) {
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
            showNote(paused ? "PAUSED  " + step + ": A FRAME ON  " + go + ": GO ON" : !port.menu.FullSpeed() ? speedNote() : port.discNote);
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
        stepFrame = false;
        port.stepping = paused; // (a frame at a time: no run-ahead)
        // (in time with the screen, the in-between runs of a game that draws its pictures in between itself wait
        // until the frame's first picture has gone up: below)
        port.betweenRunsLater = smoothSync;
        for (int run = 0; run < runs && !port.quit && (port.opt.frames == 0 || port.frame < port.opt.frames); run++) {
            port.RunFrame();
        }
        if (!port.noteAsked.empty()) {
            // (the port's own: a disc changed, a disc the game asks for missing)
            note(port.noteAsked, port.noteAsked.size() > 20 ? 6 : 1);
            port.noteAsked.clear();
        }
        // (what the game's sources asked to shake in those frames: runtime/game.h Rumble; a new ask replaces one
        // still going, so a stronger one is never cut short by a weaker one asked for a moment later)
        for (int i = 0; i < kPlayers; i++) {
            satrecomp::RumbleAsk ask;
            if (satrecomp::TakeRumble(i, ask) && playerPads[i]) {
                const Uint64 now = SDL_GetTicks();
                if (now >= rumbleUntil[i] || ask.low + ask.high >= rumbleStrength[i]) {
                    SDL_RumbleGamepad(playerPads[i], static_cast<Uint16>(ask.low * 0xFFFF), static_cast<Uint16>(ask.high * 0xFFFF),
                                      static_cast<Uint32>(ask.ms));
                    rumbleUntil[i] = now + static_cast<Uint64>(ask.ms);
                    rumbleStrength[i] = ask.low + ask.high;
                }
            }
        }
        if (runs == 0 || !port.menu.FullSpeed()) {
            audio.pending.clear(); // (no sound slowed or faster)
        }

        if (audio.stream && !audio.pending.empty()) {
            // Drop audio rather than fall behind when running unthrottled
            if (!port.opt.unthrottled || SDL_GetAudioStreamQueued(audio.stream) < 44100 * 4 / 5) {
                SDL_PutAudioStreamData(audio.stream, audio.pending.data(),
                                       static_cast<int>(audio.pending.size() * sizeof(int16_t)));
            }
        }
        audio.pending.clear();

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
                        shadeThread.Give(shading, *port.gpu, reading, shadedWhere(reading.width, reading.height, true), onCrt ? kWhole : port.zoom);
                    }
                } else if (port.gpu->ReadShown(shadedPixels)) {
                    showShaded(shadedPixels.data(), port.gpu->OutputWidth(), port.gpu->OutputHeight(), true, true);
                }
                port.gpu->CountShown();
                picturesShown++;
            } else {
                // In-between pictures (the Display page's Smooth motion; video/gpu.h, Betweens): they go up before the
                // frame's own. Not in time with the screen (its rate is another): the first a set time after the
                // frame was begun and each next one a step of the frame's time later, so that pictures are evenly
                // apart however long a frame takes to make. That set time follows what the work has lately taken,
                // and is at most a step. (A screen that takes pictures as they come shows them evenly; another,
                // as it can.)
                const bool smoothNow = (smooth || ticks > 0) && runs == 1 && !paused && port.menu.FullSpeed() && !port.opt.unthrottled;
                // (at a rate's ticks: this frame's, each with its in-between picture; where the game made none, the
                // frame's own picture)
                const uint64_t run = port.frame - 1;
                const uint32_t tickCount = ticks > 0 ? port.SmoothTicks(run) : 0;
                const uint32_t betweens = smoothNow ? std::min(port.gpu->Betweens(), ticks > 0 ? tickCount : smooth) : 0;
                static const bool presentLog = getenv("SATRECOMP_PRESENT_LOG") != nullptr;
                static uint64_t lastUp = 0, ups = 0, shortest = ~0ull, longest = 0, total = 0, even = 0;
                const uint64_t apart = static_cast<uint64_t>(1e9 / smoothRate);
                const auto up = [&](int between) {
                    port.gpu->Present(window, between);
                    picturesShown++;
                    if (presentLog) {
                        // (SATRECOMP_PRESENT_LOG=1: how far apart the pictures went up, every 600 of them)
                        const uint64_t now = SDL_GetTicksNS();
                        if (lastUp && now - lastUp < 100'000'000ull) {
                            shortest = std::min(shortest, now - lastUp);
                            longest = std::max(longest, now - lastUp);
                            total += now - lastUp;
                            even += now - lastUp + 1'000'000ull > apart && now - lastUp < apart + 1'000'000ull;
                            if (++ups == 600) {
                                fprintf(stderr, "pictures: %.2f a second, %.2f ms apart (%.2f to %.2f; %u of 600 within 1 ms of %.2f)\n",
                                        600e9 / static_cast<double>(total), static_cast<double>(total) / 600e6, static_cast<double>(shortest) / 1e6,
                                        static_cast<double>(longest) / 1e6, static_cast<unsigned>(even), static_cast<double>(apart) / 1e6);
                                ups = total = longest = even = 0;
                                shortest = ~0ull;
                            }
                        }
                        lastUp = now;
                    }
                };
                // (SATRECOMP_PRESENT_BURST=1, a test: once, 600 frames into being in time with the screen, the
                // picture goes up twelve times running. Those that take no time found room in the GPU's queue:
                // the fewer, the more pictures were waiting there, each a refresh late. =2: after a tenth of a
                // second with nothing going up, which empties the queue: how many it holds.)
                static const int burst = getenv("SATRECOMP_PRESENT_BURST") ? atoi(getenv("SATRECOMP_PRESENT_BURST")) : 0;
                static int burstIn = 600;
                if (burst && smoothSync && burstIn > 0 && --burstIn == 0) {
                    if (burst >= 2) {
                        SDL_Delay(100);
                    }
                    std::string took;
                    for (int i = 0; i < 12; i++) {
                        const uint64_t before = SDL_GetTicksNS();
                        port.gpu->Present(window, -1);
                        char text[32];
                        snprintf(text, sizeof(text), " %.1f", static_cast<double>(SDL_GetTicksNS() - before) / 1e6);
                        took += text;
                    }
                    fprintf(stderr, "pictures: twelve running took (ms):%s\n", took.c_str());
                }
                if (smoothNow && ticks > 0) {
                    if (smoothSync) {
                        for (uint32_t i = 0; i < tickCount; i++) {
                            if (byRefresh) {
                                nextRefresh();
                            }
                            up(i < betweens ? static_cast<int>(i) : -1);
                        }
                    } else {
                        // (each at its tick's time into the frame, after a set time as below)
                        static uint64_t tickLead = 0;
                        const uint64_t step = static_cast<uint64_t>(1e9 / smoothRate);
                        const uint64_t worked = SDL_GetTicksNS() - std::min(nextFrame, SDL_GetTicksNS());
                        tickLead = std::min(std::max(tickLead - tickLead / 256, worked + uint64_t{300'000}), step);
                        const double firstTick = std::ceil(static_cast<double>(run) * ticks - 1e-6);
                        for (uint32_t i = 0; i < tickCount; i++) {
                            const double into = (firstTick + i) / ticks - static_cast<double>(run);
                            const uint64_t at = nextFrame + tickLead + static_cast<uint64_t>(std::max(into, 0.0) * frameNs);
                            if (const uint64_t now = SDL_GetTicksNS(); now < at) {
                                SDL_DelayPrecise(at - now);
                            }
                            up(i < betweens ? static_cast<int>(i) : -1);
                        }
                    }
                } else if (smoothSync) {
                    // (in time with the screen: a picture each refresh, in-between ones or, where there are none,
                    // the frame's own again)
                    for (uint32_t i = 0; i <= smooth; i++) {
                        if (byRefresh) {
                            nextRefresh();
                        }
                        up(i < betweens ? static_cast<int>(i) : -1);
                        if (i == 0) {
                            // (the in-between runs for the picture drawn in this frame, if any (Port::BetweenRunsNow):
                            // here, a refresh's time apart from the frame's own work, so that neither has to fit in
                            // one refresh with the other. What they make is shown from the next frame on.)
                            port.BetweenRunsNow();
                        }
                    }
                } else if (smoothNow) {
                    // (a frame without in-between pictures still has its own at its time)
                    static uint64_t lead = 0;
                    const uint64_t step = static_cast<uint64_t>(frameNs) / (smooth + 1);
                    const uint64_t worked = SDL_GetTicksNS() - std::min(nextFrame, SDL_GetTicksNS());
                    lead = std::min(std::max(lead - lead / 256, worked + uint64_t{300'000}), step);
                    uint64_t at = nextFrame + lead;
                    for (uint32_t i = 0; i <= smooth; i++, at += step) {
                        if (i < smooth && i >= betweens) {
                            continue;
                        }
                        if (const uint64_t now = SDL_GetTicksNS(); now < at) {
                            SDL_DelayPrecise(at - now);
                        }
                        up(i < smooth ? static_cast<int>(i) : -1);
                    }
                } else {
                    up(-1);
                }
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
            picturesShown++;
        }

        // The FPS counter (the Display page's; port/hud.h, SetHudCounter): over the last second, the pictures sent
        // to the screen, the frames run and how many of the pictures were new (video/gpu.h, NewPicturesShown: with
        // the GPU renderer), written four times a second so that they can be read
        {
            struct Sample {
                uint64_t at, shown, frames, fresh;
            };
            static std::deque<Sample> samples;
            static uint64_t writtenAt = 0;
            if (satrecomp::FeatureValue("fps_counter") > 0) {
                const uint64_t now = SDL_GetTicksNS();
                if (!samples.empty() && now - samples.back().at > 250'000'000ull) {
                    samples.clear(); // (the game stood still under the menu: counted again from now)
                }
                samples.push_back({now, picturesShown, port.frame, port.gpu ? port.gpu->NewPicturesShown() : 0});
                while (samples.size() > 2 && samples[1].at + 1'000'000'000ull <= now) {
                    samples.pop_front();
                }
                const Sample &from = samples.front(), &to = samples.back();
                if (now - writtenAt >= 250'000'000ull && to.at - from.at >= 200'000'000ull) {
                    writtenAt = now;
                    const double seconds = static_cast<double>(to.at - from.at) / 1e9;
                    const auto rate = [&](uint64_t before, uint64_t after) { return std::min(static_cast<double>(after - before) / seconds, 9999.0); };
                    char text[3][32];
                    snprintf(text[0], sizeof(text[0]), "%.1f FPS", rate(from.shown, to.shown));
                    snprintf(text[1], sizeof(text[1]), "GAME %.1f", rate(from.frames, to.frames));
                    snprintf(text[2], sizeof(text[2]), "NEW %.1f", rate(from.fresh, to.fresh));
                    std::vector<HudCounterLine> lines{{text[0], 0xFFB400}, {text[1], 0x40DC60}};
                    if (port.gpu) {
                        lines.push_back({text[2], 0x60C0FF});
                    }
                    SetHudCounter(std::move(lines));
                }
            } else if (!samples.empty()) {
                samples.clear();
                writtenAt = 0;
                SetHudCounter({});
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
        // Window mode changed (the menu, or a settings file): a window, the full screen or a borderless one
        if (window) {
            if (const int mode = WindowMode(); mode != shownMode) {
                if (mode != 0 && shownMode != 0) {
                    goFullScreen(false); // (from one kind of full screen to the other: by a window)
                }
                goFullScreen(mode != 0);
                shownMode = mode;
            }
            if (shownMode != 0) {
                fullKind = shownMode;
            }
        }
#endif
        // VSync changed (the menu): how the GPU's pictures wait for the screen, made again (synced to a CRT: as it is)
        if (const int vsync = satrecomp::FeatureValue("display_vsync"); vsync != shownVsync) {
            shownVsync = vsync;
            if (window && port.gpu && !shaded && !vsyncOn) {
                SDL_SetGPUSwapchainParameters(port.gpuDevice, window, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, presentMode(false));
            }
        }
        if (syncScreen && !port.opt.unthrottled) {
            // (synced to the screen: the picture just shown waited for its refresh; the frame delay waits before the next)
            nextFrame = arcade.Shown();
        } else if (smoothSync && byRefresh) {
            nextFrame = SDL_GetTicksNS(); // (each picture waited for its refresh)
        } else if (smoothSync) {
            // (smooth motion in time with the screen, with no refresh to wait for: a picture waits in the GPU's
            // queue once that is full, and from then on the screen sets the pace. Until then, and where none
            // ever waits (a window that is not seen), the clock does: half a hundredth faster than the
            // screen, so that the queue does fill.)
            const double pictures = ticks > 0 ? port.SmoothTicks(port.frame - 1) : smooth + 1;
            nextFrame += static_cast<uint64_t>(pictures * 1e9 / screenRate * 0.995);
            const uint64_t now = SDL_GetTicksNS();
            if (now < nextFrame) {
                SDL_DelayPrecise(nextFrame - now);
            } else {
                nextFrame = now;
            }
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
