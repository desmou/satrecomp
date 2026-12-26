// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
//
// Controllers SDL doesn't know as gamepads (cps2recomp issue #213: an arcade panel that isn't an XInput one).
// A port only opens gamepads, and a controller SDL has no mapping for is only a joystick to it, so it was never
// seen. A gamecontrollerdb.txt, in SDL_GameControllerDB's form (https://github.com/mdqinc/SDL_GameControllerDB: a
// line for each controller, "GUID,name,a:b0,b:b1,...,platform:Windows,"), gives SDL the mappings for more of them.
// AddGamepadMappings, called once SDL's gamepads are started, reads that file from each folder given (beside the
// program, the player's folder), a later one's mapping winning over an earlier one's for the same controller.
// SDL takes only the lines for the system it runs on. A port's launcher and game call it with the same folders.
//
// A controller still unknown after that (most often an arcade stick or panel in DirectInput mode, which MAME and
// Fightcade read as a plain joystick) is given a generic mapping by MapUnknownJoystick, so it shows up as a gamepad
// all the same: the buttons in the usual DirectInput order (b0 Square/X, b1 Cross/A, b2 Circle/B, b3 Triangle/Y,
// b4 L1, b5 R1, b6 L2, b7 R2, b8 Select, b9 Start, b10 L3, b11 R3, b12 Home), the hat as the d-pad, the first two
// axes as the left stick. A port calls MapUnknownJoysticks once its gamepads are started (after AddGamepadMappings)
// and MapUnknownJoystick on every SDL_EVENT_JOYSTICK_ADDED, treating a true as a gamepad added (SDL may not send
// SDL_EVENT_GAMEPAD_ADDED for a mapping added after the joystick came). The buttons can be set by pressing
// each one on the launcher's Controllers page (pad_setup.h).
#pragma once

