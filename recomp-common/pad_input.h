// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
//
// A gamepad's inputs as a binding holds them (launcher/src/bindings.h's PadInput, button_panel.h's PanelInput): a button,
// or an "axis", which is one of the triggers (SDL's own number for it) or one way of a stick (a number of ours past all
// of SDL's, StickInput). In settings.ini a stick's way is SDL's name for its axis with the way before it: "-righty" is
// the right stick up, "+rightx" the right stick right. (A game from before these reads one as "none".)
//
// Read an input with PadAxisHeld, never by giving its number to SDL_GetGamepadAxis.
#pragma once

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_gamepad.h>

#include <cstdlib>
#include <string>

namespace recomp {

// How far a trigger or a stick goes before it counts as pressed (of SDL's 32767): a game's, the launcher's choosing of
// one for an action, and its Controllers test
inline constexpr int kTriggerPressed = 16000;

inline constexpr int kStickInputs = 16; // (the first stick way's number: the axis times two, and one more for its far end)

inline constexpr bool StickAxis(int axis) { return axis >= SDL_GAMEPAD_AXIS_LEFTX && axis <= SDL_GAMEPAD_AXIS_RIGHTY; }
inline constexpr int StickInput(int axis, bool positive) { return kStickInputs + axis * 2 + (positive ? 1 : 0); }
inline constexpr bool IsStickInput(int input) {
    return input >= kStickInputs && input <= StickInput(SDL_GAMEPAD_AXIS_RIGHTY, true);
}
inline constexpr SDL_GamepadAxis StickInputAxis(int input) { return static_cast<SDL_GamepadAxis>((input - kStickInputs) / 2); }
inline constexpr bool StickInputPositive(int input) { return ((input - kStickInputs) & 1) != 0; }

// A binding's axis (a trigger, or a stick's way) is held now
inline bool PadAxisHeld(SDL_Gamepad *pad, int input) {
    if (!pad || input < 0) {
        return false;
    }
    if (IsStickInput(input)) {
        const int value = SDL_GetGamepadAxis(pad, StickInputAxis(input));
        return StickInputPositive(input) ? value > kTriggerPressed : value < -kTriggerPressed;
    }
    return input < SDL_GAMEPAD_AXIS_COUNT && SDL_GetGamepadAxis(pad, static_cast<SDL_GamepadAxis>(input)) > kTriggerPressed;
}

inline std::string PadAxisText(int input) {
    const char *name = SDL_GetGamepadStringForAxis(IsStickInput(input) ? StickInputAxis(input) : static_cast<SDL_GamepadAxis>(input));
    return !name ? "" : IsStickInput(input) ? (StickInputPositive(input) ? "+" : "-") + std::string(name) : name;
}
// (-1: no trigger and no way of a stick)
inline int PadAxisFromText(const std::string &text) {
    const bool way = !text.empty() && (text[0] == '-' || text[0] == '+');
    const int axis = SDL_GetGamepadAxisFromString(text.c_str() + (way ? 1 : 0));
    if (StickAxis(axis)) {
        return way ? StickInput(axis, text[0] == '+') : -1;
    }
    return axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER ? axis : -1;
}

// A stick's way as the menus call it ("Right stick up"; nullptr: not one)
inline const char *StickInputTitle(int input) {
    static const char *const kTitles[] = {"Left stick left",  "Left stick right",  "Left stick up",  "Left stick down",
                                          "Right stick left", "Right stick right", "Right stick up", "Right stick down"};
    return IsStickInput(input) ? kTitles[input - kStickInputs] : nullptr;
}

// The sticks' pushes while a binding waits for one: each once, as the stick goes far one way, and no other of that stick
// until it is back near its middle (a diagonal, or the way back past the middle, is not the next binding's). A stick
// already pushed as the waiting begins (it moved the ring there, say) is not heard until let go.
class StickPushes {
public:
    // Every stick of every gamepad SDL has open, as they are now
    void Begin() {
        for (Stick &stick : m_sticks) {
            stick = Stick();
        }
        int count = 0;
        SDL_JoystickID *ids = SDL_GetGamepads(&count);
        for (int i = 0; ids && i < count; i++) {
            SDL_Gamepad *pad = SDL_GetGamepadFromID(ids[i]);
            for (int side = 0; pad && side < 2; side++) {
                const int x = SDL_GetGamepadAxis(pad, side ? SDL_GAMEPAD_AXIS_RIGHTX : SDL_GAMEPAD_AXIS_LEFTX);
                const int y = SDL_GetGamepadAxis(pad, side ? SDL_GAMEPAD_AXIS_RIGHTY : SDL_GAMEPAD_AXIS_LEFTY);
                if (Stick *stick = std::abs(x) >= kNear || std::abs(y) >= kNear ? Of(ids[i], side) : nullptr) {
                    stick->at[0] = x;
                    stick->at[1] = y;
                    stick->pushed = true;
                }
            }
        }
        SDL_free(ids);
    }
    // The way pushed (StickInput's number), or -1: not a stick's event, not far, or still the same push
    int Event(const SDL_GamepadAxisEvent &event) {
        if (!StickAxis(event.axis)) {
            return -1;
        }
        Stick *stick = Of(event.which, event.axis >= SDL_GAMEPAD_AXIS_RIGHTX ? 1 : 0);
        if (!stick) {
            return -1;
        }
        stick->at[event.axis & 1] = event.value;
        if (stick->pushed) {
            stick->pushed = std::abs(stick->at[0]) >= kNear || std::abs(stick->at[1]) >= kNear;
            return -1;
        }
        if (std::abs(static_cast<int>(event.value)) <= kTriggerPressed) {
            return -1;
        }
        stick->pushed = true;
        return StickInput(event.axis, event.value > 0);
    }

private:
    static constexpr int kNear = kTriggerPressed / 2;
    struct Stick {
        SDL_JoystickID pad = 0;
        int side = 0;
        int at[2] = {0, 0};
        bool pushed = false;
    };
    Stick *Of(SDL_JoystickID pad, int side) {
        Stick *free = nullptr;
        for (Stick &stick : m_sticks) {
            if (stick.pad == pad && pad && stick.side == side) {
                return &stick;
            }
            free = !free && !stick.pad ? &stick : free;
        }
        if (free) {
            free->pad = pad;
            free->side = side;
        }
        return free;
    }
    Stick m_sticks[16];
};

} // namespace recomp
