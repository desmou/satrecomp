// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
//
// Where a port keeps the player's things (settings, save states, the board's memory, logs). Usually the system's
// folder for them, a folder for each game (SDL_GetPrefPath: ~/Library/Application Support/<name>/ on macOS,
// ~/.local/share/<name>/ on Linux and Steam Deck, %APPDATA%\<name>\ on Windows). Portable mode: with a file named
// portable.txt in the folder the download was unpacked to (beside the launcher; on macOS beside the app, which
// is never written to), they are in user/<name>/ there instead, so the whole thing can go on a drive and be
// carried to another computer. Taking portable.txt away goes back to the system's folders; nothing is moved
// either way. The launcher and the game ask the same question, and so find the same folders. A folder is named by
// FolderName(name), which on Windows leaves out what Windows refuses in a name (X-Men: Children of the Atom is
// X-Men - Children of the Atom there). Nothing here knows of a game or SDL.
#pragma once

#include <cstdlib>
#include <filesystem>
#include <algorithm>
#include <set>
#include <string>
#include <system_error>
#include <vector>

namespace recomp {

constexpr const char *kPortableMarker = "portable.txt";
constexpr const char *kPortableFolder = "user";

// The folder the download was unpacked to, from the folder the program is in: that folder; on macOS the folder
// the app is in (the program is in <name>.app/Contents/MacOS or Resources); the AppImage's folder for a program
// run from one (APPIMAGE, which the AppImage sets: the program itself is in a folder that is gone when it ends).
inline std::filesystem::path InstallFolder(const std::filesystem::path &program_folder) {
    if (const char *appimage = std::getenv("APPIMAGE"); appimage && *appimage) {
        return std::filesystem::path(appimage).parent_path();
    }
    std::filesystem::path folder = program_folder.lexically_normal();
    if (!folder.has_filename() && folder.has_relative_path()) {
        folder = folder.parent_path();  // ("a/b/" is "a/b")
    }
    for (std::filesystem::path at = folder; at.has_relative_path(); at = at.parent_path()) {
        if (at.filename() == "Contents" && at.parent_path().extension() == ".app") {
            return at.parent_path().parent_path();
        }
    }
    return folder;
}

// The folder portable mode keeps the player's folders in (user/ beside portable.txt), or none when it is not on.
inline std::filesystem::path PortableFolder(const std::filesystem::path &program_folder) {
    const std::filesystem::path install = InstallFolder(program_folder);
    std::error_code error;
    return std::filesystem::is_regular_file(install / kPortableMarker, error) ? install / kPortableFolder : std::filesystem::path();
}

#ifdef _WIN32
constexpr bool kWindowsNames = true;
#else
constexpr bool kWindowsNames = false;
#endif

// The name of a player's folder for a game (or a collection) named so. As it is, except on Windows, which refuses
// < > : " / \ | ? * and the control characters in a name, and a name ending in a dot or a space (the folder can't
// be made, and a game started in it doesn't start: error 267): a colon is " -" there, the others are left out.
// Elsewhere the name is kept, so the folders players already have keep theirs.
inline std::string FolderName(const std::string &name, bool windows = kWindowsNames) {
    if (!windows) {
        return name;
    }
    std::string folder;
    for (const char c : name) {
        if (c == ':') {
            folder += " -";
        } else if (static_cast<unsigned char>(c) >= 32 && std::string("<>\"/\\|?*").find(c) == std::string::npos) {
            folder += c;
        }
    }
    while (!folder.empty() && (folder.back() == '.' || folder.back() == ' ')) {
        folder.pop_back();
    }
    return folder.empty() ? "_" : folder;
}

// `folder` with no slash at its end (SDL_GetPrefPath's has one), so that parent_path() is the folder it is in: "a/b/"'s is "a/b"
inline std::filesystem::path NoEndSlash(const std::filesystem::path &folder) {
    return !folder.has_filename() && folder.has_relative_path() ? folder.parent_path() : folder;
}

constexpr const char *kEarlierFolder = "earlier";

namespace detail {
    // (UTF-8 text as a path, in C++17 and in C++20, which has u8path no more)
    inline std::filesystem::path Utf8Path(const std::string &text) {
#ifdef __cpp_char8_t
        return std::filesystem::path(std::u8string(text.begin(), text.end()));
#else
        return std::filesystem::u8path(text);
#endif
    }
    // What is in `from` put into `to`, but nothing over what is there: that stays in `from`
    inline void MoveMissing(const std::filesystem::path &from, const std::filesystem::path &to) {
        namespace fs = std::filesystem;
        std::error_code error;
        std::vector<fs::path> names;
        for (fs::directory_iterator it(from, error), end; !error && it != end; it.increment(error)) {
            names.push_back(it->path().filename());
        }
        for (const fs::path &name : names) {
            std::error_code ignored;
            if (!fs::exists(fs::symlink_status(to / name, ignored))) {
                fs::rename(from / name, to / name, ignored);
            } else if (fs::is_directory(fs::symlink_status(from / name, ignored)) && fs::is_directory(to / name, ignored)) {
                MoveMissing(from / name, to / name);
            }
        }
        fs::remove(from, error);  // (only when it is empty)
    }
}  // namespace detail

// A collection's game's folder, `<collection>/Games/<name>`: so the system's folder holds one folder for the whole
// collection and not one for each of its games. Nothing makes it until the game is played or set up. A game's folder
// beside the collection's (`<name>` there: where the launchers before kept it) is moved in, once; if it can't be, it is
// used where it is.
// Where both are there (launchers of December 2026 did not find the one beside, and began anew), they are made one, and
// nothing is lost or written over: a game not played since (no saves, no logs) has its earlier folder back, else the
// earlier folder's saves, states, videos and the rest that the new one has not got are put into it. Of a file both
// have, the one not used is kept in `earlier/` in the game's folder.
inline std::filesystem::path CollectionGameFolder(const std::filesystem::path &collection_folder, const std::string &name) {
    namespace fs = std::filesystem;
    const fs::path collection = NoEndSlash(collection_folder), leaf = detail::Utf8Path(FolderName(name));
    const fs::path folder = collection / "Games" / leaf, before = collection.parent_path() / leaf;
    std::error_code error;
    if (before == collection || !fs::is_directory(before, error)) {
        return folder;
    }
    if (!fs::exists(folder, error)) {
        fs::create_directories(folder.parent_path(), error);
        fs::rename(before, folder, error);
        return error ? before : folder;
    }
    if (fs::exists(folder / kEarlierFolder, error)) {
        return folder;  // (made one already: this one is not the launcher's)
    }
    if (!fs::exists(folder / "saves", error) && !fs::exists(folder / "logs", error)) {
        // (only set up: the two change places, so that what stays is the earlier one's)
        const fs::path aside = collection / "Games" / detail::Utf8Path(FolderName(name) + ".new");
        fs::rename(folder, aside, error);
        if (error) {
            return folder;
        }
        fs::rename(before, folder, error);
        if (error) {
            fs::rename(aside, folder, error);
            return folder;
        }
        detail::MoveMissing(aside, folder);
        if (fs::exists(aside, error)) {
            fs::rename(aside, folder / kEarlierFolder, error);
        }
        return folder;
    }
    detail::MoveMissing(before, folder);
    if (fs::exists(before, error)) {
        fs::rename(before, folder / kEarlierFolder, error);
    }
    return folder;
}

// A folder the player chose to look in for their files (a collection's ROM sets, say), with the folders in it: the
// folder first, then the folders in it, a level at a time, each level by name (CPS2, CPS2 HACKS, then what is in
// those), down to `depth` levels below it and no more than `limit` folders in all (one chosen too high up, a whole
// drive, stays quick). Hidden folders (a name starting with a dot) and an app bundle's insides are left out; a
// folder reached twice (a link back up) is listed once. Nothing is read but the folders' names.
inline std::vector<std::filesystem::path> FoldersWithin(const std::filesystem::path &folder, int depth = 3, size_t limit = 500) {
    std::vector<std::filesystem::path> list;
    std::set<std::filesystem::path> seen;
    std::error_code error;
    if (!std::filesystem::is_directory(folder, error)) {
        return list;
    }
    auto first_time = [&](const std::filesystem::path &one) {
        std::error_code ignored;
        const std::filesystem::path real = std::filesystem::weakly_canonical(one, ignored);
        return seen.insert(ignored ? one : real).second;
    };
    first_time(folder);
    list.push_back(folder);
    size_t level_start = 0;
    for (int level = 0; level < depth && list.size() < limit; level++) {
        const size_t level_end = list.size();
        for (size_t at = level_start; at < level_end && list.size() < limit; at++) {
            std::vector<std::filesystem::path> within;
            std::filesystem::directory_iterator each(list[at], std::filesystem::directory_options::skip_permission_denied, error);
            for (; !error && each != std::filesystem::directory_iterator(); each.increment(error)) {
                const auto name = each->path().filename().native();  // (char, or wchar_t on Windows)
                std::error_code ignored;
                if (name.empty() || name[0] == '.' || each->path().extension() == ".app" || !each->is_directory(ignored)) {
                    continue;
                }
                within.push_back(each->path());
            }
            error.clear();
            std::sort(within.begin(), within.end());
            for (const std::filesystem::path &one : within) {
                if (list.size() >= limit) {
                    break;
                }
                if (first_time(one)) {
                    list.push_back(one);
                }
            }
        }
        level_start = level_end;
    }
    return list;
}

}  // namespace recomp
