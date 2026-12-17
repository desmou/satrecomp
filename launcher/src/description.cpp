// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of satrecomp: https://github.com/tmcleroy/satrecomp
// What satrecomp tells the launcher the recomp ports share (recomp-common/launcher/src/launcher.h): the words
// for a disc image, the check of the player's, what the game is started with, the buttons that can be chosen.
// The game identifies itself through LAUNCHER_* definitions (from games/<id>/game.cfg).

#include "launcher.h"

#include "../../port/bindings.h"
#include "../../port/disc_image.h"
#ifdef SATRECOMP_ICON
#include "icon_png.h" // (the game's icon: its repository's assets/icon)
#endif

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <vector>

namespace {

std::string lower_extension(const std::string& path) {
    std::string ext = std::filesystem::path(path).extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext;
}

std::string trimmed(const char* text, size_t size) {
    std::string s(text, size);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\0')) {
        s.pop_back();
    }
    return s;
}

// The data track of a .cue image: its first FILE entry, next to the .cue.
std::string first_track_of(const std::string& cue) {
    std::ifstream in(cue);
    std::string line;
    while (std::getline(in, line)) {
        size_t at = line.find("FILE");
        size_t open = line.find('"');
        size_t close = line.rfind('"');
        if (at != std::string::npos && open != std::string::npos && close > open) {
            return (std::filesystem::path(cue).parent_path() / line.substr(open + 1, close - open - 1)).string();
        }
    }
    return {};
}

bool is_disc_image(const std::string& ext) {
    return ext == ".cue" || ext == ".iso" || ext == ".chd";
}

// The Saturn disc header (the first 256 bytes of the first sector), read as the game reads the disc
// (port/disc_image.cpp: a .cue and its .bin files, an .iso or a .chd)
bool read_disc_header(const std::string& image, char header[256]) {
    port::DiscImage disc;  // read only, always
    uint8_t sector[2048];
    if (!disc.Open(image) || !disc.ReadUserData(150, sector) || std::memcmp(sector, "SEGA SEGASATURN ", 16) != 0) {
        return false;
    }
    std::memcpy(header, sector, 256);
    return true;
}

// The product number in a disc image's header, or "" if it is not a readable Saturn disc
std::string disc_product(const std::filesystem::path& image) {
    char header[256];
    if (!is_disc_image(lower_extension(image.string())) || !read_disc_header(image.string(), header)) {
        return {};
    }
    return trimmed(header + 0x20, 10);
}

// A second disc of the game (game.cfg's extra_disc_product: one the game takes some files from, as Fighting
// Vipers takes a character from its Japanese release), looked for beside the player's disc: in its folder and
// the folders in that. "" if the game has none or it is not there. Only read, as the player's.
std::string find_extra_disc(const std::string& disc) {
    if (std::strlen(LAUNCHER_EXTRA_DISC_PRODUCT) == 0 || disc.empty()) {
        return {};
    }
    std::error_code error;
    const std::filesystem::path folder = std::filesystem::path(disc).parent_path();
    std::vector<std::filesystem::path> folders = {folder};
    for (const auto& entry : std::filesystem::directory_iterator(folder, error)) {
        if (entry.is_directory(error)) {
            folders.push_back(entry.path());
        }
    }
    for (const std::filesystem::path& where : folders) {
        std::vector<std::filesystem::path> images;
        for (const auto& entry : std::filesystem::directory_iterator(where, error)) {
            const std::string ext = lower_extension(entry.path().string());
            if (entry.is_regular_file(error) && is_disc_image(ext)) {
                images.push_back(entry.path());
            }
        }
        std::sort(images.begin(), images.end());
        for (const std::filesystem::path& image : images) {
            if (disc_product(image) == LAUNCHER_EXTRA_DISC_PRODUCT) {
                return image.string();
            }
        }
    }
    return {};
}

// A game of several discs (game.cfg's `discs`, LAUNCHER_DISCS): which of them a disc is, by the number in its header
// ("CD-n/m"; 0 if none), and the name game.cfg gives that number
int disc_number(const char header[256]) {
    const std::string field = trimmed(header + 0x38, 8);
    int number = 0;
    return std::sscanf(field.c_str(), "CD-%d/", &number) == 1 ? number : 0;
}

