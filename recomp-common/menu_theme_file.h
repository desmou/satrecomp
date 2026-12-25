// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
//
// The menu's colours (menu_theme.h) in files: a port calls KeepTheme once, when it knows its settings.ini, and its menus
// have the cog. Beside the launcher's launcher.ini (which the launcher names in RECOMP_LAUNCHER_INI), so that every game
// of a collection has the same; beside settings.ini for a game started without a launcher:
//
//   menu_theme.ini       the choice: [menu] theme = ember (menu_theme.h's ids; "file:Name.json"; custom), and the player's
//                        own colours, [custom] accent = #FF8A4C .. (menu_theme.h's kRoleInfo has the keys)
//   menu_themes/*.json   the player's themes, written by the menu's Export or put there; each is in the menu's list
//
//   {
//     "format": "recomp-menu-theme",
//     "version": 1,
//     "name": "My theme",
//     "colors": { "accent": "#FF8A4C", "background": "#1A1210", "text": "#F4E9E2", ... }
//   }
//
// The same file does in any port with this menu. A colour it does not have is mixed from its accent, background and text,
// so those three make a theme; a key this build does not know is passed over.
//
// A file of its own, not launcher.ini: the launcher holds that while a game runs, and would write over a change made to
// it. Header only; needs settings.cpp.
#pragma once

#include "menu_theme.h"
#include "settings.h"
#if __has_include("launcher/src/json.h")
#include "launcher/src/json.h" // (a port's copy)
#else
#include "../launcher/src/json.h"
#endif

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

namespace recomp {

namespace theme {
    constexpr const char *kFormat = "recomp-menu-theme";
    constexpr size_t kMostBytes = 65536, kMostFiles = 200, kLongestName = 40;

    // A path as UTF-8 text and back, in C++17 and C++20 alike
    inline std::string Utf8(const std::filesystem::path &path) {
        const auto text = path.u8string();
        return std::string(text.begin(), text.end());
    }
    inline std::filesystem::path PathOf(const std::string &utf8) {
#if defined(__cpp_char8_t)
        return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
#else
        return std::filesystem::u8path(utf8);
#endif
    }

    inline Choice Load(const std::filesystem::path &file) {
        Ini ini(file);
        ini.load();
        Choice choice;
        if (const std::string id = ini.get("menu", "theme"); !id.empty()) {
            choice.id = id;
        }
        for (size_t r = 0; r < kRoles; r++) {
            ParseHex(ini.get("custom", kRoleInfo[r].key), choice.custom[r]);
        }
        return choice;
    }
    inline bool Save(const std::filesystem::path &file, const Choice &choice) {
        Ini ini(file);
        ini.load();
        ini.set("menu", "theme", choice.id);
        for (size_t r = 0; r < kRoles; r++) {
            ini.set("custom", kRoleInfo[r].key, Hex(choice.custom[r]));
        }
        return ini.save();
    }

    inline std::string ToJson(const std::string &name, const Colours &colours) {
        std::string quoted;
        for (const char c : name) {
            if (c == '"' || c == '\\') {
                quoted += '\\';
            }
            if (static_cast<unsigned char>(c) >= 0x20) {
                quoted += c;
            }
        }
        std::string out = std::string("{\n  \"format\": \"") + kFormat + "\",\n  \"version\": 1,\n  \"name\": \"" + quoted + "\",\n  \"colors\": {\n";
        for (size_t r = 0; r < kRoles; r++) {
            out += std::string("    \"") + kRoleInfo[r].key + "\": \"" + Hex(colours[r]) + (r + 1 < kRoles ? "\",\n" : "\"\n");
        }
        return out + "  }\n}\n";
    }
    // False for what is not a theme: not JSON, another format, a colour that is none, no accent, background or text
    inline bool FromJson(const std::string &text, std::string &name, Colours &colours) {
        launcher::Json json;
        if (text.size() > kMostBytes || !launcher::JsonReader(text).read(json) || json["format"].text != kFormat) {
            return false;
        }
        const launcher::Json &given = json["colors"];
        Color three[3];
        for (size_t r = 0; r < 3; r++) { // (kAccent, kBackground, kText)
            if (!ParseHex(given[kRoleInfo[r].key].text, three[r])) {
                return false;
            }
        }
        Colours all = Derive(three[kAccent], three[kBackground], three[kText]);
        for (size_t r = 0; r < kRoles; r++) {
            const std::string &one = given[kRoleInfo[r].key].text;
            if (!one.empty() && !ParseHex(one, all[r])) {
                return false;
            }
        }
        name.clear();
        for (const char c : json["name"].text) {
            if (static_cast<unsigned char>(c) >= 0x20 && c != 0x7F) {
                name += c;
            }
        }
        if (name.size() > kLongestName) { // (at a character's start)
            size_t end = kLongestName;
            while (end && (static_cast<unsigned char>(name[end]) & 0xC0) == 0x80) {
                end--;
            }
            name.resize(end);
        }
        colours = all;
        return true;
    }

