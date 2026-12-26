// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
//
// "Set up buttons" for a controller whose generic layout (gamepads.h, MapUnknownJoystick) is wrong: cheap arcade
// encoders wire their buttons in whatever order they like, the way MAME has you press each one. The launcher's
// Controllers page asks for each direction and button in turn (PadCapture hears the controller's RAW joystick
// events: a button, a hat, an axis moved past a threshold), then BuildPadMapping makes an SDL mapping line of them:
// "GUID,name,a:b2,dpup:h0.1,leftx:a0,...,platform:macOS,". The line is applied at once (SDL_AddGamepadMapping) and
// kept in the launcher folder's gamecontrollerdb.txt (SavePadMapping), which AddGamepadMappings reads before any
// guess, in the launcher and in every game, so the saved layout wins. Everything here but the SDL event types is
// plain text and numbers, tested without a window (tests/pad_setup_test.cpp).
#pragma once

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_joystick.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

namespace recomp {

// What is asked for, in this order: the four directions, then the buttons. `key` is the mapping's name for it.
struct PadStep {
    const char *key;
    const char *name;  // (as shown, through Tr)
};
constexpr PadStep kPadSteps[] = {
    {"dpup", "Up"},
    {"dpdown", "Down"},
    {"dpleft", "Left"},
    {"dpright", "Right"},
    {"a", "South button (A, Cross)"},
    {"b", "East button (B, Circle)"},
    {"x", "West button (X, Square)"},
    {"y", "North button (Y, Triangle)"},
    {"leftshoulder", "Left shoulder (L1)"},
    {"rightshoulder", "Right shoulder (R1)"},
    {"lefttrigger", "Left trigger (L2)"},
    {"righttrigger", "Right trigger (R2)"},
    {"back", "Select (Back)"},
    {"start", "Start"},
    {"leftstick", "Left stick click (L3)"},
    {"rightstick", "Right stick click (R3)"},
    {"guide", "Guide (Home)"},
};
constexpr int kPadStepCount = static_cast<int>(sizeof(kPadSteps) / sizeof(kPadSteps[0]));
constexpr int kPadDirections = 4;  // (the first four are the directions)

// One step as it is asked: which of kPadSteps it fills, and what the player is told to press
struct PadAsk {
    int step;
    std::string name;
};

// The order the steps are asked in. `own`: a port's buttons by the hardware's names, in its order, each saying which
// gamepad button it becomes ({"x", "A"}: what is pressed for A is the gamepad's West button, the one the port's usual
// layout gives A), so a stick with unlabelled buttons is set up by the board's names. The directions are always first;
// after the port's own, every step it did not name follows in the usual order, by its usual name. A key that is not
// one of kPadSteps', a direction or a repeat is left out.
inline std::vector<PadAsk> PadAskOrder(const std::vector<PadStep> &own = {}) {
    std::vector<PadAsk> order;
    bool taken[kPadStepCount] = {};
    for (int i = 0; i < kPadDirections; i++) {
        order.push_back({i, kPadSteps[i].name});
        taken[i] = true;
    }
    for (const PadStep &step : own) {
        for (int i = 0; i < kPadStepCount; i++) {
            if (!taken[i] && step.key && step.name && std::string(step.key) == kPadSteps[i].key) {
                order.push_back({i, step.name});
                taken[i] = true;
                break;
            }
        }
    }
    for (int i = 0; i < kPadStepCount; i++) {
        if (!taken[i]) {
            order.push_back({i, kPadSteps[i].name});
        }
    }
    return order;
}

// An axis counts as pressed this far (of 32767) from where it rested, and as let go within half of it
constexpr int kPadAxisPressed = 16000;
constexpr int kPadAxisReleased = 8000;

// One physical input of the controller
struct RawPadInput {
    enum Kind { None, Button, Hat, Axis };
    Kind kind = None;
    int index = 0;  // the button, hat or axis
    int value = 0;  // a hat: its direction (SDL_HAT_UP...); an axis: +1 or -1, the way it moved
    bool full = false;  // an axis that rested at its far end and moves across (a trigger): the whole range