std::string disc_name(int number) {
    std::string names = LAUNCHER_DISCS;
    for (int at = 1; !names.empty(); at++) {
        const size_t comma = names.find(',');
        std::string name = names.substr(0, comma);
        while (!name.empty() && name.front() == ' ') {
            name.erase(name.begin());
        }
        if (at == number) {
            return name;
        }
        names = comma == std::string::npos ? std::string() : names.substr(comma + 1);
    }
    return "Disc " + std::to_string(number);
}

// The game's other discs, looked for beside the player's: in its folder, the folders in that, and the folders beside
// its folder (where each disc of a set sits in a folder of its own). The first of each number found; only read.
std::vector<std::string> find_other_discs(const std::string& disc) {
    std::vector<std::string> found;
    char header[256];
    if (std::strlen(LAUNCHER_DISCS) == 0 || disc.empty() || !read_disc_header(disc, header)) {
        return found;
    }
    std::vector<int> numbers = {disc_number(header)};
    std::error_code error;
    const std::filesystem::path folder = std::filesystem::path(disc).parent_path();
    std::vector<std::filesystem::path> folders = {folder};
    for (const std::filesystem::path& top : {folder, folder.parent_path()}) {
        for (const auto& entry : std::filesystem::directory_iterator(top, error)) {
            if (entry.is_directory(error) && entry.path() != folder) {
                folders.push_back(entry.path());
            }
        }
    }
    for (const std::filesystem::path& where : folders) {
        std::vector<std::filesystem::path> images;
        for (const auto& entry : std::filesystem::directory_iterator(where, error)) {
            const std::string ext = lower_extension(entry.path().string());
            if (entry.is_regular_file(error) && is_disc_image(ext) && ext != ".bin") { // (a .cue's tracks: the .cue is read)
                images.push_back(entry.path());
            }
        }
        std::sort(images.begin(), images.end());
        for (const std::filesystem::path& image : images) {
            char other[256];
            if (!read_disc_header(image.string(), other) || trimmed(other + 0x20, 10) != LAUNCHER_DISC_PRODUCT) {
                continue;
            }
            const int number = disc_number(other);
            if (number > 0 && std::find(numbers.begin(), numbers.end(), number) == numbers.end()) {
                numbers.push_back(number);
                found.push_back(image.string());
            }
        }
    }
    return found;
}