    inline bool ReadTheme(const std::filesystem::path &file, Theme &to) {
        std::error_code error;
        if (!std::filesystem::is_regular_file(file, error) || std::filesystem::file_size(file, error) > kMostBytes || error) {
            return false;
        }
        std::ifstream in(file, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (!FromJson(text, to.name, to.colours)) {
            return false;
        }
        if (to.name.empty()) {
            to.name = Utf8(file.stem());
        }
        to.id = "file:" + Utf8(file.filename());
        return true;
    }

    // The themes of a folder's .json files, by file name; what is not a theme is passed over
    inline std::vector<Theme> ScanFolder(const std::filesystem::path &folder) {
        std::vector<std::filesystem::path> files;
        std::error_code error;
        for (std::filesystem::directory_iterator at(folder, error), end; !error && at != end && files.size() < kMostFiles; at.increment(error)) {
            if (at->path().extension() == ".json") {
                files.push_back(at->path());
            }
        }
        std::sort(files.begin(), files.end());
        std::vector<Theme> themes;
        for (const std::filesystem::path &file : files) {
            if (Theme one; ReadTheme(file, one)) {
                themes.push_back(std::move(one));
            }
        }
        return themes;
    }

    // A theme written into the folder under its name, never over a file that is there ("My theme 2.json"): the file's
    // name, "" when it could not be
    inline std::string WriteTheme(const std::filesystem::path &folder, const std::string &name, const Colours &colours) {
        std::error_code error;
        std::filesystem::create_directories(folder, error);
        std::string plain;
        for (const char c : name) { // (what a file's name may be on every system)
            plain += static_cast<unsigned char>(c) < 0x20 || std::string("<>:\"/\\|?*.").find(c) != std::string::npos ? '-' : c;
        }
        if (plain.empty()) {
            plain = "Theme";
        }
        for (int n = 1; n < 1000; n++) {
            const std::string said = n == 1 ? "" : " " + std::to_string(n);
            const std::filesystem::path file = folder / PathOf(plain + said + ".json");
            if (std::filesystem::exists(file, error)) {
                continue;
            }
            std::ofstream out(file, std::ios::binary);
            out << ToJson(name + said, colours);
            return out.flush() ? plain + said + ".json" : "";
        }
        return "";
    }

    inline std::filesystem::path FolderFor(const std::string &settingsPath) {
        const char *launcher = std::getenv("RECOMP_LAUNCHER_INI");
        return PathOf(launcher && *launcher ? std::string(launcher) : settingsPath).parent_path();
    }
} // namespace theme

// The menus' cog, with the choice kept from before and kept from now on, and the player's themes. `openFolder` shows a
// folder on the desktop (menu_sdl.h's OpenFolder); without it that row is left out. No settings file (a check, a run that
// is to leave nothing behind): a choice for this run alone, and no files.
inline void KeepTheme(const std::string &settingsPath, std::function<bool(const std::string &folder)> openFolder = nullptr) {
    if (settingsPath.empty()) {
        theme::Offer({}, {});
        return;
    }
    const std::filesystem::path file = theme::FolderFor(settingsPath) / "menu_theme.ini", folder = theme::FolderFor(settingsPath) / "menu_themes";
    theme::Files files;
    files.keep = [file](const theme::Choice &choice) { theme::Save(file, choice); };
    files.scan = [folder] { return theme::ScanFolder(folder); };
    files.write = [folder](const std::string &name, const theme::Colours &colours) { return theme::WriteTheme(folder, name, colours); };
    files.take = [folder](const std::string &path) -> std::string {
        theme::Theme one;
        if (!theme::ReadTheme(theme::PathOf(path), one)) {
            return "";
        }
        // (one that is there already, its colours the same under the same name: that one)
        for (const theme::Theme &have : theme::ScanFolder(folder)) {
            if (have.name == one.name && theme::Same(have.colours, one.colours)) {
                return have.id;
            }
        }
        const std::string made = theme::WriteTheme(folder, one.name, one.colours);
        return made.empty() ? "" : "file:" + made;
    };
    if (openFolder) {
        files.open = [folder, openFolder] {
            std::error_code error;
            std::filesystem::create_directories(folder, error);
            return openFolder(theme::Utf8(folder));
        };
    }
    theme::Offer(theme::Load(file), std::move(files));
}

} // namespace recomp