    bool operator==(const RawPadInput &other) const {
        return kind == other.kind && index == other.index && value == other.value;
    }
    // SDL's mapping syntax: b5, h0.1, +a1, -a1 or a2 (a trigger's whole range)
    std::string Text() const {
        switch (kind) {
        case Button:
            return "b" + std::to_string(index);
        case Hat:
            return "h" + std::to_string(index) + "." + std::to_string(value);
        case Axis:
            return std::string(full ? "" : value < 0 ? "-" : "+") + "a" + std::to_string(index);
        default:
            return "";
        }
    }
};

// What the controller has besides what was pressed: its first hat, and its first two axes resting at their middle.
// An arcade stick's lever is often either of them, by a switch or a mode that may go back when it is plugged in again.
// `before` is the mapping it had: its sticks are kept where nothing was pressed on them (the setup asks for none), so a
// right stick still moves what it is given to (bindings.h). Pressed on for the directions, the two change places.
struct PadOther {
    bool hat = false;
    bool stick = false;
    std::string before = {};
};

// What a mapping has for `key` ("rightx": "a2"; "" for nothing)
inline std::string MappingField(const std::string &mapping, const std::string &key) {
    const size_t at = mapping.find("," + key + ":");
    if (at == std::string::npos) {
        return "";
    }
    const size_t from = at + key.size() + 2;
    return mapping.substr(from, mapping.find(',', from) - from);
}

// The mapping line for what was pressed (a step left None is left out). The platform is SDL_GetPlatform()'s, the name
// has no commas (one ends the name). Up and Down on one axis, the way a stick moves, are the left stick's Y (with ~
// when the axis grows going up, as SDL's is the other way), Left and Right the left stick's X. The hat or the stick the
// directions were not pressed on (`other`) is kept as the d-pad or the left stick, unless something was pressed on it.
inline std::string BuildPadMapping(const std::string &guid, std::string name, const std::string &platform,
                                   const RawPadInput (&inputs)[kPadStepCount], PadOther other = {}) {
    for (char &c : name) {
        c = c == ',' || c == '\n' || c == '\r' ? ' ' : c;
    }
    std::string mapping = guid + "," + (name.empty() ? "Joystick" : name);
    auto pair = [&](int low, int high, const char *stick, bool low_is_negative) {
        const RawPadInput &a = inputs[low], &b = inputs[high];
        if (a.kind != RawPadInput::Axis || b.kind != RawPadInput::Axis || a.index != b.index || a.full || b.full || a.value == b.value) {
            return false;
        }
        // (low is Up or Left: SDL's axis goes negative that way)
        mapping += std::string(",") + stick + ":a" + std::to_string(a.index) + ((a.value < 0) == low_is_negative ? "" : "~");
        return true;
    };
    const bool y = pair(0, 1, "lefty", true), x = pair(2, 3, "leftx", true);
    for (int i = 0; i < kPadStepCount; i++) {
        const bool paired = (i < 2 && y) || (i >= 2 && i < 4 && x);
        if (inputs[i].kind != RawPadInput::None && !paired) {
            mapping += std::string(",") + kPadSteps[i].key + ":" + inputs[i].Text();
        }
    }
    bool pressed = false, dpad = false;
    for (int i = 0; i < kPadStepCount; i++) {
        const RawPadInput &in = inputs[i];
        if (in.kind == RawPadInput::None) {
            continue;
        }
        if (i < kPadDirections) {
            pressed = true;
            dpad = dpad || !(i < 2 ? y : x);
        }
        other.hat = other.hat && !(in.kind == RawPadInput::Hat && in.index == 0);
        other.stick = other.stick && !(in.kind == RawPadInput::Axis && in.index < 2);
    }
    if (pressed && other.hat && !dpad) {
        mapping += ",dpup:h0.1,dpright:h0.2,dpdown:h0.4,dpleft:h0.8";
    }
    if (pressed && other.stick && !x && !y) {
        mapping += ",leftx:a0,lefty:a1";
    }
    // (the sticks it had: each axis nothing here has taken yet, the left stick's as the right one if the left is taken)
    auto taken = [&](const std::string &field) {
        const size_t digits = field.find_first_of("0123456789");
        if (digits == std::string::npos) {
            return true;
        }
        const std::string axis = "a" + field.substr(digits, field.find_first_not_of("0123456789", digits) - digits);
        for (const RawPadInput &in : inputs) {
            if (in.kind == RawPadInput::Axis && "a" + std::to_string(in.index) == axis) {
                return true;
            }
        }
        for (const char *stick : {"leftx", "lefty", "rightx", "righty"}) {
            const std::string has = MappingField(mapping + ",", stick);
            if (has == axis || has == axis + "~") {
                return true;
            }
        }
        return false;
    };
    for (const char *way : {"x", "y"}) {
        for (const char *side : {"left", "right"}) {
            for (const char *from : {side, side[0] == 'l' ? "right" : "left"}) {
                // (the right stick never becomes the left one by itself: that one moves the player)
                if ((side[0] == 'l' && from[0] == 'r') || !MappingField(mapping + ",", std::string(side) + way).empty()) {
                    continue;
                }
                const std::string field = MappingField(other.before, std::string(from) + way);
                if (!field.empty() && field[0] == 'a' && !taken(field)) {
                    mapping += "," + std::string(side) + way + ":" + field;
                }
            }
        }
    }
    return mapping + ",platform:" + platform + ",";
}

// ---- the file's lines ----------------------------------------------------------------------

// The line's GUID (up to its first comma)
inline std::string MappingGuid(const std::string &line) {
    return line.substr(0, line.find(','));
}

// Whether the line is for this controller on this system ("platform:" is a field of its own)
inline bool MappingIsFor(const std::string &line, const std::string &guid, const std::string &platform) {
    auto lower = [](std::string text) {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return text;
    };
    return !guid.empty() && lower(MappingGuid(line)) == lower(guid) && line.find(",platform:" + platform + ",") != std::string::npos;
}

// The file's text with this controller's line (for this system) replaced by `line`, or added at the end. Every other
// line stays as it is; a second line for the same controller is dropped.
inline std::string ReplaceMappingLine(const std::string &text, const std::string &guid, const std::string &platform,
                                      const std::string &line) {
    std::istringstream in(text);
    std::string out, one;
    bool placed = false;
    while (std::getline(in, one)) {
        if (!one.empty() && one.back() == '\r') {
            one.pop_back();
        }
        if (MappingIsFor(one, guid, platform)) {
            if (!placed && !line.empty()) {
                out += line + "\n";
                placed = true;
            }
            continue;
        }
        out += one + "\n";
    }
    return placed || line.empty() ? out : out + line + "\n";
}

// ... without it
inline std::string RemoveMappingLine(const std::string &text, const std::string &guid, const std::string &platform) {
    return ReplaceMappingLine(text, guid, platform, "");
}

inline bool HasMappingLine(const std::string &text, const std::string &guid, const std::string &platform) {
    std::istringstream in(text);
    std::string one;
    while (std::getline(in, one)) {
        if (MappingIsFor(one, guid, platform)) {
            return true;
        }
    }
    return false;
}

// ---- the file ------------------------------------------------------------------------------

inline std::filesystem::path PadMappingsFile(const std::filesystem::path &folder) {
    return folder / "gamecontrollerdb.txt";
}

inline std::string ReadPadMappings(const std::filesystem::path &folder) {
    std::ifstream in(PadMappingsFile(folder), std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// Keeps `line` (empty: removes the controller's line) in the folder's gamecontrollerdb.txt; false if it could not be written
inline bool SavePadMapping(const std::filesystem::path &folder, const std::string &guid, const std::string &platform,
                           const std::string &line) {
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    const std::string text = ReplaceMappingLine(ReadPadMappings(folder), guid, platform, line);
    std::ofstream out(PadMappingsFile(folder), std::ios::binary | std::ios::trunc);
    out << text;
    return static_cast<bool>(out);
}

// ---- hearing the buttons ---------------------------------------------------------------------

// Walks the steps for one controller from its raw joystick events. A press is taken for the step it is on; then that
// input must be let go before the next is heard, and one taken for an earlier step is not taken again (a worn
// button's bounce). Axes are judged from where they rested when it began, so a trigger resting at -32768 is no press.
// Some sticks say their lever rests at its far end until it is first moved (DirectInput): SDL puts that right when it
// sees the middle, without an event, so such an axis is asked about again; and a direction is never a trigger.
class PadCapture {
  public:
    // The order and names the steps are asked in (PadAskOrder; kept for every later Begin)
    void Ask(const std::vector<PadStep> &own) { order_ = PadAskOrder(own); }

    // `rest`: every axis's value now
    void Begin(SDL_JoystickID id, std::vector<int> rest) {
        id_ = id;
        rest_ = std::move(rest);
        other_ = PadOther();
        step_ = 0;
        held_ = RawPadInput();
        for (RawPadInput &input : inputs_) {
            input = RawPadInput();
        }
    }
    void Begin(SDL_Joystick *joystick) {
        std::vector<int> rest;
        for (int a = 0; joystick && a < SDL_GetNumJoystickAxes(joystick); a++) {
            rest.push_back(SDL_GetJoystickAxis(joystick, a));
        }
        Begin(SDL_GetJoystickID(joystick), std::move(rest));
        other_.hat = joystick && SDL_GetNumJoystickHats(joystick) > 0;
    }

    SDL_JoystickID id() const { return id_; }
    int step() const { return step_; }  // (how many are behind: the place in the order, not kPadSteps')
    bool done() const { return step_ >= kPadStepCount; }
    // What the player is asked to press now ("" when done)
    const std::string &asking() const {
        static const std::string none;
        return done() ? none : order_[static_cast<size_t>(step_)].name;
    }
    // (the axes as they are known to rest by now)
    PadOther other() {
        PadOther now = other_;
        now.stick = rest_.size() >= 2 && std::abs(Rest(0)) < kPadAxisReleased && std::abs(Rest(1)) < kPadAxisReleased;
        return now;
    }
    const RawPadInput (&inputs() const)[kPadStepCount] { return inputs_; }
    bool any() const {
        return std::any_of(std::begin(inputs_), std::end(inputs_), [](const RawPadInput &i) { return i.kind != RawPadInput::None; });
    }
    // Leaves this step without an input
    void Skip() {
        if (!done()) {
            step_++;
        }
    }

    // Whether the event is this controller's (it is then the capture's alone). A press moves on to the next step.
    bool Feed(const SDL_Event &event) {
        RawPadInput now;
        bool released = false;
        switch (event.type) {
        case SDL_EVENT_JOYSTICK_BUTTON_DOWN:
        case SDL_EVENT_JOYSTICK_BUTTON_UP:
            if (event.jbutton.which != id_) {
                return false;
            }
            now.kind = RawPadInput::Button;
            now.index = event.jbutton.button;
            released = event.type == SDL_EVENT_JOYSTICK_BUTTON_UP;
            break;
        case SDL_EVENT_JOYSTICK_HAT_MOTION:
            if (event.jhat.which != id_) {
                return false;
            }
            now.kind = RawPadInput::Hat;
            now.index = event.jhat.hat;
            now.value = event.jhat.value;
            released = now.value == 0;
            if (!released && (now.value & (now.value - 1)) != 0) {
                return true;  // (a diagonal, on the way to another direction)
            }
            if (released) {
                if (held_.kind == RawPadInput::Hat && held_.index == now.index) {
                    held_ = RawPadInput();
                }
                return true;
            }
            break;
        case SDL_EVENT_JOYSTICK_AXIS_MOTION: {
            if (event.jaxis.which != id_) {
                return false;
            }
            const int axis = event.jaxis.axis;
            const int rest = Rest(axis);
            const int away = event.jaxis.value - rest;
            now.kind = RawPadInput::Axis;
            now.index = axis;
            now.value = away < 0 ? -1 : 1;
            now.full = step_ >= kPadDirections && rest < -kPadAxisPressed && away > 0;
            if (std::abs(away) < kPadAxisReleased) {
                if (held_.kind == RawPadInput::Axis && held_.index == axis) {
                    held_ = RawPadInput();
                }
                return true;
            }
            if (std::abs(away) < kPadAxisPressed) {
                return true;
            }
            if (step_ < kPadDirections && std::abs(rest) > kPadAxisPressed) {
                // (a lever that was said to rest at its far end: it is pressed only at the other, and rests in the middle)
                if (std::abs(event.jaxis.value) < kPadAxisPressed) {
                    return true;
                }
                rest_[static_cast<size_t>(axis)] = 0;
            }
            break;
        }
        default:
            return false;
        }
        if (released) {
            if (held_ == now) {
                held_ = RawPadInput();
            }
            return true;
        }
        if (done() || held_ == now) {
            return true;
        }
        for (const RawPadInput &taken : inputs_) {
            if (taken == now) {
                held_ = now;  // (not again, and not until it is let go)
                return true;
            }
        }
        inputs_[order_[static_cast<size_t>(step_++)].step] = now;
        held_ = now;
        return true;
    }

  private:
    // Where the axis rests: one said to be at its far end is in the middle if SDL has found so since
    int Rest(int axis) {
        if (axis < 0 || axis >= static_cast<int>(rest_.size())) {
            return 0;
        }
        int &rest = rest_[static_cast<size_t>(axis)];
        if (std::abs(rest) > kPadAxisPressed) {
            SDL_Joystick *joystick = SDL_GetJoystickFromID(id_);
            Sint16 first = 0;
            if (joystick && SDL_GetJoystickAxisInitialState(joystick, axis, &first) && std::abs(first) < kPadAxisReleased) {
                rest = first;
            }
        }
        return rest;
    }

    SDL_JoystickID id_ = 0;
    std::vector<int> rest_;
    PadOther other_;
    int step_ = 0;
    std::vector<PadAsk> order_ = PadAskOrder();  // (always kPadStepCount long, the directions first)
    RawPadInput held_;  // the input pressed last, until it is let go
    RawPadInput inputs_[kPadStepCount];
};

}  // namespace recomp