#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_joystick.h>
#include <SDL3/SDL_log.h>
#include <SDL3/SDL_platform.h>

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace recomp {

constexpr const char *kGamepadMappingsFile = "gamecontrollerdb.txt";

// Controllers whose mapping in SDL (3.4.16, SDL_gamepad_db.h) is wrong, as they should be. Windows only.
//   Akishop PS360+ (an arcade stick's board): its lever is the d-pad or the left stick, as its player set it. SDL's has no
//   left stick (no directions at all then), and gives Down as Down and Right ("leftx:h0.4").
struct CorrectedMapping {
    Uint16 vendor, product;  // (its USB ids)
    const char *layout;      // (the mapping's line after its GUID)
};
constexpr CorrectedMapping kCorrectedWindowsMappings[] = {
    {0x0010, 0x0082, "PS360+,a:b1,b:b2,back:b8,dpdown:h0.4,dpleft:h0.8,dpright:h0.2,dpup:h0.1,guide:b12,"
     "leftshoulder:b4,lefttrigger:b6,leftx:a0,lefty:a1,rightshoulder:b5,righttrigger:b7,start:b9,x:b0,y:b3,"},
};

// SDL's GUID for a USB controller: the bus (3), its name's CRC, vendor, 0, product, 0, version, 0, each low byte first.
// A mapping without a CRC and a version is for every one of them.
inline std::string UsbPadGuid(Uint16 vendor, Uint16 product, Uint16 crc = 0, Uint16 version = 0) {
    std::string guid;
    for (const Uint16 part : {Uint16(3), crc, vendor, Uint16(0), product, Uint16(0), version, Uint16(0)}) {
        for (const int byte : {part & 0xFF, part >> 8}) {
            guid += "0123456789abcdef"[byte >> 4];
            guid += "0123456789abcdef"[byte & 15];
        }
    }
    return guid;
}

// (SDL_AddGamepadMapping takes a line for any system, so the system is asked about here)
inline void AddCorrectedMappings(const char *platform = SDL_GetPlatform()) {
    if (std::strcmp(platform, "Windows") != 0) {
        return;
    }
    for (const CorrectedMapping &pad : kCorrectedWindowsMappings) {
        if (SDL_AddGamepadMapping((UsbPadGuid(pad.vendor, pad.product) + "," + pad.layout).c_str()) < 0) {
            SDL_Log("corrected controller mapping: %s", SDL_GetError());
        }
    }
}

// The mappings added from the folders' files (a file named twice is read once; one SDL couldn't read is logged), after
// the corrected ones, so a player's own wins over those
inline int AddGamepadMappings(const std::vector<std::filesystem::path> &folders) {
    AddCorrectedMappings();
    int added = 0;
    std::vector<std::filesystem::path> read;
    for (const std::filesystem::path &folder : folders) {
        if (folder.empty()) {
            continue;
        }
        std::error_code error;
        const std::filesystem::path file = folder / kGamepadMappingsFile;
        if (!std::filesystem::is_regular_file(file, error)) {
            continue;
        }
        std::filesystem::path same = std::filesystem::weakly_canonical(file, error);
        if (error) {
            same = file;
        }
        bool again = false;
        for (const std::filesystem::path &before : read) {
            again = again || before == same;
        }
        if (again) {
            continue;
        }
        read.push_back(same);
        const auto name = file.u8string(); // (SDL takes UTF-8)
        const std::string utf8(name.begin(), name.end());
        const int count = SDL_AddGamepadMappingsFromFile(utf8.c_str());
        if (count < 0) {
            SDL_Log("%s: %s", utf8.c_str(), SDL_GetError());
        } else {
            SDL_Log("%s: %d controller mappings", utf8.c_str(), count);
            added += count;
        }
    }
    return added;
}

// The folders a game reads that file from, given its settings.ini: beside the program, the launcher's own folder, where
// the Controllers page's Set up buttons keeps a layout, and the game's. The launcher tells the games it starts where
// its launcher.ini is (RECOMP_LAUNCHER_INI); for a game started without it, the nearest folder above the game's that has
// one. A game that doesn't read them has a controller set up there as SDL knows it, and not as the player set it.
inline std::vector<std::filesystem::path> GamepadMappingFolders(const std::string &settingsPath) {
    auto path = [](const std::string &utf8) { // (UTF-8: by its wide name on Windows)
#ifdef __cpp_char8_t
        return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
#else
        return std::filesystem::u8path(utf8);
#endif
    };
    std::vector<std::filesystem::path> folders;
    if (const char *base = SDL_GetBasePath()) {
        folders.push_back(path(base));
#ifdef __APPLE__
        folders.push_back(path(base) / ".." / "MacOS"); // (an app's: SDL's is its Resources, the launcher's its programs')
#endif
    }
    const std::filesystem::path mine = settingsPath.empty() ? std::filesystem::path() : path(settingsPath).parent_path();
    const char *told = std::getenv("RECOMP_LAUNCHER_INI");
    if (told && *told) {
        folders.push_back(path(told).parent_path());
    } else {
        std::error_code error;
        std::filesystem::path at = mine;
        for (int up = 0; up < 4 && !at.empty(); up++) {
            if (std::filesystem::is_regular_file(at / "launcher.ini", error)) {
                folders.push_back(at);
                break;
            }
            if (at == at.parent_path()) {
                break;
            }
            at = at.parent_path();
        }
    }
    folders.push_back(mine);
    return folders;
}

// The generic mapping for a joystick (empty for one without the buttons and directions a game needs: at least 4
// buttons and a hat or two axes; not every joystick is a pad)
inline std::string GenericPadMapping(SDL_JoystickID id) {
    if (!id) {
        return "";
    }
    SDL_Joystick *joystick = SDL_OpenJoystick(id);
    if (!joystick) {
        return "";
    }
    const int buttons = SDL_GetNumJoystickButtons(joystick);
    const int axes = SDL_GetNumJoystickAxes(joystick);
    const int hats = SDL_GetNumJoystickHats(joystick);
    SDL_CloseJoystick(joystick);
    if (buttons < 4 || (hats < 1 && axes < 2)) {
        return "";
    }
    char guid[33];
    SDL_GUIDToString(SDL_GetJoystickGUIDForID(id), guid, sizeof(guid));
    std::string name = SDL_GetJoystickNameForID(id) ? SDL_GetJoystickNameForID(id) : "";
    for (char &c : name) {
        c = c == ',' ? ' ' : c; // (a comma ends the name in a mapping)
    }
    std::string mapping = std::string(guid) + "," + (name.empty() ? "Joystick" : name);
    static constexpr const char *kButtons[] = {"x", "a", "b", "y", "leftshoulder", "rightshoulder", "lefttrigger",
                                               "righttrigger", "back", "start", "leftstick", "rightstick", "guide"};
    for (int b = 0; b < buttons && b < static_cast<int>(sizeof(kButtons) / sizeof(kButtons[0])); b++) {
        mapping += std::string(",") + kButtons[b] + ":b" + std::to_string(b);
    }
    if (hats > 0) {
        mapping += ",dpup:h0.1,dpright:h0.2,dpdown:h0.4,dpleft:h0.8";
    }
    if (axes >= 2) {
        mapping += ",leftx:a0,lefty:a1";
    }
    return mapping + ",";
}

// A generic mapping for a joystick SDL has none for (true: it is a gamepad now)
inline bool MapUnknownJoystick(SDL_JoystickID id) {
    if (!id || SDL_IsGamepad(id)) {
        return false;
    }
    const std::string mapping = GenericPadMapping(id);
    if (mapping.empty()) {
        return false;
    }
    if (SDL_AddGamepadMapping(mapping.c_str()) < 0) {
        SDL_Log("generic mapping for %s: %s", mapping.substr(0, mapping.find(',')).c_str(), SDL_GetError());
        return false;
    }
    SDL_Log("generic mapping for an unknown controller: %s", mapping.c_str());
    return SDL_IsGamepad(id);
}

// ... for every joystick connected now (how many were mapped)
inline int MapUnknownJoysticks() {
    int count = 0, mapped = 0;
    SDL_JoystickID *ids = SDL_GetJoysticks(&count);
    for (int i = 0; ids && i < count; i++) {
        mapped += MapUnknownJoystick(ids[i]) ? 1 : 0;
    }
    SDL_free(ids);
    return mapped;
}

} // namespace recomp