// A disc image: .cue (with its .bin files), .iso or .chd, the ones the port reads (port/disc_image.cpp). Reads the
// disc's header to tell which game and release it is. The launcher only ever reads it: never copies, moves or
// changes it.
launcher::FileCheck check_disc(const std::string& path) {
    using Result = launcher::FileCheck::Result;
    launcher::FileCheck check;
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error)) {
        check.message = "The file can't be opened.";
        return check;
    }
    std::string ext = lower_extension(path);
    if (ext == ".cue") {
        const std::string data = first_track_of(path);
        if (data.empty() || !std::filesystem::is_regular_file(data, error)) {
            check.result = Result::NotUsable;
            check.message = "The .cue file's tracks (.bin files) aren't next to it.";
            return check;
        }
    } else if (ext == ".ccd" || ext == ".mds") {
        check.result = Result::NotUsable;
        check.message = "This kind of disc image can't be read yet. Use a .chd, a .cue file with its .bin files, or an .iso.";
        return check;
    } else if (!is_disc_image(ext)) {
        check.result = Result::NotUsable;
        check.message = "This isn't a disc image. Choose the .chd or .cue file (or an .iso).";
        return check;
    }
    char header[256];
    if (!read_disc_header(path, header)) {
        check.result = Result::NotUsable;
        check.message = "This isn't a Sega Saturn disc.";
        return check;
    }
    std::string product = trimmed(header + 0x20, 10);
    std::string version = trimmed(header + 0x2A, 6);
    if (product != LAUNCHER_DISC_PRODUCT && std::strlen(LAUNCHER_EXTRA_DISC_PRODUCT) > 0 && product == LAUNCHER_EXTRA_DISC_PRODUCT) {
        check.result = Result::NotUsable;
        check.message = "This is " LAUNCHER_EXTRA_DISC_NAME ". Choose " LAUNCHER_DISC_NAME " here, and keep this one in the same "
                        "folder (or a folder in it): the game takes what it needs from it.";
    } else if (product != LAUNCHER_DISC_PRODUCT) {
        check.result = Result::NotUsable;
        check.message = "This disc is a different game (" + trimmed(header + 0x60, 112) + "), not " LAUNCHER_GAME_NAME ".";
    } else if (version != LAUNCHER_DISC_VERSION) {
        check.result = Result::Usable;
        check.message = LAUNCHER_GAME_NAME ", but another release (" + version + ") than the known one: parts of it will run slower.";
    } else {
        check.result = Result::Good;
        check.message = LAUNCHER_DISC_NAME ", verified.";
    }
    if (check.result != Result::NotUsable && std::strlen(LAUNCHER_DISCS) > 0) {
        // (a game of several discs: which this is, and which of the others are beside it)
        std::string others;
        for (const std::string& other : find_other_discs(path)) {
            char header2[256];
            if (read_disc_header(other, header2)) {
                others += (others.empty() ? "" : ", ") + disc_name(disc_number(header2));
            }
        }
        check.message = disc_name(disc_number(header)) + " of " + check.message +
                        (others.empty() ? " The game's other discs aren't beside it: it will ask for them." : " Found beside it: " + others + ".");
    }
    if (check.result != Result::NotUsable && std::strlen(LAUNCHER_EXTRA_DISC_PRODUCT) > 0) {
        check.message += find_extra_disc(path).empty()
            ? " (" LAUNCHER_EXTRA_DISC_NAME " isn't beside it: what the game takes from that disc is left out.)"
            : " " LAUNCHER_EXTRA_DISC_NAME " found beside it.";
    }
    return check;
}

// What the game is started with: the player's disc image (read only) and their saves folder.
std::vector<std::string> arguments(const launcher::Launch& launch) {
    std::vector<std::string> args = {"--disc", launch.file, "--backup", (launch.folder / "saves" / "backup.bin").string(),
                                     "--settings", (launch.folder / "settings.ini").string()};
    for (const std::string& other : find_other_discs(launch.file)) {
        // (a game of several discs: the others too, the chosen one staying in the drive at first)
        args.push_back("--disc");
        args.push_back(other);
    }
    if (const std::string extra = find_extra_disc(launch.file); !extra.empty()) {
        args.push_back("--extra-disc");
        args.push_back(extra);
    }
    if (launch.on("fullscreen")) {
        args.push_back("--fullscreen");
    }
    if (!launch.on("high_resolution")) {
        args.push_back("--video");
        args.push_back("software");
    } else if (launch.on("widescreen")) {
        args.push_back("--widescreen");
    }
    return args;
}

// A console-like session, where a window is no use: SteamOS's Game Mode (Steam Deck, Steam Machine), which runs
// one program at a time full screen under gamescope. There the game fills the screen unless the player says not.
bool console_session() {
    auto is = [](const char* name, const char* value) {
        const char* found = std::getenv(name);
        return found && std::strcmp(found, value) == 0;
    };
    return is("XDG_CURRENT_DESKTOP", "gamescope") || is("SteamGamepadUI", "1") || is("SteamDeck", "1");
}

}  // namespace


