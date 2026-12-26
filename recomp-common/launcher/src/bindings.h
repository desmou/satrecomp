// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
//
// Which key and which gamepad button does what, for each player: the launcher's Controllers page writes the
// player's choices to settings.ini and the game reads them. Both include this file (it needs only SDL3) and
// hand it the port's table of actions; nothing else here is about a system.
//
//   [keyboard1]         a key by SDL's name for it ("Up", "A", "Return"), or "none"
//   up = Up
//   [gamepad1]          a button or a trigger by SDL's name ("a", "leftshoulder", "righttrigger"), a stick's way
//   lp = x              ("-righty" the right stick up, "+rightx" right: src/pad_input.h), or "none"
//
// (and [keyboard2], [gamepad2] for player 2, and so on for a port with more players). What is not in the file
// is as the table's usual layout has it.
//
// Which gamepad is which player's (the Controllers page's Connected list):
//
//   [controllers]       a gamepad (PadIdentity) = the player it is (1 to 4), "none" (nobody's) or "auto"
//   <GUID> = 1           (SDL's GUID for the gamepad: 32 hex digits)
//   <GUID>-2 = 2         (the second one of that kind connected)
//
// A gamepad not listed, or "auto", goes to the first player who has none, in the order they were connected; one
// chosen for a player who is not connected leaves that player to the automatic ones. So with nothing chosen the
// first gamepad is player 1's, the second player 2's, and so on (as it always was), and a Steam Deck's own controls
// can be "none" or a later player, so two gamepads plugged into it play each other.
//
// A game reads the file once when it starts (LoadBindings) and from then on looks only at the table in
// memory: nothing is looked up by name while playing.
#pragma once

#include <SDL3/SDL.h>