const launcher::Description& launcher::describe() {
    static const Description about = [] {
        Description d;
        d.original = "on the Saturn";
        d.file_heading = "GAME DISC";
        // (the launcher shows only what is set before a game starts: port/main.cpp's LauncherFeatureList marks them;
        // everything else is the in-game menu's)
        d.launcher_features_only = true;
        d.features_name = "Settings";
        d.layout = launcher::Description::Layout::Tabs;  // (the in-game menu's look: tabs along the top)
#ifdef SATRECOMP_ICON
        d.icon_png = kIconPng; // (the window's, and beside the name in the top bar)
        d.icon_png_size = kIconPngSize;
#endif
#ifdef __ANDROID__
        // (Android: the system's picker gives the files, which are copied into the app's folder; the .chd or .cue among them
        // is the disc: recomp-common's launcher, Description::file_many)
        d.file_intro = "Choose your own copy of the game (a disc image): its .chd file, or its .cue file and all its .bin files "
                       "together. They are copied into the app's folder.\n\nWhile playing, Back or the screen's Menu button, or Back (Select) on a "
                       "gamepad, opens the in-game menu.";
        d.file_empty = "No game disc chosen. Choose its .chd file, or its .cue file and all its .bin files.";
        d.file_many = true;
#else
        d.file_intro = "Choose your own copy of the game (a disc image). It stays where it is: the launcher only reads it. Pictures you "
                       "export from the in-game menu (Export pictures) go to the pictures folder of YOUR FILES, below.";
        d.file_empty = "No game disc chosen. Drop its .chd or .cue file on this window or choose it.";
#endif
        d.file_not_set_up = "The game isn't set up yet. Open the launcher (without --play) once to choose your game disc.";
        d.file_filter = {"Saturn disc image", "chd;cue;iso"};
        d.file_key = "disc";
        d.check = check_disc;
        d.arguments = arguments;
        d.saves_folder = true;
        // (a custom soundtrack's files and discs: port/soundtrack.h)
        static const std::string soundtrack_detail =
            std::string("Music in place of the disc's, while the Custom soundtrack feature is on. Put in this folder your own "
                        "music files, named after the songs") +
            (std::strlen(LAUNCHER_SOUNDTRACK_DISCS) > 0 ? std::string(", or the disc image of ") + LAUNCHER_SOUNDTRACK_DISCS + " (its .chd, or its .cue and .bin files)"
                                                        : std::string()) +
            ". The game writes songs.txt there: the songs' names, and what plays for each. None chosen: the soundtrack folder "
            "in the game's own folder.";
        if (LAUNCHER_CUSTOM_SOUNDTRACK) // (only a game that has one: game.cfg's custom_soundtrack)
            d.folders = {{"soundtrack", "Custom soundtrack", soundtrack_detail.c_str(), "--soundtrack"}};
        d.display = {
            // (a window unless asked, as in the other ports; in SteamOS's Game Mode the other way round)
            {"fullscreen", "Full screen", "F11 switches while playing.", console_session(), nullptr},
            {"high_resolution", "High resolution", "Polygons drawn at the window's resolution. Off: the original's.", true, nullptr},
            {"widescreen", "Widescreen", "16:9: fights show more at the sides. Needs high resolution.", false, "high_resolution"},
        };
        if (!LAUNCHER_WIDESCREEN) // (game.cfg's widescreen = no: a game that cannot be wide)
            d.display.pop_back();
        // (where the players talk, game.cfg's community_url and the rest: a card on the Game page under Play)
        if (std::strlen(LAUNCHER_COMMUNITY_URL) > 0) {
            d.community_url = LAUNCHER_COMMUNITY_URL;
            d.community_title = LAUNCHER_COMMUNITY_TITLE;
            d.community_detail = LAUNCHER_COMMUNITY_DETAIL;
            if (std::strlen(LAUNCHER_COMMUNITY_BUTTON) > 0)
                d.community_button = LAUNCHER_COMMUNITY_BUTTON;
        }
        d.bindings = port::BindingTable();
        d.controls_heading = "WHILE PLAYING";
#ifdef __ANDROID__
        d.controls = {{"Touch", "The stick at the left, the buttons at the right; MENU opens the in-game menu, as Back does. They hide while a gamepad or keys are used, and come back at a touch."},
                      {"Gamepad", "Back (Select), alone or with Start, or a stick's click opens and closes the menu. (A button given to the game above does only that.)"}};
#else
        d.controls = {{"Keys", "Esc or F1: menu (save states, cheats, training aids, quit)   F11: full screen. On a gamepad: Back (Select), alone or with Start, or a stick's click opens and closes the menu. (A button given to the game above does only that.)"}};
#endif
        return d;
    }();
    return about;
}