// (beside launcher/ in a port's copy of recomp-common; in recomp-common itself, in src/)
#if __has_include("../../pad_input.h")
#include "../../pad_input.h"
#else
#include "../../src/pad_input.h"
#endif

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace recomp {

inline constexpr int kBindPlayers = 2;    // how many players a table has unless it says
inline constexpr int kBindMaxPlayers = 4; // ... and the most it can say
inline constexpr int kBindMaxActions = 32;

// A gamepad's button, or one of its triggers, or one way of a stick, or nothing. Read with PadInputHeld.
struct PadInput {
    int button = -1; // SDL_GamepadButton
    int axis = -1;   // SDL_GamepadAxis (a trigger), or a stick's way (pad_input.h's StickInput)
    bool operator==(const PadInput &other) const { return button == other.button && axis == other.axis; }
    bool operator!=(const PadInput &other) const { return !(*this == other); }
};

// Something that can be bound: its name in settings.ini, what the launcher calls it, and the usual layout
// (each player's key and gamepad input when nothing is chosen)
struct BindAction {
    const char *name;
    const char *title;
    SDL_Scancode key[kBindMaxPlayers]; // (players a table lists none for: no key, no gamepad input)
    PadInput pad[kBindMaxPlayers];
};

// A port's actions (at most kBindMaxActions) and how many players have them (1 to kBindMaxPlayers)
struct BindTable {
    const BindAction *actions = nullptr;
    int count = 0;
    int players = kBindPlayers;
};

struct Bindings {
    SDL_Scancode key[kBindMaxPlayers][kBindMaxActions];
    PadInput pad[kBindMaxPlayers][kBindMaxActions];
};

// The layout with nothing chosen
inline Bindings DefaultBindings(const BindTable &table) {
    Bindings b{};
    for (int player = 0; player < kBindMaxPlayers; player++) {
        for (int action = 0; action < kBindMaxActions; action++) {
            const bool has = action < table.count && player < table.players;
            b.key[player][action] = has ? table.actions[action].key[player] : SDL_SCANCODE_UNKNOWN;
            b.pad[player][action] = has ? table.actions[action].pad[player] : PadInput{};
        }
    }
    return b;
}

// --- as text, for settings.ini ---

inline std::string KeyText(SDL_Scancode key) {
    const char *name = key == SDL_SCANCODE_UNKNOWN ? "" : SDL_GetScancodeName(key);
    return name && *name ? name : "none";
}
inline SDL_Scancode KeyFromText(const std::string &text) {
    return text == "none" ? SDL_SCANCODE_UNKNOWN : SDL_GetScancodeFromName(text.c_str());
}
inline std::string PadText(PadInput input) {
    const char *button = input.button >= 0 ? SDL_GetGamepadStringForButton(static_cast<SDL_GamepadButton>(input.button)) : nullptr;
    const std::string name = button ? button : input.button < 0 && input.axis >= 0 ? PadAxisText(input.axis) : "";
    return name.empty() ? "none" : name;
}
inline PadInput PadFromText(const std::string &text) {
    PadInput input;
    if (text != "none") {
        input.button = SDL_GetGamepadButtonFromString(text.c_str());
        if (input.button < 0) {
            input.axis = PadAxisFromText(text);
        }
    }
    return input;
}
inline std::string BindingSection(bool gamepad, int player) {
    return (gamepad ? "gamepad" : "keyboard") + std::to_string(player + 1);
}

// One line of settings.ini taken in: `section` is the heading it is under
inline void ApplyBinding(Bindings &b, const BindTable &table, const std::string &section, const std::string &name, const std::string &value) {
    for (int player = 0; player < table.players; player++) {
        for (int gamepad = 0; gamepad < 2; gamepad++) {
            if (section != BindingSection(gamepad, player)) {
                continue;
            }
            for (int action = 0; action < table.count; action++) {
                if (name == table.actions[action].name) {
                    if (gamepad) {
                        b.pad[player][action] = PadFromText(value);
                    } else if (value == "none" || KeyFromText(value) != SDL_SCANCODE_UNKNOWN) {
                        b.key[player][action] = KeyFromText(value);
                    }
                }
            }
        }
    }
}

// Each line of settings.ini, with the heading it is under (nothing, when there is no file)
template <typename Line> inline void ReadSettingsLines(const std::string &settingsPath, Line line_of) {
    // (the path is UTF-8: by its wide name on Windows, where a folder with an accent is not in the system's code page)
#ifdef __cpp_char8_t
    std::ifstream file(std::filesystem::path(std::u8string(settingsPath.begin(), settingsPath.end())));
#else
    std::ifstream file(std::filesystem::u8path(settingsPath));
#endif
    std::string line, section;
    auto trim = [](std::string text) {
        const size_t first = text.find_first_not_of(" \t\r"), last = text.find_last_not_of(" \t\r");
        return first == std::string::npos ? std::string() : text.substr(first, last - first + 1);
    };
    while (std::getline(file, line)) {
        line = trim(line);
        const size_t equals = line.find('=');
        if (!line.empty() && line[0] == '[') {
            section = line.substr(1, line.find(']') - 1);
        } else if (equals != std::string::npos) {
            line_of(section, trim(line.substr(0, equals)), trim(line.substr(equals + 1)));
        }
    }
}

// The player's choices from settings.ini (the usual layout where it says nothing, or there is no file)
inline Bindings LoadBindings(const std::string &settingsPath, const BindTable &table) {
    Bindings b = DefaultBindings(table);
    ReadSettingsLines(settingsPath, [&](const std::string &section, const std::string &name, const std::string &value) {
        ApplyBinding(b, table, section, name, value);
    });
    return b;
}

// Some player has this gamepad input bound (then it does not also do what it does otherwise while playing)
inline bool PadInputBound(const Bindings &b, const BindTable &table, PadInput input) {
    for (int player = 0; player < table.players; player++) {
        for (int action = 0; action < table.count; action++) {
            if (b.pad[player][action] == input) {
                return true;
            }
        }
    }
    return false;
}

// This button, trigger or stick's way is held on this gamepad now (nullptr: no)
inline bool PadInputHeld(SDL_Gamepad *pad, PadInput input) {
    return pad && ((input.button >= 0 && SDL_GetGamepadButton(pad, static_cast<SDL_GamepadButton>(input.button))) ||
                   PadAxisHeld(pad, input.axis));
}

// This player has this gamepad input bound
inline bool PlayerHasInput(const Bindings &b, const BindTable &table, int player, PadInput input) {
    for (int action = 0; player >= 0 && player < table.players && action < table.count; action++) {
        if (b.pad[player][action] == input) {
            return true;
        }
    }
    return false;
}

// --- the left stick ---
//
// A game reads the left stick besides the bindings: it moves the player with nothing chosen (LeftStickHeld). A way of it
// the player has given to an action does that alone; the others go on moving (so a stick turned a quarter, for a screen
// held upright, is its four ways given to the four directions).
//
// Pushed the way a direction waiting for its button asks for, it is that direction already: the Controllers page and a
// game's Set up buttons say so and leave the binding as it is, so that the d-pad goes on working beside it (an arcade
// stick whose lever SDL reads as that stick has no d-pad button to give). Any other way is given as a button is. To make
// such a lever the d-pad itself, everywhere, there is the Controllers page's Set up buttons (pad_setup.h).

struct StickHeld {
    bool up = false, down = false, left = false, right = false;
};
// The directions this player's left stick moves now: the ways pushed that are not bound to something
inline StickHeld LeftStickHeld(SDL_Gamepad *pad, const Bindings &b, const BindTable &table, int player) {
    auto held = [&](SDL_GamepadAxis axis, bool positive) {
        const int way = StickInput(axis, positive);
        return PadAxisHeld(pad, way) && !PlayerHasInput(b, table, player, {-1, way});
    };
    return {held(SDL_GAMEPAD_AXIS_LEFTY, false), held(SDL_GAMEPAD_AXIS_LEFTY, true), held(SDL_GAMEPAD_AXIS_LEFTX, false),
            held(SDL_GAMEPAD_AXIS_LEFTX, true)};
}

// The stick's way `input` (StickInput) moves this player as the action at `action` says already: the left stick's own way
// for that direction, not given to anything else
inline bool StickMovesAlready(const Bindings &b, const BindTable &table, int player, int action, int input) {
    if (action < 0 || action >= table.count || !IsStickInput(input) || PlayerHasInput(b, table, player, {-1, input})) {
        return false;
    }
    const SDL_GamepadAxis axis = StickInputAxis(input);
    const bool positive = StickInputPositive(input);
    const char *way = axis == SDL_GAMEPAD_AXIS_LEFTX   ? (positive ? "right" : "left")
                      : axis == SDL_GAMEPAD_AXIS_LEFTY ? (positive ? "down" : "up")
                                                       : nullptr;
    return way && std::strcmp(table.actions[action].name, way) == 0;
}

// --- quitting to the launcher ---
//
// Every port's table ends with this action: one key or button that quits the game, as the menu's Quit game does (so
// the launcher is back, or, run without it, the game simply ends). Nothing has it until a player gives it one on the
// Controllers page: a key or button that quit by itself would end a game by accident.
//   [gamepad1]
//   quit = back
inline constexpr BindAction kQuitAction = {"quit", "Quit to launcher", {}, {}};

// Its place in a table (-1: the table has none)
inline int QuitActionOf(const BindTable &table) {
    for (int action = 0; action < table.count; action++) {
        if (std::strcmp(table.actions[action].name, kQuitAction.name) == 0) {
            return action;
        }
    }
    return -1;
}

// An action's place in a table, by its name (-1: the table has none)
inline int ActionNamed(const BindTable &table, const char *name) {
    for (int action = 0; action < table.count; action++) {
        if (std::strcmp(table.actions[action].name, name) == 0) {
            return action;
        }
    }
    return -1;
}

// Some player holds the action at `action` (a place in the table; -1: never) now: a key of theirs (`keys`:
// SDL_GetKeyboardState's, `keyCount` long; nullptr: no keyboard), or a button, trigger or stick of their own gamepad
// (`pads`: each player's, as AssignPads gives them; nullptr: none)
inline bool ActionHeld(const Bindings &b, const BindTable &table, int action, const bool *keys, int keyCount, SDL_Gamepad *const *pads);

// Some player holds Quit to launcher now (as ActionHeld)
inline bool QuitHeld(const Bindings &b, const BindTable &table, const bool *keys, int keyCount, SDL_Gamepad *const *pads) {
    return ActionHeld(b, table, QuitActionOf(table), keys, keyCount, pads);
}

inline bool ActionHeld(const Bindings &b, const BindTable &table, int action, const bool *keys, int keyCount, SDL_Gamepad *const *pads) {
    if (action < 0) {
        return false;
    }
    for (int player = 0; player < table.players && player < kBindMaxPlayers; player++) {
        const SDL_Scancode key = b.key[player][action];
        if (keys && key != SDL_SCANCODE_UNKNOWN && key < keyCount && keys[key]) {
            return true;
        }
        if (PadInputHeld(pads ? pads[player] : nullptr, b.pad[player][action])) {
            return true;
        }
    }
    return false;
}

// Its press: true once, as it goes down. Held when the game starts (the button that started it, say) is no press
// until let go. (Open the menu's too.)
struct QuitPress {
    bool held = true;
    bool Step(bool now) {
        const bool pressed = now && !held;
        held = now;
        return pressed;
    }
};

// --- opening the in-game menu ---
//
// A key or button of the player's choosing that opens and closes the in-game menu, besides Esc, F1 and the gamepad's
// (menu_buttons.h): one on an arcade cabinet's panel, say, whose encoder gives its buttons as keys or as a gamepad's.
// A port's table has it before Quit to launcher; nothing has it until a player gives it one. It is the player's to
// choose one the game does not use: the game still sees it too.
//   [keyboard1]
//   menu = 6
inline constexpr BindAction kMenuAction = {"menu", "Open the menu", {}, {}};

// Some player holds Open the menu now (as ActionHeld)
inline bool MenuActionHeld(const Bindings &b, const BindTable &table, const bool *keys, int keyCount, SDL_Gamepad *const *pads) {
    return ActionHeld(b, table, ActionNamed(table, kMenuAction.name), keys, keyCount, pads);
}

// --- save states without the menu ---
//
// Save state, Load state and the slot before or after, from a key or button of the player's choosing (a port's table
// has them before Quit to launcher; nothing on a gamepad until a player gives them one, since a gamepad has no buttons
// to spare): the menu's Save state, Load state and Slot, in the game. The port does the same as for the menu's, and
// says which slot it is now (Menu::SlotLine).
//   [gamepad1]
//   state_slot_next = dpright      (a button the game does not use, or a back paddle Steam Input gives one)
inline constexpr BindAction kStateActions[] = {
    {"state_save", "Save state", {}, {}},
    {"state_load", "Load state", {}, {}},
    {"state_slot_prev", "Save-state slot before", {}, {}},
    {"state_slot_next", "Save-state slot after", {}, {}},
};
inline constexpr int kStateActionCount = static_cast<int>(sizeof(kStateActions) / sizeof(kStateActions[0]));
enum StatePress : unsigned { kStateSave = 1, kStateLoad = 2, kStateSlotPrev = 4, kStateSlotNext = 8 };

// Their presses: each true once, as it goes down (held when the game starts: no press until let go), as kState... bits
struct StatePresses {
    bool held[kStateActionCount] = {true, true, true, true};
    unsigned Step(const Bindings &b, const BindTable &table, const bool *keys, int keyCount, SDL_Gamepad *const *pads) {
        unsigned pressed = 0;
        for (int i = 0; i < kStateActionCount; i++) {
            const bool now = ActionHeld(b, table, ActionNamed(table, kStateActions[i].name), keys, keyCount, pads);
            pressed |= now && !held[i] ? 1u << i : 0;
            held[i] = now;
        }
        return pressed;
    }
};

// --- which gamepad is which player's ---

inline constexpr const char *kPadPlayersSection = "controllers";
inline constexpr int kPadAuto = -1;   // given to the first player without one
inline constexpr int kPadNobody = -2; // nobody's: it plays nothing

// A connected gamepad as settings.ini names it: its kind (SDL's GUID, the same each time it is plugged in), and,
// for the second of a kind connected and so on, its place among them ("-2"). (Two of the same gamepad are told apart
// only by the order they were connected in; under Steam every gamepad is a Steam one, in Steam's own order.)
inline std::string PadIdentity(SDL_JoystickID id) {
    int count = 0;
    SDL_JoystickID *all = SDL_GetGamepads(&count);
    const SDL_GUID guid = SDL_GetGamepadGUIDForID(id);
    int same = 0;
    for (int i = 0; all && i < count && all[i] != id; i++) {
        const SDL_GUID other = SDL_GetGamepadGUIDForID(all[i]);
        same += std::memcmp(other.data, guid.data, sizeof guid.data) == 0;
    }
    SDL_free(all);
    char text[33];
    SDL_GUIDToString(guid, text, sizeof text);
    return same == 0 ? std::string(text) : std::string(text) + "-" + std::to_string(same + 1);
}

// What [controllers] says: each gamepad named there, and the player it is (0 to 3), kPadAuto or kPadNobody
struct PadChoices {
    std::map<std::string, int> player;
    int of(const std::string &identity) const {
        auto it = player.find(identity);
        return it == player.end() ? kPadAuto : it->second;
    }
};

inline std::string PadChoiceText(int player) {
    return player == kPadNobody ? "none" : player >= 0 ? std::to_string(player + 1) : "auto";
}
inline int PadChoiceFromText(const std::string &text) {
    if (text == "none") {
        return kPadNobody;
    }
    const int number = std::atoi(text.c_str());
    return number >= 1 && number <= kBindMaxPlayers ? number - 1 : kPadAuto;
}

inline PadChoices LoadPadChoices(const std::string &settingsPath) {
    PadChoices choices;
    ReadSettingsLines(settingsPath, [&](const std::string &section, const std::string &name, const std::string &value) {
        if (section == kPadPlayersSection && !name.empty()) {
            choices.player[name] = PadChoiceFromText(value);
        }
    });
    return choices;
}

// Each player's gamepad (nobody's: -1) from the connected ones, in the order they were connected (`identities`,
// PadIdentity's): those chosen for a player are that player's (the first, if two were chosen for one), and the rest
// go in order to the players who have none. `players` is how many there are (at most kBindMaxPlayers). An empty
// identity is an empty seat (a game that keeps a let-go gamepad's place for it): it takes an automatic place, so the
// players after it keep theirs, and that player plays nothing until it is back.
inline void AssignPads(const PadChoices &choices, const std::vector<std::string> &identities, int players, int out[kBindMaxPlayers]) {
    for (int player = 0; player < kBindMaxPlayers; player++) {
        out[player] = -1;
    }
    players = players < kBindMaxPlayers ? players : kBindMaxPlayers;
    const int count = static_cast<int>(identities.size());
    std::vector<int> chosen(identities.size());
    for (int i = 0; i < count; i++) {
        int &player = chosen[static_cast<size_t>(i)];
        player = identities[static_cast<size_t>(i)].empty() ? kPadAuto : choices.of(identities[static_cast<size_t>(i)]);
        if (player >= 0 && player < players && out[player] < 0) {
            out[player] = i;
        } else if (player >= 0) {
            player = kPadAuto; // (its player has one, or the game has no such player)
        }
    }
    for (int i = 0, player = 0; i < count; i++) {
        if (chosen[static_cast<size_t>(i)] != kPadAuto) {
            continue;
        }
        while (player < players && out[player] >= 0) {
            player++;
        }
        if (player < players) {
            out[player] = i;
        }
    }
}

// The same for SDL's gamepads by id
inline void AssignPads(const PadChoices &choices, const SDL_JoystickID *ids, int count, int players, int out[kBindMaxPlayers]) {
    std::vector<std::string> identities;
    for (int i = 0; i < count; i++) {
        identities.push_back(PadIdentity(ids[i]));
    }
    AssignPads(choices, identities, players, out);
}

// The same for a game's open gamepads, in the order they were connected (nullptr: an empty seat): each player's (or
// nullptr). A game calls it when one is connected or let go, not every frame (it asks SDL for every gamepad's GUID).
inline void AssignPads(const PadChoices &choices, SDL_Gamepad *const *open, int count, int players, SDL_Gamepad *out[kBindMaxPlayers]) {
    std::vector<std::string> identities;
    for (int i = 0; i < count; i++) {
        identities.push_back(open[i] ? PadIdentity(SDL_GetGamepadID(open[i])) : std::string());
    }
    int index[kBindMaxPlayers];
    AssignPads(choices, identities, players, index);
    for (int player = 0; player < kBindMaxPlayers; player++) {
        out[player] = index[player] >= 0 ? open[index[player]] : nullptr;
    }
}

} // namespace recomp
