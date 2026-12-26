// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
#include "app.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <sstream>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#include <sys/sysctl.h>
#endif
#ifdef __ANDROID__
#include <dlfcn.h>
#include <jni.h>
#endif

#include "chime.h"
#include "video_keys.h"
#include "folders.h"
#include "game_covers.h"
#include "jpeg_to_png.h"
#include "gamepads.h"
#include "i18n.h"
#include "icon.h"
#include "layout.h"
#include "menu_buttons.h"
#include "online.h"
#include "report.h"
#include "run_program.h"
#include "countries.h"
#include "covers.h"
#include "flags.h"
#include "startup.h"
#include "steam.h"
#include "ui.h"

using launcher::FileCheck;
using layout::Card;
using layout::inset_separator;
using layout::row;
using ui::Font;
using ui::Kind;
using ui::px;

namespace {

// A narrow window (a small screen, or large text) has a narrower sidebar and less room round the page
bool narrow() {
    return ImGui::GetMainViewport()->Size.x / ui::scale() < 760.0f;
}
float sidebar_width() {
    return narrow() ? 180.0f : 220.0f;
}
float page_padding_x() {
    return narrow() ? 24.0f : 44.0f;
}
float page_padding_top() {
    return narrow() ? 26.0f : 40.0f;
}
constexpr float kContentMaxWidth = 720.0f;
constexpr size_t kAnyGame = static_cast<size_t>(-1);  // (a file or folder for whichever game takes it)

struct UiScaleChoice {
    const char* key;
    const char* label;
    float value;
};

constexpr UiScaleChoice kUiScales[] = {
    {"75", "75%", 0.75f},
    {"", "100%", 1.0f},
    {"125", "125%", 1.25f},
    {"150", "150%", 1.5f},
    {"175", "175%", 1.75f},
    {"200", "200%", 2.0f},
    {"250", "250%", 2.5f},
    {"300", "300%", 3.0f},
};

float parse_ui_scale(const std::string& value) {
    for (const UiScaleChoice& one : kUiScales) {
        if (value == one.key || (one.key[0] == '\0' && value == "100")) {
            return one.value;
        }
    }
    return 1.0f;
}

void wake();

// The folder the launcher program is in (the game program is beside it).
std::filesystem::path base_path() {
#ifdef __APPLE__
    // Not SDL_GetBasePath: inside an app bundle that is Contents/Resources, not Contents/MacOS.
    char buffer[4096];
    uint32_t size = sizeof buffer;
    std::error_code error;
    if (_NSGetExecutablePath(buffer, &size) == 0) {
        std::filesystem::path program = std::filesystem::canonical(buffer, error);
        if (!error) {
            return program.parent_path();
        }
    }
#endif
#ifdef __ANDROID__
    // (the folder the app's libraries are unpacked to: the launcher's, and each game's beside it)
    Dl_info info;
    if (dladdr(reinterpret_cast<void*>(&wake), &info) && info.dli_fname) {
        return std::filesystem::path(info.dli_fname).parent_path();
    }
#endif
    // (SDL's paths are UTF-8: by their wide name on Windows, where a folder with an accent is not in the system's code page)
    const char* base = SDL_GetBasePath();
    return base ? std::filesystem::u8path(base) : std::filesystem::current_path();
}

void wake() {
    SDL_Event event{};
    event.type = SDL_EVENT_USER;
    SDL_PushEvent(&event);
}

const char* kPresetNames[] = {"pure", "enhanced", "custom"};

// A game's program beside the launcher. In a build folder the player build is <exe>_app (<exe> there is the
// strict test build); in an app bundle or AppImage it's <exe>. On Android it is a library, lib<exe>.so.
std::filesystem::path program_path(const std::string& exe) {
    std::filesystem::path base = base_path();
#ifdef __ANDROID__
    return base / ("lib" + exe + ".so");
#endif
    std::error_code error;
    if (std::filesystem::exists(base / (exe + "_app"), error)) {
        return base / (exe + "_app");
    }
#ifdef _WIN32
    return base / (exe + ".exe");
#else
    return base / exe;
#endif
}

// The system's folder for a game's (or a collection's) things, named by it (SDL_GetPrefPath makes it)
std::filesystem::path system_folder(const char* game_name) {
    const std::string name = recomp::FolderName(game_name);  // (what Windows takes as a folder's name)
#ifdef __ANDROID__
    // (SDL_GetPrefPath is one folder for the whole app there: the app's own folder on the shared storage, which a
    // computer sees over USB in Android/data, with a folder for each name in it)
    const char* storage = SDL_GetAndroidExternalStoragePath();
    if (!storage) {
        storage = SDL_GetAndroidInternalStoragePath();
    }
    if (storage) {
        std::filesystem::path folder = std::filesystem::path(storage) / std::filesystem::u8path(name);
        std::error_code error;
        std::filesystem::create_directories(folder, error);
        return folder;
    }
#endif
    char* path = SDL_GetPrefPath("", name.c_str());
    std::filesystem::path folder = path ? std::filesystem::u8path(path) : base_path() / recomp::kPortableFolder / std::filesystem::u8path(name);
    SDL_free(path);
    return recomp::NoEndSlash(folder);
}

// The player's folder for a game (or a collection): named by it, in user/ beside the launcher in portable mode
// (folders.h), or the folder a variable names (tests)
std::filesystem::path player_folder(const char* name, const char* home_env) {
    if (const char* home = home_env && *home_env ? std::getenv(home_env) : nullptr; home && *home) {
        return home;
    }
    if (std::filesystem::path portable = recomp::PortableFolder(base_path()); !portable.empty()) {
        return portable / std::filesystem::u8path(recomp::FolderName(name));
    }
    return system_folder(name);  // where the game keeps settings.ini too
}

// A game's file as launcher.ini keeps it, as a path to read. A path from the launcher's own folder ("roms/ddonpach.zip",
// which only portable mode writes: kept_file) is read from that folder wherever it is now; any other is as it is.
std::string read_file(const std::string& kept) {
    if (kept.empty() || kept.find("://") != std::string::npos) {
        return kept;
    }
    const std::filesystem::path path = std::filesystem::u8path(kept);
    if (!path.is_relative()) {
        return kept;
    }
    return (recomp::InstallFolder(base_path()) / path).lexically_normal().u8string();
}

// A game's file as launcher.ini is to keep it. In portable mode (folders.h) a file inside the launcher's own folder is
// kept as a path from that folder, with / between its parts, so the whole folder can go to another drive or computer
// (another drive letter) and the games still find their files; any other file, and any file when portable mode is
// off, as it is, as it always was.
std::string kept_file(const std::string& path) {
    if (path.empty() || recomp::PortableFolder(base_path()).empty()) {
        return path;
    }
    const std::filesystem::path file = std::filesystem::u8path(path);
    if (!file.is_absolute()) {
        return path;
    }
    const std::filesystem::path from = recomp::InstallFolder(base_path()).lexically_normal();
    const std::filesystem::path inside = file.lexically_normal().lexically_relative(from);
    if (inside.empty() || inside.is_absolute() || *inside.begin() == "..") {
        return path;
    }
    return inside.generic_u8string();
}

// The folder beside the launcher that is looked in for the games' files (and the folders in it), for a game whose file
// is not found: a collection's sets carried with it ("roms", as in the download's folder)
std::filesystem::path roms_beside() {
    return recomp::InstallFolder(base_path()) / "roms";
}

// A folder as a file:// URL, for the system to open
std::string file_url(const std::filesystem::path& folder) {
    std::string url = "file://";
    std::string path = folder.generic_u8string();
    if (path.empty() || path[0] != '/') {
        url += '/';  // (file:///C:/...)
    }
    for (unsigned char c : path) {
        if (std::isalnum(c) || std::strchr("/-_.~:", c)) {
            url += static_cast<char>(c);
        } else {
            char escaped[4];
            std::snprintf(escaped, sizeof escaped, "%%%02X", c);
            url += escaped;
        }
    }
    return url;
}

// A port's launcher's description, or a collection's (its first game's: what the games share, the controls)
const launcher::Collection* the_collection() {
#ifdef LAUNCHER_COLLECTION
    return &launcher::describe_collection();
#else
    return nullptr;
#endif
}

const launcher::Description& the_description() {
#ifdef LAUNCHER_COLLECTION
    return launcher::describe_collection().games.front().description;
#else
    return launcher::describe();
#endif
}

// Who a game is, as the launcher keeps it: a port's one game, or one of a collection's.
struct Target {
    const launcher::Description* about = nullptr;
    std::string id, name, folder_name, exe, genre, series, released, added, hardware, orientation, mod_of, file_section = "game", video_section = "video"; // (folder_name: its folder's, a collection's game's)
    bool version = false;
    std::string mod_author, mod_url;
    std::string cover_name;  // (CollectionGame::cover_name, or "")
    std::filesystem::path folder;
    bool full_screen = false;  // (the game full screen, its Display switch as it is: the Start up card's game)
};

// A collection's game's folder, inside the collection's own (folders.h; one from before it was is moved in, once)
std::filesystem::path collection_game_folder(const std::string& name) {
    return recomp::CollectionGameFolder(player_folder(LAUNCHER_GAME_NAME, LAUNCHER_HOME_ENV), name);
}

std::vector<Target> targets() {
    std::vector<Target> list;
    if (const launcher::Collection* collection = the_collection()) {
        // (a test's folder for the collection holds one for each game, unless the game's own variable says)
        const char* home = std::getenv(LAUNCHER_HOME_ENV);
        for (const launcher::CollectionGame& game : collection->games) {
            Target target;
            target.about = &game.description;
            target.id = game.id;
            target.name = game.name;
            target.folder_name = game.folder && *game.folder ? game.folder : game.name;
            target.exe = game.exe;
            target.series = game.series ? game.series : "";
            target.genre = game.genre ? game.genre : "";
            target.cover_name = game.cover_name ? game.cover_name : "";
            target.released = game.released ? game.released : "";
            target.added = game.added ? game.added : "";
            target.hardware = game.hardware ? game.hardware : "";
            target.orientation = game.orientation ? game.orientation : "";
            target.mod_of = game.mod_of ? game.mod_of : "";
            if (target.mod_of.empty() && game.version_of && *game.version_of) {
                target.mod_of = game.version_of;  // (a version is kept with its game as a mod is)
                target.version = true;
            }
            target.mod_author = game.mod_author ? game.mod_author : "";
            target.mod_url = game.mod_url ? game.mod_url : "";
            target.file_section = std::string("game.") + game.id;
            target.video_section = std::string("video.") + game.id;
            const char* own = game.home_env && *game.home_env ? std::getenv(game.home_env) : nullptr;
            target.folder = own && *own ? std::filesystem::path(own)
                            : home && *home ? std::filesystem::path(home) / game.id
                                            : collection_game_folder(target.folder_name);
            list.push_back(target);
        }
        return list;
    }
    Target target;
    target.about = &the_description();
    target.name = LAUNCHER_GAME_NAME;
    target.exe = LAUNCHER_GAME_EXE;
    target.folder = player_folder(LAUNCHER_GAME_NAME, LAUNCHER_HOME_ENV);
    list.push_back(target);
    return list;
}

// Where a switch is kept: a global one in [video] (the same for every game), another in the game's own section
const std::string& toggle_section(const std::string& video_section, const launcher::Toggle& toggle) {
    static const std::string kGlobal = "video";
    return toggle.global ? kGlobal : video_section;
}

// A variable of this process, which the games it starts have too
void set_variable(const char* name, const std::string& value) {
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

bool toggle_state(const recomp::Ini& prefs, const std::string& section, const launcher::Toggle& toggle) {
    std::string value = prefs.get(section, toggle.key);
    return toggle.on_by_default ? value != "0" : value == "1";
}

// What the game is started with: the port says (the player's file, read only; their folder; the switches).
std::vector<std::string> arguments_for(const recomp::Ini& prefs, const Target& target) {
    const launcher::Description& about = *target.about;
    launcher::Launch launch;
    launch.file = read_file(prefs.get(target.file_section, about.file_key));
    launch.file_version = prefs.get(target.file_section, std::string(about.file_key) + "_version");
    launch.folder = target.folder;
    launch.on = [&](const char* key) {
        if (target.full_screen && std::strcmp(key, "fullscreen") == 0) {
            return true;
        }
        for (const launcher::Toggle& toggle : about.display) {
            if (std::strcmp(toggle.key, key) == 0) {
                // (a switch that needs another is only on with it)
                return toggle_state(prefs, toggle_section(target.video_section, toggle), toggle) && (!toggle.needs || launch.on(toggle.needs));
            }
        }
        return false;
    };
    launch.file_of = [&](const char* id) {
        for (const Target& other : targets()) {
            if (other.id == id) {
                return read_file(prefs.get(other.file_section, other.about->file_key));
            }
        }
        return std::string();
    };
    std::vector<std::string> arguments = about.arguments(launch);
    // (where the game finds the switches it may change itself: Toggle::global)
    std::string global;
    for (const launcher::Toggle& toggle : about.display) {
        if (toggle.global) {
            global += (global.empty() ? "" : ",") + std::string(toggle.key);
        }
    }
    set_variable("RECOMP_LAUNCHER_INI", prefs.path().u8string());
    set_variable("RECOMP_LAUNCHER_VIDEO", target.video_section);
    set_variable("RECOMP_LAUNCHER_GLOBAL", global);
    // (the games' menu offers Restart and Shut down the computer, writing the request here: the Start up card's)
    set_variable("RECOMP_POWER_FILE",
                 prefs.get("launcher", "power_menu") == "1" ? launcher::power_request_file(prefs.path().parent_path()).u8string() : std::string());
    // (its covers, for a game that shows them beside its picture: its own, else its game's, as its tile's)
    std::vector<std::filesystem::path> covers;
    if (the_collection()) {
        const auto covers_of = [&prefs](const Target& one) {
            return launcher::game_covers(launcher::covers_folder(prefs.path().parent_path()), one.id,
                                         std::atoi(prefs.get("covers", one.id).c_str()) - 1,
                                         static_cast<int>(launcher::cover_names(one.cover_name).size()));
        };
        covers = covers_of(target);
        if (covers.empty() && !target.mod_of.empty()) {
            for (const Target& other : targets()) {
                if (other.id == target.mod_of) {
                    covers = covers_of(other);
                }
            }
        }
    }
    set_variable(recomp::covers::kEnvironment, recomp::covers::Listed(covers));
    if (about.mute_argument && prefs.get("audio", "muted") == "1") {
        arguments.push_back(about.mute_argument);
    }
    for (const launcher::FolderChoice& folder : about.folders) {
        std::string chosen = prefs.get(target.file_section, folder.key);
        if (!chosen.empty()) {
            arguments.push_back(folder.argument);
            arguments.push_back(chosen);
        }
    }
    return arguments;
}

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

}  // namespace

using recomp::Tr;
using recomp::i18n::TrFormat;

// (--play is often typed: what goes wrong is said on the terminal too)
static void say(SDL_MessageBoxFlags kind, const std::string& title, const std::string& message) {
    std::fprintf(stderr, "%s: %s\n", title.c_str(), message.c_str());
    SDL_ShowSimpleMessageBox(kind, title.c_str(), Tr(message).c_str(), nullptr);
}

bool prepare_folders(bool ask) {
    if (const char* home = std::getenv(LAUNCHER_HOME_ENV); home && *home) {
        return true;  // (a test's folder)
    }
    const std::filesystem::path portable = recomp::PortableFolder(base_path());
    if (portable.empty()) {
        return true;
    }
    std::error_code error;
    const bool first = !std::filesystem::exists(portable, error);
    std::filesystem::create_directories(portable, error);
    // (a drive that is read-only, or a folder the player may not write to, such as Program Files)
    const std::filesystem::path probe = portable / ".writable";
    bool writable = !error && std::ofstream(probe).good();
    std::filesystem::remove(probe, error);
    if (!writable) {
        say(SDL_MESSAGEBOX_ERROR, LAUNCHER_GAME_NAME,
            "portable.txt is beside the launcher, so your settings and saves go in " + portable.u8string() +
                ", but that folder cannot be written to.\n\nMove the launcher's folder somewhere you can write to (not a "
                "read-only drive or Program Files), or take portable.txt away to keep them in your user folder.");
        return false;
    }
    if (!first || !ask) {
        return true;
    }
    // The first time: what the system's folders have may be copied here (never moved, never written over)
    std::vector<std::pair<std::filesystem::path, std::filesystem::path>> copies;
    auto consider = [&](const char* name) {
        const std::filesystem::path to = portable / std::filesystem::u8path(recomp::FolderName(name));
        for (const auto& copy : copies) {
            if (copy.second == to) {
                return;
            }
        }
        const std::filesystem::path from = system_folder(name);
        std::error_code ignored;
        if (std::filesystem::is_empty(from, ignored)) {
            std::filesystem::remove(from, ignored);  // (made just now by asking where it is: it was not there)
        } else if (!ignored) {
            copies.push_back({from, to});
        }
    };
    consider(LAUNCHER_GAME_NAME);
    for (const Target& target : targets()) {
        consider(target.folder_name.empty() ? target.name.c_str() : target.folder_name.c_str());
    }
    if (copies.empty()) {
        return true;
    }
    std::string message = "portable.txt is beside the launcher: your settings, save states and the boards' memory are kept in " +
                          portable.u8string() + " from now on.\n\nCopy what you have in your user folder there?\n";
    for (const auto& copy : copies) {
        message += "\n" + copy.first.u8string();
    }
    message += "\n\nNothing is taken away from it. Without portable.txt the launcher uses it again, as it was.";
    const SDL_MessageBoxButtonData buttons[] = {
        {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Copy them"},
        {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Start afresh"},
    };
    const SDL_MessageBoxData box = {SDL_MESSAGEBOX_INFORMATION, nullptr, LAUNCHER_GAME_NAME, message.c_str(), 2, buttons, nullptr};
    int chosen = 0;
    if (!SDL_ShowMessageBox(&box, &chosen) || chosen != 1) {
        return true;
    }
    std::string failed;
    for (const auto& copy : copies) {
        std::filesystem::copy(copy.first, copy.second,
                              std::filesystem::copy_options::recursive | std::filesystem::copy_options::skip_existing, error);
        if (error) {
            failed += "\n" + copy.first.u8string() + ": " + error.message();
        }
    }
    if (!failed.empty()) {
        say(SDL_MESSAGEBOX_WARNING, LAUNCHER_GAME_NAME, "Not everything could be copied:" + failed);
    }
    return true;
}

// The reason given to a run whose log says the system has no graphics API the game can draw with (no driver)
static const char* const kGpuDriverReason = "gpu:no-driver";

// The game's log is written over at each start: the log of a run that stopped with an error is kept beside it
// (logs/stopped-<when>.log, the newest five), to send with a report
StoppedLog keep_stopped_log(const std::filesystem::path& folder) {
    namespace fs = std::filesystem;
    StoppedLog kept;
    const fs::path logs = folder / "logs";
    std::error_code error;
    if (!fs::exists(logs / "game.log", error)) {
        return kept;
    }
    std::time_t now = std::time(nullptr);
    std::tm parts{};
#ifdef _WIN32
    localtime_s(&parts, &now);
#else
    localtime_r(&now, &parts);
#endif
    char name[64];
    std::strftime(name, sizeof name, "stopped-%Y-%m-%d-%H%M%S.log", &parts);
    fs::copy_file(logs / "game.log", logs / name, fs::copy_options::overwrite_existing, error);
    if (error) {
        return kept;
    }
    kept.path = logs / name;
    // (the newest five kept; the names sort by time)
    std::vector<fs::path> old;
    for (const auto& entry : fs::directory_iterator(logs, error)) {
        const std::string file = entry.path().filename().u8string();
        if (file.rfind("stopped-", 0) == 0 && entry.path().extension() == ".log") {
            old.push_back(entry.path());
        }
    }
    std::sort(old.begin(), old.end());
    for (size_t i = 0; i + 5 < old.size(); i++) {
        fs::remove(old[i], error);
    }
    // What stopped it, when the runtime said ("recomp stop: <id> ..."): its last such line
    std::ifstream in(kept.path, std::ios::binary);
    std::string line;
    bool no_gpu = false;
    while (std::getline(in, line)) {
        // (SDL's own words when the system has no graphics API the game can draw with: a driver's matter, said so)
        no_gpu = no_gpu || line.find("No supported SDL_GPU backend found") != std::string::npos;
        const size_t at = line.find("recomp stop: ");
        if (at != std::string::npos) {
            std::string id = line.substr(at + 13);
            id = id.substr(0, id.find(' '));
            while (!id.empty() && (id.back() == '\r' || id.back() == '\n')) {
                id.pop_back();
            }
            kept.reason = id;
        }
    }
    if (no_gpu) {
        kept.reason = kGpuDriverReason;
    }
    return kept;
}

// "<name> stopped with code N (reason)"
static std::string stopped_text(const std::string& name, int code, const std::string& reason) {
    return reason.empty() ? TrFormat("{} stopped with code {}", {name, std::to_string(code)})
                          : TrFormat("{} stopped with code {} ({})", {name, std::to_string(code), reason});
}

// What a code means, for a player: a crash (a signal, or a Windows exception), or the runtime stopping on
// purpose (its "recomp stop: <area>:..." line names the part of the game it was in), or "" when not known
static std::string stopped_meaning(int code, const std::string& reason) {
    if (reason == kGpuDriverReason) {
#ifdef _WIN32
        return "Your graphics driver has no Direct3D 12 or Vulkan support, which the game needs to draw. Update your "
               "graphics card's driver from NVIDIA, AMD or Intel; a card too old for either can't run it.";
#elif defined(__APPLE__)
        return "This Mac's graphics have no Metal support, which the game needs to draw. It needs macOS on a Mac "
               "with Metal graphics.";
#else
        return "Your graphics driver has no Vulkan support, which the game needs to draw. Install or update your "
               "system's Vulkan driver (Mesa's, or your graphics card maker's).";
#endif
    }
    if (!reason.empty()) {
        static const std::pair<const char*, const char*> kAreas[] = {
            {"dsound:", "its sound"}, {"audio", "its sound"}, {"d3d", "its graphics"}, {"input:", "the controllers"},
            {"memory:", "its memory"}, {"kernel:", "the Xbox system it runs on"}, {"xapi:", "the Xbox system it runs on"},
            {"import:", "the Xbox system it runs on"}, {"save", "its saves"}, {"file", "reading the game's files"},
        };
        std::string area = "it";
        for (const auto& [prefix, name] : kAreas) {
            if (reason.rfind(prefix, 0) == 0) {
                area = name;
                break;
            }
        }
        return TrFormat("The game met something in {} that this version can't handle yet, so it closed itself rather than go on wrong. "
                        "It's a bug in the port, not in your copy of the game.",
                        {Tr(area)});
    }
    if (code < 0 && code > -64) {
        const int signal = -code;
        const char* what = signal == 11 || signal == 10 ? " (a bad memory access)"
                           : signal == 6             ? " (it gave up on an error)"
                           : signal == 9             ? " (it was killed, perhaps by the system for using too much memory)"
                           : signal == 4             ? " (an instruction it couldn't run)"
                           : signal == 8             ? " (a bad calculation)"
                                                     : "";
        return TrFormat("The game crashed{}. It's a bug in the port, not in your copy of the game.", {Tr(what)});
    }
    const unsigned int windows = static_cast<unsigned int>(code);
    if (windows >= 0xC0000000u) {
        char hex[16];
        std::snprintf(hex, sizeof hex, "0x%08X", windows);
        const char* what = windows == 0xC0000005u   ? " (a bad memory access)"
                           : windows == 0xC00000FDu ? " (it ran out of stack)"
                           : windows == 0xC0000409u ? " (it gave up on an error)"
                           : windows == 0xC0000135u ? " (a file it needs, a .dll, is missing beside it)"
                                                    : "";
        return std::string("The game crashed") + what + ", Windows error " + hex +
               ". It's a bug in the port, not in your copy of the game.";
    }
    return std::string();
}

// A lobby match's ping, to add to its line: the service's guess from how far apart the two players are (its "~"
// says so), or nothing when it couldn't tell where one of them is
// What an invitation says of its match's set (launcher::Invitation::set), after "invites you to GAME": "a casual
// match", "a first-to-3 set"; "" when it doesn't say
static std::string set_said(const std::string& set) {
    if (set == "Casual") {
        return Tr("a casual match");
    }
    // ("FT3": a first-to-3 set)
    if (set.size() > 2 && set.compare(0, 2, "FT") == 0 && set.find_first_not_of("0123456789", 2) == std::string::npos) {
        return TrFormat("a first-to-{} set", {set.substr(2)});
    }
    return set;
}

static std::string ping_text(const launcher::OpenMatch& match) {
    return match.ping < 0 ? std::string() : TrFormat(". Ping ~{} ms", {std::to_string(match.ping)});
}

#ifdef LAUNCHER_ISSUES_REPO
// A new GitHub issue in the port's repository, its title filled in
static std::string issue_url(const std::string& title) {
    std::string url = "https://github.com/" LAUNCHER_ISSUES_REPO "/issues/new?title=";
    for (unsigned char c : title) {
        if (std::isalnum(c) || std::strchr("-_.~", c)) {
            url += static_cast<char>(c);
        } else {
            char escaped[4];
            std::snprintf(escaped, sizeof escaped, "%%%02X", c);
            url += escaped;
        }
    }
    return url;
}
#endif

// The language of the launcher and of the games it starts (i18n.h): launcher.ini's [launcher] language, or ("") the
// system's. The games are told in RECOMP_LANGUAGE.
void use_language(const recomp::Ini& prefs) {
    // (RECOMP_LANGUAGE the launcher was started with goes before the system's: a test's, say)
    static const std::string given = std::getenv("RECOMP_LANGUAGE") ? std::getenv("RECOMP_LANGUAGE") : "";
    std::vector<std::string> preferred;
    if (!given.empty()) {
        preferred.push_back(given);
    }
    int count = 0;
    if (SDL_Locale** locales = SDL_GetPreferredLocales(&count)) {
        // (stop at the first empty entry: SDL 3.4 on macOS fits the system's list into 128 bytes and counts the
        // languages that didn't fit, leaving their entries NULL, so 23 or so preferred languages crashed here)
        for (int i = 0; i < count && locales[i]; i++) {
            std::string code = locales[i]->language ? locales[i]->language : "";
            if (locales[i]->country) {
                code += std::string("-") + locales[i]->country;
            }
            preferred.push_back(code);
        }
        SDL_free(locales);
    }
    for (const char* name : {"LANGUAGE", "LC_ALL", "LC_MESSAGES", "LANG"}) {
        if (const char* value = std::getenv(name); value && *value) {
            preferred.push_back(value);
        }
    }
    const std::string language = recomp::i18n::Resolve(prefs.get("launcher", "language"), preferred);
    recomp::i18n::SetLanguage(language);
#ifdef _WIN32
    _putenv_s("RECOMP_LANGUAGE", language.c_str());
#else
    setenv("RECOMP_LANGUAGE", language.c_str(), 1);
#endif
}

// The gamepad's buttons that open the games' in-game menu (menu_buttons.h): launcher.ini's [launcher] menu_button, or
// the port's own (RECOMP_MENU_BUTTON_DEFAULT; LAUNCHER_MENU_BUTTON). The games are told in RECOMP_MENU_BUTTON.
static recomp::MenuButtons chosen_menu_buttons(const recomp::Ini& prefs) {
    return recomp::ParseMenuButtons(prefs.get("launcher", "menu_button").c_str(), recomp::DefaultMenuButtons());
}

// Whether a gamepad's LB and RB change tab, in the launcher and the games' menus (menu_buttons.h): on unless the
// player switched it off ([launcher] menu_tabs = 0)
static bool shoulder_tabs(const recomp::Ini& prefs) {
    return recomp::ParseMenuTabButtons(prefs.get("launcher", "menu_tabs").c_str());
}

// Whether the right face button confirms, here and in the games' menus ([launcher] menu_confirm = east), as on
// Nintendo's; otherwise the bottom one does, as it always did
static bool confirm_east(const recomp::Ini& prefs) {
    return recomp::ParseMenuConfirmEast(prefs.get("launcher", "menu_confirm").c_str());
}

static void use_menu_buttons(const recomp::Ini& prefs) {
    const char* key = recomp::MenuButtonsKey(chosen_menu_buttons(prefs));
#ifdef _WIN32
    _putenv_s("RECOMP_MENU_BUTTON", key);
#else
    setenv("RECOMP_MENU_BUTTON", key, 1);
#endif
    // (and whether LB and RB change tab, here and in the games' menus: [launcher] menu_tabs, on unless "0")
    const char* tabs = shoulder_tabs(prefs) ? "1" : "0";
#ifdef _WIN32
    _putenv_s("RECOMP_MENU_TABS", tabs);
#else
    setenv("RECOMP_MENU_TABS", tabs, 1);
#endif
    // (and whether the mouse pointer is hidden in the games whatever the mouse does: [launcher] hide_pointer, idle_cursor.h)
    const char* pointer = prefs.get("launcher", "hide_pointer") == "1" ? "1" : "0";
#ifdef _WIN32
    _putenv_s("RECOMP_HIDE_POINTER", pointer);
#else
    setenv("RECOMP_HIDE_POINTER", pointer, 1);
#endif
    // (and which face button confirms: [launcher] menu_confirm, "east" or the bottom one; ImGui's own the same)
    const char* confirm = confirm_east(prefs) ? "east" : "south";
#ifdef _WIN32
    _putenv_s("RECOMP_MENU_CONFIRM", confirm);
#else
    setenv("RECOMP_MENU_CONFIRM", confirm, 1);
#endif
    if (ImGui::GetCurrentContext()) {
        ImGui::GetIO().ConfigNavSwapGamepadButtons = confirm_east(prefs);
    }
}

// The face button that is Back here (the right one, or the bottom one when the right confirms)
static ImGuiKey pad_back_key() {
    return ImGui::GetCurrentContext() && ImGui::GetIO().ConfigNavSwapGamepadButtons ? ImGuiKey_GamepadFaceDown : ImGuiKey_GamepadFaceRight;
}

int play_directly(const std::string& id, const std::vector<std::string>& extra, bool* needs_setup) {
    // Straight into the game with the file chosen earlier (e.g. a Steam shortcut in Game Mode).
    std::vector<Target> all = targets();
    const Target* target = &all.front();
    for (const Target& one : all) {
        if (one.id == id) {
            target = &one;
        }
    }
    if (the_collection() && target->id != id) {
        std::string message = "There is no game \"" + id + "\" here. Start it with --play and one of:";
        for (const Target& one : all) {
            message += " " + one.id;
        }
        say(SDL_MESSAGEBOX_INFORMATION, LAUNCHER_GAME_NAME, message);
        return 1;
    }
    const launcher::Description& about = *target->about;
    recomp::Ini prefs(player_folder(LAUNCHER_GAME_NAME, LAUNCHER_HOME_ENV) / "launcher.ini");
    prefs.load();
    use_language(prefs);
    use_menu_buttons(prefs);
    if (the_description().own_shaders.feature) {
        // (the player's own shader presets: the shared folder, made, and the game told of it)
        recomp::shaders::Prepare(recomp::shaders::LauncherFolder(player_folder(LAUNCHER_GAME_NAME, LAUNCHER_HOME_ENV)));
    }
    if (about.game_page && !about.check(read_file(prefs.get(target->file_section, about.file_key))).usable()) {
        if (needs_setup) {
            *needs_setup = true;
            return 0;
        }
        say(SDL_MESSAGEBOX_INFORMATION, target->name, about.file_not_set_up);
        return 1;
    }
    GameProcess game;
    std::string message;
    std::error_code error;
    if (about.saves_folder) {
        std::filesystem::create_directories(target->folder / "saves", error);
    }
    std::filesystem::create_directories(target->folder / "logs", error);
    launcher::rotate_logs(target->folder / "logs");  // (the runs before kept: report.h)
    std::vector<std::string> arguments = arguments_for(prefs, *target);
    arguments.insert(arguments.end(), extra.begin(), extra.end());
    launcher::take_power_request(prefs.path().parent_path());  // (one left from before: not this game's)
    if (!game.start(program_path(target->exe), arguments, target->folder, message, target->folder / "logs" / "game.log")) {
        say(SDL_MESSAGEBOX_ERROR, target->name, message);
        return 1;
    }
    while (game.running()) {
        SDL_Delay(100);
    }
    // (its menu's Restart or Shut down the computer: the game has quit as it always does, and now the computer)
    if (const launcher::Power asked = launcher::take_power_request(prefs.path().parent_path()); asked != launcher::Power::None) {
        std::string why;
        if (!launcher::power(asked, why)) {
            say(SDL_MESSAGEBOX_ERROR, LAUNCHER_GAME_NAME, why);
        }
        return 0;
    }
    // (stopped with an error: no launcher window is open to say so, so a box says what to send and where)
    const int code = game.exit_code();
    const bool next = the_collection() && std::any_of(the_collection()->multi.begin(), the_collection()->multi.end(),
                                                       [&](const launcher::MultiMode& m) { return m.next_code == code; });
    if (code != 0 && !next) {
        const StoppedLog kept = keep_stopped_log(target->folder);
        std::string text = stopped_text(target->name, code, kept.reason) + ".";
        if (std::string meaning = stopped_meaning(code, kept.reason); !meaning.empty()) {
            text += "\n\n" + meaning;
        }
        if (!kept.path.empty()) {
#ifdef LAUNCHER_ISSUES_REPO
            text += "\n\nTo report it, open an issue on GitHub, say what you were doing, and attach this run's log:\n" +
                    kept.path.u8string();
#else
            text += "\n\nTo report it, say what you were doing and send this run's log:\n" + kept.path.u8string();
#endif
        }
        std::fprintf(stderr, "%s\n", text.c_str());
        std::vector<SDL_MessageBoxButtonData> buttons;
#ifdef LAUNCHER_ISSUES_REPO
        buttons.push_back({0, 1, "Report on GitHub"});
#endif
#ifndef __ANDROID__
        if (!kept.path.empty()) {
            buttons.push_back({0, 2, "Show the log"});
        }
#endif
        buttons.push_back({SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT | SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Close"});
        const std::string title = target->name;
        SDL_MessageBoxData box{};
        box.flags = SDL_MESSAGEBOX_ERROR;
        box.title = title.c_str();
        box.message = text.c_str();
        box.numbuttons = static_cast<int>(buttons.size());
        box.buttons = buttons.data();
        int chosen = 0;
        if (SDL_ShowMessageBox(&box, &chosen)) {
#ifdef LAUNCHER_ISSUES_REPO
            if (chosen == 1) {
                SDL_OpenURL(issue_url(stopped_text(target->name, code, kept.reason)).c_str());
            }
#endif
            if (chosen == 2) {
                SDL_OpenURL(file_url(kept.path.parent_path()).c_str());
            }
        }
    }
    return code;
}

std::filesystem::path App::Slot::program() const {
    return program_path(exe);
}

std::chrono::steady_clock::time_point App::Slot::program_now{};

bool App::Slot::has_program() const {
    const auto now = program_now != std::chrono::steady_clock::time_point{} ? program_now : std::chrono::steady_clock::now();
    if (program_looked == std::chrono::steady_clock::time_point{} || now - program_looked > std::chrono::seconds(2)) {
        std::error_code error;
        program_here = std::filesystem::exists(program(), error);
        program_looked = now;
    }
    return program_here;
}

void draw_loading_screen() {
    const ui::Palette& p = ui::palette();
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->Pos);
    ImGui::SetNextWindowSize(viewport->Size);
    ImGui::Begin("##loading", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoNav);
    ImGui::GetWindowDrawList()->AddRectFilled(viewport->Pos, viewport->Pos + viewport->Size, p.background);
    const char* label = Tr("Loading games…");
    ui::push_font(ui::Font::Semibold, ui::size::kBody);
    const ImVec2 size = ImGui::CalcTextSize(label);
    ui::pop_font();
    const float spin = ui::px(30);  // (the spinner and its gap, as on the library's page)
    const ImVec2 at = viewport->Pos + ImVec2((viewport->Size.x - spin - size.x) * 0.5f, (viewport->Size.y - size.y) * 0.5f);
    ui::spinner(at + ImVec2(ui::px(10), size.y * 0.5f), ui::px(8), p.accent);
    ImGui::SetCursorScreenPos(at + ImVec2(spin, 0));
    ui::text(label, ui::Font::Semibold, ui::size::kBody, p.secondary);
    ImGui::End();
}

float saved_ui_scale() {
    recomp::Ini prefs(player_folder(LAUNCHER_GAME_NAME, LAUNCHER_HOME_ENV) / "launcher.ini");
    prefs.load();
    return parse_ui_scale(prefs.get("launcher", "ui_scale"));
}

App::App(SDL_Window* window, const std::function<void()>& waiting)
    : collection_(the_collection()),
      window_(window),
      folder_(player_folder(LAUNCHER_GAME_NAME, LAUNCHER_HOME_ENV)),
      prefs_(folder_ / "launcher.ini"),
      program_folder_(base_path()),
      about_(the_description()) {
    recomp::sdl::SetWindowIcon(window_, about_.icon_png, about_.icon_png_size);
    if (tabbed()) {
        ui::set_menu_look(true);
        ui::apply_style(ui::scale());
    }
    prefs_.load();
    ui_scale_ = parse_ui_scale(prefs_.get("launcher", "ui_scale"));
    use_language(prefs_);
    use_menu_buttons(prefs_);
    // (the player's own shader presets: the shared folder, made now so the player can put them in before a game ever
    // ran, and the games told of it)
    if (about_.own_shaders.feature) {
        own_shaders_ = recomp::shaders::LauncherFolder(folder_);
        recomp::shaders::Prepare(own_shaders_);
    }
    // (controllers SDL doesn't know: gamecontrollerdb.txt beside the launcher or in its folder, as the game reads it)
    remember_pad_defaults();
    recomp::AddGamepadMappings({program_folder_, folder_});
    recomp::MapUnknownJoysticks();  // (and any still unknown: an arcade stick in DirectInput mode)
    for (const Target& target : targets()) {
        auto slot = std::make_unique<Slot>(target.folder / "settings.ini");
        slot->about = target.about;
        slot->id = target.id;
        slot->name = target.name;
        slot->exe = target.exe;
        slot->series = target.series;
        slot->genre = target.genre;
        slot->cover_name = target.cover_name;
        slot->released = target.released;
        slot->added = target.added;
        slot->hardware = target.hardware;
        slot->orientation = target.orientation;
        slot->mod_of = target.mod_of;
        slot->version = target.version;
        slot->mod_author = target.mod_author;
        slot->mod_url = target.mod_url;
        slot->file_section = target.file_section;
        slot->video_section = target.video_section;
        slot->folder = target.folder;
        slots_.push_back(std::move(slot));
    }
    // (a mod is in the series of the game it is a mod of: its row is under that game's)
    for (auto& slot : slots_) {
        if (slot->mod_of.empty()) {
            continue;
        }
        for (size_t j = 0; j < slots_.size(); j++) {
            const auto& game = slots_[j];
            if (game->id == slot->mod_of) {
                slot->series = game->series;
                slot->genre = game->genre;
                if (game->mod_of.empty() && slot->base_index == std::string::npos) {
                    slot->base_index = j;
                }
            }
        }
    }
    load_order();
    // Load startup caches: feature lists (keyed by binary size+mtime) and ROM check results (keyed by file/folder stamp).
    feature_cache_.load(folder_ / "features-cache.txt");
    {
#ifdef LAUNCHER_VERSION
        const std::string cache_version = LAUNCHER_VERSION;
#else
        const std::string cache_version;
#endif
        rom_cache_.load(folder_ / "rom-cache.txt", cache_version);
    }
    // Each game's list of features from its program: served from features-cache.txt on warm launches; uncached
    // binaries are probed in a bounded worker pool (asynchronously after the window opens when interactive, or
    // synchronously for --screenshot). Each unique binary is asked once.
    std::vector<bool> features_pending(slots_.size(), false);
    {
        struct FeatureJob {
            std::filesystem::path program;
            std::vector<size_t> slots;
        };
        std::vector<FeatureJob> jobs;
        std::map<std::filesystem::path, size_t> job_by_program;
        feature_lists_.assign(slots_.size(), std::string());
        for (size_t which = 0; which < slots_.size(); which++) {
            if (!slots_[which]->has_program()) {
                continue;
            }
            const std::filesystem::path program = slots_[which]->program();
            std::string cached;
            if (feature_cache_.find(program, cached)) {
                feature_lists_[which] = std::move(cached);
                continue;
            }
            auto it = job_by_program.find(program);
            if (it == job_by_program.end()) {
                job_by_program[program] = jobs.size();
                jobs.push_back({program, {which}});
            } else {
                jobs[it->second].slots.push_back(which);
            }
            features_pending[which] = true;
        }
        if (!jobs.empty()) {
            const size_t workers = std::min<size_t>(jobs.size(), std::clamp(std::thread::hardware_concurrency(), 2u, 8u));
            if (!waiting) {
                // Non-interactive (--screenshot): probe synchronously so all features are present on frame 1.
                std::atomic<size_t> next{0};
                std::vector<std::string> outputs(jobs.size());
                std::vector<std::thread> pool;
                pool.reserve(workers);
                for (size_t w = 0; w < workers; w++) {
                    pool.emplace_back([&] {
                        for (;;) {
                            const size_t idx = next.fetch_add(1);
                            if (idx >= jobs.size()) {
                                break;
                            }
                            outputs[idx] = GameProcess::output_of(jobs[idx].program, {"--list-features"});
                        }
                    });
                }
                for (std::thread& t : pool) {
                    t.join();
                }
                for (size_t i = 0; i < jobs.size(); i++) {
                    feature_cache_.put(jobs[i].program, outputs[i]);
                    for (size_t which : jobs[i].slots) {
                        feature_lists_[which] = outputs[i];
                        features_pending[which] = false;
                    }
                }
                feature_cache_.save(folder_ / "features-cache.txt");
            } else {
                // Interactive: open the window right away and probe uncached binaries in the background.
                features_loading_ = true;
                features_save_pending_ = true;
                features_thread_ = std::thread([this, jobs = std::move(jobs), workers] {
                    std::atomic<size_t> next{0};
                    std::vector<std::thread> pool;
                    pool.reserve(workers);
                    for (size_t w = 0; w < workers; w++) {
                        pool.emplace_back([&] {
                            for (;;) {
                                if (stopping_) {
                                    break;
                                }
                                const size_t idx = next.fetch_add(1);
                                if (idx >= jobs.size()) {
                                    break;
                                }
                                std::string out = GameProcess::output_of(jobs[idx].program, {"--list-features"});
                                {
                                    std::lock_guard<std::mutex> lock(mutex_);
                                    features_ready_.push_back({jobs[idx].slots, jobs[idx].program, std::move(out)});
                                }
                                wake();
                            }
                        });
                    }
                    for (std::thread& t : pool) {
                        t.join();
                    }
                    features_loading_ = false;
                    wake();
                });
            }
        }
    }
    start_checks_ = static_cast<int>(std::clamp(std::thread::hardware_concurrency(), 2u, 8u));
    for (size_t which = 0; which < slots_.size(); which++) {
        Slot& one = *slots_[which];
        // (files are asked after without throwing: on Android, those left by an app removed before belong to it, and a
        // look at one is refused, which ended the launcher at every start)
        std::error_code unreadable;
        one.settings.load();
        // A collection's game that had a launcher of its own: where its file was and its Display switches, from
        // that launcher's launcher.ini (in the game's folder, which the collection keeps using)
        if (collection_ && prefs_.get(one.file_section, one.about->file_key).empty()) {
            recomp::Ini own(one.folder / "launcher.ini");
            own.load();
            if (!own.get("game", one.about->file_key).empty()) {
                prefs_.set(one.file_section, one.about->file_key, own.get("game", one.about->file_key));
                for (const launcher::Toggle& toggle : one.about->display) {
                    if (!own.get("video", toggle.key).empty()) {
                        prefs_.set(one.video_section, toggle.key, own.get("video", toggle.key));
                    }
                }
                prefs_.save();
            }
        }
        // The launcher's default is the Enhanced preset (the game alone, with no settings, runs Pure).
        std::string chosen = one.id.empty() ? std::string("preset_chosen") : "preset_chosen." + one.id;
        if (prefs_.get("launcher", chosen).empty()) {
            if (one.settings.get("features", "preset").empty()) {
                one.settings.set("features", "preset", "enhanced");
                // (a collection's: kept when the game is first played or set up, so a game never played has no
                // folder; until then it is set again each time the launcher opens)
                if (!collection_) {
                    one.settings.save();
                }
            }
            if (!collection_ || std::filesystem::exists(one.settings.path(), unreadable)) {
                prefs_.set("launcher", chosen, "1");
                prefs_.save();
            }
        }
        if (!features_pending[which]) {
            load_features(one);
        }
        std::string remembered = one.about->game_page ? read_file(prefs_.get(one.file_section, one.about->file_key)) : std::string();
        if (!remembered.empty()) {
            FileCheck cached;
            if (rom_cache_.find(rom_cache_key(one), remembered, cached)) {
                use_game_file(which, remembered, true, &cached);
            } else {
                use_game_file(which, remembered, true);  // (behind the window: games appear as checks finish)
            }
        }
        // (a file the port knows of near the program, or in the folder the download was unpacked to, is looked for
        // once the check of a remembered one is done: frame(), which knows whether it turned out usable)
        beside_wanted_ = beside_wanted_ || (one.about->game_page && one.about->find_beside) ||
                         (one.about->game_page && one.about->candidates && std::filesystem::is_directory(roms_beside(), unreadable)) ||
                         (one.about->game_page && std::any_of(slots_.begin(), slots_.end(), [&](const auto& other) {
                              return other.get() != &one && other->exe == one.exe;  // (its file: look_beside)
                          }));
    }
    migrate_global_display();
    find_shared();
    give_shared();
    if (!collection_ && about_.game_page && (about_.open_on_game_page || about_.own_pages_after_game)) {
        page_ = place_of(Page::Game);
    }
    // The keys and buttons: a port's game's, or a collection's first game's that is here (they are set for all)
    size_t first = 0;
    for (size_t which = 0; which < slots_.size(); which++) {
        if (slots_[which]->has_program()) {
            first = which;
            break;
        }
    }
    bindings_ = recomp::LoadBindings(slots_[first]->settings.path().u8string(), shared_table());
    pad_choices_ = recomp::LoadPadChoices(slots_[first]->settings.path().u8string());
    // (and each game's own, for those given one)
    own_bindings_.resize(slots_.size());
    for (size_t which = 0; which < slots_.size(); which++) {
        if (own_layout(which)) {
            own_bindings_[which] = recomp::LoadBindings(slots_[which]->settings.path().u8string(), slots_[which]->about->bindings);
        }
    }
#ifdef LAUNCHER_UPDATE_REPO
#ifdef _WIN32
    const char* launcher_name = LAUNCHER_GAME_EXE "-launcher.exe";
#else
    const char* launcher_name = LAUNCHER_GAME_EXE "-launcher";
#endif
    updater_ = std::make_unique<launcher::Updater>(program_folder_, launcher_name, LAUNCHER_VERSION, LAUNCHER_UPDATE_REPO, wake);
    if (std::getenv("RECOMP_UPDATE_RELEASES")) {
        updater_->check();  // (a test's list of releases: checked for pictures too)
    }
#endif
#ifdef LAUNCHER_MESSAGES_URL
#ifdef __ANDROID__
    const char* platform = "android";
#else
    const char* platform = launcher::Updater::platform();
#endif
    messages_ = std::make_unique<launcher::Messages>(LAUNCHER_MESSAGES_URL, LAUNCHER_PROJECT, LAUNCHER_VERSION, platform, wake);
    if (std::getenv("RECOMP_MESSAGES")) {
        messages_->load();  // (a test's messages: read for pictures too)
    }
#endif
}

App::~App() {
    for (auto& [id, picture] : pictures_) {
        if (picture.texture) {
            SDL_DestroyTexture(picture.texture);
        }
        if (picture.behind) {
            SDL_DestroyTexture(picture.behind);
        }
    }
    for (auto& [path, texture] : scene_pictures_) {
        if (texture) {
            SDL_DestroyTexture(texture);
        }
    }
    stopping_ = true;  // (a look in the folder the download was unpacked to ends after the game it is on)
    start_free_.notify_all();
    if (features_thread_.joinable()) {
        features_thread_.join();
    }
    for (auto& one : slots_) {
        if (one->checker.joinable()) {
            one->checker.join();
        }
    }
    rom_cache_step(true);
    if (features_save_pending_) {
        features_step();
    }
    if (finder_.joinable()) {
        finder_.join();
    }
    if (beside_.joinable()) {
        beside_.join();
    }
    clips_.stop = true;
    if (clips_.thread.joinable()) {
        clips_.thread.join();  // (its game's program ended with it)
    }
    if (covers_thread_.joinable()) {
        covers_thread_.join();  // (stopping_: it stops after the game it is on)
    }
}

bool App::busy() const {
    for (const launcher::CustomPage& page : about_.pages) {
        if (page.busy && page.busy()) {
            return true;
        }
    }
    for (const auto& one : slots_) {
        if (one->checking) {
            return true;
        }
    }
#ifdef LAUNCHER_UPDATE_REPO
    if (updater_->busy()) {
        return true;
    }
#endif
#ifdef LAUNCHER_MESSAGES_URL
    if (messages_->busy()) {
        return true;
    }
#endif
    // (not a game that is running: the launcher behind it draws only when something happens, as when idle, so it takes
    // nothing from the game; the game's end wakes it, game_process.cpp)
    return finding_ || beside_running_ || features_loading_;
}

bool App::ready_for_keys() const {
    if (!collection_) {
        return !busy() && !any_running();
    }
    return !finding_ && !beside_running_ && !features_loading_ &&
           std::none_of(slots_.begin(), slots_.end(), [](const auto& one) { return one->checking.load(); });
}

bool App::any_running() const {
    return std::any_of(slots_.begin(), slots_.end(), [](const auto& one) { return one->game.running(); });
}

bool App::navigation_paused() const {
    if (capture_action_ >= 0 || nav_hold_ || pad_setup_on_ || big_picture_.on) {
        return true;
    }
    if (collection_) {
        // (a window that is not shown, for pictures, is never in front)
        return any_running() && interactive_ && !(SDL_GetWindowFlags(window_) & SDL_WINDOW_INPUT_FOCUS);
    }
    return any_running();
}

// Games for a list to choose one from (the Online page's Host and Invite to): A to Z by name, whatever the
// sidebar's order, as a long collection's sidebar order (by series) is no help in a list (cps2recomp)
std::vector<size_t> App::by_name(std::vector<size_t> games) const {
    const auto lower = [](std::string text) {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return text;
    };
    std::stable_sort(games.begin(), games.end(), [&](size_t a, size_t b) { return lower(slots_[a]->name) < lower(slots_[b]->name); });
    return games;
}

std::vector<size_t> App::titled() const {
    std::vector<size_t> list;
    for (size_t which : order_) {
        const Slot& one = *slots_[which];
        if (!one.has_program() || !on_hardware(which)) {
            continue;  // (before the lock: on_hardware() may work out the filters, which asks titled())
        }
        std::lock_guard<std::mutex> lock(mutex_);
        if (!one.file_path.empty() && !one.checking && one.file.usable()) {
            list.push_back(which);
        }
    }
    return list;
}

std::string App::sort_by() const {
    const std::string by = prefs_.get("games", "sort");
    return by == "name" || by == "released" || by == "added" ? by : std::string();
}

std::vector<std::string> App::hardwares() const {
    std::vector<std::string> list;
    for (const auto& one : slots_) {
        if (!one->hardware.empty() && one->has_program() && std::find(list.begin(), list.end(), one->hardware) == list.end()) {
            list.push_back(one->hardware);
        }
    }
    return list.size() > 1 ? list : std::vector<std::string>();
}

std::vector<std::string> App::orientations() const {
    std::vector<std::string> list;
    for (const auto& one : slots_) {
        if (!one->orientation.empty() && one->has_program() && std::find(list.begin(), list.end(), one->orientation) == list.end()) {
            list.push_back(one->orientation);
        }
    }
    std::sort(list.begin(), list.end());  // (Tate before Yoko, whichever game comes first)
    return list.size() > 1 ? list : std::vector<std::string>();
}

void App::know_filters() const {
    const std::string chosen = prefs_.get("games", "hardware");
    const std::vector<std::string> list = hardwares();
    hardware_chosen_ = std::find(list.begin(), list.end(), chosen) != list.end() ? chosen : std::string();
    const std::string stood = prefs_.get("games", "orientation");
    const std::vector<std::string> ways = orientations();
    orientation_chosen_ = std::find(ways.begin(), ways.end(), stood) != ways.end() ? stood : std::string();
    filters_known_ = true;  // (the hardware first: titled() below asks on_hardware())
    const bool any_checking = std::any_of(slots_.begin(), slots_.end(), [](const auto& one) { return one->checking.load(); });
    installed_only_ = collection_ && prefs_.get("games", "installed_only") == "1" && (any_checking || !titled().empty());
}

std::string App::hardware_chosen() const {
    if (!filters_known_) {
        know_filters();
    }
    return hardware_chosen_;
}

std::string App::orientation_chosen() const {
    if (!filters_known_) {
        know_filters();
    }
    return orientation_chosen_;
}

bool App::on_hardware(size_t which) const {
    if (!filters_known_) {
        know_filters();
    }
    return (hardware_chosen_.empty() || slots_[which]->hardware == hardware_chosen_) &&
           (orientation_chosen_.empty() || slots_[which]->orientation == orientation_chosen_);
}

bool App::installed_only() const {
    if (!filters_known_) {
        know_filters();
    }
    return installed_only_;
}

bool App::shown(size_t which) const {
    const Slot& one = *slots_[which];
    if (!one.has_program() || !on_hardware(which)) {
        return false;
    }
    if (!installed_only()) {
        return true;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    return !one.file_path.empty() && (one.checking || one.file.usable());
}

// The player's favourite games ([games] favorites: their ids, a space between), a game's versions and mods its own
std::string App::favorite_id(size_t which) const {
    const size_t base = mod_base(which);
    return slots_[base == std::string::npos ? which : base]->id;
}

bool App::favorite(size_t which) const {
    std::istringstream ids(prefs_.get("games", "favorites"));
    const std::string id = favorite_id(which);
    for (std::string one; ids >> one;) {
        if (one == id) {
            return true;
        }
    }
    return false;
}

void App::set_favorite(size_t which, bool on) {
    std::istringstream ids(prefs_.get("games", "favorites"));
    const std::string id = favorite_id(which);
    std::string kept;
    for (std::string one; ids >> one;) {
        if (one != id) {
            kept += (kept.empty() ? "" : " ") + one;
        }
    }
    if (on) {
        kept += (kept.empty() ? "" : " ") + id;
    }
    prefs_.set("games", "favorites", kept);
    prefs_.save();
}

int App::fixed_pages() const {
    return collection_ ? 3 + (collection_->multi.empty() ? 0 : 1) + (collection_->lobby ? 1 : 0) + (tabbed() ? 1 : 0) : 0;
}

int App::page_count() const {
    if (collection_) {
        return fixed_pages() + static_cast<int>(rows().size());
    }
    return static_cast<int>(single_layout().size());
}

std::vector<int> App::single_layout() const {
    const auto page = [](Page kind) { return -1 - static_cast<int>(kind); };
    std::vector<int> layout, own;
    for (size_t i = 0; i < about_.pages.size(); i++) {
        own.push_back(static_cast<int>(i));
    }
    const bool online = about_.online_page && about_.online.host_argument && about_.online.join_argument;
    if (!about_.own_pages_after_game) {
        layout = own;
    }
    if (about_.game_page) {
        layout.push_back(page(Page::Game));
    }
    if (online) {
        layout.push_back(page(Page::Online));
    }
    if (about_.own_pages_after_game) {
        layout.insert(layout.end(), own.begin(), own.end());
    }
    layout.push_back(page(Page::Features));
    layout.push_back(page(Page::Controllers));
    return layout;
}

int App::port_page(int index) const {
    if (collection_) {
        return -1;
    }
    const std::vector<int> layout = single_layout();
    return index >= 0 && static_cast<size_t>(index) < layout.size() && layout[static_cast<size_t>(index)] >= 0 ? layout[static_cast<size_t>(index)] : -1;
}

int App::place_of(Page kind) const {
    const std::vector<int> layout = single_layout();
    for (size_t i = 0; i < layout.size(); i++) {
        if (layout[i] == -1 - static_cast<int>(kind)) {
            return static_cast<int>(i);
        }
    }
    return 0;
}

// A game's row is in the list (and so has a page) only with its series open, and a mod's or a version's only with its
// game's mods open too
void App::open_to(size_t which) {
    if (!slots_[which]->series.empty() && !series_open(slots_[which]->series)) {
        open_series(slots_[which]->series, true);
    }
    const size_t parent = mod_parent(which);
    if (parent != std::string::npos && !mods_open(slots_[parent]->id)) {
        open_mods(slots_[parent]->id, true);
    }
}

void App::set_page(const std::string& id) {
    if (id == "multi" && !collection_->multi.empty()) {
        page_ = fixed_pages() - (tabbed() ? 2 : 1);
    }
    if (id == "tools" && collection_ && tabbed()) {
        page_ = fixed_pages() - 1;
    }
    if (id == "online" && collection_ && collection_->lobby) {
        page_ = 1;
    }
    for (size_t which : titled()) {
        if (slots_[which]->id == id) {
            open_to(which);
        }
    }
    std::vector<Row> list = rows();
    for (size_t i = 0; i < list.size(); i++) {
        if (!list[i].series && slots_[list[i].game]->id == id) {
            page_ = fixed_pages() + static_cast<int>(i);
        }
    }
}

void App::load_order() {
    order_.clear();
    std::stringstream ids(prefs_.get("games", "order"));
    for (std::string id; std::getline(ids, id, ',');) {
        for (size_t which = 0; which < slots_.size(); which++) {
            if (slots_[which]->id == id && std::find(order_.begin(), order_.end(), which) == order_.end()) {
                order_.push_back(which);
            }
        }
    }
    for (size_t which = 0; which < slots_.size(); which++) {
        if (std::find(order_.begin(), order_.end(), which) == order_.end()) {
            order_.push_back(which);
        }
    }
    // (sorted: by name, by when they came out, or by when they were added to the collection, the newest first; the
    // unknown last; each series where its first game falls)
    const std::string by = sort_by();
    auto lower = [](std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    };
    if (by == "name") {
        std::stable_sort(order_.begin(), order_.end(), [&](size_t a, size_t b) { return lower(slots_[a]->name) < lower(slots_[b]->name); });
    } else if (by == "released") {
        std::stable_sort(order_.begin(), order_.end(), [&](size_t a, size_t b) {
            const std::string &x = slots_[a]->released, &y = slots_[b]->released;
            if (x.empty() != y.empty()) {
                return y.empty();
            }
            return x != y ? x < y : lower(slots_[a]->name) < lower(slots_[b]->name);
        });
    } else if (by == "added") {
        std::stable_sort(order_.begin(), order_.end(), [&](size_t a, size_t b) {
            const std::string &x = slots_[a]->added, &y = slots_[b]->added;
            if (x.empty() != y.empty()) {
                return y.empty();
            }
            return x != y ? x > y : lower(slots_[a]->name) < lower(slots_[b]->name);
        });
    }
    group_order();
}

void App::group_order() {
    std::vector<size_t> list = titled();
    std::vector<size_t> grouped;
    for (size_t which : order_) {
        const std::string& series = slots_[which]->series;
        if (series.empty()) {
            grouped.push_back(which);
            continue;
        }
        auto same = [&](size_t one) { return slots_[one]->series == series; };
        auto first = std::find_if(list.begin(), list.end(), same);
        if (which == (first != list.end() ? *first : *std::find_if(order_.begin(), order_.end(), same))) {
            std::copy_if(order_.begin(), order_.end(), std::back_inserter(grouped), same);
        }
    }
    // (a game's mods right after it, in the order they had: they move with it)
    auto parent = [&](size_t which) {
        const std::string& of = slots_[which]->mod_of;
        auto at = std::find_if(grouped.begin(), grouped.end(), [&](size_t one) { return !of.empty() && slots_[one]->id == of; });
        return at != grouped.end() && slots_[*at]->mod_of.empty() ? static_cast<long>(*at) : -1L;
    };
    order_.clear();
    for (size_t which : grouped) {
        if (parent(which) >= 0) {
            continue;
        }
        order_.push_back(which);
        for (size_t mod : grouped) {
            if (parent(mod) == static_cast<long>(which)) {
                order_.push_back(mod);
            }
        }
    }
    for (auto& slot : slots_) {
        slot->mod_children.clear();
    }
    for (size_t one : order_) {
        const size_t base = slots_[one]->base_index;
        if (base != std::string::npos) {
            slots_[base]->mod_children.push_back(one);
        }
    }
}

size_t App::mod_parent(size_t which) const {
    const std::string& of = slots_[which]->mod_of;
    if (of.empty()) {
        return std::string::npos;
    }
    for (size_t one : titled()) {
        if (slots_[one]->id == of && slots_[one]->mod_of.empty()) {
            return one;
        }
    }
    return std::string::npos;
}

std::vector<size_t> App::mods_of(size_t which) const {
    std::vector<size_t> list;
    for (size_t one : titled()) {
        if (mod_parent(one) == which) {
            list.push_back(one);
        }
    }
    return list;
}

std::vector<size_t> App::with_mods(const std::vector<size_t>& list) const {
    std::vector<size_t> all;
    for (size_t which : list) {
        all.push_back(which);
        for (size_t mod : mods_of(which)) {
            all.push_back(mod);
        }
    }
    return all;
}

bool App::mods_open(const std::string& id) const {
    std::stringstream ids(prefs_.get("games", "mods_open"));
    for (std::string one; std::getline(ids, one, ',');) {
        if (one == id) {
            return true;
        }
    }
    return false;
}

void App::open_mods(const std::string& id, bool open) {
    std::stringstream ids(prefs_.get("games", "mods_open"));
    std::string kept;
    for (std::string one; std::getline(ids, one, ',');) {
        if (one != id && !one.empty()) {
            kept += (kept.empty() ? "" : ",") + one;
        }
    }
    if (open) {
        kept += (kept.empty() ? "" : ",") + id;
        opened_ = "mods:" + id;
    }
    prefs_.set("games", "mods_open", kept);
    prefs_.save();
}

std::vector<std::vector<size_t>> App::units() const {
    std::vector<std::vector<size_t>> list;
    for (size_t which : titled()) {
        if (mod_parent(which) != std::string::npos) {
            continue;  // (under its game's row, and moved with it)
        }
        const std::string& series = slots_[which]->series;
        if (!series.empty() && !list.empty() && slots_[list.back().front()]->series == series) {
            list.back().push_back(which);
        } else {
            list.push_back({which});
        }
    }
    return list;
}

// A unit is a series' row (with its games under it) when its games have a series, even if it is the only game of
// it so far (a kind of game, Shoot-'em-ups, before the second comes)
bool App::grouped(const std::vector<size_t>& unit) const {
    return !unit.empty() && !slots_[unit.front()]->series.empty();
}

std::vector<App::Row> App::rows() const {
    std::vector<Row> list;
    // (a game's mods under its row, while it is open)
    auto mods = [&](size_t which) {
        if (mods_open(slots_[which]->id)) {
            for (size_t mod : mods_of(which)) {
                list.push_back({mod, false, true, true});
            }
        }
    };
    for (const std::vector<size_t>& unit : units()) {
        if (!grouped(unit)) {
            list.push_back({unit.front()});
            mods(unit.front());
            continue;
        }
        list.push_back({unit.front(), true});
        if (series_open(slots_[unit.front()]->series)) {
            for (size_t which : unit) {
                list.push_back({which, false, true});
                mods(which);
            }
        }
    }
    return list;
}

bool App::series_open(const std::string& series) const {
    std::stringstream names(prefs_.get("games", "open"));
    for (std::string name; std::getline(names, name, ',');) {
        if (name == series) {
            return true;
        }
    }
    return false;
}

void App::open_series(const std::string& series, bool open) {
    std::stringstream names(prefs_.get("games", "open"));
    std::string kept;
    for (std::string name; std::getline(names, name, ',');) {
        if (name != series && !name.empty()) {
            kept += (kept.empty() ? "" : ",") + name;
        }
    }
    if (open) {
        kept += (kept.empty() ? "" : ",") + series;
        opened_ = series;
    }
    prefs_.set("games", "open", kept);
    prefs_.save();
}

void App::keep_page(const std::function<void()>& change) {
    size_t which = 0;
    Page kind = own_page(page_, &which);
    std::string series = kind == Page::Series ? slots_[which]->series : std::string();
    change();
    if (kind != Page::Title && kind != Page::Series) {
        return;
    }
    std::vector<Row> list = rows();
    for (size_t i = 0; i < list.size(); i++) {
        const Row& row = list[i];
        bool same = kind == Page::Series ? row.series && slots_[row.game]->series == series
                                         : !row.series && row.game == which;
        // (a game of a series that has closed: the series)
        bool closed = kind == Page::Title && row.series && slots_[row.game]->series == slots_[which]->series;
        // (a mod whose game's row has closed: that game)
        closed = closed || (kind == Page::Title && !row.series && !row.mod && !slots_[which]->mod_of.empty() &&
                            slots_[row.game]->id == slots_[which]->mod_of);
        if (same || closed) {
            page_ = fixed_pages() + static_cast<int>(i);
            if (same) {
                break;
            }
        }
    }
}

void App::reorder(const std::vector<size_t>& list) {
    keep_page([&] {
        // (the games with a page take the places such games had; those without stay where they are)
        std::vector<size_t> before = titled();
        size_t next = 0;
        for (size_t& one : order_) {
            if (next < list.size() && std::find(before.begin(), before.end(), one) != before.end()) {
                one = list[next++];
            }
        }
        group_order();
        std::string ids;
        for (size_t one : order_) {
            ids += (ids.empty() ? "" : ",") + slots_[one]->id;
        }
        prefs_.set("games", "order", ids);
        prefs_.set("games", "sort", ""); // (a game moved: what is shown is the player's own order now)
        prefs_.save();
    });
}

void App::move_game(size_t which, int place) {
    std::vector<std::vector<size_t>> list = units();
    for (size_t unit = 0; unit < list.size(); unit++) {
        std::vector<size_t>& games = list[unit];
        auto at = std::find(games.begin(), games.end(), which);
        if (at == games.end()) {
            continue;
        }
        if (games.size() == 1) {
            move_unit(unit, place);
            return;
        }
        place = std::clamp(place, 0, static_cast<int>(games.size()) - 1);
        if (at - games.begin() == place) {
            return;
        }
        games.erase(at);
        games.insert(games.begin() + place, which);
        std::vector<size_t> flat;
        for (const std::vector<size_t>& one : list) {
            flat.insert(flat.end(), one.begin(), one.end());
        }
        reorder(with_mods(flat));
        return;
    }
}

void App::move_unit(size_t unit, int place) {
    std::vector<std::vector<size_t>> list = units();
    if (unit >= list.size() || list.size() < 2) {
        return;
    }
    place = std::clamp(place, 0, static_cast<int>(list.size()) - 1);
    if (static_cast<int>(unit) == place) {
        return;
    }
    std::vector<size_t> moved = list[unit];
    list.erase(list.begin() + static_cast<long>(unit));
    list.insert(list.begin() + place, moved);
    std::vector<size_t> flat;
    for (const std::vector<size_t>& one : list) {
        flat.insert(flat.end(), one.begin(), one.end());
    }
    reorder(with_mods(flat));
}

// The launcher's own page at a place in the sidebar (a port's pages come first), or Page::Count; for a
// collection's game's page, which game
Page App::own_page(int index, size_t* which) const {
    if (collection_) {
        int fixed = fixed_pages();
        if (index < fixed) {
            // (Games, then Online where there is one: the pages played from; then the settings, then Multi game and, as tabs, Tools)
            int online = collection_->lobby ? 1 : 0;
            return index == 0          ? Page::Library
                   : index < 1 + online ? Page::Online
                   : index == 1 + online ? Page::Features
                   : index == 2 + online ? Page::Controllers
                   : tabbed() && index == fixed - 1 ? Page::Tools
                                         : Page::Multi;
        }
        std::vector<Row> list = rows();
        if (index < fixed || static_cast<size_t>(index - fixed) >= list.size()) {
            return Page::Count;
        }
        const Row& row = list[static_cast<size_t>(index - fixed)];
        if (which) {
            *which = row.game;
        }
        return row.series ? Page::Series : Page::Title;
    }
    const std::vector<int> layout = single_layout();
    if (index < 0 || static_cast<size_t>(index) >= layout.size() || layout[static_cast<size_t>(index)] >= 0) {
        return Page::Count;
    }
    return static_cast<Page>(-1 - layout[static_cast<size_t>(index)]);
}

launcher::PageContext App::context(float width) {
    Slot& one = slot();
    launcher::PageContext context{width, window_, prefs_, one.settings, one.folder, program_folder_, one.game.running(), one.game.exit_code(), one.play_error, {}};
    context.play = [this] { play(slot_); };
    return context;
}

// ---- game file ---------------------------------------------------------------------------

#ifdef __ANDROID__
// Android: the system's picker gives documents, not files the games can open. The app's activity (in the port's
// Java) copies those the player chooses into a folder of the launcher's, by their own names:
//   void importFiles(String folder, boolean many)   the picker, then the copies
//   String importResult()   the copies' paths, one a line ("" for none), or null while it is choosing and copying
// Their paths, once that is done (on a thread of the caller's: it waits for the player)
std::vector<std::string> import_files(const std::filesystem::path& folder, bool many) {
    std::vector<std::string> paths;
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    jobject activity = static_cast<jobject>(SDL_GetAndroidActivity());
    if (!env || !activity) {
        return paths;
    }
    jclass activity_class = env->GetObjectClass(activity);
    jmethodID import = env->GetMethodID(activity_class, "importFiles", "(Ljava/lang/String;Z)V");
    jmethodID result = env->GetMethodID(activity_class, "importResult", "()Ljava/lang/String;");
    if (import && result) {
        jstring folder_text = env->NewStringUTF(folder.string().c_str());
        env->CallVoidMethod(activity, import, folder_text, static_cast<jboolean>(many));
        env->DeleteLocalRef(folder_text);
        for (;;) {
            SDL_Delay(100);
            jstring text = static_cast<jstring>(env->CallObjectMethod(activity, result));
            if (env->ExceptionCheck()) {
                env->ExceptionClear();
                break;
            }
            if (!text) {
                continue;
            }
            const char* chars = env->GetStringUTFChars(text, nullptr);
            std::istringstream lines(chars ? chars : "");
            for (std::string line; std::getline(lines, line);) {
                if (!line.empty()) {
                    paths.push_back(line);
                }
            }
            env->ReleaseStringUTFChars(text, chars);
            env->DeleteLocalRef(text);
            break;
        }
    }
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
    }
    env->DeleteLocalRef(activity_class);
    env->DeleteLocalRef(activity);
    return paths;
}

// A folder (a custom soundtrack's, say) is not copied: the system's folder picker gives a tree's content:// URI, which
// the app keeps the right to read (takePersistableUriPermission) and the game reads the files of through the activity
// (descriptors, not paths), in the port's Java:
//   void pickFolder()   the picker (ACTION_OPEN_DOCUMENT_TREE)
//   String pickFolderResult()   the tree's URI, "" if none was chosen, or null while it is choosing
// The URI, once chosen (on a thread of the caller's: it waits for the player); "" for none
std::string pick_folder() {
    std::string uri;
    JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    jobject activity = static_cast<jobject>(SDL_GetAndroidActivity());
    if (!env || !activity) {
        return uri;
    }
    jclass activity_class = env->GetObjectClass(activity);
    jmethodID pick = env->GetMethodID(activity_class, "pickFolder", "()V");
    jmethodID result = env->GetMethodID(activity_class, "pickFolderResult", "()Ljava/lang/String;");
    if (pick && result) {
        env->CallVoidMethod(activity, pick);
        for (;;) {
            SDL_Delay(100);
            jstring text = static_cast<jstring>(env->CallObjectMethod(activity, result));
            if (env->ExceptionCheck()) {
                env->ExceptionClear();
                break;
            }
            if (!text) {
                continue;
            }
            const char* chars = env->GetStringUTFChars(text, nullptr);
            uri = chars ? chars : "";
            env->ReleaseStringUTFChars(text, chars);
            env->DeleteLocalRef(text);
            break;
        }
    }
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
    }
    env->DeleteLocalRef(activity_class);
    env->DeleteLocalRef(activity);
    return uri;
}

// A tree's URI as the player reads it: its path ("primary:Music/Soundtrack"), the part after /tree/ decoded
std::string tree_name(const std::string& uri) {
    const size_t at = uri.find("/tree/");
    if (uri.rfind("content://", 0) != 0 || at == std::string::npos) {
        return uri;
    }
    std::string name;
    for (size_t i = at + 6; i < uri.size(); i++) {
        if (uri[i] == '%' && i + 2 < uri.size() && std::isxdigit(static_cast<unsigned char>(uri[i + 1])) && std::isxdigit(static_cast<unsigned char>(uri[i + 2]))) {
            name += static_cast<char>(std::stoi(uri.substr(i + 1, 2), nullptr, 16));
            i += 2;
        } else {
            name += uri[i];
        }
    }
    return name;
}

// Where those copies go: a folder beside the launcher's own (one game's file is still found among the others there)
std::filesystem::path imported_folder() {
    return player_folder(LAUNCHER_GAME_NAME, LAUNCHER_HOME_ENV) / "roms";
}
#endif

void App::choose_game_file(size_t which) {
#ifdef __ANDROID__
    picked_for_ = which;
    const launcher::Description* about = slots_[which]->about;
    const bool many = about->file_many;
    const std::string pattern = about->file_filter.pattern ? about->file_filter.pattern : "*";
    std::thread([this, about, many, pattern] {
        std::vector<std::string> paths = import_files(imported_folder(), many);
        if (!paths.empty()) {
            // (of several, one the filter names: a disc's .cue among its tracks; the first its check finds good, where
            // two discs' files were chosen at once)
            std::string chosen = paths.front();
            if (many && pattern != "*") {
                std::vector<std::string> named_paths;
                for (const std::string& path : paths) {
                    std::string ext = std::filesystem::u8path(path).extension().u8string();
                    if (!ext.empty()) {
                        ext.erase(0, 1);
                    }
                    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    bool named = false;
                    for (size_t at = 0; at <= pattern.size();) {
                        const size_t end = std::min(pattern.find(';', at), pattern.size());
                        named = named || (!ext.empty() && pattern.compare(at, end - at, ext) == 0);
                        at = end + 1;
                    }
                    if (named) {
                        named_paths.push_back(path);
                    }
                }
                if (!named_paths.empty()) {
                    chosen = named_paths.front();
                }
                for (const std::string& path : named_paths) {
                    if (about->check && about->check(path).result == launcher::FileCheck::Result::Good) {
                        chosen = path;
                        break;
                    }
                }
            }
            std::lock_guard<std::mutex> lock(mutex_);
            picked_ = chosen;
            picked_folder_ = false;
        }
        wake();
    }).detach();
    return;
#endif
    const Slot& one = *slots_[which];
    std::string start = one.file_path.empty() ? std::string() : std::filesystem::u8path(one.file_path).parent_path().u8string();
    picked_for_ = which;
    SDL_ShowOpenFileDialog(
        [](void* self, const char* const* files, int) {
            if (files && files[0]) {
                App* app = static_cast<App*>(self);
                std::lock_guard<std::mutex> lock(app->mutex_);
                app->picked_ = files[0];
                app->picked_folder_ = false;
            }
            wake();
        },
        this, window_, &one.about->file_filter, 1, start.empty() ? nullptr : start.c_str(), false);
}

void App::choose_folder() {
    picked_for_ = kAnyGame;
#ifdef __ANDROID__
    // (the sets chosen, copied into the launcher's folder for them, which is then looked in for every game)
    std::thread([this] {
        if (!import_files(imported_folder(), true).empty()) {
            std::lock_guard<std::mutex> lock(mutex_);
            picked_ = imported_folder().u8string();
            picked_folder_ = true;
        }
        wake();
    }).detach();
    return;
#endif
    SDL_ShowOpenFolderDialog(
        [](void* self, const char* const* files, int) {
            if (files && files[0]) {
                App* app = static_cast<App*>(self);
                std::lock_guard<std::mutex> lock(app->mutex_);
                app->picked_ = files[0];
                app->picked_folder_ = true;
            }
            wake();
        },
        this, window_, nullptr, false);
}

void App::choose_folder_for(size_t which, int choice) {
    const Slot& one = *slots_[which];
    std::string start = prefs_.get(one.file_section, one.about->folders[static_cast<size_t>(choice)].key);
    picked_for_ = which;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        picked_choice_ = choice;
    }
#ifdef __ANDROID__
    // (the system's folder picker, which keeps the right to read the tree it gives)
    std::thread([this] {
        const std::string uri = pick_folder();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!uri.empty()) {
                picked_ = uri;
                picked_folder_ = true;
            } else {
                picked_choice_ = -1;
            }
        }
        wake();
    }).detach();
    return;
#endif
    SDL_ShowOpenFolderDialog(
        [](void* self, const char* const* files, int) {
            App* app = static_cast<App*>(self);
            std::lock_guard<std::mutex> lock(app->mutex_);
            if (files && files[0]) {
                app->picked_ = files[0];
                app->picked_folder_ = true;
            } else {
                app->picked_choice_ = -1;
            }
            wake();
        },
        this, window_, start.empty() ? nullptr : start.c_str(), false);
}

void App::set_folder_choice(size_t which, int choice, const std::string& path) {
    Slot& one = *slots_[which];
    prefs_.set(one.file_section, one.about->folders[static_cast<size_t>(choice)].key, path);
    prefs_.save();
}

#ifdef __ANDROID__
// Files of the player's copied into a Sound card's folder in the game's own (FolderChoice::add_button)
void App::add_folder_files(size_t which, int choice) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (folder_add_.adding) {
            return;
        }
        folder_add_ = FolderAdd{which, choice, true, -1};
    }
    const std::filesystem::path folder =
        slots_[which]->folder / std::filesystem::u8path(slots_[which]->about->folders[static_cast<size_t>(choice)].add_folder);
    std::thread([this, folder] {
        const size_t count = import_files(folder, true).size();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            folder_add_.adding = false;
            folder_add_.added = count ? static_cast<int>(count) : -1;
        }
        wake();
    }).detach();
}
#endif

// A Sound card's folder made from a file of the player's (FolderChoice::make_button): the file asked for first
void App::choose_make_file(size_t which, int choice) {
    const launcher::FolderChoice& folder = slots_[which]->about->folders[static_cast<size_t>(choice)];
    picked_for_ = which;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        picked_make_choice_ = choice;
    }
    SDL_ShowOpenFileDialog(
        [](void* self, const char* const* files, int) {
            if (files && files[0]) {
                App* app = static_cast<App*>(self);
                std::lock_guard<std::mutex> lock(app->mutex_);
                app->picked_ = files[0];
                app->picked_folder_ = false;
                app->picked_make_ = app->picked_make_choice_;
            }
            wake();
        },
        this, window_, &folder.make_filter, 1, nullptr, false);
}

// ... then the game started unseen with the folder's make_argument, the file and the folder it is to make
void App::folder_make_start(size_t which, int choice, const std::string& file) {
    if (folder_make_.game && folder_make_.game->running()) {
        return;
    }
    Slot& one = *slots_[which];
    const launcher::FolderChoice& folder = one.about->folders[static_cast<size_t>(choice)];
    folder_make_ = FolderMake{};
    folder_make_.which = which;
    folder_make_.choice = choice;
    folder_make_.folder = one.folder / std::filesystem::u8path(folder.make_folder);
    folder_make_.log = one.folder / "logs" / "make.log";
    Target target;
    target.about = one.about;
    target.file_section = one.file_section;
    target.video_section = one.video_section;
    target.folder = one.folder;
    std::error_code error;
    std::filesystem::create_directories(one.folder / "logs", error);
    std::filesystem::remove(folder_make_.log, error);
    std::vector<std::string> arguments = arguments_for(prefs_, target);
    const auto made = folder_make_.folder.u8string();
    arguments.insert(arguments.end(), {folder.make_argument, file, std::string(made.begin(), made.end())});
    auto game = std::make_unique<GameProcess>();
    std::string message;
    if (!one.has_program() || !game->start(one.program(), arguments, one.folder, message, folder_make_.log)) {
        folder_make_.said = message.empty() ? Tr("The game's program isn't there.") : message;
        folder_make_.failed = true;
        return;
    }
    folder_make_.said = Tr("Reading it…");
    folder_make_.game = std::move(game);
}

// Each frame while it runs: its log's last line, read a few times a second; at its end, the folder chosen (0) or why not
void App::folder_make_step() {
    FolderMake& make = folder_make_;
    if (!make.game) {
        return;
    }
    const bool ended = !make.game->running();
    const uint64_t now = SDL_GetTicks();
    if (!ended && now - make.looked < 250) {
        return;
    }
    make.looked = now;
    std::ifstream log(make.log, std::ios::binary);
    std::string line, last;
    while (std::getline(log, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (!line.empty()) {
            last = line;
        }
    }
    if (!last.empty()) {
        make.said = last;
    }
    if (!ended) {
        return;
    }
    const int code = make.game->exit_code();
    make.game.reset();
    if (code == 0) {
        const auto folder = make.folder.u8string();
        set_folder_choice(make.which, make.choice, std::string(folder.begin(), folder.end()));
    } else {
        make.failed = true;
        if (last.empty()) {
            make.said = TrFormat("It could not be made (the game ended with {}).", {std::to_string(code)});
        }
    }
}

void App::use_game_file(size_t which, const std::string& path, bool starting, const launcher::FileCheck* checked) {
    Slot& one = *slots_[which];
    if (one.checking) {
        return;
    }
    if (one.checker.joinable()) {
        one.checker.join();
    }
    // (the file launcher.ini names already, however it names it, is left as it is written there)
    const std::string kept = prefs_.get(one.file_section, one.about->file_key);
    const bool same = path == kept || path == read_file(kept);
    if (!same) {
        set_file_version(one, "");  // (another file: the version is the one it is)
    }
    one.file_path = path;
    // Remember where it is; the file itself is only ever read. (Written only when it changed: at the start this is
    // each game's set, and launcher.ini written again for each of a collection's dozens took seconds on Windows)
    if (!same) {
        prefs_.set(one.file_section, one.about->file_key, kept_file(path));
        prefs_.save();
    }
    if (checked) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            one.file = *checked;
        }
        if (!starting && rom_cache_.put(rom_cache_key(one), path, *checked)) {
            rom_cache_dirty_ = true;
            rom_cache_save_at_ = SDL_GetTicks();
        }
        return;
    }
    if (!one.about->check_on_thread && !starting) {
        one.file = one.about->check(path);
        if (rom_cache_.put(rom_cache_key(one), path, one.file)) {
            rom_cache_dirty_ = true;
            rom_cache_save_at_ = SDL_GetTicks();
        }
        return;
    }
    one.checking = true;
    const std::string cache_key = rom_cache_key(one);
    one.checker = std::thread([this, &one, path, starting, cache_key] {
        // (the launcher's start: every game's set checked behind the window, a few at once, while games appear as they finish)
        if (starting) {
            std::unique_lock<std::mutex> lock(start_gate_);
            start_free_.wait(lock, [this] { return start_checks_ > 0 || stopping_; });
            if (stopping_) {
                one.checking = false;
                return;
            }
            start_checks_--;
        }
        FileCheck result = one.about->check(path);
        if (starting) {
            {
                std::lock_guard<std::mutex> lock(start_gate_);
                start_checks_++;
            }
            start_free_.notify_one();
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            one.file = result;
            rom_cache_pending_.push_back({cache_key, path, result});
        }
        one.checking = false;
        wake();
    });
}

// The game's file forgotten (Clear): none chosen, as before one was, until another is chosen or dropped. The file
// itself is left where it is. What is found near the program or beside the download is looked for once a start, so
// not again now.
void App::clear_game_file(size_t which) {
    Slot& one = *slots_[which];
    if (one.checking) {
        return;
    }
    if (one.checker.joinable()) {
        one.checker.join();
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        one.file_path.clear();
        one.file = FileCheck{};
    }
    if (rom_cache_.erase(rom_cache_key(one))) {
        rom_cache_dirty_ = true;
        rom_cache_save_at_ = SDL_GetTicks();
    }
    prefs_.set(one.file_section, one.about->file_key, "");
    set_file_version(one, "");
    prefs_.save();
}

// A file the folder the download was unpacked to had for a game (Description::find_beside), its check already done
// on that thread: it becomes the game's unless the player chose one meanwhile, or the game's is usable. On this
// thread, so that launcher.ini is written by one thread only.
void App::adopt_file(size_t which, const std::string& path, const launcher::FileCheck& file) {
    Slot& one = *slots_[which];
    if (one.checking) {
        return;  // (a file being checked is the player's: theirs stays)
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!one.file_path.empty() && one.file.usable()) {
            return;
        }
        one.file_path = path;
        one.file = file;
    }
    if (rom_cache_.put(rom_cache_key(one), path, file)) {
        rom_cache_dirty_ = true;
        rom_cache_save_at_ = SDL_GetTicks();
    }
    set_file_version(one, "");
    // Remember where it is; the file itself is only ever read.
    prefs_.set(one.file_section, one.about->file_key, kept_file(path));
    prefs_.save();
}

// A collection's: the file or folder dropped or chosen, for whichever of the games it is. A folder is looked in
// for each game's file (its description's candidates), and so are the folders in it (folders.h, FoldersWithin: a
// player's sets sorted into CPS1, CPS2, CPS2 HACKS...); the folder itself may be one game's. A game's first
// candidate in any of those folders comes before its second in any (its own set, wherever it is, before its
// parent's), the nearer folder first. On a thread (a check may read a large file); frame() takes what was found.
void App::find_in(const std::string& path) {
    if (finding_) {
        return;
    }
    if (finder_.joinable()) {
        finder_.join();
    }
    finding_ = true;
    find_message_.clear();
    std::vector<std::pair<size_t, const launcher::Description*>> games;
    for (size_t which = 0; which < slots_.size(); which++) {
        if (slots_[which]->has_program()) {
            games.push_back({which, slots_[which]->about});
        }
    }
    finder_ = std::thread([this, path, games] {
        std::vector<FoundBeside> found;
        std::error_code error;
        std::filesystem::path given = std::filesystem::u8path(path);
        const std::vector<std::filesystem::path> folders = recomp::FoldersWithin(given);
        for (const auto& [which, about] : games) {
            std::vector<std::filesystem::path> tries = {given};
            if (about->candidates && !folders.empty()) {
                std::vector<std::vector<std::filesystem::path>> each;
                size_t longest = 0;
                for (const std::filesystem::path& folder : folders) {
                    each.push_back(about->candidates(folder));
                    longest = std::max(longest, each.back().size());
                }
                for (size_t n = 0; n < longest; n++) {
                    for (const std::vector<std::filesystem::path>& in : each) {
                        if (n < in.size()) {
                            tries.push_back(in[n]);
                        }
                    }
                }
            }
            for (const std::filesystem::path& one : tries) {
                if (!std::filesystem::exists(one, error)) {
                    continue;
                }
                launcher::FileCheck file = about->check(one.u8string());
                if (file.usable()) {
                    found.push_back({which, one.u8string(), std::move(file)});
                    break;
                }
            }
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            found_ = found;
            found_ready_ = true;
        }
        finding_ = false;
        wake();
    });
}

// The folder the download was unpacked to (folders.h: the app's own on macOS, the AppImage's), looked in for the
// games that have no usable file: what each game's description says may be there (Description::find_beside), tried
// in turn with the game's own check, so that a file it says is good is one Play will start. One thread for all of
// them, and one read of each file. frame() takes what it found.
void App::look_beside() {
    if (beside_started_) {
        return;
    }
    if (beside_.joinable()) {
        beside_.join();
    }
    beside_started_ = true;
    const std::filesystem::path install = recomp::InstallFolder(program_folder_);
    // (and a roms folder beside the launcher, with the folders in it, for a game that is looked for by its candidates)
    std::error_code roms_error;
    const std::filesystem::path roms = roms_beside();
    const bool has_roms = std::filesystem::is_directory(roms, roms_error);
    struct Wanting {
        size_t which;
        const launcher::Description* about;
        std::vector<std::string> kin;
    };
    std::vector<Wanting> games;
    for (size_t which = 0; which < slots_.size(); which++) {
        Slot& one = *slots_[which];
        // (a game that is another's program, started another way: that game's file may be its too)
        std::vector<std::string> kin;
        bool usable = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            usable = !one.file_path.empty() && one.file.usable();
            for (const auto& other : slots_) {
                if (other.get() != &one && other->exe == one.exe && !other->file_path.empty()) {
                    kin.push_back(other->file_path);
                }
            }
        }
        if (!one.about->game_page || (kin.empty() && !one.about->find_beside && !(has_roms && one.about->candidates)) ||
            !one.has_program()) {
            continue;
        }
        if (!usable) {
            games.push_back({which, one.about, std::move(kin)});
        }
    }
    if (games.empty()) {
        return;
    }
    beside_running_ = true;
    beside_ = std::thread([this, install, roms, has_roms, games] {
        std::vector<FoundBeside> found;
        // (the roms folder's folders, read once: as a chosen folder is, find_in)
        const std::vector<std::filesystem::path> roms_folders = has_roms ? recomp::FoldersWithin(roms) : std::vector<std::filesystem::path>();
        for (const auto& [which, about, kin] : games) {
            if (stopping_) {
                break;
            }
            std::vector<std::filesystem::path> tries;
            for (const std::string& file : kin) {
                tries.push_back(std::filesystem::u8path(file));
            }
            if (about->find_beside) {
                for (std::filesystem::path& file : about->find_beside(install)) {
                    tries.push_back(std::move(file));
                }
            }
            if (about->candidates && !roms_folders.empty()) {
                // (a game's first candidate in any of those folders before its second in any, the nearer folder first)
                std::vector<std::vector<std::filesystem::path>> each;
                size_t longest = 0;
                for (const std::filesystem::path& folder : roms_folders) {
                    each.push_back(about->candidates(folder));
                    longest = std::max(longest, each.back().size());
                }
                for (size_t n = 0; n < longest; n++) {
                    for (const std::vector<std::filesystem::path>& in : each) {
                        if (n < in.size()) {
                            tries.push_back(in[n]);
                        }
                    }
                }
            }
            for (const std::filesystem::path& one : tries) {
                if (stopping_) {
                    break;
                }
                std::error_code error;
                if (!std::filesystem::is_regular_file(one, error)) {
                    continue;
                }
                launcher::FileCheck file = about->check(one.u8string());
                if (file.usable()) {
                    found.push_back({which, one.u8string(), std::move(file)});
                    break;
                }
            }
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            beside_found_ = std::move(found);
            beside_ready_ = true;
        }
        wake();
    });
}

void App::play(size_t which, const std::vector<std::string>& extra, bool full_screen) {
    Slot& one = *slots_[which];
    if (one.game.running()) {
        return;  // (one of each game at a time: a second would share its settings and saves)
    }
    one.play_error.clear();
    one.online_refused = false;
    // (hosting or joining: one online match at a time, see Slot::online_run; watching one is not playing it)
    const launcher::Online& online = one.about->online;
    const bool hosting = !extra.empty() && online.host_argument && extra[0] == online.host_argument;
    const bool joining = !extra.empty() && online.join_argument && extra[0] == online.join_argument;
    if (hosting || joining) {
        if (const Slot* other = online_elsewhere(which)) {
            one.play_error = online_busy(*other);
            one.online_refused = true;
            return;
        }
    }
#ifdef LAUNCHER_UPDATE_REPO
    if (updater_->status().state == launcher::Updater::State::Installing || updater_->status().state == launcher::Updater::State::Installed) {
        one.play_error = "The update is being installed: the games start again after it.";
        return;
    }
#endif
    std::error_code error;
    if (one.about->saves_folder) {
        std::filesystem::create_directories(one.folder / "saves", error);
    }
    std::filesystem::create_directories(one.folder / "logs", error);
    launcher::rotate_logs(one.folder / "logs");
    one.settings.save();
    one.values_before = recomp::FeatureValues(one.settings, one.features);
    one.own_shader_before = recomp::shaders::Chosen(one.settings);
    Target target;
    target.about = one.about;
    target.file_section = one.file_section;
    target.video_section = one.video_section;
    target.folder = one.folder;
    target.full_screen = full_screen;
    std::vector<std::string> arguments = arguments_for(prefs_, target);
    arguments.insert(arguments.end(), extra.begin(), extra.end());
    // (started from Big Picture: Esc quits the game back to it, menu_sdl.h EscQuits)
    set_variable("RECOMP_ESC_QUITS", big_picture_.on ? "1" : "");
    launcher::take_power_request(folder_);  // (one left from before: not this game's)
    one.stopped_log.clear();
    one.stopped_reason.clear();
    // (seen as running from here: a game that stops before the next frame still has its end noticed, and its log kept)
    one.was_running = one.game.start(one.program(), arguments, one.folder, one.play_error, one.folder / "logs" / "game.log");
    one.online_run = hosting ? Slot::Online::Hosting : joining ? Slot::Online::Joined : Slot::Online::None;
}

// A game's program's arguments for Big Picture's live picture of it (Collection::preview_argument), as it would be started
std::vector<std::string> App::preview_arguments(size_t which) const {
    const Slot& one = *slots_[which];
    Target target;
    target.about = one.about;
    target.file_section = one.file_section;
    target.video_section = one.video_section;
    target.folder = one.folder;
    std::vector<std::string> arguments = arguments_for(prefs_, target);
    arguments.push_back(collection_->preview_argument);
    return arguments;
}

const App::Slot* App::online_elsewhere(size_t which) const {
    for (size_t i = 0; i < slots_.size(); i++) {
        if (i != which && slots_[i]->online_run != Slot::Online::None && slots_[i]->game.running()) {
            return slots_[i].get();
        }
    }
    return nullptr;
}

std::string App::online_busy(const Slot& other) const {
    return other.online_run == Slot::Online::Hosting
               ? TrFormat("{} is already hosting a match. A computer hosts one match at a time (a second one is never reached), so "
                          "close it first. To play while you wait for someone, host one game with Arcade while waiting on.",
                          {other.name})
               : TrFormat("{} is in an online match: close it first.", {other.name});
}

bool App::toggle_on(const Slot& one, const launcher::Toggle& toggle) const {
    if (toggle.needs) {
        for (const launcher::Toggle& other : one.about->display) {
            if (std::strcmp(other.key, toggle.needs) == 0 && !toggle_on(one, other)) {
                return false;
            }
        }
    }
    return toggle_state(prefs_, toggle_section(one.video_section, toggle), toggle);
}

void App::set_toggle(Slot& one, const launcher::Toggle& toggle, bool on) {
    launcher::reread_switches(prefs_, one.about->display, one.video_section);  // (a running game may have changed others)
    prefs_.set(toggle_section(one.video_section, toggle), toggle.key, on ? "1" : "0");
    for (const launcher::Toggle& other : one.about->display) {
        if (on && toggle.needs && std::strcmp(other.key, toggle.needs) == 0) {
            prefs_.set(toggle_section(one.video_section, other), other.key, "1");  // (what it needs comes on with it)
        }
        if (!on && other.needs && std::strcmp(other.needs, toggle.key) == 0) {
            prefs_.set(toggle_section(one.video_section, other), other.key, "0");  // (what needs it goes off with it)
        }
    }
    prefs_.save();
}

// ---- features ----------------------------------------------------------------------------

// Whether the launcher shows a feature at all: with Description::launcher_features_only, only those set before a game
// starts (kFeatureLauncher)
bool App::in_launcher(const recomp::FeatureInfo& info) const {
    return !about_.launcher_features_only || (info.flags & recomp::kFeatureLauncher) != 0;
}

bool App::feature_shown(const Slot& one, size_t feature) {
    if (!in_launcher(one.features[feature])) {
        return false;
    }
    if (!one.about->feature_shown) {
        return true;
    }
    bool good;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        good = !one.checking && one.file.result == FileCheck::Result::Good;
    }
    return one.about->feature_shown(one.features[feature].name, good ? one.file_path : std::string());
}

std::vector<bool> App::hidden_choices(const Slot& one, size_t feature) {
    const recomp::FeatureInfo& info = one.features[feature];
    if (!one.about->choice_shown || info.choices.empty()) {
        return {};
    }
    bool good;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        good = !one.checking && one.file.result == FileCheck::Result::Good;
    }
    std::vector<bool> hidden(info.choices.size(), false);
    bool any = false;
    for (size_t choice = 1; choice < info.choices.size(); choice++) {
        hidden[choice] = !one.about->choice_shown(info.name, static_cast<int>(choice), good ? one.file_path : std::string(), one.folder);
        any = any || hidden[choice];
    }
    return any ? hidden : std::vector<bool>{};
}

std::string App::rom_cache_key(const Slot& one) const {
    return one.id.empty() ? std::string(one.about->file_key) : one.id;
}

void App::rom_cache_step(bool force) {
    std::vector<RomCacheUpdate> updates;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        updates.swap(rom_cache_pending_);
    }
    if (!updates.empty()) {
        for (const RomCacheUpdate& u : updates) {
            if (rom_cache_.put(u.key, u.path, u.file)) {
                rom_cache_dirty_ = true;
                rom_cache_save_at_ = SDL_GetTicks();
            }
        }
    }
    if (!rom_cache_dirty_) {
        return;
    }
    const bool any_checking = !force && std::any_of(slots_.begin(), slots_.end(), [](const auto& one) { return one->checking.load(); });
    if (force || (!any_checking && SDL_GetTicks() - rom_cache_save_at_ >= 500)) {
        rom_cache_.save(folder_ / "rom-cache.txt");
        rom_cache_dirty_ = false;
    }
}

void App::features_step() {
    std::vector<FeatureResult> ready;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ready.swap(features_ready_);
    }
    if (!ready.empty()) {
        for (const FeatureResult& item : ready) {
            feature_cache_.put(item.program, item.output);
            for (size_t which : item.slots) {
                load_features(*slots_[which], &item.output);
            }
        }
        find_shared();
    }
    if (features_save_pending_ && !features_loading_) {
        features_save_pending_ = false;
        feature_cache_.save(folder_ / "features-cache.txt");
        give_shared();
    }
}

void App::load_features(Slot& one, const std::string* preloaded) {
    one.features.clear();
    one.features_error.clear();
    one.program_note.clear();
    if (!one.has_program()) {
        one.features_error = "The game program wasn't found next to the launcher.";
        return;
    }
    // (at the start, the list made for every game at once: App::App, or delivered asynchronously by features_step)
    const size_t which = static_cast<size_t>(std::find_if(slots_.begin(), slots_.end(), [&](const auto& s) { return s.get() == &one; }) - slots_.begin());
    std::string list;
    if (preloaded) {
        list = *preloaded;
    } else if (which < feature_lists_.size() && !feature_lists_[which].empty()) {
        list = std::move(feature_lists_[which]);
        feature_lists_[which].clear();
    } else {
        list = GameProcess::output_of(one.program(), {"--list-features"});
    }
    one.features = recomp::ParseFeatureList(list);
    one.program_note = recomp::ParseFeatureListNote(list); // (a build with no translated code, say: settings.h)
    // (a file from before a feature was kept by name: made over once, settings.h)
    if (recomp::MigrateFeatures(one.settings, one.features)) {
        one.settings.save();
    }
}

// A collection's features that more than one of its games (those here) has, by the same name and with the same
// choices: one row for all of them. (A choice whose choices are not the same in each, a stage of each game's say,
// is each game's own.)
void App::find_shared() {
    shared_.clear();
    if (!collection_) {
        return;
    }
    for (size_t which = 0; which < slots_.size(); which++) {
        const Slot& one = *slots_[which];
        for (size_t i = 0; i < one.features.size(); i++) {
            if (one.features[i].flags & recomp::kFeatureOwn || own_controls(one, one.features[i].name)) {
                continue;
            }
            auto known = std::find_if(shared_.begin(), shared_.end(), [&](const Shared& s) {
                return s.info.name == one.features[i].name && s.info.choices == one.features[i].choices;
            });
            if (known == shared_.end()) {
                shared_.push_back({one.features[i], {}});
                known = shared_.end() - 1;
            }
            known->where.push_back({which, i});
        }
    }
    // (a Controllers page feature is kept for one game too: the others may each have their own)
    shared_.erase(std::remove_if(shared_.begin(), shared_.end(),
                                 [&](const Shared& s) { return s.where.size() < (controller_feature(s.info.name) ? 1u : 2u); }),
                  shared_.end());
}

bool App::controller_feature(const std::string& name) const {
    return std::any_of(about_.controller_features.begin(), about_.controller_features.end(), [&](const char* n) { return name == n; });
}

// A game with its own Controllers page features ([games] own_controls: ids, a space between): Guwange's autofire off,
// say, where holding the shot is the game. They are left out of the rows for every game (find_shared), so that what
// is set there, or in another game's menu, is not its too.
bool App::own_controls(const Slot& one, const std::string& feature) const {
    if (!collection_ || !feature.empty() && !controller_feature(feature)) {
        return false;
    }
    std::istringstream ids(prefs_.get("games", "own_controls"));
    for (std::string id; ids >> id;) {
        if (id == one.id) {
            return true;
        }
    }
    return false;
}

void App::set_own_controls(Slot& one, bool own) {
    std::istringstream ids(prefs_.get("games", "own_controls"));
    std::string kept;
    for (std::string id; ids >> id;) {
        if (id != one.id) {
            kept += (kept.empty() ? "" : " ") + id;
        }
    }
    if (!own) {
        // (back to every game's: their values, from one that has them)
        for (const Shared& shared : shared_) {
            if (!controller_feature(shared.info.name) || shared.where.empty()) {
                continue;
            }
            const auto& [from, at] = shared.where[0];
            const int value = recomp::FeatureValues(slots_[from]->settings, slots_[from]->features)[at];
            for (size_t i = 0; i < one.features.size(); i++) {
                if (one.features[i].name == shared.info.name && one.features[i].choices == shared.info.choices) {
                    recomp::SetFeature(one.settings, one.features, i, value);
                }
            }
        }
        one.settings.save();
    } else {
        kept += (kept.empty() ? "" : " ") + one.id;
    }
    prefs_.set("games", "own_controls", kept);
    prefs_.save();
    find_shared();
}

// A game new to the collection (a mod, or a game an update added) has none of the shared features' values the player
// chose on the Features page, which wrote them only to the games there were then: its VSync, its shader and the rest
// were its own defaults while the page showed the others'. Each shared feature it has no value of its own for takes
// the one the games that have chosen it agree on. (A choice of its own, or games that differ, is left as it is.)
void App::give_shared() {
    // (all found before any is set: setting one makes the game's preset custom, which writes down its other values)
    struct Gift {
        size_t which, feature;
        int value;
    };
    std::vector<Gift> gifts;
    for (const Shared& shared : shared_) {
        int agreed = -1;
        bool differ = false;
        std::vector<std::pair<size_t, size_t>> unchosen;
        for (const auto& [which, feature] : shared.where) {
            const Slot& one = *slots_[which];
            if (!recomp::FeatureChosen(one.settings, one.features[feature])) {
                unchosen.push_back({which, feature});
                continue;
            }
            const int value = recomp::FeatureValues(one.settings, one.features)[feature];
            differ = differ || (agreed >= 0 && value != agreed);
            agreed = value;
        }
        if (agreed < 0 || differ) {
            continue;
        }
        for (const auto& [which, feature] : unchosen) {
            const Slot& one = *slots_[which];
            if (recomp::FeatureValues(one.settings, one.features)[feature] != agreed) {
                gifts.push_back({which, feature, agreed});
            }
        }
    }
    for (const Gift& gift : gifts) {
        set_feature(*slots_[gift.which], gift.feature, gift.value);
    }
}

void App::set_preset(const std::string& name) {
    for (auto& one : slots_) {
        if (!collection_ && one.get() != slots_.front().get()) {
            continue;
        }
        recomp::SetPreset(one->settings, one->features, name);
        one->settings.save();
    }
}

void App::set_feature(Slot& one, size_t index, int value) {
    recomp::SetFeature(one.settings, one.features, index, value);
    one.settings.save();
}

void App::set_menu_choices(Slot& one, size_t index, const std::vector<bool>& offered) {
    recomp::SetMenuChoices(one.settings, one.features[index], offered);
    one.settings.save();
}

void App::set_shared(size_t index, int value) {
    for (const auto& [which, feature] : shared_[index].where) {
        set_feature(*slots_[which], feature, value);
    }
}

// A collection's game has ended: what its own menu changed of a feature the others have is theirs too
void App::after_game(Slot& one) {
    if (!collection_ || one.values_before.size() != one.features.size()) {
        return;
    }
    std::vector<int> values = recomp::FeatureValues(one.settings, one.features);
    for (size_t i = 0; i < one.features.size(); i++) {
        if (values[i] == one.values_before[i]) {
            continue;
        }
        for (const Shared& shared : shared_) {
            if (std::none_of(shared.where.begin(), shared.where.end(), [&](const auto& at) { return slots_[at.first].get() == &one && at.second == i; })) {
                continue;
            }
            for (const auto& [which, feature] : shared.where) {
                Slot& other = *slots_[which];
                if (&other == &one) {
                    continue;
                }
                if (other.game.running()) {
                    // (it would write its settings.ini over this: set when it ends)
                    const std::string name = other.features[feature].name;
                    other.pending.erase(std::remove_if(other.pending.begin(), other.pending.end(), [&](const auto& p) { return p.first == name; }),
                                        other.pending.end());
                    other.pending.push_back({name, values[i]});
                } else if (recomp::FeatureValues(other.settings, other.features)[feature] != values[i]) {
                    set_feature(other, feature, values[i]);
                }
            }
        }
    }
    // What the others' menus changed while it ran, of what its own did not
    std::vector<int> now = recomp::FeatureValues(one.settings, one.features);
    for (const auto& [name, value] : one.pending) {
        for (size_t i = 0; i < one.features.size(); i++) {
            if (one.features[i].name == name && now[i] == one.values_before[i] && now[i] != value) {
                set_feature(one, i, value);
            }
        }
    }
    one.pending.clear();
    one.values_before.clear();
    // (its own shader preset, as its features: chosen in its menu, it is the others' too)
    if (about_.own_shaders.feature) {
        const std::string chosen = recomp::shaders::Chosen(one.settings);
        if (chosen != one.own_shader_before) {
            for (auto& other : slots_) {
                if (other.get() == &one || std::none_of(other->features.begin(), other->features.end(),
                                                        [&](const recomp::FeatureInfo& f) { return own_shader_feature(f); })) {
                    continue;
                }
                if (other->game.running()) {
                    other->pending_own = chosen;
                    other->has_pending_own = true;
                } else if (recomp::shaders::Chosen(other->settings) != chosen) {
                    recomp::shaders::Choose(other->settings, chosen);
                    other->settings.save();
                }
            }
        } else if (one.has_pending_own && chosen != one.pending_own) {
            recomp::shaders::Choose(one.settings, one.pending_own);
            one.settings.save();
        }
        one.has_pending_own = false;
    }
}

// ---- frame -------------------------------------------------------------------------------

bool App::consume(const SDL_Event& event) {
    // (any key, button, press or move of the mouse: the player is at the launcher, not away)
    switch (event.type) {
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_MOTION:
        case SDL_EVENT_MOUSE_WHEEL:
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_FINGER_DOWN:
            input_at_ = SDL_GetTicks();
            break;
        default:
            break;
    }
    if (capture_action_ >= 0 && capture(event)) {
        return true;
    }
    if (big_picture_event(event)) {
        return true;
    }
    if (pad_setup_on_ && pad_setup_event(event)) {
        return true;
    }
    if (event.type == SDL_EVENT_JOYSTICK_ADDED) {
        recomp::MapUnknownJoystick(event.jdevice.which);  // (the Controllers page lists the gamepads each frame)
    }
    if (event.type == SDL_EVENT_GAMEPAD_ADDED && interactive_ && SDL_GetTicks() < 2000) {
        show_focus_ = true;  // (a gamepad that was there when the launcher started)
    }
    if (event.type == SDL_EVENT_DROP_FILE && event.drop.data) {
        if (collection_) {
            // (whichever game it is, or a folder with several)
            find_in(event.drop.data);
            page_ = 0;
            return true;
        }
        // To the port's page that is shown if it takes files, else to the first of its pages that does,
        // else it is the game file
        const int count = page_count();
        const bool first_only = about_.open_on_game_page || about_.own_pages_after_game;
        for (int i = -1; i < (first_only ? 0 : count); i++) {
            const int index = i < 0 ? page_ : i;
            const int own = port_page(index);
            if (own >= 0 && about_.pages[static_cast<size_t>(own)].drop) {
                launcher::PageContext dropped = context(0.0f);
                about_.pages[static_cast<size_t>(own)].drop(dropped, event.drop.data);
                page_ = index;
                return true;
            }
        }
        if (about_.game_page) {
            use_game_file(0, event.drop.data);
            page_ = place_of(Page::Game);
        }
        return true;
    }
    return false;
}

void App::frame() {
    Slot::program_now = std::chrono::steady_clock::now();
    picture_loads_this_frame_ = 0;
    features_step();
    rom_cache_step(false);
    saved_step();
    tool_step();  // (a Tool's job for every game, whichever page shows: tools_card)
    folder_make_step();  // (a Sound card's folder being made: FolderChoice::make_button)
    covers_step();
    forget_filters();  // (a game set up or left, or launcher.ini changed, since the last frame)
    std::string picked;
    bool picked_folder = false;
    int picked_choice = -1;
    int picked_make = -1;
    std::vector<FoundBeside> found;
    bool found_ready = false;
    std::vector<FoundBeside> beside;
    bool beside_ready = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        picked.swap(picked_);
        picked_folder = picked_folder_;
        if (!picked.empty()) {
            picked_choice = picked_choice_;
            picked_choice_ = -1;
            picked_make = picked_make_;
            picked_make_ = -1;
        }
        found.swap(found_);
        found_ready = found_ready_;
        found_ready_ = false;
        beside.swap(beside_found_);
        beside_ready = beside_ready_;
        beside_ready_ = false;
    }
    if (!picked.empty() && picked_make >= 0) {
        folder_make_start(picked_for_, picked_make, picked);
    } else if (!picked.empty() && picked_choice >= 0) {
        set_folder_choice(picked_for_, picked_choice, picked);
    } else if (!picked.empty()) {
        if (picked_folder || picked_for_ == kAnyGame) {
            find_in(picked);
        } else {
            use_game_file(picked_for_, picked);
        }
    }
    if (found_ready) {
        // (checked on the finder's thread already: not again here, where a check of each game's set would hold the
        // window still)
        for (const FoundBeside& one : found) {
            use_game_file(one.which, one.path, false, &one.file);
        }
        int here = 0;
        for (const auto& one : slots_) {
            here += one->has_program();
        }
        if (found.empty()) {
            find_message_ = Tr("None of the games was found there.");
        } else {
            std::string names;
            for (size_t i = 0; i < found.size(); i++) {
                names += (i == 0 ? "" : i + 1 == found.size() ? Tr(" and ") : ", ") + slots_[found[i].which]->name;
            }
            find_message_ = TrFormat("Found {} ({} of {}).", {names, std::to_string(found.size()), std::to_string(here)});
        }
    }
    // A file the folder the download was unpacked to had for a game that has none: its check was the game's own
    if (beside_ready) {
        beside_running_ = false;
        for (const FoundBeside& one : beside) {
            adopt_file(one.which, one.path, one.file);
        }
    }
    // A game whose file was remembered and is not one it can play: the port may know of one near the program (a
    // build inside the source tree), and then of one in the folder the download was unpacked to. Both are looked
    // for once, when no check is going on, so that the answer is about the file the game will have.
    for (size_t which = 0; which < slots_.size(); which++) {
        Slot& one = *slots_[which];
        if (!one.about->game_page || !one.about->find_nearby || one.nearby_tried || one.checking) {
            continue;
        }
        bool usable = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            usable = !one.file_path.empty() && one.file.usable();
        }
        if (usable) {
            continue;
        }
        one.nearby_tried = true;
        std::string nearby = one.about->find_nearby(program_folder_);
        if (!nearby.empty()) {
            use_game_file(which, nearby);
        }
    }
    if (beside_wanted_ && !beside_started_ &&
        std::none_of(slots_.begin(), slots_.end(), [](const auto& one) { return one->checking.load(); })) {
        look_beside();
    }
    // A game that ended may have changed its settings.ini (its menu's features): what it left is what is shown
    // and kept
    for (size_t which = 0; which < slots_.size(); which++) {
        Slot& one = *slots_[which];
        if (one.was_running && !one.game.running()) {
            one.settings.load();
            // (a switch its menu changed, Widescreen: in launcher.ini, which this launcher keeps in memory)
            launcher::reread_switches(prefs_, one.about->display, one.video_section);
            after_game(one);
            bindings_after_game(which);
            show_focus_ = interactive_ && SDL_HasGamepad();  // (back from the game with a gamepad in hand)
            one.was_running = false;
            if (one.game.exit_code() != 0 &&
                !(collection_ && std::any_of(collection_->multi.begin(), collection_->multi.end(),
                                             [&](const launcher::MultiMode& m) { return m.next_code == one.game.exit_code(); }))) {
                keep_stopped_log(one);
            }
            if (multi_.mode >= 0 && multi_.at < multi_.games.size() && multi_.games[multi_.at] == which) {
                multi_after(one.game.exit_code() == collection_->multi[static_cast<size_t>(multi_.mode)].next_code);
            }
            power_after_game();
        }
        one.was_running = one.game.running();
    }
    start_game_step();
#ifdef LAUNCHER_UPDATE_REPO
    // The new version installed: it is started, and this one quits (not for pictures, which start nothing)
    if (interactive_ && !relaunched_ && updater_->status().state == launcher::Updater::State::Installed && updater_->relaunch()) {
        relaunched_ = true;
        SDL_Event quit{};
        quit.type = SDL_EVENT_QUIT;
        SDL_PushEvent(&quit);
    }
#endif
    if (big_picture_.on) {
        big_picture_frame();
        popup_was_open_ = false;
        return;
    }
    navigation();
    const ui::Palette& p = ui::palette();
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->Pos);
    ImGui::SetNextWindowSize(viewport->Size);
    ImGui::Begin("##root", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse);
    float height = viewport->Size.y;
    if (tabbed()) {
        // (the Tabs layout: the tabs along the top, the page under them, the whole width)
        constexpr float kBar = 64.0f;
        ImGui::GetWindowDrawList()->AddRectFilled(viewport->Pos, viewport->Pos + viewport->Size, p.background);
        top_bar(viewport->Size.x);
        float top = px(kBar);
#ifdef LAUNCHER_UPDATE_REPO
        ImGui::SetCursorScreenPos(viewport->Pos + ImVec2(0, top));
        top += update_banner(viewport->Size.x);
#endif
#ifdef LAUNCHER_MESSAGES_URL
        ImGui::SetCursorScreenPos(viewport->Pos + ImVec2(0, top));
        top += message_banner(viewport->Size.x, top > px(kBar));
#endif
        ImGui::SetCursorScreenPos(viewport->Pos + ImVec2(0, top));
        page(viewport->Size.x, height - top);
        ImGui::End();
        popup_was_open_ = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
        return;
    }
    ImGui::GetWindowDrawList()->AddRectFilled(viewport->Pos, viewport->Pos + ImVec2(px(sidebar_width()), height), p.sidebar);
    ImGui::GetWindowDrawList()->AddRectFilled(viewport->Pos + ImVec2(px(sidebar_width()) - 1.0f, 0), viewport->Pos + ImVec2(px(sidebar_width()), height),
                                              p.separator);
    sidebar(height);
    float top = 0.0f;
#ifdef LAUNCHER_MESSAGES_URL
    ImGui::SetCursorScreenPos(viewport->Pos + ImVec2(px(sidebar_width()), 0));
    top = message_banner(viewport->Size.x - px(sidebar_width()), false);
#endif
    ImGui::SetCursorScreenPos(viewport->Pos + ImVec2(px(sidebar_width()), top));
    page(viewport->Size.x - px(sidebar_width()), height - top);
    {
        // (the close button, over the page's corner: a window of its own, so that it is above the page and the arrows
        // come to it only as navigation() says)
        const ImVec2 cell(px(44), px(44));
        ImGui::SetCursorScreenPos(viewport->Pos + ImVec2(viewport->Size.x - cell.x - px(4), top));
        ImGui::BeginChild("##close", cell, ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        close_button(ImGui::GetWindowPos(), cell, true);
        ImGui::EndChild();
    }
    ImGui::End();
    popup_was_open_ = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
}

bool App::scroll_sidebar(float x, float by) {
    // (the Tabs layout has no sidebar: a drag at the left is the page's, its game grid's first column on a phone)
    if (tabbed() || x - ImGui::GetMainViewport()->Pos.x >= px(sidebar_width())) {
        return false;
    }
    sidebar_scroll_ += by;  // (kept within the list: sidebar)
    scrolled_for_ = page_;  // (and not brought back to the page shown)
    return true;
}

void App::set_interactive() {
    interactive_ = true;
    show_focus_ = SDL_HasGamepad();
    // The Start up card's: the launcher full screen, its sign-in entry made again for wherever it now is, and its game
    if (prefs_.get("launcher", "fullscreen") == "1") {
        SDL_SetWindowFullscreen(window_, true);
    }
    if (prefs_.get("launcher", "big_picture") == "1") {
        open_big_picture();  // (the Start up card's Open in Big Picture)
    }
    launcher::refresh_starts_with_computer();
    launcher::take_power_request(folder_);  // (one left from before: not for now)
    start_game_pending_ = !prefs_.get("launcher", "start_game").empty();
    if (cover_pictures() && collection_->covers_url && !covers_asked_) {
        covers_asked_ = true;
        start_covers(false);
    }
#ifdef LAUNCHER_UPDATE_REPO
    if (prefs_.get("update", "check") != "0" && updater_->status().state == launcher::Updater::State::Idle) {
        updater_->check();
    }
#endif
#ifdef LAUNCHER_MESSAGES_URL
    if (prefs_.get("update", "check") != "0") {  // (the one switch for asking GitHub anything when the launcher opens)
        messages_->load();
    }
#endif
}

// A gamepad's test (the Controllers page) ends when the page is no longer shown, the gamepad goes, or its B is held for
// a second. Then nothing moves until that B is let go (it is ImGui's again from the next frame, and would be Back).
void App::pad_test_frame() {
    if (testing_pad_) {
        SDL_Gamepad* pad = SDL_GetGamepadFromID(testing_pad_);
        const bool back = pad && SDL_GetGamepadButton(pad, ImGui::GetIO().ConfigNavSwapGamepadButtons ? SDL_GAMEPAD_BUTTON_SOUTH : SDL_GAMEPAD_BUTTON_EAST);
        const Uint64 now = SDL_GetTicks();
        test_back_since_ = !back ? 0 : test_back_since_ ? test_back_since_ : now;
        const bool held = back && now - test_back_since_ >= 1000;
        if (!test_shown_ || !pad || held) {
            testing_pad_ = 0;
            test_back_since_ = 0;
            nav_hold_ = nav_hold_ || held;
        }
        if (back) {
            ui::request_frames(2);  // (the hold is timed while frames are drawn)
        }
    }
    test_shown_ = false;
    if (pad_setup_on_) {
        // (it ends when the page is no longer shown or the controller goes; ten seconds with nothing pressed skips the step)
        if (!pad_setup_shown_ || !SDL_GetJoystickFromID(pad_setup_.id())) {
            end_pad_setup(false);
        } else if (SDL_GetTicks() - pad_setup_since_ >= 10000) {
            pad_setup_.Skip();
            pad_setup_since_ = SDL_GetTicks();
            if (pad_setup_.done()) {
                end_pad_setup(true);
            }
        }
        ui::request_frames(2);
    }
    pad_setup_shown_ = false;
}

// ---- Set up buttons ------------------------------------------------------------------------

namespace {
std::string pad_guid(SDL_JoystickID id) {
    char guid[33];
    SDL_GUIDToString(SDL_GetJoystickGUIDForID(id), guid, sizeof(guid));
    return guid;
}
}  // namespace

bool App::has_saved_pad_mapping(SDL_JoystickID id) const {
    return recomp::HasMappingLine(recomp::ReadPadMappings(folder_), pad_guid(id), SDL_GetPlatform());
}

// What SDL has for each controller with a saved setup, before that is read: Reset to default's, and the sticks a new
// setup keeps
void App::remember_pad_defaults() {
    std::istringstream lines(recomp::ReadPadMappings(folder_));
    std::string line;
    while (std::getline(lines, line)) {
        const std::string guid = recomp::MappingGuid(line);
        if (guid.size() != 32 || !recomp::MappingIsFor(line, guid, SDL_GetPlatform())) {
            continue;
        }
        if (char* now = SDL_GetGamepadMappingForGUID(SDL_StringToGUID(guid.c_str()))) {
            pad_defaults_[guid] = now;
            SDL_free(now);
        }
    }
}

void App::begin_pad_setup(SDL_JoystickID id) {
    SDL_Joystick* joystick = SDL_OpenJoystick(id);
    if (!joystick) {
        return;
    }
    // (what SDL had for it, for Reset to default, unless that is a saved setup)
    const std::string guid = pad_guid(id);
    if (!pad_defaults_.count(guid) && SDL_IsGamepad(id) && !has_saved_pad_mapping(id)) {
        if (char* now = SDL_GetGamepadMappingForID(id)) {
            pad_defaults_[guid] = now;
            SDL_free(now);
        }
    }
    pad_setup_.Ask(about_.pad_setup_buttons);
    pad_setup_.Begin(joystick);
    SDL_CloseJoystick(joystick);  // (the gamepad stays open, and the raw events come with it)
    pad_setup_on_ = true;
    pad_setup_shown_ = true;  // (drawn from the next frame on)
    pad_setup_since_ = SDL_GetTicks();
    pad_setup_note_.clear();
    testing_pad_ = 0;
}

// Over: all the steps done (or `save` false: left, nothing kept). The mapping is used at once and kept in gamecontrollerdb.txt.
void App::end_pad_setup(bool save) {
    const SDL_JoystickID id = pad_setup_.id();
    pad_setup_on_ = false;
    nav_hold_ = true;  // (the button last pressed is not the launcher's until it is let go)
    pad_setup_note_pad_ = id;
    if (!save || !pad_setup_.any()) {
        pad_setup_note_ = save ? "Nothing was pressed, so nothing changed." : "Cancelled: nothing changed.";
        return;
    }
    const char* name = SDL_GetJoystickNameForID(id);
    recomp::PadOther other = pad_setup_.other();
    const auto before = pad_defaults_.find(pad_guid(id));
    other.before = before != pad_defaults_.end() ? before->second : "";
    const std::string line = recomp::BuildPadMapping(pad_guid(id), name ? name : "", SDL_GetPlatform(), pad_setup_.inputs(), other);
    if (SDL_AddGamepadMapping(line.c_str()) < 0) {
        pad_setup_note_ = "That layout could not be used.";
        return;
    }
    pad_setup_note_ = recomp::SavePadMapping(folder_, pad_guid(id), SDL_GetPlatform(), line)
                          ? "Saved: every game uses this layout from now on."
                          : "In use now, but it could not be saved.";
}

// The saved layout removed; the controller goes back to what SDL had for it (or the generic guess)
void App::reset_pad_setup(SDL_JoystickID id) {
    recomp::SavePadMapping(folder_, pad_guid(id), SDL_GetPlatform(), "");
    const auto before = pad_defaults_.find(pad_guid(id));
    const std::string mapping = before != pad_defaults_.end() ? before->second : recomp::GenericPadMapping(id);
    if (!mapping.empty()) {
        SDL_AddGamepadMapping(mapping.c_str());
    }
    pad_setup_note_ = "Back to the default layout.";
    pad_setup_note_pad_ = id;
}

// While a setup waits for a button: the controller's own events are the setup's (its raw ones are what is asked for, its
// gamepad ones must not move the launcher), Esc leaves and Space skips the step.
bool App::pad_setup_event(const SDL_Event& event) {
    if (event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP) {
        const SDL_Scancode key = event.key.scancode;
        if (key == SDL_SCANCODE_ESCAPE || key == SDL_SCANCODE_SPACE) {
            if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
                if (key == SDL_SCANCODE_ESCAPE) {
                    end_pad_setup(false);
                } else {
                    pad_setup_.Skip();
                    pad_setup_since_ = SDL_GetTicks();
                    if (pad_setup_.done()) {
                        end_pad_setup(true);
                    }
                }
            }
            return true;
        }
        return false;
    }
    if (event.type == SDL_EVENT_JOYSTICK_REMOVED && event.jdevice.which == pad_setup_.id()) {
        end_pad_setup(false);
        return false;
    }
    if (event.type >= SDL_EVENT_GAMEPAD_AXIS_MOTION && event.type <= SDL_EVENT_GAMEPAD_STEAM_HANDLE_UPDATED) {
        return event.gbutton.which == pad_setup_.id();  // (every gamepad event has its device first after the common fields)
    }
    const int before = pad_setup_.step();
    if (!pad_setup_.Feed(event)) {
        return false;
    }
    if (pad_setup_.step() != before) {
        pad_setup_since_ = SDL_GetTicks();
        ui::request_frames(2);
        if (pad_setup_.done()) {
            end_pad_setup(true);
        }
    }
    return true;
}

// What the arrow keys and a gamepad do beyond moving the ring and pressing what it is on (which is ImGui's).
void App::navigation() {
    // (the ring in the Library's pane last frame: the pane, drawn after this, says so again if it still is)
    const bool in_pane = pane_focused_;
    pane_focused_ = false;
    bool held = false;
    for (int key = ImGuiKey_GamepadStart; key <= ImGuiKey_GamepadRStickDown; key++) {
        held = held || ImGui::IsKeyDown(static_cast<ImGuiKey>(key));
    }
    if (held) {
        ui::request_frames(2);  // (a held button repeats, and a held stick scrolls, only while frames are drawn)
    }
    if (capture_action_ < 0 && !held && nav_hold_) {
        nav_hold_ = false;
        ui::show_focus();  // (the ring is where it was)
    }
    pad_test_frame();
    if (show_focus_ && ImGui::GetFocusID() != 0) {
        ui::show_focus();
        show_focus_ = false;
        start_focus_ = starting_ ? ImGui::GetFocusID() : 0;
        starting_ = false;
    }
    // While something is being typed (in the Features page's search box), the arrow keys and Esc are the
    // box's: Esc empties it, a second Esc leaves it
    if (ImGui::GetIO().WantTextInput) {
        left_from_ = 0;
        up_from_ = 0;
        right_from_sidebar_ = false;
        focus_page_ = false;
        return;
    }
    // Left with nothing to the left of the ring in the page: to the sidebar
    ImGuiID focused = ImGui::GetFocusID();
    bool left_failed = left_from_ != 0 && left_from_ == focused && !in_sidebar_ && !ui::takes_arrows(focused);
    left_from_ = 0;
    // (the Sidebar layout: Up with nothing above the ring, in the sidebar or a page, to the close button; Down from it
    // into the page, Left and Back to the sidebar)
    const bool up_failed = up_from_ != 0 && up_from_ == focused && !close_focused_ && (in_sidebar_ || page_at_top_) && !ui::takes_arrows(focused);
    up_from_ = 0;
    // Right in the sidebar: into the page, at its top (ImGui's own search only looks level with the row)
    focus_page_ = right_from_sidebar_ && in_sidebar_;
    right_from_sidebar_ = false;
    if (navigation_paused() || popup_was_open_) {
        focus_page_ = false;
        return;
    }
    if (in_sidebar_ && ui::focus_shown() &&
        (ImGui::IsKeyPressed(ImGuiKey_RightArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickRight))) {
        right_from_sidebar_ = true;
        ui::request_frames(3);
    }
    if (left_failed) {
        focus_sidebar_ = true;
    }
    if (up_failed) {
        focus_close_ = true;
    }
    if (!tabbed() && ui::focus_shown()) {
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadUp, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickUp, false)) {
            up_from_ = focused;
            ui::request_frames(3);
        } else if (close_focused_ && (ImGui::IsKeyPressed(ImGuiKey_DownArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadDown) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickDown))) {
            focus_page_ = true;
        }
    }
    if (ui::focus_shown() && (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickLeft))) {
        left_from_ = focused;
        ui::request_frames(3);
    }
    // The shoulder buttons: the page before, the page after
    // (unless the player switched them off on the Controllers page: a cabinet's buttons wired as LB and RB)
    int turn = !shoulder_tabs(prefs_) ? 0
                                      : (ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false) ? 1 : 0) - (ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false) ? 1 : 0);
    if (turn != 0 && tabbed()) {
        // (the Tabs layout: through the tabs, around; a game's page is the Library tab's)
        const int tabs = tab_count();
        const int at = page_ < tabs ? page_ : 0;
        page_ = ((at + turn) % tabs + tabs) % tabs;
        focus_page_ = true;
    } else if (turn != 0) {
        page_ = std::clamp(page_ + turn, 0, page_count() - 1);
        focus_sidebar_ = true;
    }
    // Back (Esc, or a gamepad's B): from a page to the sidebar
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(pad_back_key(), false)) {
        if (tabbed() && in_pane && ui::focus_shown()) {
            focus_tile_ = true;  // (from the Library's pane: back to its game's tile, then to the tab)
        } else {
            focus_sidebar_ = true;
        }
    }
}

void App::sidebar(float height) {
    const ui::Palette& p = ui::palette();
    ImVec2 origin = ImGui::GetMainViewport()->Pos;
    float inner = sidebar_width() - 40.0f;
    ImGui::SetCursorScreenPos(origin + ImVec2(px(24), px(28)));
    ui::text(LAUNCHER_GAME_NAME, Font::Semibold, 17.0f, p.text);
    ImGui::SetCursorScreenPos(origin + ImVec2(px(24), px(50)));
    // (a collection's subtitle may take two lines, or more in a narrow sidebar)
    ui::text(collection_ ? collection_->subtitle : about_.subtitle, Font::Regular, ui::size::kDetail, p.secondary, collection_ ? px(inner) : 0.0f);
#ifdef LAUNCHER_VERSION
    // (the version, under the name: the one online play's matches must have too)
    ui::gap(4);
    ImGui::SetCursorScreenPos(ImVec2(origin.x + px(24), ImGui::GetCursorScreenPos().y));
    ui::text(TrFormat("Version {}", {LAUNCHER_VERSION}).c_str(), Font::Regular, ui::size::kSmall, p.tertiary);
#endif
    const char* own[] = {"Game", about_.features_name, "Controllers", "Games", "", "Multi game", "Online", "", "Tools", ""};
    float fixed = static_cast<float>(fixed_pages());
    float top = std::max(collection_ ? px(108) : px(100), ImGui::GetCursorScreenPos().y - origin.y + px(24));
    float step = px(38);
    // (a collection's games' pages under a gap and a heading)
    float games_gap = px(52);
    // Where a row is in the list, and on the screen: the list scrolls when it is longer than the room for it (a
    // collection of many games, a small window), with the mouse wheel, and to keep the row the ring is on, or the
    // page shown, in view
    auto row_y = [&](float index) { return top + index * step + (collection_ && index > fixed - 0.5f ? games_gap : 0.0f); };
    int count = page_count();
    float view_top = top - px(4);
    float view_bottom = height - px(56);
    float max_scroll = std::max(0.0f, row_y(static_cast<float>(count - 1)) + px(36) + px(4) - view_bottom);
    // (the row the ring is on, while it is in the sidebar; else the page shown's)
    auto want_row = [&] { return in_sidebar_ && ui::focus_shown() && focus_row_ >= 0 ? focus_row_ : page_; };
    float mouse_y = ImGui::GetIO().MousePos.y - origin.y;
    bool over = ImGui::GetIO().MousePos.x - origin.x < px(sidebar_width()) && ImGui::IsWindowHovered();
    if (max_scroll > 0.0f) {
        auto show_row = [&](int index) {
            float at = row_y(static_cast<float>(index));
            sidebar_scroll_ = std::min(sidebar_scroll_, at - view_top);
            sidebar_scroll_ = std::max(sidebar_scroll_, at + px(36) - view_bottom);
        };
        if (over && ImGui::GetIO().MouseWheel != 0.0f) {
            sidebar_scroll_ -= ImGui::GetIO().MouseWheel * step;
        } else if (dragging_ >= 0) {
            // (a row dragged to the top or the foot of the list scrolls it)
            float speed = px(420) * ImGui::GetIO().DeltaTime;
            sidebar_scroll_ += mouse_y < view_top + px(24) ? -speed : mouse_y > view_bottom - px(24) ? speed : 0.0f;
            ui::request_frames(2);
        } else if (want_row() != scrolled_for_) {
            show_row(want_row());
        }
    }
    scrolled_for_ = want_row();
    sidebar_scroll_ = std::clamp(sidebar_scroll_, 0.0f, max_scroll);
    float scroll = sidebar_scroll_;
    ImGui::PushClipRect(origin + ImVec2(0, view_top), origin + ImVec2(px(sidebar_width()) - 1.0f, view_bottom), true);
    ImGuiID indicator = ImHashStr("nav-indicator");
    // A game's row (a collection's) can be dragged up or down: it follows the mouse, the others make room, and the
    // game takes the place it is over (move_game, once the rows are drawn). A series' row is dragged closed, with its
    // games; a game's under it, among them.
    std::vector<Row> list = collection_ ? rows() : std::vector<Row>();
    int games = static_cast<int>(list.size());
    int dropped = -1;  // (the row let go of: that is not a click on it)
    bool dropped_series = dragging_series_;
    if (dragging_ >= 0 && (!ImGui::IsMouseDown(ImGuiMouseButton_Left) || games < 2)) {
        dropped = dragging_;
        dragging_ = -1;
    }
    // (the dragged row's, and the rows it can go among: its series' games, or the whole list)
    int drag_row = -1, first_row = 0, last_row = games - 1;
    for (int i = 0; i < games && dragging_ >= 0; i++) {
        if (static_cast<int>(list[i].game) == dragging_ && list[i].series == dragging_series_) {
            drag_row = i;
        }
    }
    if (drag_row >= 0 && list[drag_row].inside && !slots_[list[drag_row].game]->series.empty()) {
        const std::string& series = slots_[list[drag_row].game]->series;
        for (first_row = drag_row; first_row > 0 && list[first_row - 1].inside && slots_[list[first_row - 1].game]->series == series; first_row--) {
        }
        for (last_row = drag_row; last_row + 1 < games && list[last_row + 1].inside && slots_[list[last_row + 1].game]->series == series; last_row++) {
        }
    }
    float drag_at = std::clamp(mouse_y + scroll - drag_grab_, row_y(fixed + static_cast<float>(first_row)), row_y(fixed + static_cast<float>(std::max(first_row, last_row))));  // (in the list)
    size_t shown_game = 0;
    Page shown_kind = own_page(page_, &shown_game);
    bool dragging_shown = dragging_ >= 0 && static_cast<int>(shown_game) == dragging_ &&
                          (dragging_series_ ? shown_kind == Page::Series : shown_kind == Page::Title);
    if (dragging_shown) {
        ui::set_value(indicator, drag_at);
    }
    float at = (dragging_shown ? drag_at : ui::animate(indicator, row_y(static_cast<float>(page_)), 18.0f)) - scroll;
    ImVec2 pill = origin + ImVec2(px(20), at);
    ImGui::GetWindowDrawList()->AddRectFilled(pill, pill + ImVec2(px(inner), px(36)), p.control_hover, px(10));
    if (collection_) {
        ImGui::SetCursorScreenPos(origin + ImVec2(px(24), row_y(fixed) - scroll - px(26)));
        ui::text(list.empty() ? "YOUR GAMES: NONE YET" : "YOUR GAMES", Font::Semibold, ui::size::kSmall, p.tertiary, px(inner));
    }
    // With the arrow keys or a gamepad: from a page, left goes to the row of the page shown and to no
    // other; once there, up and down change the page; right goes into it.
    ImGuiID focused = ImGui::GetFocusID();
    int shown = page_;
    bool in_sidebar = false;
    int move_to = -1;
    std::string toggle;       // (a series' row pressed: it opens or closes)
    std::string close_drag;   // (a series' row taken hold of while open: it closes)
    std::string toggle_mods;  // (a game's row with mods pressed: they open or close)
    std::string close_mods;   // (such a row taken hold of while open: they close)
    float series_y = 0.0f;    // (the last series' row's place: its games' rows come out from under it)
    float game_y = 0.0f;      // (the last game's row's place: its mods' rows come out from under it)
    focus_row_ = -1;
    for (int i = 0; i < count; i++) {
        size_t which = 0;
        Page kind = own_page(i, &which);
        float y = row_y(static_cast<float>(i));
        int k = i - static_cast<int>(fixed);  // (in the list)
        const Row* row = kind == Page::Title || kind == Page::Series ? &list[static_cast<size_t>(k)] : nullptr;
        if (row) {
            // (by the game's id, or the series' name, so that its row is the same row wherever it is)
            ImGui::PushID(row->series ? ("series:" + slots_[which]->series).c_str() : slots_[which]->id.c_str());
            ImGuiID place = ImGui::GetID("place");
            if (row->series) {
                series_y = y;
            } else if (!row->mod) {
                game_y = y;
            }
            if (row->inside && !row->mod && opened_ == slots_[which]->series) {
                ui::set_value(place, series_y);
            }
            if (row->mod && (opened_ == "mods:" + slots_[which]->mod_of || opened_ == slots_[which]->series)) {
                ui::set_value(place, opened_ == slots_[which]->series ? series_y : game_y);
            }
            if (k == drag_row) {
                ui::set_value(place, drag_at);
                y = drag_at;
            } else {
                y = ui::animate(place, y, 18.0f);
            }
        } else {
            ImGui::PushID(i);
        }
        y -= scroll;
        ImGui::SetCursorScreenPos(origin + ImVec2(px(20), y));
        const int port = port_page(i);
        const char* name = port >= 0 ? about_.pages[static_cast<size_t>(port)].name
                           : !row     ? own[static_cast<int>(kind)]
                           : row->series ? slots_[which]->series.c_str()
                                         : slots_[which]->name.c_str();
        // (a mod's or version's row under its game's: what its name has past the game's, "CSL Edition", "Ver 1.0")
        std::string mod_name;
        if (row && row->mod) {
            mod_name = short_name(which);
            name = mod_name.c_str();
        }
        // (a game with mods: its row opens and closes as a series' does)
        const bool has_mods = row && !row->series && !row->mod && !mods_of(which).empty();
        int fold = row && row->series ? (series_open(slots_[which]->series) ? 1 : 0) : has_mods ? (mods_open(slots_[which]->id) ? 1 : 0) : -1;
        bool was_dropped = row && static_cast<int>(which) == dropped && row->series == dropped_series;
        float indent = !row || !row->inside ? 0.0f : row->mod && !slots_[which]->series.empty() ? 28.0f : 14.0f;
        if (ui::nav_item(name, shown == i, inner, in_sidebar_ || shown == i, indent, fold) && !was_dropped) {
            page_ = i;
            if (row && row->series) {
                toggle = slots_[which]->series;
            } else if (has_mods) {
                toggle_mods = slots_[which]->id;
            }
        }
        if (kind == Page::Library && update_news()) {
            // (a new version: a dot at the Games row's end, where its update card is)
            const ImVec2 at(ImGui::GetItemRectMax().x - px(18), (ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * 0.5f);
            ImGui::GetWindowDrawList()->AddCircleFilled(at, px(4), ui::palette().accent);
        }
        if (row && !row->mod && games > 1 && ImGui::IsItemActive()) {  // (a mod's row moves with its game's)
            if (dragging_ < 0 && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
                dragging_ = static_cast<int>(which);
                dragging_series_ = row->series;
                drag_grab_ = ImGui::GetIO().MouseClickedPos[ImGuiMouseButton_Left].y - origin.y - y;
                if (fold == 1 && row->series) {
                    close_drag = slots_[which]->series;
                } else if (fold == 1) {
                    close_mods = slots_[which]->id;
                }
            }
            if (row && k == drag_row) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
                move_to = static_cast<int>(std::floor((drag_at - row_y(fixed)) / step + 0.5f));
            }
        }
        if (focused == ImGui::GetItemID()) {
            in_sidebar = true;
            focus_row_ = i;
            if (focused != focus_seen_ && in_sidebar_ && ui::focus_shown()) {
                page_ = i;
            }
        }
        if (focus_sidebar_ && shown == i) {
            ui::focus_item();
            focus_sidebar_ = false;
        }
        ImGui::PopID();
    }
    opened_.clear();
    ImGui::PopClipRect();
    // (a line where the list goes on out of view)
    float line = std::max(1.0f, std::floor(ui::scale()));
    if (scroll > 0.0f) {
        ImGui::GetWindowDrawList()->AddRectFilled(origin + ImVec2(0, view_top), origin + ImVec2(px(sidebar_width()) - 1.0f, view_top + line), p.separator);
    }
    if (scroll < max_scroll) {
        ImGui::GetWindowDrawList()->AddRectFilled(origin + ImVec2(0, view_bottom - line), origin + ImVec2(px(sidebar_width()) - 1.0f, view_bottom),
                                                  p.separator);
    }
    if (move_to >= 0 && drag_row >= 0) {
        if (list[drag_row].inside) {
            // (its place among its series' games: the mods' rows between are not places)
            int place = 0;
            for (int r = first_row; r < move_to && r <= last_row; r++) {
                place += list[r].mod ? 0 : 1;
            }
            move_game(list[drag_row].game, place);
        } else {
            // (past the places it is over: a series' rows are passed once the dragged row is over its last, going down,
            // or its first, going up)
            std::vector<std::vector<size_t>> places = units();
            int unit = -1, target = -1, place = -1;
            for (int i = 0; i < games; i++) {
                if (list[i].inside) {
                    continue;
                }
                place++;
                int last = i;
                while (last + 1 < games && list[last + 1].inside) {
                    last++;
                }
                if (i == drag_row) {
                    unit = place;
                } else if (i > drag_row && last <= move_to) {
                    target = place;
                } else if (i < drag_row && i >= move_to && target < 0) {
                    target = place;
                }
            }
            if (unit >= 0 && target >= 0) {
                move_unit(static_cast<size_t>(unit), target);
            }
        }
    }
    if (!close_drag.empty()) {
        keep_page([&] { open_series(close_drag, false); });
    }
    if (!toggle.empty()) {
        bool open = !series_open(toggle);
        keep_page([&] { open_series(toggle, open); });
    }
    if (!close_mods.empty()) {
        keep_page([&] { open_mods(close_mods, false); });
    }
    if (!toggle_mods.empty()) {
        bool open = !mods_open(toggle_mods);
        keep_page([&] { open_mods(toggle_mods, open); });
    }
    in_sidebar_ = in_sidebar;
    focus_seen_ = focused;
    ImGui::SetCursorScreenPos(origin + ImVec2(px(24), height - px(36)));
    ui::text(LAUNCHER_DISCLAIMER, Font::Regular, ui::size::kSmall, p.tertiary, px(inner));
}

// As the window's close button: the launcher quits (a game it started goes on)
void App::close_launcher() {
    SDL_Event quit{};
    quit.type = SDL_EVENT_QUIT;
    SDL_PushEvent(&quit);
}

// The launcher's own close button, red, always there: the window's is out of a gamepad's reach, and there is none full
// screen or in Steam's game mode (which doesn't say that it is full screen). In the middle of `cell`; `reachable`: the
// ring may go on it.
void App::close_button(ImVec2 at, ImVec2 cell, bool reachable) {
    const ui::Palette& p = ui::palette();
    ImDrawList* list = ImGui::GetWindowDrawList();
    ImGui::SetCursorScreenPos(at);
    ImGui::PushStyleColor(ImGuiCol_NavCursor, IM_COL32(0, 0, 0, 0));  // (its own ring, below)
    const bool pressed = ImGui::InvisibleButton("##close-launcher", cell, reachable ? ImGuiButtonFlags_EnableNav : ImGuiButtonFlags_None);
    ImGui::PopStyleColor();
    if (focus_close_) {
        ui::focus_item();
        focus_close_ = false;
    }
    const bool hovered = ImGui::IsItemHovered();
    const bool focused = ImGui::IsItemFocused() && ui::focus_shown();
    close_focused_ = ImGui::IsItemFocused();
    const ImVec2 mid = at + ImVec2(cell.x / 2, cell.y / 2);
    const ImVec2 half(px(16), px(16));
    // (a red of its own: the Tabs palette's danger is nearer pink)
    list->AddRectFilled(mid - half, mid + half, IM_COL32(214, 40, 40, 255), px(8));
    if (hovered || focused) {
        list->AddRectFilled(mid - half, mid + half, IM_COL32(255, 255, 255, 40), px(8));
    }
    if (focused) {
        const ImVec2 ring = half + ImVec2(px(3), px(3));
        list->AddRect(mid - ring, mid + ring, p.accent, px(11), px(2));
    }
    const float arm = px(6);
    list->AddLine(mid - ImVec2(arm, arm), mid + ImVec2(arm, arm), IM_COL32_WHITE, px(2));
    list->AddLine(mid + ImVec2(-arm, arm), mid + ImVec2(arm, -arm), IM_COL32_WHITE, px(2));
    if (hovered) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ImGui::SetTooltip("%s", Tr("Close the launcher"));
    }
    if (pressed) {
        close_launcher();
    }
}

void App::page(float width, float height) {
    page_ = std::clamp(page_, 0, page_count() - 1);  // (a collection's game's page goes when its file does)
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(px(page_padding_x()), px(page_padding_top())));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ui::palette().background);
    // (the page as a whole is not something the ring goes on; what is in it is)
    ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
    // (a collection's game's page by the game's id, so that it stays the same page when the game moves in the list)
    size_t shown_game = 0;
    Page shown_kind = own_page(page_, &shown_game);
    ImGuiID child = shown_kind == Page::Title    ? ImHashStr(slots_[shown_game]->id.c_str())
                    : shown_kind == Page::Series ? ImHashStr(("series:" + slots_[shown_game]->series).c_str())
                                                 : static_cast<ImGuiID>(page_ + 100);
    // (the Tabs layout: the page and the tabs one place for the arrows and a gamepad, so that Up from the page's top goes
    // to the tabs, and Down from them into the page)
    ImGui::BeginChild(child, ImVec2(width, height), ImGuiChildFlags_AlwaysUseWindowPadding | (tabbed() ? ImGuiChildFlags_NavFlattened : 0));
    ImGui::PushItemFlag(ImGuiItemFlags_NoNav, false);
    // (The sidebar and the page are apart for the arrow keys and a gamepad: ImGui's own search would go from
    // a sidebar row to whatever in the page is nearest. Left, Right and Back go between them: navigation().)
    page_at_top_ = ImGui::GetScrollY() <= 0.0f;
    // A gamepad's right stick scrolls the page (what is only text is not somewhere the ring goes)
    float stick = ImGui::GetKeyData(ImGuiKey_GamepadRStickDown)->AnalogValue - ImGui::GetKeyData(ImGuiKey_GamepadRStickUp)->AnalogValue;
    if (focus_page_) {
        ImGui::SetScrollY(0.0f);
        ui::focus_next_item();
        focus_page_ = false;
    }
    if (stick != 0.0f && !popup_was_open_) {
        ImGui::SetScrollY(std::clamp(ImGui::GetScrollY() + stick * px(1100) * ImGui::GetIO().DeltaTime, 0.0f, ImGui::GetScrollMaxY()));
    }
    float content = std::min(width - px(page_padding_x()) * 2, px(kContentMaxWidth));
    size_t which = 0;
    Page kind = own_page(page_, &which);
    slot_ = kind == Page::Title ? which : 0;
    if (port_page(page_) >= 0) {
        launcher::PageContext shown = context(content);
        about_.pages[static_cast<size_t>(port_page(page_))].draw(shown);
    }
    if (room_url()) {
        const bool online_page = collection_ || about_.online_page;
        follow_room(kind == (online_page ? Page::Online : Page::Game) && !any_running());
    }
    switch (kind) {
    case Page::Game:
        game_page(content);
        break;
    case Page::Features:
        features_page(content);
        // (the Tabs layout: what a collection's Games page has below its games in the Sidebar layout, the tools
        // and the files, is on the Tools tab: tools_page)
        break;
    case Page::Controllers:
        controllers_page(content);
        break;
    case Page::Library:
        library_page(tabbed() ? width - px(page_padding_x()) * 2 : content);
        break;
    case Page::Title:
        title_page(which, content);
        break;
    case Page::Series:
        series_page(which, content);
        break;
    case Page::Online:
        if (collection_) {
            online_page(content);
        } else {
            single_online_page(content);
        }
        break;
    case Page::Multi:
        multi_page(content);
        break;
    case Page::Tools:
        tools_page(content);
        break;
    case Page::Count:
        break;
    }
    browser();
    ui::gap(40);
    ImGui::PopItemFlag();
    ImGui::EndChild();
    ImGui::PopItemFlag();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}

// ---- Game --------------------------------------------------------------------------------

// Which of the file's versions is played: the one chosen, if it is still there, else the file's own
size_t App::file_version(const Slot& one, const FileCheck& file) const {
    const std::string chosen = prefs_.get(one.file_section, file_version_key(one));
    for (size_t n = 0; !chosen.empty() && n < file.versions.size(); n++) {
        if (file.versions[n].id == chosen) {
            return n;
        }
    }
    return file.version;
}

// What the check said of the file, as the version chosen
std::string App::file_message(const Slot& one, const FileCheck& file) const {
    const size_t now = file_version(one, file);
    return now != file.version && now < file.versions.size() && !file.versions[now].full.empty() ? file.versions[now].full : file.message;
}

void App::set_file_version(Slot& one, const std::string& id) {
    const std::string key = file_version_key(one);
    if (prefs_.get(one.file_section, key) != id) {
        prefs_.set(one.file_section, key, id);
        prefs_.save();
    }
}

// The card with the game's file in it, and the button that chooses it
void App::file_card(size_t which, float width) {
    const ui::Palette& p = ui::palette();
    Slot& one = *slots_[which];
    FileCheck file;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        file = one.file;
    }
    ui::text(one.about->file_heading, Font::Semibold, ui::size::kDetail, p.secondary);
    ui::gap(10);
    Card card(width);
    std::string shown = one.file_path.empty() ? one.about->fileEmpty() : one.file_path;
    shown = ui::fit_start(shown, Font::Regular, ui::size::kBody, width - px(200));
    std::string status;
    if (one.checking) {
        status = "Checking…";
    } else if (!one.file_path.empty()) {
        status = file_message(one, file);
    }
    ImVec2 row_top = ImGui::GetCursorScreenPos();
    const bool clearable = !one.file_path.empty() && !one.checking && !one.game.running();
    row(width, shown.c_str(), status.c_str(), clearable ? 230.0f : 130.0f, 36.0f, [&] {
        if (clearable) {
            if (ui::button("Clear", Kind::Secondary, 90.0f)) {
                clear_game_file(which);
            }
            ImGui::SameLine(0.0f, px(10));
        }
        if (ui::button("Choose…", Kind::Secondary, 130.0f, !one.checking)) {
            // (the system's file dialog wants a mouse or a keyboard)
            if (ui::gamepad_in_use()) {
                open_browser(which, false);
            } else {
                choose_game_file(which);
            }
        }
    });
    if (!one.file_path.empty() && !one.checking) {
        // A mark at the card's left edge: good file, usable file, or not usable.
        ImVec2 center(row_top.x - px(14), row_top.y + px(24));
        if (file.result == FileCheck::Result::Good) {
            ui::check_mark(center, px(12), p.success);
        } else if (file.usable()) {
            ui::check_mark(center, px(12), p.accent);
        } else {
            ui::cross_mark(center, px(12), p.danger);
        }
    }
    if (!one.checking && file.usable() && file.versions.size() > 1) {
        inset_separator(width);
        std::vector<std::string> labels;
        for (const launcher::FileVersion& version : file.versions) {
            labels.push_back(version.name);
        }
        int now = static_cast<int>(file_version(one, file));
        row(width, one.about->file_versions, "Which of those found is played.", 230.0f, 36.0f, [&] {
            if (ui::dropdown("##file-version", labels, now, 230.0f)) {
                set_file_version(one, file.versions[static_cast<size_t>(now)].id);
            }
        });
    }
    card.end();
}

// The Display card (its switches) and the Sound card
void App::display_cards(size_t which, float width) {
    const ui::Palette& p = ui::palette();
    Slot& one = *slots_[which];
    // (a collection's global switches are on its Games page: global_display_card)
    auto shown_here = [&](const launcher::Toggle& toggle) { return !(collection_ && toggle.global); };
    if (std::any_of(one.about->display.begin(), one.about->display.end(), shown_here)) {
        ui::gap(24);
        ui::text("DISPLAY", Font::Semibold, ui::size::kDetail, p.secondary);
        ui::gap(10);
        Card display(width);
        bool first = true;
        for (const launcher::Toggle& toggle : one.about->display) {
            if (!shown_here(toggle)) {
                continue;
            }
            if (!first) {
                inset_separator(width);
            }
            first = false;
            bool on = toggle_on(one, toggle);
            std::string id = std::string("##") + toggle.key;
            row(width, toggle.title, toggle.detail, 42.0f, 24.0f, [&] {
                if (ui::toggle(id.c_str(), on)) {
                    set_toggle(one, toggle, !on);
                }
            });
        }
        display.end();
    }
    if (one.about->mute_argument || !one.about->folders.empty()) {
        ui::gap(24);
        ui::text("SOUND", Font::Semibold, ui::size::kDetail, p.secondary);
        ui::gap(10);
        Card sound(width);
        bool first = true;
        if (one.about->mute_argument) {
            first = false;
            bool muted = prefs_.get("audio", "muted") == "1";
            row(width, "Muted",
                collection_ ? "Start the games with no sound. A game's menu switches it back on." : "Start the game with no sound. The game's menu switches it back on.",
                42.0f, 24.0f, [&] {
                    if (ui::toggle("##muted", muted)) {
                        prefs_.set("audio", "muted", muted ? "0" : "1");
                        prefs_.save();
                    }
                });
        }
        for (size_t n = 0; n < one.about->folders.size(); n++) {
            const launcher::FolderChoice& folder = one.about->folders[n];
            if (!first) {
                inset_separator(width);
            }
            first = false;
            std::string chosen = prefs_.get(one.file_section, folder.key);
#ifdef __ANDROID__
            const std::string shown = tree_name(chosen);
#else
            const std::string& shown = chosen;
#endif
#ifdef __ANDROID__
            const bool makes = false;  // (the game reads no file the system's picker gives)
#else
            const bool makes = folder.make_button != nullptr;
#endif
            const bool mine = folder_make_.which == which && folder_make_.choice == static_cast<int>(n);
            const bool making = mine && folder_make_.game != nullptr;
            std::string detail = chosen.empty() ? std::string(folder.detail) : ui::fit_start(shown, Font::Regular, ui::size::kDetail, width - px(makes ? 520 : 300));
            if (makes && chosen.empty() && folder.make_detail) {
                detail += std::string(" ") + Tr(folder.make_detail);
            }
            if (mine && !folder_make_.said.empty()) {
                detail += "\n" + (folder_make_.failed ? TrFormat("Not made: {}", {folder_make_.said}) : folder_make_.said);
            }
#ifdef __ANDROID__
            if (folder.add_button && folder.add_folder) {
                FolderAdd add;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    add = folder_add_;
                }
                std::string words = Tr(folder.add_detail ? folder.add_detail : folder.detail);
                if (add.which == which && add.choice == static_cast<int>(n) && add.added > 0) {
                    words += "\n" + (add.added == 1 ? std::string(Tr("1 file added.")) : TrFormat("{} files added.", {std::to_string(add.added)}));
                }
                ImGui::PushID(static_cast<int>(n));
                row(width, folder.title, words.c_str(), 190.0f, 36.0f, [&] {
                    if (ui::button(add.adding ? Tr("Adding…") : Tr(folder.add_button), Kind::Secondary, 190.0f, !add.adding)) {
                        add_folder_files(which, static_cast<int>(n));
                    }
                });
                ImGui::PopID();
                continue;
            }
#endif
            const float make_width = 220.0f;
            ImGui::PushID(static_cast<int>(n));
            row(width, folder.title, detail.c_str(), (chosen.empty() ? 130.0f : 230.0f) + (makes ? make_width + 10.0f : 0.0f), 36.0f, [&] {
                if (makes) {
                    if (ui::button(making ? Tr("Making it…") : Tr(folder.make_button), Kind::Secondary, make_width, !making)) {
                        choose_make_file(which, static_cast<int>(n));
                    }
                    ImGui::SameLine(0.0f, px(10));
                }
                if (!chosen.empty()) {
                    if (ui::button("Clear", Kind::Secondary, 90.0f, !making)) {
                        set_folder_choice(which, static_cast<int>(n), "");
                    }
                    ImGui::SameLine(0.0f, px(10));
                }
                if (ui::button("Choose…", Kind::Secondary, 130.0f)) {
                    // (the system's folder dialog wants a mouse or a keyboard)
                    // (Android's picker takes a gamepad too, and the app's own browser cannot see a tree)
#ifdef __ANDROID__
                    if (false) {
#else
                    if (ui::gamepad_in_use()) {
#endif
                        open_browser(which, true);
                        browse_choice_ = static_cast<int>(n);
                        if (!chosen.empty()) {
                            list_folder(std::filesystem::u8path(chosen));
                        }
                    } else {
                        choose_folder_for(which, static_cast<int>(n));
                    }
                }
            });
            ImGui::PopID();
        }
        sound.end();
    }
}

// A collection's global Display switches (Toggle::global): the first game's words for each, one card for every game
std::vector<std::pair<size_t, const launcher::Toggle*>> App::global_toggles() const {
    std::vector<std::pair<size_t, const launcher::Toggle*>> list;
    if (!collection_) {
        return list;
    }
    for (size_t which = 0; which < slots_.size(); which++) {
        for (const launcher::Toggle& toggle : slots_[which]->about->display) {
            if (toggle.global && std::none_of(list.begin(), list.end(), [&](const auto& have) { return std::strcmp(have.second->key, toggle.key) == 0; })) {
                list.push_back({which, &toggle});
            }
        }
    }
    return list;
}

void App::global_display_card(float width) {
    const std::vector<std::pair<size_t, const launcher::Toggle*>> list = global_toggles();
    if (list.empty()) {
        return;
    }
    ui::gap(24);
    ui::text("DISPLAY", Font::Semibold, ui::size::kDetail, ui::palette().secondary);
    ui::gap(10);
    Card card(width);
    bool first = true;
    for (const auto& entry : list) {
        if (!first) {
            inset_separator(width);
        }
        first = false;
        Slot& one = *slots_[entry.first];
        const launcher::Toggle& toggle = *entry.second;
        bool on = toggle_on(one, toggle);
        std::string id = std::string("##global_") + toggle.key;
        row(width, toggle.title, toggle.detail, 42.0f, 24.0f, [&] {
            if (ui::toggle(id.c_str(), on)) {
                set_toggle(one, toggle, !on);
            }
        });
    }
    card.end();
}

// The global switches before this launcher had them were each game's own ([video.<id>]). The one for every game is
// taken from the game played last that had it set (its log is the latest written), else it is the switch's default.
void App::migrate_global_display() {
    for (const auto& entry : global_toggles()) {
        const launcher::Toggle* toggle = entry.second;
        if (!prefs_.get("video", toggle->key).empty()) {
            continue;
        }
        std::filesystem::file_time_type latest{};
        std::string value;
        bool found = false;
        for (const auto& slot : slots_) {
            for (const launcher::Toggle& own : slot->about->display) {
                const std::string kept = prefs_.get(slot->video_section, toggle->key);
                if (!own.global || std::strcmp(own.key, toggle->key) != 0 || kept.empty()) {
                    continue;
                }
                std::error_code error;
                const auto played = std::filesystem::last_write_time(slot->folder / "logs" / "game.log", error);
                const auto when = error ? std::filesystem::file_time_type::min() : played;
                if (!found || when > latest) {
                    found = true;
                    latest = when;
                    value = kept;
                }
            }
        }
        if (found) {
            prefs_.set("video", toggle->key, value);
            prefs_.save();
        }
    }
}

// Play, what went wrong with the last start, and (Linux) Add to Steam
bool App::play_button(size_t which, float width) {
    const ui::Palette& p = ui::palette();
    Slot& one = *slots_[which];
    FileCheck file;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        file = one.file;
    }
    bool file_ok = !one.checking && file.usable();
    bool have_program = one.has_program();
    // (a port's launcher: while its game runs; a collection's: while this game runs, the others may start)
    bool ready = file_ok && have_program && !one.game.running() && (collection_ || !any_running());
    if (one.about->preset_summary) {
        std::string preset = recomp::Preset(one.settings);
        std::string summary = preset == "pure"       ? TrFormat("Features: Pure (exactly as {})", {Tr(one.about->original)})
                              : preset == "enhanced" ? Tr("Features: Enhanced")
                                                     : Tr("Features: Custom");
        ui::text(summary.c_str(), Font::Regular, ui::size::kDetail, p.secondary);
        ui::gap(12);
    }
    if (ui::button(one.game.running() ? "Playing…###play" : "Play###play", Kind::Primary, 200.0f, ready, 48.0f)) {
        play(which);
    }
    // With a gamepad in hand the ring starts on Play, once there is a game to play
    if (start_focus_ != 0 && ImGui::GetFocusID() != start_focus_) {
        start_focus_ = 0;
    } else if (start_focus_ != 0 && ready) {
        ui::focus_item();
        start_focus_ = 0;
    }
    if (!have_program) {
        ui::gap(10);
        ui::text("The game program wasn't found next to the launcher.", Font::Regular, ui::size::kDetail, p.danger, width);
    } else if (!one.play_error.empty()) {
        ui::gap(10);
        ui::text(one.play_error.c_str(), Font::Regular, ui::size::kDetail, p.danger, width);
    } else if (!one.game.running() && one.game.exit_code() != 0 &&
               !(collection_ && std::any_of(collection_->multi.begin(), collection_->multi.end(),
                                            [&](const launcher::MultiMode& m) { return m.next_code == one.game.exit_code(); }))) {
        stopped_note(one, width);
    }
    if (have_program && !one.program_note.empty()) {
        ui::gap(10);
        ui::text(one.program_note.c_str(), Font::Regular, ui::size::kDetail, p.danger, width);
    }
    return ready;
}

void App::keep_stopped_log(Slot& one) {
    StoppedLog kept = ::keep_stopped_log(one.folder);
    one.stopped_log = kept.path;
    one.stopped_reason = kept.reason;
}

// A game that stopped with an error: the code and the reason, the log to send, and where to report it
void App::stopped_note(Slot& one, float width) {
    const ui::Palette& p = ui::palette();
    ui::gap(10);
    std::string text = stopped_text(collection_ ? one.name : Tr("The game"), one.game.exit_code(), one.stopped_reason) + ".";
    ui::text(text.c_str(), Font::Regular, ui::size::kDetail, p.danger, width);
    if (std::string meaning = stopped_meaning(one.game.exit_code(), one.stopped_reason); !meaning.empty()) {
        ui::gap(6);
        ui::text(meaning.c_str(), Font::Regular, ui::size::kDetail, p.text, width);
    }
    if (one.stopped_log.empty()) {
        return;
    }
    ui::gap(6);
#ifdef LAUNCHER_ISSUES_REPO
    std::string help = TrFormat("To report it, open an issue on GitHub (Report below), say what you were doing, and attach this "
                                "run's log: {}",
                                {one.stopped_log.u8string()});
#else
    std::string help = TrFormat("To report it, say what you were doing and send this run's log: {}", {one.stopped_log.u8string()});
#endif
#ifdef __ANDROID__
    help += Tr(" (a computer sees it over USB, in Android/data)");
#endif
    ui::text(help.c_str(), Font::Regular, ui::size::kDetail, p.secondary, width);
    ImGui::PushID(one.id.c_str());
    bool row = false;
    const float row_left = ImGui::GetCursorScreenPos().x;
#ifndef __ANDROID__
    ui::gap(8);
    if (ui::button("Show the log", Kind::Secondary, 150.0f) && interactive_) {
        SDL_OpenURL(file_url(one.stopped_log.parent_path()).c_str());
    }
    row = true;
#endif
#ifdef LAUNCHER_ISSUES_REPO
    // (beside Show the log when both fit the page's width, as buttons grow to their labels; under it if not)
    ui::push_font(Font::Semibold, ui::size::kBody);
    const float report_width = std::max(px(180.0f), ImGui::CalcTextSize("Report on GitHub").x + px(40));
    ui::pop_font();
    if (row && ImGui::GetItemRectMax().x + px(10) + report_width <= row_left + width) {
        ImGui::SameLine(0.0f, px(10));
    } else {
        ui::gap(8);
    }
    if (ui::button("Report on GitHub", Kind::Secondary, 180.0f) && interactive_) {
        SDL_OpenURL(issue_url(stopped_text(collection_ ? one.name : std::string(LAUNCHER_GAME_NAME), one.game.exit_code(),
                                           one.stopped_reason)).c_str());
    }
#endif
    (void)row;
    (void)row_left;
    ImGui::PopID();
}

void App::play_cards(size_t which, float width, bool ready) {
    const ui::Palette& p = ui::palette();
    Slot& one = *slots_[which];
    if (collection_ || !about_.online_page) {
        online_card(which, width, ready);
    }
    // Linux and Steam Deck: shortcuts for Steam's Game Mode.
    static const bool steam = can_add_to_steam();
    if (steam) {
        ui::gap(28);
        ui::text("STEAM", Font::Semibold, ui::size::kDetail, p.secondary);
        ui::gap(10);
        Card card(width);
        std::string detail = !steam_message_.empty() ? steam_message_
                             : collection_ ? TrFormat("Adds \"{}\" (straight into the game) and \"{}\" to your Steam library, to play from Game Mode.",
                                                      {one.name, LAUNCHER_GAME_NAME})
                                           : TrFormat("Adds \"{}\" (straight into the game) and \"{} Launcher\" to your Steam library, to play from Game Mode.",
                                                      {LAUNCHER_GAME_NAME, LAUNCHER_GAME_NAME});
        row(width, "Play from Steam", detail.c_str(), 150.0f, 36.0f, [&] {
            if (ui::button("Add to Steam", Kind::Secondary, 150.0f, ready)) {
                if (collection_) {
                    add_to_steam(steam_message_, one.name, std::string(LAUNCHER_GAME_EXE "-") + one.id, "--play " + one.id);
                } else {
                    add_to_steam(steam_message_);
                }
            }
        });
        card.end();
    }
}

// Online play (launcher::Online): Host, with the addresses the other player can use, and Join, with the host's
void App::online_card(size_t which, float width, bool ready) {
    const ui::Palette& p = ui::palette();
    Slot& one = *slots_[which];
    const launcher::Online& online = one.about->online;
    if (!online.host_argument || !online.join_argument) {
        return;
    }
    load_online();
    if (collection_ || !about_.online_page) {
        // (on the Game page; on an Online page of its own, the page's heading says it)
        ui::gap(28);
        ui::text("ONLINE", Font::Semibold, ui::size::kDetail, p.secondary);
        if (online.detail && *online.detail) {
            ui::gap(6);
            ui::text(online.detail, Font::Regular, ui::size::kDetail, p.secondary, width);
        }
        ui::gap(10);
    }
    Card card(width);
    std::string here;
    for (const std::string& address : online_here_) {
        here += (here.empty() ? "" : ", ") + address;
    }
    std::string port = online.port ? TrFormat(" (UDP port {})", {std::to_string(online.port)}) : "";
    std::string detail = online.codes ? TrFormat("Waits for the other player. The game shows a code to give them; on this network they can also join at {}.",
                                                 {(here.empty() ? Tr("this machine's address") : here) + port})
                                      : TrFormat("Waits for the other player, who joins this machine at {}. Over the internet: this network's public "
                                                 "address, with that port forwarded to this machine.",
                                                 {(here.empty() ? Tr("its address") : here) + port});
    const bool lobby = online.lobby && online.list_argument;
    const Slot* busy = online_elsewhere(which);
    if (busy) {
        detail = online_busy(*busy);
    }
    row(width, "Host a match", detail.c_str(), 130.0f, 36.0f, [&] {
        if (ui::button("Host", Kind::Secondary, 130.0f, ready && !busy)) {
            play(which, host_arguments(online));
        }
    });
    arcade_row(width, online);
    if (lobby && online.name_argument) {
        inset_separator(width);
        row(width, "Your name",
            "With a name, the matches you host are listed in the lobby under it until someone joins. Without one, only those you "
            "give the code to can join.",
            190.0f, 36.0f, [&] {
                if (ui::text_field("##online_name", online_name_, sizeof(online_name_), "Your name", 190.0f)) {
                    prefs_.set("online", "name", online_name_);
                    prefs_.save();
                }
            });
    }
    inset_separator(width);
    row(width, "Join a match",
        online.codes ? "The code the host's game shows, or the host's address." : "The host's address, as their Online card says it (ADDRESS, or ADDRESS:PORT).",
        330.0f, 36.0f, [&] {
        if (ui::text_field("##online_address", online_address_, sizeof(online_address_), online.codes ? "Code or address" : "The host's address", 190.0f)) {
            prefs_.set("online", "address", online_address_);
            prefs_.save();
        }
        ImGui::SameLine(0.0f, px(10));
        std::string address = online_address_;
        address.erase(0, address.find_first_not_of(" \t"));
        address.erase(address.find_last_not_of(" \t") + 1);
        if (ui::button("Join", Kind::Secondary, 130.0f, ready && !address.empty())) {
            play(which, join_arguments(online, address));
        }
    });
    card.end();
    // (a launcher of one game: its invitations and waiting room here, as a collection's Online page has them)
    if (!collection_ && room_url()) {
        ui::gap(24);
        invitations_card(width);
        room_card(width, {which});
    }
    if (lobby) {
        lobby_card(which, width, ready);
    }
}

const char* App::room_url() const {
    return collection_ ? collection_->room : about_.online.room;
}

int App::room_protocol() const {
    return collection_ ? collection_->room_protocol : about_.online.room_protocol;
}

std::string App::room_game(size_t which) const {
    return collection_ || !about_.online.game ? slots_[which]->id : about_.online.game;
}

std::vector<std::string> App::host_arguments(const launcher::Online& online) const {
    std::vector<std::string> args = {online.host_argument};
    // (a match is in the lobby when the player has a name for it to be listed under; without one, only its code joins it)
    // (the name: the game shows it to the other player as well)
    if (online.name_argument && online_name_[0]) {
        if (online.lobby && online.list_argument) {
            args.push_back(online.list_argument);
        }
        args.push_back(online.name_argument);
        args.push_back(online_name_);
    }
    if (online.spectators_argument && spectators_on(online)) {
        args.push_back(online.spectators_argument);
    }
    if (online.arcade_argument && prefs_.get("online", "arcade") == "1") {
        args.push_back(online.arcade_argument);
    }
    delay_arguments(args, online);
    return args;
}

std::vector<std::string> App::join_arguments(const launcher::Online& online, const std::string& match, bool watching) const {
    std::vector<std::string> args = {watching ? online.watch_argument : online.join_argument, match};
    if (online.name_argument && online_name_[0]) {
        args.push_back(online.name_argument);
        args.push_back(online_name_);
    }
    if (online.delay_own && !watching) {
        delay_arguments(args, online);
    }
    return args;
}

void App::delay_arguments(std::vector<std::string>& args, const launcher::Online& online) const {
    if (online.delay_argument) {
        args.push_back(online.delay_argument);
        args.push_back(std::to_string(delay_chosen(online)));
    }
}

bool App::spectators_on(const launcher::Online& online) const {
    const std::string on = prefs_.get("online", "spectators");
    return on.empty() ? online.spectators_default : on == "1";
}

int App::delay_chosen(const launcher::Online& online) const {
    const std::string delay = prefs_.get("online", "delay");
    return delay.size() == 1 && delay[0] >= '0' && delay[0] <= '8' ? delay[0] - '0' : std::clamp(online.delay_default, 0, 8);
}

void App::arcade_row(float width, const launcher::Online& online, bool first) {
    // (a line above each row, but the card's first when `first`)
    const auto line = [&] {
        if (!first) {
            inset_separator(width);
        }
        first = false;
    };
    if (online.spectators_argument) {
        line();
        const bool on = spectators_on(online);
        row(width, "Allow spectators", "Let viewers watch your running match from the public lobby. Viewers cannot control the players.",
            42.0f, 24.0f, [&] {
                if (ui::toggle("##online_spectators", on)) {
                    prefs_.set("online", "spectators", on ? "0" : "1");
                    prefs_.save();
                }
            });
    }
    if (online.delay_argument) {
        line();
        int chosen = delay_chosen(online);
        const std::string usual = std::to_string(std::clamp(online.delay_default, 0, 8));
        std::vector<std::string> frames;
        for (int n = 0; n <= 8; n++) {
            frames.push_back(n == 1 ? Tr("1 frame") : TrFormat("{} frames", {std::to_string(n)}));
        }
        const std::string said =
            online.delay_own
                ? TrFormat("Frames your own controls wait in every match you host or join; the other player chooses theirs. Fewer "
                           "feel quicker, but the other player sees more of your moves corrected on a slow connection. {} unless "
                           "you choose.",
                           {usual})
                : TrFormat("Frames each player's controls wait in the matches you host; the other player gets the same. Fewer feel "
                           "quicker but leave more to guess on a slow connection, which shows as corrections. {} unless you choose.",
                           {usual});
        row(width, "Input delay", said.c_str(),
            190.0f, 36.0f, [&] {
                if (ui::dropdown("##online_delay", frames, chosen, 190.0f)) {
                    prefs_.set("online", "delay", std::to_string(chosen));
                    prefs_.save();
                }
            });
    }
    if (!online.arcade_argument) {
        return;
    }
    line();
    const bool on = prefs_.get("online", "arcade") == "1";
    row(width, "Arcade while waiting",
        "Play the game on your own until someone joins. They come into the game as it is, and press Start to challenge you.",
        42.0f, 24.0f, [&] {
            if (ui::toggle("##online_arcade", on)) {
                prefs_.set("online", "arcade", on ? "0" : "1");
                prefs_.save();
            }
        });
}

void App::load_online() {
    if (online_loaded_) {
        return;
    }
    online_loaded_ = true;
    std::snprintf(online_address_, sizeof(online_address_), "%s", prefs_.get("online", "address").c_str());
    std::snprintf(online_name_, sizeof(online_name_), "%s", prefs_.get("online", "name").c_str());
    for (const launcher::LocalAddress& here : launcher::local_addresses()) {
        online_here_.push_back(here.kind.empty() ? here.address : here.address + " (" + here.kind + ")");
    }
}

int App::online_refresh() const {
    const std::string chosen = prefs_.get("online", "refresh");
    return chosen == "0" ? 0 : chosen == "5" ? 5 : chosen == "10" ? 10 : 3;
}

Uint64 App::online_every() const {
    // (Off: the lists stay as they are, but the waiting room is still checked in at, so as not to be let go)
    const int every = online_refresh() == 0 ? 10 : online_refresh();
    return static_cast<Uint64>((SDL_GetWindowFlags(window_) & SDL_WINDOW_INPUT_FOCUS) ? every : std::max(every, 10)) * 1000;
}

void App::refresh_lists() {
    lists_asked_ = true;
    lobby_at_ = 0;
    room_at_ = 0;
}

void App::live_label(const char* text, float width, bool fetching) {
    const ui::Palette& p = ui::palette();
    const int refresh = online_refresh();
    const std::string every = refresh == 0 ? std::string(Tr("Refresh")) : TrFormat("Updates every {} seconds", {std::to_string(refresh)});
    const ImVec2 top = ImGui::GetCursorScreenPos();
    const ImVec2 size = ui::text_size(every.c_str(), Font::Regular, ui::size::kDetail);
    ImGui::SetCursorScreenPos(ImVec2(top.x + width - size.x - px(4), top.y));
    if (refresh == 0) {
        // (Off, under the Online page's You: a link that fetches the lists now)
        ImGui::PushID(text);
        if (ui::link("##refresh-lists", every.c_str())) {
            refresh_lists();
        }
        ImGui::PopID();
    } else {
        ui::text(every.c_str(), Font::Regular, ui::size::kDetail, p.tertiary);
    }
    if (fetching) {
        ui::spinner(ImVec2(top.x + width - size.x - px(16), top.y + size.y * 0.5f), px(5), p.tertiary);
    }
    ImGui::SetCursorScreenPos(top);
    layout::label(text);
}

void App::empty_row(float width, const char* text, bool looking) {
    const ui::Palette& p = ui::palette();
    row(width, text, "", looking ? 24.0f : 0.0f, 24.0f, [&] {
        if (looking) {
            const ImVec2 at = ImGui::GetCursorScreenPos();
            ui::spinner(at + ImVec2(px(12), px(12)), px(7), p.secondary);
        }
    });
}

void App::follow_lobby(const std::string& url) {
    const Uint64 now = SDL_GetTicks();
    const bool online_page = collection_ && collection_->lobby && url == collection_->lobby;
    if (lobby_fetch_.valid() && lobby_fetch_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        auto [ok, matches] = lobby_fetch_.get();
        lobby_failed_ = !ok;
        if (ok) {
            lobby_ = std::move(matches);
        }
        lobby_at_ = now;
        lists_asked_ = false;
    }
    if (lobby_url_ != url) {
        // (another list: the one being fetched is for the last, and is let go when it comes)
        lobby_url_ = url;
        lobby_.clear();
        lobby_failed_ = false;
        lobby_at_ = 0;
        if (online_page && room_in_) {
            room_at_ = 0; // (the waiting room's check-in, which brings it, now)
        }
        if (lobby_fetch_.valid()) {
            return;
        }
    }
    if (online_page && room_in_ && room_lists_) {
        return; // (follow_room's check-in brings it)
    }
    if (!lobby_fetch_.valid() && (lobby_at_ == 0 || (online_refresh() != 0 && now - lobby_at_ > online_every()))) {
        lobby_fetch_ = std::async(std::launch::async, [url] {
            std::vector<launcher::OpenMatch> matches;
            const bool ok = launcher::fetch_lobby(url, matches);
            return std::make_pair(ok, matches);
        });
    }
}

const char* App::own_version() {
#ifdef LAUNCHER_VERSION
    return LAUNCHER_VERSION;
#else
    return "";
#endif
}

bool App::version_matches(const std::string& version) {
    // (a launcher that knows no version of its own, or a match that says none, can't tell: let the game's handshake)
    return version.empty() || !*own_version() || version == own_version();
}

bool App::can_play(size_t which) const {
    const Slot& one = *slots_[which];
    bool usable;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        usable = one.file.usable();
    }
    return !one.checking && usable && one.has_program() && !one.game.running();
}

// The Online page: host in the lobby in any of the games, and every game's open matches, each to join
// A link to where the players talk (Collection::community_url, Description::community_url): a row with the button
// that opens it in the browser, then a gap. Nothing without one.
void App::community_card(float width, const char* url, const char* title, const char* detail, const char* button) {
    if (!url) {
        return;
    }
    Card community(width, true);
    row(width, title, detail, 150.0f, 36.0f, [&] {
        if (ui::button(button, Kind::Primary, 150.0f)) {
            SDL_OpenURL(url);
        }
    });
    community.end();
    ui::gap(24);
}

void App::online_page(float width) {
    const ui::Palette& p = ui::palette();
    load_online();
    layout::heading("Online", collection_->online_intro, width);
    // (a match not hosted or joined, as another game is in one: said up top, where the lobby's Join was pressed)
    for (size_t which = 0; which < slots_.size(); which++) {
        Slot& one = *slots_[which];
        if (one.online_refused && !online_elsewhere(which)) {
            one.online_refused = false;  // (that game has stopped: nothing in the way now)
            one.play_error.clear();
        }
        if (one.online_refused) {
            ui::text((one.name + ": " + one.play_error).c_str(), Font::Regular, ui::size::kDetail, p.danger, width);
            ui::gap(16);
        }
    }
    // (the games that can be played now, in the sidebar's order, for hosting; a game's Online, for its arguments)
    std::vector<size_t> playable;
    for (size_t which : titled()) {
        if (can_play(which) && slots_[which]->about->online.host_argument) {
            playable.push_back(which);
        }
    }
#ifdef LAUNCHER_UPDATE_REPO
    // A new version: said first, as both players of a match need the same one (the Games page has the update; in the
    // Tabs layout the banner above says it)
    if (update_news() && !tabbed()) {
        const launcher::Updater::Status status = updater_->status();
        ui::text("NEW VERSION", Font::Semibold, ui::size::kDetail, p.accent);
        ui::gap(10);
        Card news(width, true);
        const std::string title = TrFormat("Version {} is out", {status.version});
        row(width, title.c_str(), "Both players of a match need the same version. Update to play the players who have the new one.", 130.0f,
            36.0f, [&] {
                if (ui::button("Update…", Kind::Primary, 130.0f)) {
                    show_update();  // (the Games page: the update card)
                }
            });
        news.end();
        ui::gap(24);
    }
#endif
    // (the players' meeting place, Collection::community_url: on the Games page, so that this one starts with the
    // matches; testers' feedback, cps2recomp #500)
    if (collection_->room) {
        invitations_card(width);
    }
    if (!online_name_[0]) {
        name_up_top_ = true;  // (its field first until the launcher closes: it doesn't move away as it is typed)
    }
    // Every game's open matches, by game, in the sidebar's order; highlighted while one can be joined
    follow_lobby(collection_->lobby);
    const auto joinable = [&](const launcher::OpenMatch& match, size_t which) {
        std::lock_guard<std::mutex> lock(mutex_);
        return slots_[which]->id == match.game && version_matches(match.version) && !slots_[which]->checking && slots_[which]->file.usable();
    };
    bool any_joinable = false;
    for (const launcher::OpenMatch& match : lobby_) {
        for (size_t which = 0; which < slots_.size(); which++) {
            any_joinable = any_joinable || joinable(match, which);
        }
    }
    live_label("ONLINE MATCHES", width, lobby_fetch_.valid() || (room_in_ && room_lists_ && room_fetch_.valid()));
    Card list(width, any_joinable);
    if (lobby_.empty()) {
        const char* empty = lobby_failed_    ? "Couldn't reach the online service."
                            : lobby_at_ == 0 ? "Looking…"
                                             : "None right now. They show here as players host them, a few seconds after.";
        empty_row(width, empty, !lobby_failed_ && lobby_at_ == 0);
    }
    // (the games of the collection's in the sidebar's order, then those it hasn't: another version's games, say)
    bool first = true;
    int n = 0;
    const auto waited = [](const launcher::OpenMatch& match) {
        if (match.watching) return std::string(Tr("match in progress")) + ping_text(match);
        const int minutes = match.waiting / 60;
        return (minutes < 1 ? Tr("waiting for a player") : TrFormat("waiting {} min", {std::to_string(minutes)})) + ping_text(match);
    };
    for (size_t which : order_) {
        const Slot& one = *slots_[which];
        for (const launcher::OpenMatch& match : lobby_) {
            if (match.game != one.id) {
                continue;
            }
            if (!first) {
                inset_separator(width);
            }
            first = false;
            // (a game whose file isn't chosen yet: greyed, and Add…, which chooses it as the Games page's Choose… does: it has
            // no page of its own until then)
            bool file;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                file = !one.checking && one.file.usable();
            }
            const bool ready = can_play(which);
            // (a match on another version can't be joined: both need the same)
            const bool other = !version_matches(match.version);
            std::string detail = one.name + ": " + waited(match) + (match.version.empty() ? "" : TrFormat(". Version {}", {match.version})) +
                                 (other ? TrFormat(" (you have {}): both need the same version to play.", {own_version()})
                                  : file ? ""
                                         : TrFormat(". Add your {} {} to join.", {one.name, Tr(collection_->file_name)}));
            ImGui::PushID(n++);
            row(
                width, match.name.c_str(), detail.c_str(), 130.0f, 36.0f,
                [&] {
                    if (other) {
                        ui::button(match.watching ? "Watch" : "Join", Kind::Secondary, 130.0f, false);
                    } else if (!file) {
                        if (ui::button("Add…", Kind::Secondary, 130.0f, !one.checking)) {
                            // (the system's file dialog wants a mouse or a keyboard)
                            if (ui::gamepad_in_use()) {
                                open_browser(which, false);
                            } else {
                                choose_game_file(which);
                            }
                        }
                    } else if (ui::button(match.watching ? "Watch" : "Join", Kind::Primary, 130.0f, ready && (!match.watching || one.about->online.watch_argument))) {
                        play(which, join_arguments(one.about->online, match.code, match.watching));
                    }
                },
                !file || other);
            ImGui::PopID();
        }
    }
    for (const launcher::OpenMatch& match : lobby_) {
        if (std::any_of(slots_.begin(), slots_.end(), [&](const auto& one) { return one->id == match.game; })) {
            continue;
        }
        if (!first) {
            inset_separator(width);
        }
        first = false;
        // (a game a newer version has: its name as its host's game gave it; the Games page has the updates)
        std::string detail = (match.title.empty() ? match.game : match.title) + ": " + waited(match) +
#ifdef LAUNCHER_UPDATE_REPO
                             TrFormat(". Not in your version of {}: update to play it.", {LAUNCHER_GAME_NAME});
#else
                             TrFormat(". Not in your version of {}.", {LAUNCHER_GAME_NAME});
#endif
        ImGui::PushID(n++);
        row(
            width, match.name.c_str(), detail.c_str(), 130.0f, 36.0f,
            [&] {
#ifdef LAUNCHER_UPDATE_REPO
                if (ui::button("Update…", Kind::Secondary, 130.0f)) {
                    show_update();  // (the Games page: the update card)
                }
#endif
            },
            true);
        ImGui::PopID();
    }
    list.end();
    lan_card(width);
    // Host a match: the game, and the host's choices for the match (the set's format...), first of what can be set
    ui::gap(24);
    layout::label("HOST A MATCH");
    Card host(width);
    if (name_up_top_) {
        row(width, "Your name",
            collection_->room ? "With a name, the matches you host are listed in the lobby under it, and you're in the waiting room below. Without "
                                "one, your matches are joined only by their code."
                              : "With a name, the matches you host are listed in the lobby under it. Without one, they're joined only by their code.",
            190.0f, 36.0f, [&] {
                if (ui::text_field("##online_page_name", online_name_, sizeof(online_name_), "Your name", 190.0f)) {
                    prefs_.set("online", "name", online_name_);
                    prefs_.save();
                }
            });
        inset_separator(width);
    }
    // (the features shown here rather than under In a match: Collection::online_host_features)
    const auto host_feature = [&](const std::string& name) {
        if (!collection_->online_host_features) {
            return false;
        }
        const std::string list = std::string(",") + collection_->online_host_features + ",";
        return list.find("," + name + ",") != std::string::npos;
    };
    std::vector<FeatureRow> host_rows, match_rows;
    if (collection_->online_features) {
        for (size_t i = 0; i < shared_.size(); i++) {
            const Shared& shared = shared_[i];
            if (shared.info.category == collection_->online_features && !shared.where.empty() && in_launcher(shared.info)) {
                const auto& [which, index] = shared.where[0];
                FeatureRow feature{&shared.info, recomp::FeatureValues(slots_[which]->settings, slots_[which]->features)[index], "", i};
                (host_feature(shared.info.name) ? host_rows : match_rows).push_back(feature);
            }
        }
    }
    const auto set_feature = [&](const FeatureRow& feature, int value) { set_shared(feature.index, value); };
    const auto offered = [&](const FeatureRow& feature) {
        const auto& [which, index] = shared_[feature.index].where[0];
        return recomp::MenuChoices(slots_[which]->settings, slots_[which]->features[index]);
    };
    const auto set_offered = [&](const FeatureRow& feature, const std::vector<bool>& to) {
        for (const auto& [which, index] : shared_[feature.index].where) {
            set_menu_choices(*slots_[which], index, to);
        }
    };
    if (playable.empty()) {
        row(width, "No game to host yet", "Choose a game's ROM set on its page first.", 0.0f, 24.0f, [] {});
    } else {
        std::vector<std::string> names;
        int chosen = 0;
        const std::string last = prefs_.get("online", "game");
        const std::vector<size_t> games = by_name(playable);
        for (size_t n = 0; n < games.size(); n++) {
            names.push_back(slots_[games[n]]->name);
            if (slots_[games[n]]->id == last) {
                chosen = static_cast<int>(n);
            }
        }
        const size_t which = games[static_cast<size_t>(chosen)];
        const launcher::Online& online = slots_[which]->about->online;
        const Slot* busy = online_elsewhere(which);
        const bool running = slots_[which]->game.running();
        const std::string said = busy ? online_busy(*busy)
                                 : running && slots_[which]->online_run == Slot::Online::Hosting
                                     ? TrFormat("You're hosting a match in {}. It's listed above for others to join, under your name.", {slots_[which]->name})
                                     : std::string(Tr("In the game chosen. It's listed above for others to join, under your name."));
        row(width, "Host a match", said.c_str(), 400.0f, 36.0f, [&] {
            if (ui::dropdown("##online_game", names, chosen, 260.0f)) {
                prefs_.set("online", "game", slots_[games[static_cast<size_t>(chosen)]]->id);
                prefs_.save();
            }
            ImGui::SameLine(0.0f, px(10));
            if (ui::button("Host", Kind::Primary, 130.0f, !busy && !running)) {
                play(which, host_arguments(online));
            }
        });
        for (const FeatureRow& feature : host_rows) {
            inset_separator(width);
            feature_row(width, feature, set_feature, offered, set_offered);
        }
    }
    host.end();
    if (collection_->room) {
        room_card(width, playable);
    }
    // The features about a match (Collection::online_features), as the Features page has them: set for every game
    if (!match_rows.empty()) {
        ui::gap(24);
        layout::label("IN A MATCH");
        feature_list(width, match_rows, "", set_feature, offered, set_offered, false);
    }
    // (a code for an unlisted match: a way into a match, so above the settings)
    if (collection_->code_lookup) {
        join_code_card(width);
    }
    // Last, what is seldom changed (so that finding a match needs no scrolling past it): the player's own name and
    // country, and the hosting settings (spectators, input delay, the arcade while waiting)
    you_card(width);
    if (!playable.empty()) {
        ui::gap(24);
        layout::label("HOSTING SETTINGS");
        Card settings(width);
        arcade_row(width, slots_[playable[0]]->about->online, true);
        settings.end();
    }
    (void)p;
}

// The Online page's player: their name, and the waiting room's settings about them (their country, invitations, blocked)
void App::you_card(float width) {
    ui::gap(24);
    layout::label("YOU");
    Card card(width);
    bool first = true;
    // (the name: here, unless it is at the top of Host a match this time, name_up_top_)
    if (!name_up_top_) {
        first = false;
        row(width, "Your name",
            collection_->room ? "With a name, the matches you host are listed in the lobby under it, and you're in the waiting room. Without "
                                "one, your matches are joined only by their code."
                              : "With a name, the matches you host are listed in the lobby under it. Without one, they're joined only by their code.",
            190.0f, 36.0f, [&] {
                if (ui::text_field("##online_you_name", online_name_, sizeof(online_name_), "Your name", 190.0f)) {
                    prefs_.set("online", "name", online_name_);
                    prefs_.save();
                }
            });
    }
    if (collection_->room) {
        const bool named = online_name_[0] != '\0';
        const bool invitable = prefs_.get("online", "invitable") != "0";
        if (!first) {
            inset_separator(width);
        }
        row(width, "Let others invite me",
            (named ? TrFormat("While your {} page is open, you're in the waiting room under your name, and others can invite you to a match. "
                              "An invitation never interrupts a game: it waits here.",
                              {Tr("Online")})
                   : TrFormat("With a name, you're in the waiting room while your {} page is open, and others can invite you to a match.",
                              {Tr("Online")}))
                .c_str(),
            42.0f, 24.0f, [&] {
                if (ui::toggle("##online_invitable", invitable)) {
                    prefs_.set("online", "invitable", invitable ? "0" : "1");
                    prefs_.save();
                    room_at_ = 0;  // (said at once)
                }
            });
        country_row(width);
        const std::string blocked = prefs_.get("online", "blocked");
        if (!blocked.empty()) {
            inset_separator(width);
            const size_t count = static_cast<size_t>(std::count(blocked.begin(), blocked.end(), ',')) + 1;
            const std::string title = count == 1 ? Tr("1 player blocked") : TrFormat("{} players blocked", {std::to_string(count)});
            row(width, title.c_str(), "You see nothing of a player you've blocked, nor they of you.", 130.0f, 36.0f, [&] {
                if (ui::button("Unblock all", Kind::Secondary, 130.0f)) {
                    prefs_.set("online", "blocked", "");
                    prefs_.save();
                    room_at_ = 0;
                }
            });
        }
    }
    // (how often the matches and the waiting room's players are fetched again: [online] refresh, seconds, 0 for never)
    {
        if (!first || collection_->room) {
            inset_separator(width);
        }
        static const char* const kEvery[] = {"0", "3", "5", "10"};
        std::vector<std::string> names = {Tr("Off"), TrFormat("{} seconds", {"3"}), TrFormat("{} seconds", {"5"}), TrFormat("{} seconds", {"10"})};
        const int refresh = online_refresh();
        int index = refresh == 0 ? 0 : refresh == 5 ? 2 : refresh == 10 ? 3 : 1;
        row(width, "Refresh the lists",
            "How often the online matches and the waiting room's players are fetched again. Off: only when you press Refresh above them. "
            "Invitations still come.",
            190.0f, 36.0f, [&] {
                if (ui::dropdown("##online_refresh", names, index, 190.0f)) {
                    prefs_.set("online", "refresh", kEvery[index]);
                    prefs_.save();
                }
            });
    }
    card.end();
}

// Join with a code: only for a match its host kept out of the lobby (the lobby's own join with their buttons), so folded
// away at the bottom of the page; which game the code is for, asked of the service, and that game started with it
void App::join_code_card(float width) {
    // (an address typed: the host's answer, its game and version, as a code's lookup gives them; or none in time)
    if (join_asked_) {
        launcher::LanMatch match;
        if (lan_.heard(join_host_, join_asked_, match)) {
            join_asked_ = 0;
            join_needs_ = -1;
            join_said_.clear();
            size_t which = slots_.size();
            for (size_t n = 0; n < slots_.size(); n++) {
                if (slots_[n]->id == match.game) {
                    which = n;
                }
            }
            const std::string title = match.title.empty() ? match.game : match.title;
            if (!version_matches(match.version)) {
                join_said_ = TrFormat("That match is on version {}, and you have {}: both need the same version.", {match.version, own_version()});
            } else if (which < slots_.size() && can_play(which)) {
                play(which, join_arguments(slots_[which]->about->online, join_host_ + ":" + std::to_string(join_port_)));
            } else if (which < slots_.size()) {
                join_said_ = TrFormat("That's a {} match: add your {} to join it.", {slots_[which]->name, Tr(collection_->file_name)});
                join_needs_ = static_cast<int>(which);
            } else {
                join_said_ = TrFormat("That's a {} match, which your version of {} hasn't: update to play it.", {title, LAUNCHER_GAME_NAME});
            }
        } else if (launcher::lan_now() - join_asked_ > 3000) {
            join_asked_ = 0;
            join_said_ = "No match is waiting at that address. Is its host's game waiting for players, on the same version as yours?";
        }
    }
    if (join_lookup_.valid() && join_lookup_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        const launcher::CodeLookup found = join_lookup_.get();
        join_needs_ = -1;
        join_said_.clear();
        size_t which = slots_.size();
        for (size_t n = 0; n < slots_.size(); n++) {
            if (slots_[n]->id == found.game) {
                which = n;
            }
        }
        if (found.status == 200 && !version_matches(found.version)) {
            join_said_ = TrFormat("That match is on version {}, and you have {}: both need the same version.", {found.version, own_version()});
        } else if (found.status == 200 && which < slots_.size() && can_play(which)) {
            play(which, join_arguments(slots_[which]->about->online, join_code_));
        } else if (found.status == 200 && which < slots_.size()) {
            join_said_ = TrFormat("That's a {} match: add your {} to join it.", {slots_[which]->name, Tr(collection_->file_name)});
            join_needs_ = static_cast<int>(which);
        } else if (found.status == 200) {
            join_said_ = TrFormat("That's a {} match, which your version of {} hasn't: update to play it.", {found.title, LAUNCHER_GAME_NAME});
        } else if (found.status == 404) {
            join_said_ = "There's no match with that code. Codes last 30 minutes, and each is good for one match.";
        } else if (found.status != 0) {
            join_said_ = found.error.empty() ? "That match can't be joined." : found.error;
        } else {
            join_said_ = "Couldn't reach the online service.";
        }
    }
    ui::gap(24);
    // (open when the player has a code typed, or a lookup said something)
    if (!join_code_open_ && !join_code_[0] && join_said_.empty()) {
        if (ui::button("Have a code or an address for a match?", Kind::Ghost, 0.0f)) {
            join_code_open_ = true;
        }
        return;
    }
    layout::label("JOIN WITH A CODE OR AN ADDRESS");
    Card join(width);
    // (its letters and digits, and dashes: it goes at the end of a URL)
    std::string code;
    for (const char* c = join_code_; *c; c++) {
        if (std::isalnum(static_cast<unsigned char>(*c)) || *c == '-') {
            code += *c;
        }
    }
    // (or the host's address, on this network or one forwarded to it: 203.0.113.20, or with :PORT)
    std::string host;
    int port = slots_.empty() || !slots_[0]->about->online.port ? 7845 : slots_[0]->about->online.port;
    const bool address = launcher::lan_address(join_code_, host, port);
    const bool asking = join_lookup_.valid() || join_asked_;
    row(width, "Code or address",
        join_said_.empty() ? "A code, for a match its host kept out of the lobby; or the host's address, as their game shows it while it waits, "
                             "for a match on this network that isn't listed above."
                           : join_said_.c_str(),
        330.0f, 36.0f,
        [&] {
            if (ui::text_field("##join_code", join_code_, sizeof(join_code_), "Code or address", 190.0f)) {
                join_said_.clear();
                join_needs_ = -1;
            }
            ImGui::SameLine(0.0f, px(10));
            if (join_needs_ >= 0) {
                if (ui::button("Add…", Kind::Secondary, 130.0f)) {
                    if (ui::gamepad_in_use()) {
                        open_browser(static_cast<size_t>(join_needs_), false);
                    } else {
                        choose_game_file(static_cast<size_t>(join_needs_));
                    }
                }
            } else if (ui::button(asking ? "Joining…" : "Join", Kind::Secondary, 130.0f, !asking && (address || !code.empty()))) {
                if (address) {
                    join_host_ = host;
                    join_port_ = port;
                    join_asked_ = launcher::lan_now();
                    lan_.ask(host, port);
                } else {
                    join_lookup_ = std::async(std::launch::async, [url = std::string(collection_->code_lookup) + code] { return launcher::lookup_code(url); });
                }
            }
        });
    join.end();
}

void App::minimized() {
    // (the page isn't drawn, and it is what follows the room: without this the others stop seeing the player)
    if (room_in_) {
        follow_room(!any_running());
    }
}

void App::follow_room(bool here) {
    const std::string url = room_url();
    // (a game running, or the first look: the player counts as here, not away, when they come back to the launcher)
    if (input_at_ == 0 || any_running()) {
        input_at_ = SDL_GetTicks();
    }
    if (accept_fetch_.valid() && accept_fetch_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        if (!accept_fetch_.get() && !accepted_.from.empty()) {
            room_note_ = TrFormat("{}'s challenge is over: they took it back, or it ran out.", {accepted_.name});
            room_note_at_ = SDL_GetTicks();
            accepted_ = {};
        }
    }
    if (room_fetch_.valid() && room_fetch_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        launcher::Room room = room_fetch_.get();
        room_at_ = SDL_GetTicks();
        if (!room_in_) {
            // (left while it was asked: out again)
            if (room.ok) {
                launcher::room_leave(url, prefs_.get("online", "room"));
            }
        } else if (room.ok) {
            // (the invitations answered here and no longer listed are forgotten)
            room_answered_.erase(std::remove_if(room_answered_.begin(), room_answered_.end(),
                                                [&](const std::string& code) {
                                                    return std::none_of(room.invitations.begin(), room.invitations.end(),
                                                                        [&](const auto& i) { return i.code == code; });
                                                }),
                                 room_answered_.end());
            // A new invitation: a chime (not for one answered here or one already chimed, and not while the games are
            // muted: the Sound card's Muted switch). Those no longer listed are forgotten.
            bool fresh = false;
            for (const launcher::Invitation& invitation : room.invitations) {
                if (std::find(room_answered_.begin(), room_answered_.end(), invitation.code) == room_answered_.end() &&
                    std::find(room_chimed_.begin(), room_chimed_.end(), invitation.code) == room_chimed_.end()) {
                    room_chimed_.push_back(invitation.code);
                    fresh = true;
                }
            }
            room_chimed_.erase(std::remove_if(room_chimed_.begin(), room_chimed_.end(),
                                              [&](const std::string& code) {
                                                  return std::none_of(room.invitations.begin(), room.invitations.end(),
                                                                      [&](const auto& i) { return i.code == code; });
                                              }),
                               room_chimed_.end());
            if (fresh && prefs_.get("audio", "muted") != "1") {
                launcher::play_chime();
            }
            // (the lists' refresh Off: the players and matches shown stay as they were, until Refresh; the invitations
            // still come)
            const bool kept = online_refresh() == 0 && !lists_asked_ && room_.ok;
            lists_asked_ = false;
            if (kept) {
                room.players = room_.players;
                room.others = room_.others;
            }
            // (the Online page's lobby list, with it: shown if that page's list is the one followed)
            room_lists_ = room.listed;
            if (room.listed && !kept && collection_ && collection_->lobby && lobby_url_ == collection_->lobby) {
                lobby_ = std::move(room.matches);
                lobby_failed_ = false;
                lobby_at_ = room_at_;
            }
            room_ = std::move(room);
            follow_challenges();
        } else {
            room_.ok = false;
            if (room_lists_ && collection_ && collection_->lobby && lobby_url_ == collection_->lobby) {
                lobby_failed_ = true;
                lobby_at_ = room_at_;
            }
        }
    }
    if (!here) {
        if (room_in_) {
            room_in_ = false;
            room_ = {};
            room_at_ = 0;
            if (!room_fetch_.valid()) {
                launcher::room_leave(url, prefs_.get("online", "room"));
            }
        }
        return;
    }
    room_in_ = true;
    // (a check-in that failed is tried again soon, focused or not: the service lets go of a player it doesn't hear from)
    // (every second while a challenge waits, this player's or one accepted here: the match starts as soon as it can)
    const bool challenging = !ask_.to.empty() || !accepted_.from.empty();
    const Uint64 every = challenging ? 1000 : room_.ok ? online_every() : 3000;
    if (room_fetch_.valid() || (room_at_ != 0 && SDL_GetTicks() - room_at_ < every)) {
        return;
    }
    // (who this player is: a secret of their own, kept, from which the service makes their id)
    if (prefs_.get("online", "room").size() != 32) {
        prefs_.set("online", "room", launcher::new_room_secret());
        prefs_.save();
    }
    load_online(); // (the page, which loads the player's name, is drawn after this: the first check-in had none)
    launcher::RoomCheckIn me;
    me.secret = prefs_.get("online", "room");
    me.name = online_name_;
    me.country = launcher::flags::known(prefs_.get("online", "country"));
    for (size_t which = 0; which < slots_.size(); which++) {
        if (can_play(which) || (slots_[which]->game.running())) {
            me.games.push_back(room_game(which));
        }
    }
    me.protocol = room_protocol();
    me.version = own_version();
    me.invitable = prefs_.get("online", "invitable") != "0";
    me.lobby = collection_ && collection_->lobby;
    me.away = room_away();
    if (!ask_.to.empty()) {
        me.ask_to = ask_.to;
        me.ask_game = ask_.game;
        me.ask_title = ask_.which < slots_.size() ? slots_[ask_.which]->name : ask_.game;
    }
    const std::string blocked = prefs_.get("online", "blocked");
    for (size_t at = 0; at < blocked.size();) {
        const size_t comma = std::min(blocked.find(',', at), blocked.size());
        if (comma > at) {
            me.blocked.push_back(blocked.substr(at, comma - at));
        }
        at = comma + 1;
    }
    room_fetch_ = std::async(std::launch::async, [url, me] { return launcher::room_check_in(url, me); });
}

// The country the player shows with their name in the waiting room ([online] country), chosen from every ISO country
// by name; none unless chosen. Their flag beside the choice.
void App::country_row(float width) {
    inset_separator(width);
    static std::vector<int> order;  // (the countries by name, in this language)
    static std::string order_language;
    if (order.empty() || order_language != recomp::i18n::Current()) {
        order_language = recomp::i18n::Current();
        order.clear();
        for (int n = 0; n < launcher::kFlagCount; n++) {
            order.push_back(n);
        }
        std::sort(order.begin(), order.end(), [](int a, int b) {
            return std::strcmp(Tr(launcher::kCountryFlags[a].name), Tr(launcher::kCountryFlags[b].name)) < 0;
        });
    }
    std::vector<std::string> names = {Tr("Not shown")};
    const int mine = launcher::flags::find(prefs_.get("online", "country"));
    int chosen = 0;
    for (size_t i = 0; i < order.size(); i++) {
        names.push_back(Tr(launcher::kCountryFlags[order[i]].name));
        if (order[i] == mine) {
            chosen = static_cast<int>(i) + 1;
        }
    }
    row(width, "Your country",
        "Shown with your name, as a flag, to the others in the waiting room. Only if you choose one: nothing works it out.",
        306.0f, 36.0f, [&] {
            const ImVec2 at = ImGui::GetCursorScreenPos();
            ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + px(7)));
            launcher::flags::draw(SDL_GetRenderer(window_), mine < 0 ? "" : launcher::kCountryFlags[mine].code, 22.0f);
            ImGui::SetCursorScreenPos(ImVec2(at.x + px(46), at.y));
            if (ui::dropdown("##online_country", names, chosen, 260.0f)) {
                prefs_.set("online", "country", chosen == 0 ? "" : launcher::kCountryFlags[order[static_cast<size_t>(chosen) - 1]].code);
                prefs_.save();
                room_at_ = 0;  // (said at once)
            }
        });
}

void App::block(const std::string& id) {
    std::string blocked = prefs_.get("online", "blocked");
    if (id.empty() || (',' + blocked + ',').find(',' + id + ',') != std::string::npos) {
        return;
    }
    prefs_.set("online", "blocked", blocked.empty() ? id : blocked + "," + id);
    prefs_.save();
    // (gone from here at once; the service's next answer leaves them out too)
    for (std::vector<launcher::RoomPlayer>* list : {&room_.players, &room_.others}) {
        list->erase(std::remove_if(list->begin(), list->end(), [&](const launcher::RoomPlayer& player) { return player.id == id; }), list->end());
    }
    for (const launcher::Invitation& invitation : room_.invitations) {
        if (invitation.from == id) {
            launcher::room_decline(room_url(), prefs_.get("online", "room"), invitation.code);
            room_answered_.push_back(invitation.code);
        }
    }
    room_at_ = 0;
}

// (no key, button or mouse move in the launcher for this long, and the player is away: shown so to the others, who
// can't challenge them, as on Fightcade)
constexpr Uint64 kAwayAfter = 10 * 60 * 1000;

bool App::room_away() const {
    return input_at_ != 0 && SDL_GetTicks() - input_at_ > kAwayAfter;
}

// A challenge to the player (Invite, theirs taking challenges): said at the next check-in, which is now; no game
// starts until they accept (follow_challenges)
void App::challenge(size_t which, const launcher::RoomPlayer& player) {
    ask_ = {player.id, player.name, room_game(which), which, SDL_GetTicks()};
    room_note_.clear();
    room_at_ = 0;
}

// A challenge accepted: the service is told, and the asker's game, once it starts and invites this player, is joined
// (follow_challenges). This player's own challenge, if any, is over.
void App::accept_challenge(size_t which, const launcher::Invitation& invitation) {
    (void)which;
    room_answered_.push_back(invitation.code);
    ask_ = {};
    accepted_ = {invitation.from, invitation.name, invitation.game, SDL_GetTicks()};
    room_note_.clear();
    const std::string url = room_url(), secret = prefs_.get("online", "room"), from = invitation.from;
    accept_fetch_ = std::async(std::launch::async, [url, secret, from] { return launcher::room_accept(url, secret, from); });
    room_at_ = 0;
}

// After each check-in's answer: this player's challenge accepted (the game started, hosting, inviting them), crossed
// with theirs, or over; and a challenge accepted here, joined as soon as the asker's game invites
void App::follow_challenges() {
    const Uint64 now = SDL_GetTicks();
    const auto note = [&](std::string text) {
        room_note_ = std::move(text);
        room_note_at_ = now;
    };
    if (!ask_.to.empty() && room_.ask.to == ask_.to && room_.ask.game == ask_.game) {
        const std::string state = room_.ask.state;
        const Ask ask = ask_;
        if (state == "accepted") {
            ask_ = {};
            if (ask.which < slots_.size() && can_play(ask.which)) {
                launcher::RoomPlayer player;
                player.id = ask.to;
                player.name = ask.name;
                note(TrFormat("{} accepted: starting the match.", {ask.name}));
                play(ask.which, invite_arguments(slots_[ask.which]->about->online, player));
            }
        } else if (state == "crossed") {
            ask_ = {};
            accepted_ = {ask.to, ask.name, ask.game, now};
            note(TrFormat("{} challenged you too: joining their match.", {ask.name}));
        } else if (!state.empty() && state != "waiting") {
            ask_ = {};
            note(state == "declined"     ? TrFormat("{} declined.", {ask.name})
                 : state == "unanswered" ? TrFormat("{} didn't answer.", {ask.name})
                 : state == "busy"       ? TrFormat("{} is starting another match.", {ask.name})
                                         : TrFormat("{} can't be challenged right now: away, or gone.", {ask.name}));
        }
    } else if (!ask_.to.empty() && now - ask_.since > 45 * 1000) {
        ask_ = {};  // (the service never said it: let go)
    }
    if (!accepted_.from.empty()) {
        for (const launcher::Invitation& invitation : room_.invitations) {
            if (invitation.ask || invitation.from != accepted_.from || invitation.game != accepted_.game ||
                std::find(room_answered_.begin(), room_answered_.end(), invitation.code) != room_answered_.end()) {
                continue;
            }
            for (size_t which = 0; which < slots_.size(); which++) {
                if (room_game(which) == invitation.game && can_play(which)) {
                    room_answered_.push_back(invitation.code);
                    accepted_ = {};
                    play(which, join_arguments(slots_[which]->about->online, invitation.code));
                    return;
                }
            }
        }
        if (now - accepted_.at > 45 * 1000) {
            note(TrFormat("{}'s game didn't start: the challenge is over.", {accepted_.name}));
            accepted_ = {};
        }
    }
}

// (what a player's row says of challenges: this player's to them waiting, or why they can't be challenged)
std::string App::challenge_said(const launcher::RoomPlayer& player) const {
    if (!player.asks) {
        return "";
    }
    return ask_.to == player.id ? Tr("Waiting for their answer…") : player.busy ? Tr("Starting a match") : player.away ? Tr("Away") : "";
}

// The challenge under way, or what became of the last: above the invitations
void App::challenge_card(float width) {
    const bool noted = !room_note_.empty() && SDL_GetTicks() - room_note_at_ < 10 * 1000;
    if (ask_.to.empty() && accepted_.from.empty() && !noted) {
        return;
    }
    ui::text("CHALLENGE", Font::Semibold, ui::size::kDetail, ui::palette().accent);
    ui::gap(10);
    Card card(width, true);
    const std::string title = !ask_.to.empty()        ? TrFormat("Waiting for {} to accept", {ask_.name})
                              : !accepted_.from.empty() ? TrFormat("Starting the match with {}", {accepted_.name})
                                                        : room_note_;
    const char* detail = !ask_.to.empty()        ? "No game starts until they accept. They have 30 seconds."
                         : !accepted_.from.empty() ? "Your game starts as soon as theirs is ready."
                                                   : "";
    row(width, title.c_str(), detail, 130.0f, 36.0f, [&] {
        if (!ask_.to.empty() && ui::button("Cancel", Kind::Secondary, 130.0f)) {
            ask_ = {};
            room_at_ = 0;
        }
    });
    card.end();
    ui::gap(24);
}

std::vector<std::string> App::invite_arguments(const launcher::Online& online, const launcher::RoomPlayer& player) const {
    // (the match isn't listed: it is for the player invited, or anyone given its code)
    std::vector<std::string> args = {online.host_argument, online.name_argument, online_name_, online.invite_argument, player.id + ":" + room_.id};
    if (online.invite_name_argument) {
        args.push_back(online.invite_name_argument);
        args.push_back(player.name);
    }
    if (online.spectators_argument && spectators_on(online)) {
        args.push_back(online.spectators_argument);
    }
    if (online.arcade_argument && prefs_.get("online", "arcade") == "1") {
        args.push_back(online.arcade_argument);
    }
    delay_arguments(args, online);
    return args;
}

// The invitations waiting for this player, each from a player in the waiting room to a match in one of the games
void App::invitations_card(float width) {
    std::vector<const launcher::Invitation*> shown;
    for (const launcher::Invitation& invitation : room_.invitations) {
        if (std::find(room_answered_.begin(), room_answered_.end(), invitation.code) == room_answered_.end()) {
            shown.push_back(&invitation);
        }
    }
    challenge_card(width);
    if (shown.empty()) {
        return;
    }
    ui::text("INVITATIONS", Font::Semibold, ui::size::kDetail, ui::palette().accent);
    ui::gap(10);
    Card card(width, true);
    int n = 0;
    for (const launcher::Invitation* invitation : shown) {
        if (n > 0) {
            inset_separator(width);
        }
        size_t which = slots_.size();
        for (size_t i = 0; i < slots_.size(); i++) {
            if (room_game(i) == invitation->game) {
                which = i;
            }
        }
        const bool known = which < slots_.size();
        bool file = false;
        if (known) {
            std::lock_guard<std::mutex> lock(mutex_);
            file = !slots_[which]->checking && slots_[which]->file.usable();
        }
        const std::string game = known ? slots_[which]->name : invitation->title;
        const std::string set = set_said(invitation->set);
        const std::string title = set.empty() ? TrFormat("{} invites you to {}", {invitation->name, game})
                                              : TrFormat("{} invites you to {} of {}", {invitation->name, set, game});
        const std::string detail = !known ? TrFormat("Your version of {} hasn't {}: update to play it.", {LAUNCHER_GAME_NAME, game})
                                   : file && invitation->ask
                                       ? TrFormat("Accept, and the game starts for both of you as soon as {}'s is ready.", {invitation->name})
                                   : file ? Tr("Accept starts the game and joins their match.")
                                          : TrFormat("Add your {} {} to accept.", {game, Tr(collection_ ? collection_->file_name : "game files")});
        ImGui::PushID(n++);
        row(width, title.c_str(), detail.c_str(), 370.0f, 36.0f, [&] {
            if (known && file) {
                if (ui::button("Accept", Kind::Primary, 130.0f, can_play(which) && (!invitation->ask || accepted_.from.empty()))) {
                    if (invitation->ask) {
                        accept_challenge(which, *invitation);
                    } else {
                        room_answered_.push_back(invitation->code);
                        play(which, join_arguments(slots_[which]->about->online, invitation->code));
                    }
                }
            } else if (known) {
                if (ui::button("Add…", Kind::Secondary, 130.0f, !slots_[which]->checking)) {
                    if (ui::gamepad_in_use()) {
                        open_browser(which, false);
                    } else {
                        choose_game_file(which);
                    }
                }
            } else {
                ui::button("Accept", Kind::Primary, 130.0f, false);
            }
            ImGui::SameLine(0.0f, px(10));
            if (ui::button("Decline", Kind::Secondary, 120.0f)) {
                room_answered_.push_back(invitation->code);
                launcher::room_decline(room_url(), prefs_.get("online", "room"), invitation->code);
            }
            ImGui::SameLine(0.0f, px(10));
            if (ui::button("Block", Kind::Secondary, 100.0f)) {
                block(invitation->from);
            }
        });
        ImGui::PopID();
    }
    card.end();
    ui::gap(24);
}

// The waiting room: the other players whose Online page is open, each to invite to a match in a game chosen here
void App::room_card(float width, const std::vector<size_t>& playable) {
    ui::gap(24);
    live_label("WAITING ROOM", width, room_fetch_.valid());
    Card card(width, !room_.players.empty());  // (highlighted while there's someone to invite)
    const bool named = online_name_[0] != '\0';
    const bool invitable = prefs_.get("online", "invitable") != "0";
    // (the game to invite to: one this player can play; a launcher of one game, that one)
    size_t which = collection_ ? slots_.size() : 0;
    if (collection_ && !playable.empty()) {
        std::vector<std::string> names;
        int chosen = 0;
        const std::string last = prefs_.get("online", "invite_game").empty() ? prefs_.get("online", "game") : prefs_.get("online", "invite_game");
        const std::vector<size_t> games = by_name(playable);
        for (size_t n = 0; n < games.size(); n++) {
            names.push_back(slots_[games[n]]->name);
            if (slots_[games[n]]->id == last) {
                chosen = static_cast<int>(n);
            }
        }
        which = games[static_cast<size_t>(chosen)];
        row(width, "Invite to", "The game a player you invite is asked to play. You host the match; they see your invitation in their launcher.",
            260.0f, 36.0f, [&] {
                if (ui::dropdown("##invite_game", names, chosen, 260.0f)) {
                    prefs_.set("online", "invite_game", slots_[games[static_cast<size_t>(chosen)]]->id);
                    prefs_.save();
                }
            });
        inset_separator(width);
    }
    // This player, first: whether the others see them here, ready to play (a collection's; a launcher of one game says so
    // under Let others invite me)
    if (collection_) {
        const int mine = launcher::flags::find(prefs_.get("online", "country"));
        const std::string title = named ? TrFormat("{} (you)", {online_name_}) : Tr("You");
        const char* detail = !named         ? "Not shown to the others: give yourself a name to be in the room and have your matches listed."
                             : !invitable   ? "Shown to nobody: Let others invite me is off, at the bottom of the page."
                             : room_at_ == 0 ? "Coming into the room…"
                             : !room_.ok     ? "Couldn't reach the online service: the others can't see you."
                             : room_away()   ? "Away: nothing pressed here for 10 minutes, so nobody can invite you. Move the mouse or press a "
                                               "button to be back."
                                             : "Ready to play: the others here see you and can invite you to a match.";
        row(width, title.c_str(), detail, 284.0f, 36.0f, [&] {
            const ImVec2 at = ImGui::GetCursorScreenPos();
            ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + px(7)));
            launcher::flags::draw(SDL_GetRenderer(window_), mine < 0 ? "" : launcher::kCountryFlags[mine].code, 22.0f);
        });
        inset_separator(width);
    }
    if (room_.players.empty() && room_.others.empty()) {
        const char* empty = room_at_ == 0 ? "Looking…"
                            : !room_.ok   ? "Couldn't reach the online service."
                            : collection_ ? "Nobody else is here right now. Players show here while their Online page is open, a few seconds "
                                            "after they open it."
                                          : "Nobody else is here right now. Players show here while their launcher's Game page is open, a "
                                            "few seconds after they open it.";
        empty_row(width, empty, room_at_ == 0);
    }
    // (those on another version last: they can't be invited until both have the same)
    std::vector<launcher::RoomPlayer> everyone = room_.players;
    everyone.insert(everyone.end(), room_.others.begin(), room_.others.end());
    for (size_t n = 0; n < everyone.size(); n++) {
        const launcher::RoomPlayer& player = everyone[n];
        const bool other = n >= room_.players.size();
        if (n > 0) {
            inset_separator(width);
        }
        std::string detail;
        if (!other && which < slots_.size()) {
            const std::string& game = slots_[which]->name;
            detail = std::find(player.games.begin(), player.games.end(), room_game(which)) != player.games.end()
                         ? TrFormat("Has {}.", {game})
                         : TrFormat("Hasn't added {} yet: they can when invited.", {game});
        }
        if (!other && !named) {
            detail += std::string(detail.empty() ? "" : " ") + Tr("Give yourself a name to invite.");
        }
        const std::string said = other ? "" : challenge_said(player);
        if (!said.empty()) {
            detail = said + (detail.empty() ? "" : " · " + detail);
        }
        const std::string version = player.version.empty() && !other ? own_version() : player.version;
        if (!version.empty()) {
            detail = TrFormat("Version {}", {version}) +
                     (other ? TrFormat(" (you have {}): both need the same version.", {own_version()}) : detail.empty() ? "" : " · " + detail);
        }
        // (the service's guess from how far apart the two are, as with a lobby's match: its "~" says so)
        if (player.ping >= 0) {
            detail = TrFormat("Ping ~{} ms", {std::to_string(player.ping)}) + (detail.empty() ? "" : " · " + detail);
        }
        const int country = launcher::flags::find(player.country);
        if (country >= 0) {
            detail = std::string(Tr(launcher::kCountryFlags[country].name)) + (detail.empty() ? "" : " · " + detail);
        }
        const launcher::Online* online = which < slots_.size() ? &slots_[which]->about->online : nullptr;
        // (a collection's: the games they have, those this player can play too first and marked, so as to know what to
        // invite them to; clicking one both players have selects it in the Invite to dropdown)
        struct TheirGame {
            ui::Piece piece;
            size_t slot = 0;
        };
        std::vector<TheirGame> theirs;
        size_t both = 0;
        if (collection_ && !player.games.empty()) {
            std::vector<TheirGame> others;
            for (const std::string& id : player.games) {
                std::string name = id;
                bool mine = false;
                size_t found = slots_.size();
                for (size_t slot = 0; slot < slots_.size(); slot++) {
                    if (room_game(slot) == id) {
                        name = slots_[slot]->name;
                        mine = std::find(playable.begin(), playable.end(), slot) != playable.end();
                        found = slot;
                        break;
                    }
                }
                (mine ? theirs : others).push_back({{name, mine, mine}, found});
            }
            both = theirs.size();
            const auto by_name = [](const TheirGame& a, const TheirGame& b) { return a.piece.text < b.piece.text; };
            std::sort(theirs.begin(), theirs.end(), by_name);
            std::sort(others.begin(), others.end(), by_name);
            theirs.insert(theirs.end(), others.begin(), others.end());
        }
        const auto their_games = [&](float text_width) {
            if (theirs.empty()) {
                return;
            }
            const ui::Palette& p = ui::palette();
            // (folded by default to the games they share with this player, which are what an invitation is for: one
            // player with a long list would otherwise push everyone under them down the page; a short list is shown whole)
            const bool folds = both < theirs.size() && theirs.size() > 4;
            const bool open = !folds || games_shown_.count(player.id) > 0;
            const std::string total = std::to_string(theirs.size());
            ui::gap(6);
            const std::string count = both == 0              ? TrFormat("Their games ({}): none you have too", {total})
                                      : !open                ? TrFormat("Their games ({}), the {} you both have:", {total, std::to_string(both)})
                                      : both < theirs.size() ? TrFormat("Their games ({}), the {} you both have first:", {total, std::to_string(both)})
                                                             : TrFormat("Their games ({}), all of which you have:", {total});
            ui::text(count.c_str(), ui::Font::Regular, ui::size::kDetail, p.secondary, text_width);
            if (open || both > 0) {
                ui::gap(2);
                const size_t shown_count = open ? theirs.size() : both;
                std::vector<ui::Piece> shown;
                shown.reserve(shown_count);
                for (size_t i = 0; i < shown_count; i++) {
                    shown.push_back(theirs[i].piece);
                }
                const int clicked = ui::pieces(shown, ", ", ui::size::kDetail, p.secondary, p.accent, text_width);
                if (clicked >= 0 && static_cast<size_t>(clicked) < shown_count) {
                    const size_t slot = theirs[static_cast<size_t>(clicked)].slot;
                    if (slot < slots_.size()) {
                        prefs_.set("online", "invite_game", slots_[slot]->id);
                        prefs_.save();
                        ui::request_frames(2);
                    }
                }
            }
            if (folds) {
                const std::string label = open ? Tr("Show fewer") : TrFormat("Show all {}", {total});
                if (ui::link("##their_games", label.c_str())) {
                    if (open) {
                        games_shown_.erase(player.id);
                    } else {
                        games_shown_.insert(player.id);
                    }
                }
            }
        };
        ImGui::PushID(static_cast<int>(n));
        layout::row_more(width, player.name.c_str(), detail.c_str(), 284.0f, 36.0f, [&] {
            // (their flag before the buttons: 30 points wide, then 14 of room; the space kept when they have none)
            const ImVec2 at = ImGui::GetCursorScreenPos();
            ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + px(7)));
            launcher::flags::draw(SDL_GetRenderer(window_), player.country, 22.0f);
            ImGui::SetCursorScreenPos(ImVec2(at.x + px(44), at.y));
            const bool asked = player.asks && ask_.to == player.id;
            // (a challenge: one at a time, and not to a player away or starting a match)
            const bool free = !player.asks || (ask_.to.empty() && accepted_.from.empty() && !player.away && !player.busy);
            if (asked) {
                if (ui::button("Cancel", Kind::Secondary, 130.0f)) {
                    ask_ = {};
                    room_at_ = 0;
                }
            } else if (ui::button("Invite", Kind::Secondary, 130.0f, free && !other && named && online && online->invite_argument && !room_.id.empty() && can_play(which))) {
                // (they have invited this player to the same game already, the invitation not answered: theirs joined,
                // not a second match hosted, which would leave both waiting for each other. Invitations made at the
                // same moment, before either has seen the other's, the service puts together: online/)
                const launcher::Invitation* theirs = nullptr;
                for (const launcher::Invitation& invitation : room_.invitations) {
                    if (invitation.from == player.id && invitation.game == room_game(which) &&
                        std::find(room_answered_.begin(), room_answered_.end(), invitation.code) == room_answered_.end()) {
                        theirs = &invitation;
                    }
                }
                if (theirs && theirs->ask) {
                    accept_challenge(which, *theirs);
                } else if (theirs) {
                    room_answered_.push_back(theirs->code);
                    play(which, join_arguments(*online, theirs->code));
                } else if (player.asks) {
                    challenge(which, player);
                } else {
                    play(which, invite_arguments(*online, player));
                }
            }
            ImGui::SameLine(0.0f, px(10));
            if (ui::button("Block", Kind::Secondary, 100.0f)) {
                block(player.id);
            }
        }, their_games);
        ImGui::PopID();
    }
    if (collection_) {
        card.end();  // (the player's own settings: you_card, at the bottom of the Online page)
        return;
    }
    inset_separator(width);
    row(width, "Let others invite me",
        (named ? TrFormat("While your {} page is open, you're in the waiting room under your name, and others can invite you to a match. "
                          "An invitation never interrupts a game: it waits here.",
                          {Tr(collection_ ? "Online" : "Game")})
               : TrFormat("With a name, you're in the waiting room while your {} page is open, and others can invite you to a match.",
                          {Tr(collection_ ? "Online" : "Game")}))
            .c_str(),
        42.0f, 24.0f, [&] {
            if (ui::toggle("##online_invitable", invitable)) {
                prefs_.set("online", "invitable", invitable ? "0" : "1");
                prefs_.save();
                room_at_ = 0;  // (said at once)
            }
        });
    country_row(width);
    const std::string blocked = prefs_.get("online", "blocked");
    if (!blocked.empty()) {
        inset_separator(width);
        const size_t count = static_cast<size_t>(std::count(blocked.begin(), blocked.end(), ',')) + 1;
        const std::string title = count == 1 ? Tr("1 player blocked") : TrFormat("{} players blocked", {std::to_string(count)});
        row(width, title.c_str(), "You see nothing of a player you've blocked, nor they of you.", 130.0f, 36.0f, [&] {
            if (ui::button("Unblock all", Kind::Secondary, 130.0f)) {
                prefs_.set("online", "blocked", "");
                prefs_.save();
                room_at_ = 0;
            }
        });
    }
    card.end();
}

// The lobby's open matches for the game, fetched every few seconds while they are shown (online_every)
void App::lan_card(float width, size_t only) {
    const ui::Palette& p = ui::palette();
    std::vector<launcher::LanMatch> found;
    for (const launcher::LanMatch& match : lan_.matches()) {
        if (only == SIZE_MAX || slots_[only]->id == match.game || (!collection_ && about_.online.game && match.game == about_.online.game)) {
            found.push_back(match);
        }
    }
    if (found.empty() && !lobby_failed_) {
        return;
    }
    ui::gap(24);
    layout::label("ON THIS NETWORK"); // (heard as the hosts say it, every second: no refresh of its own)
    ui::text("Matches hosted on a computer on your network, joined straight to it: no internet needed.", Font::Regular, ui::size::kDetail,
             p.secondary, width);
    ui::gap(10);
    const auto slot_of = [&](const launcher::LanMatch& match) {
        if (only != SIZE_MAX) {
            return only;
        }
        for (size_t which = 0; which < slots_.size(); which++) {
            if (slots_[which]->id == match.game) {
                return which;
            }
        }
        return slots_.size();
    };
    bool any = false;
    for (const launcher::LanMatch& match : found) {
        const size_t which = slot_of(match);
        any = any || (which < slots_.size() && can_play(which) && version_matches(match.version));
    }
    Card card(width, any);
    if (found.empty()) {
        empty_row(width, "None right now. A match hosted on this network shows here, a few seconds after.", true);
    }
    for (size_t n = 0; n < found.size(); n++) {
        const launcher::LanMatch& match = found[n];
        if (n > 0) {
            inset_separator(width);
        }
        const size_t which = slot_of(match);
        const bool have = which < slots_.size();
        bool file = false;
        if (have) {
            std::lock_guard<std::mutex> lock(mutex_);
            file = !slots_[which]->checking && slots_[which]->file.usable();
        }
        const bool other = !version_matches(match.version);
        const std::string game = have ? slots_[which]->name : match.title.empty() ? match.game : match.title;
        std::string detail = (collection_ || !have ? game + ": " : std::string()) + match.address;
        if (!match.version.empty()) {
            detail += TrFormat(". Version {}", {match.version});
        }
        if (!have) {
            detail += TrFormat(". Not in your version of {}.", {LAUNCHER_GAME_NAME});
        } else if (other) {
            detail += TrFormat(" (you have {}): both need the same version to play.", {own_version()});
        } else if (!file) {
            detail += TrFormat(". Add your {} {} to join.", {slots_[which]->name, Tr(collection_ ? collection_->file_name : "game file")});
        }
        const std::string name = match.name.empty() ? std::string(Tr("A match")) : match.name;
        ImGui::PushID(static_cast<int>(n) + 4096);
        row(
            width, name.c_str(), detail.c_str(), 130.0f, 36.0f,
            [&] {
                if (have && !file && !other) {
                    if (ui::button("Add…", Kind::Secondary, 130.0f, !slots_[which]->checking)) {
                        if (ui::gamepad_in_use()) {
                            open_browser(which, false);
                        } else {
                            choose_game_file(which);
                        }
                    }
                } else if (ui::button("Join", Kind::Primary, 130.0f, have && !other && can_play(which) && !online_elsewhere(which))) {
                    play(which, join_arguments(slots_[which]->about->online, match.address));
                }
            },
            !have || other || !file);
        ImGui::PopID();
    }
    card.end();
}

void App::lobby_card(size_t which, float width, bool ready) {
    const ui::Palette& p = ui::palette();
    Slot& one = *slots_[which];
    const launcher::Online& online = one.about->online;
    follow_lobby(online.lobby);
    ui::gap(24);
    live_label("ONLINE MATCHES", width, lobby_fetch_.valid());
    ui::text("Join a waiting match to play, or Watch a running match whose host allows spectators.", Font::Regular, ui::size::kDetail, p.secondary, width);
    ui::gap(10);
    Card card(width);
    if (lobby_.empty()) {
        const char* empty = lobby_failed_       ? "Couldn't reach the online service."
                            : lobby_at_ == 0    ? "Looking…"
                                                : "None right now. They show here as players host them in the lobby, a few seconds after.";
        empty_row(width, empty, !lobby_failed_ && lobby_at_ == 0);
    }
    for (size_t n = 0; n < lobby_.size(); n++) {
        const launcher::OpenMatch& match = lobby_[n];
        if (n > 0) {
            inset_separator(width);
        }
        const int minutes = match.waiting / 60;
        std::string waited = minutes < 1 ? Tr("Waiting for a player") : TrFormat("Waiting {} min", {std::to_string(minutes)});
        if (match.watching) waited = Tr("Match in progress");
        waited += ping_text(match);
        const bool other = !version_matches(match.version);
        if (!match.version.empty()) {
            waited += TrFormat(". Version {}", {match.version}) +
                      (other ? TrFormat(" (you have {}): both need the same version.", {own_version()}) : "");
        }
        ImGui::PushID(static_cast<int>(n));
        row(
            width, match.name.c_str(), waited.c_str(), 130.0f, 36.0f,
            [&] {
                if (ui::button(match.watching ? "Watch" : "Join", Kind::Secondary, 130.0f, ready && !other && (!match.watching || online.watch_argument))) {
                    play(which, join_arguments(online, match.code, match.watching));
                }
            },
            other);
        ImGui::PopID();
    }
    card.end();
    lan_card(width, which);
}

void App::game_page(float width) {
    layout::heading(LAUNCHER_GAME_NAME, about_.fileIntro().c_str(), width);
    bool ready = play_button(0, width);
    ui::gap(28);
    if (!about_.online_page) {  // (with an Online page of its own, the link is at the top of that)
        community_card(width, about_.community_url, about_.community_title, about_.community_detail, about_.community_button);
    }
    notice_card(width);
#ifdef LAUNCHER_UPDATE_REPO
    update_card(width, true, true);  // (at the top, new version or not, as a collection's Games page has it)
    ui::gap(28);
#endif
    file_card(0, width);
    display_cards(0, width);
    board_card(0, width);
    play_cards(0, width, ready);
    language_card(width);
    startup_card(width);
    files_card(width);
}

// Text and UI scaling (launcher.ini [launcher] ui_scale): multiplies the display's own content scale so the
// launcher is readable on a big TV or a high-resolution screen. Updates immediately as you choose an option.
void App::ui_scale_card(float width) {
    const ui::Palette& p = ui::palette();
    ui::text("INTERFACE", Font::Semibold, ui::size::kDetail, p.secondary);
    ui::gap(10);
    Card card(width);
    std::vector<std::string> labels;
    int index = 1;  // 100%
    const std::string chosen = prefs_.get("launcher", "ui_scale");
    for (size_t i = 0; i < std::size(kUiScales); i++) {
        labels.push_back(kUiScales[i].label);
        if (chosen == kUiScales[i].key || (kUiScales[i].key[0] == '\0' && chosen == "100")) {
            index = static_cast<int>(i);
        }
    }
    row(width, "Text and UI scale", "Scales the launcher's text and controls. Updates immediately so you can preview it.", 220.0f,
        36.0f, [&] {
            if (ui::dropdown("##ui-scale", labels, index, 220.0f)) {
                prefs_.set("launcher", "ui_scale", kUiScales[static_cast<size_t>(index)].key);
                prefs_.save();
                ui_scale_ = kUiScales[static_cast<size_t>(index)].value;
                ui::request_frames(3);
            }
        });
    card.end();
}

// The language of the launcher and the games' menus (i18n.h): the system's, or one chosen
void App::language_card(float width) {
    const ui::Palette& p = ui::palette();
    ui::gap(36);
    ui::text("LANGUAGE", Font::Semibold, ui::size::kDetail, p.secondary);
    ui::gap(10);
    Card card(width);
    std::vector<std::string> names = {"The system's"};
    std::vector<std::string> codes = {""};
    for (const recomp::i18n::Language& language : recomp::i18n::kLanguages) {
        names.push_back(language.name);
        codes.push_back(language.code);
    }
    const std::string chosen = prefs_.get("launcher", "language");
    int index = 0;
    for (size_t i = 0; i < codes.size(); i++) {
        index = codes[i] == chosen ? static_cast<int>(i) : index;
    }
    row(width, "Language", "The launcher's words and the in-game menu's, in every game. The games' own words stay as they are.", 220.0f,
        36.0f, [&] {
            if (ui::dropdown("##language", names, index, 220.0f)) {
                prefs_.set("launcher", "language", codes[static_cast<size_t>(index)]);
                prefs_.save();
                use_language(prefs_);
            }
        });
    card.end();
}

// Start up (startup.h): for a computer that does nothing but play, from a pad alone. The launcher opened when the player
// signs in, full screen, straight into a game (full screen; quitting it comes back here); the computer restarted or
// shut down from the games' menu (its System tab) and from here, each asking for a second press.
void App::startup_card(float width) {
    const ui::Palette& p = ui::palette();
    ui::gap(36);
    ui::text("START UP", Font::Semibold, ui::size::kDetail, p.secondary);
    ui::gap(10);
    Card card(width);
    if (launcher::can_start_with_computer()) {
        bool on = launcher::starts_with_computer();
        row(width, "Open with the computer", "Opens the launcher when you sign in to the computer.", 42.0f, 24.0f, [&] {
            if (ui::toggle("##startup_with_computer", on) && interactive_) {
                startup_error_.clear();
                launcher::set_starts_with_computer(!on, startup_error_);
            }
        });
        inset_separator(width);
    }
    {
        bool on = prefs_.get("launcher", "fullscreen") == "1";
        row(width, "Launcher full screen", "Opens the launcher filling the screen.", 42.0f, 24.0f, [&] {
            if (ui::toggle("##startup_fullscreen", on)) {
                prefs_.set("launcher", "fullscreen", on ? "0" : "1");
                prefs_.save();
                if (interactive_) {
                    SDL_SetWindowFullscreen(window_, !on);
                }
            }
        });
    }
    if (collection_) {
        inset_separator(width);
        bool on = prefs_.get("launcher", "big_picture") == "1";
        row(width, "Open in Big Picture", "Opens on the games alone, full screen, for a TV or a cabinet: a stick and buttons are all it needs. Esc goes to these pages.", 42.0f, 24.0f, [&] {
            if (ui::toggle("##startup_big_picture", on)) {
                prefs_.set("launcher", "big_picture", on ? "0" : "1");
                prefs_.save();
            }
        });
    }
    inset_separator(width);
    {
        // (a port's one game is "1"; a collection's, its id)
        std::vector<std::string> names = {Tr("None")};
        std::vector<std::string> ids = {""};
        if (collection_) {
            // (another every time: any game whose ROM set is found, or any of the favourites (the star in a game's pane))
            names.push_back(Tr("Random game"));
            ids.push_back(kRandomGame);
            names.push_back(Tr("Random favorite"));
            ids.push_back(kRandomFavorite);
        }
        for (const auto& one : slots_) {
            if (!collection_ || one->has_program()) {
                names.push_back(collection_ ? one->name : std::string(Tr("Play")));
                ids.push_back(collection_ ? one->id : std::string("1"));
            }
        }
        const std::string chosen = prefs_.get("launcher", "start_game");
        int index = 0;
        for (size_t i = 0; i < ids.size(); i++) {
            index = ids[i] == chosen ? static_cast<int>(i) : index;
        }
        row(width, collection_ ? "Start a game" : "Start the game",
            collection_ ? "Starts it full screen as soon as the launcher opens. Quitting it comes back to the launcher. Random favorite: one of "
                          "the games starred in the Library (any game while none is)."
                        : "Starts it full screen as soon as the launcher opens. Quitting it comes back to the launcher.",
            220.0f, 36.0f, [&] {
                if (ui::dropdown("##startup_game", names, index, 220.0f)) {
                    prefs_.set("launcher", "start_game", ids[static_cast<size_t>(index)]);
                    prefs_.save();
                }
            });
    }
    inset_separator(width);
    const bool power_menu = prefs_.get("launcher", "power_menu") == "1";
    row(width, "Restart and shut down", "Restart and Shut down the computer in the game's menu (its System tab) and here, each asking for a second press.",
        42.0f, 24.0f, [&] {
            if (ui::toggle("##startup_power", power_menu)) {
                prefs_.set("launcher", "power_menu", power_menu ? "0" : "1");
                prefs_.save();
                power_armed_ = 0;
            }
        });
    if (power_menu) {
        inset_separator(width);
        row(width, "The computer", power_armed_ ? "Press again to go on, or anything else to stay." : "Quits the launcher too.", 352.0f, 36.0f,
            [&] {
                // (the ids after ###: the same button, its words changed, so that the ring stays on it)
                const int was = power_armed_;
                bool near = false;  // (the one pressed once still has the ring or the mouse: else it is put down)
                if (ui::button(was == 1 ? "Press again: restart###power_restart" : "Restart###power_restart", Kind::Danger, 170.0f)) {
                    power_armed_ = was == 1 ? 0 : 1;
                    if (was == 1 && interactive_) {
                        startup_error_.clear();
                        launcher::power(launcher::Power::Restart, startup_error_);
                    }
                }
                near = near || (was == 1 && (ImGui::IsItemFocused() || ImGui::IsItemHovered()));
                ImGui::SameLine(0, px(12));
                if (ui::button(was == 2 ? "Press again: shut down###power_shutdown" : "Shut down###power_shutdown", Kind::Danger, 170.0f)) {
                    power_armed_ = was == 2 ? 0 : 2;
                    if (was == 2 && interactive_) {
                        startup_error_.clear();
                        launcher::power(launcher::Power::Shutdown, startup_error_);
                    }
                }
                near = near || (was == 2 && (ImGui::IsItemFocused() || ImGui::IsItemHovered()));
                if ((was == 1 || was == 2) && power_armed_ == was && !near) {  // (3: the top bar's, its own)
                    power_armed_ = 0;
                }
            });
    }
    card.end();
    if (!startup_error_.empty()) {
        ui::gap(10);
        ui::text(startup_error_.c_str(), Font::Regular, ui::size::kDetail, p.danger, width);
    }
}

// The Start up card's game, once, when the launcher opens: started as soon as its file is checked and usable (given up
// after a while without one, so that the launcher is left as it is)
void App::start_game_step() {
    if (!start_game_pending_ || !interactive_) {
        return;
    }
    static const Uint64 opened = SDL_GetTicks();
    std::string id = prefs_.get("launcher", "start_game");
    if (collection_ && (id == kRandomGame || id == kRandomFavorite)) {
        // (a random one: chosen once every game's set is checked, from those that can be played; the favourites', if
        // any of them can)
        if (SDL_GetTicks() - opened > 15000) {
            start_game_pending_ = false;
            return;
        }
        std::vector<size_t> any, favorites;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (size_t i = 0; i < slots_.size(); i++) {
                if (slots_[i]->checking) {
                    return;
                }
            }
            for (size_t i = 0; i < slots_.size(); i++) {
                const Slot& one = *slots_[i];
                if (one.has_program() && mod_base(i) == std::string::npos && !one.file_path.empty() && one.file.usable()) {
                    any.push_back(i);
                    if (favorite(i)) {
                        favorites.push_back(i);
                    }
                }
            }
        }
        const std::vector<size_t>& from = id == kRandomFavorite && !favorites.empty() ? favorites : any;
        if (from.empty()) {
            start_game_pending_ = false;
            return;
        }
        std::random_device seed;
        const size_t pick = from[std::uniform_int_distribution<size_t>(0, from.size() - 1)(seed)];
        // (a game folded with its versions plays the version chosen on its tile)
        id = slots_[fold_versions() ? tile_choice(pick) : pick]->id;
    }
    size_t which = slots_.size();
    for (size_t i = 0; i < slots_.size(); i++) {
        if (collection_ ? slots_[i]->id == id : id == "1") {
            which = i;
        }
    }
    if (which == slots_.size() || SDL_GetTicks() - opened > 15000) {
        start_game_pending_ = false;
        return;
    }
    Slot& one = *slots_[which];
    bool usable;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        usable = !one.checking && one.file.usable();
    }
    if (!usable || !one.has_program() || any_running()) {
        return;
    }
    start_game_pending_ = false;
    play(which, {}, true);
}

// A game's menu asked for the computer to restart or shut down (startup.h): the game has quit, so now the computer
void App::power_after_game() {
    const launcher::Power asked = launcher::take_power_request(folder_);
    if (asked != launcher::Power::None && interactive_) {
        startup_error_.clear();
        launcher::power(asked, startup_error_);
    }
}

// The port's notice (Description::notice), highlighted as an invitation is, its button opening the port's page
void App::notice_card(float width) {
    if (!about_.notice) {
        return;
    }
    const launcher::Notice notice = about_.notice(slot().folder);
    if (notice.title.empty()) {
        return;
    }
    int place = -1;
    const std::vector<int> layout = single_layout();
    for (size_t i = 0; i < layout.size(); i++) {
        if (layout[i] >= 0 && about_.pages[static_cast<size_t>(layout[i])].name == notice.page) {
            place = static_cast<int>(i);
        }
    }
    ui::text(notice.heading.c_str(), Font::Semibold, ui::size::kDetail, ui::palette().accent);
    ui::gap(10);
    Card card(width, true);
    const bool button = !notice.button.empty() && place >= 0;
    row(width, notice.title.c_str(), notice.detail.c_str(), button ? 150.0f : 0.0f, 36.0f, [&] {
        if (button && ui::button((notice.button + "##notice").c_str(), Kind::Primary, 150.0f)) {
            page_ = place;
        }
    });
    card.end();
    ui::gap(28);
}

// A launcher of one game's Online page (Description::online_page): what the Game page's Online card has, on a page
void App::single_online_page(float width) {
    layout::heading("Online", about_.online.detail, width);
    community_card(width, about_.community_url, about_.community_title, about_.community_detail, about_.community_button);
    bool ready;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ready = !slots_[0]->checking && slots_[0]->file.usable();
    }
    ready = ready && slots_[0]->has_program() && !slots_[0]->game.running();
    online_card(0, width, ready);
}

// A collection's first page: every game, its file (or where to find them all), and Play
// Where the games' files are looked for: a folder the player chooses (Android: the sets themselves)
void App::find_card(float width) {
    const ui::Palette& p = ui::palette();
    ui::text("FIND YOUR GAMES", Font::Semibold, ui::size::kDetail, p.secondary);
    ui::gap(10);
    Card find(width);
    std::string detail = finding_ ? std::string("Looking…") : find_message_.empty() ? std::string(collection_->find_detail) : find_message_;
    row(width, collection_->find_title, detail.c_str(), 150.0f, 36.0f, [&] {
#ifdef __ANDROID__
        // (Android: the sets themselves are chosen, and copied into the launcher's folder: choose_folder)
        const char* label = "Add ROM sets…";
        const bool browse = false;
#else
        const char* label = "Choose folder…";
        const bool browse = ui::gamepad_in_use();
#endif
        if (ui::button(label, Kind::Secondary, 150.0f, !finding_)) {
            if (browse) {
                open_browser(kAnyGame, true);
            } else {
                choose_folder();
            }
        }
    });
    find.end();
}

void App::library_page(float width) {
    if (tabbed()) {
        library_grid(width);  // (the update card is in its Update drawer)
        return;
    }
    const ui::Palette& p = ui::palette();
    layout::heading("Games", collection_->intro, width);
#ifdef LAUNCHER_UPDATE_REPO
    update_card(width, true, true);  // (above the games, new version or not)
#endif
    find_card(width);
    ui::gap(24);
    community_card(width, collection_->community_url, collection_->community_title, collection_->community_detail,
                   collection_->community_button);
    ui::text("GAMES", Font::Semibold, ui::size::kDetail, p.secondary);
    ui::gap(10);
    Card games(width);
    bool first = true;
    // The games' order: the player's own (dragged in the sidebar), by name, or by when they came out
    {
        static const std::vector<std::string> kSorts = {"Your order", "Name", "Release date", "Date added"};
        const std::string by = sort_by();
        int chosen = by == "name" ? 1 : by == "released" ? 2 : by == "added" ? 3 : 0;
        row(width, "Sort", "The order of the games here and in the sidebar. Dragging a game in the sidebar makes the order shown your own.", 190.0f, 36.0f, [&] {
            if (ui::dropdown("##sort", kSorts, chosen, 190.0f)) {
                keep_page([&] {
                    prefs_.set("games", "sort", chosen == 1 ? "name" : chosen == 2 ? "released" : chosen == 3 ? "added" : "");
                    prefs_.save();
                    load_order();
                });
            }
        });
        first = false;
    }
    // Which hardware's games are listed, where the games name more than one
    if (const std::vector<std::string> list = hardwares(); !list.empty()) {
        std::vector<std::string> names = {Tr("All")};
        names.insert(names.end(), list.begin(), list.end());
        const std::string now = hardware_chosen();
        int chosen = 0;
        for (size_t i = 0; i < list.size(); i++) {
            chosen = list[i] == now ? static_cast<int>(i) + 1 : chosen;
        }
        inset_separator(width);
        row(width, "Hardware", "List every game, or only those of one arcade board (here and in the sidebar).", 190.0f, 36.0f, [&] {
            if (ui::dropdown("##hardware", names, chosen, 190.0f)) {
                keep_page([&] {
                    prefs_.set("games", "hardware", chosen > 0 ? list[static_cast<size_t>(chosen) - 1] : "");
                    forget_filters();
                    prefs_.save();
                    group_order();
                });
            }
        });
    }
    // Tate or Yoko games only, where the games have both
    if (const std::vector<std::string> list = orientations(); !list.empty()) {
        std::vector<std::string> names = {Tr("All")};
        for (const std::string& way : list) {
            names.push_back(Tr(way.c_str()));
        }
        const std::string now = orientation_chosen();
        int chosen = 0;
        for (size_t i = 0; i < list.size(); i++) {
            chosen = list[i] == now ? static_cast<int>(i) + 1 : chosen;
        }
        inset_separator(width);
        row(width, "Screen", "List every game, or only the Tate ones (the screen stood on its side) or the Yoko ones (here and in the sidebar).", 190.0f, 36.0f, [&] {
            if (ui::dropdown("##orientation", names, chosen, 190.0f)) {
                keep_page([&] {
                    prefs_.set("games", "orientation", chosen > 0 ? list[static_cast<size_t>(chosen) - 1] : "");
                    forget_filters();
                    prefs_.save();
                    group_order();
                });
            }
        });
    }
    // Only the games the player has, for one who plays one or two of them (once one is set up)
    if (!titled().empty()) {
        if (!first) {
            inset_separator(width);
        }
        const bool only = installed_only();
        size_t hidden = 0;
        for (size_t which = 0; which < slots_.size(); which++) {
            hidden += slots_[which]->has_program() && on_hardware(which) && !shown(which);
        }
        std::string detail = !only ? std::string("Leave out the games you have not set up, here and on the Features and Controllers pages.")
                             : hidden == 0 ? std::string("Every game is set up.")
                             : hidden == 1 ? Tr("1 game you have not set up is left out. Choose folder… above still finds them.")
                                           : TrFormat("{} games you have not set up are left out. Choose folder… above still finds them.",
                                                      {std::to_string(hidden)});
        row(width, "Only the games you have", detail.c_str(), 42.0f, 24.0f, [&] {
            if (ui::toggle("##installed-only", only)) {
                prefs_.set("games", "installed_only", only ? "0" : "1");
                forget_filters();
                prefs_.save();
            }
        });
        first = false;
    }
    // (a series' games under its name, where two or more of them are on the page)
    std::map<std::string, int> in_series;
    for (size_t which : order_) {
        in_series[slots_[which]->series] += shown(which) ? 1 : 0;
    }
    std::string series;
    for (size_t which : order_) {
        Slot& one = *slots_[which];
        if (!shown(which)) {
            continue;  // (not in this build, or not set up and left out)
        }
        if (!first) {
            inset_separator(width);
        }
        first = false;
        if (one.series != series && !one.series.empty() && in_series[one.series] > 1) {
            ImVec2 at = ImGui::GetCursorScreenPos();
            ImGui::SetCursorScreenPos(at + ImVec2(px(18), px(14)));
            std::string heading = one.series;
            std::transform(heading.begin(), heading.end(), heading.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
            ui::text(heading.c_str(), Font::Semibold, ui::size::kSmall, p.secondary);
            ImGui::SetCursorScreenPos(ImVec2(at.x, ImGui::GetCursorScreenPos().y - px(8)));
        }
        series = one.series;
        FileCheck file;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            file = one.file;
        }
        bool usable = !one.checking && !one.file_path.empty() && file.usable();
        std::string status = one.checking ? std::string("Checking…") : one.file_path.empty() ? one.about->fileEmpty() : file_message(one, file);
        if (!one.program_note.empty()) {
            status += "  ·  " + one.program_note; // (what the program says of itself: its row shows it)
        }
        ImGui::PushID(static_cast<int>(which));
        ImVec2 row_top = ImGui::GetCursorScreenPos();
        // (Play first, so that the ring coming into the row from the left is on it)
        const bool clearable = !one.file_path.empty() && !one.checking && !one.game.running();
        row(width, one.name.c_str(), status.c_str(), clearable ? 330.0f : 230.0f, 36.0f, [&] {
            if (ui::button(one.game.running() ? "Playing…" : "Play", Kind::Primary, 110.0f, usable && !one.game.running())) {
                play(which);
            }
            ImGui::SameLine(0.0f, px(10));
            if (clearable) {
                if (ui::button("Clear", Kind::Secondary, 90.0f)) {
                    clear_game_file(which);
                }
                ImGui::SameLine(0.0f, px(10));
            }
            if (ui::button("Choose…", Kind::Secondary, 110.0f, !one.checking)) {
                if (ui::gamepad_in_use()) {
                    open_browser(which, false);
                } else {
                    choose_game_file(which);
                }
            }
        });
        if (!one.file_path.empty() && !one.checking) {
            ImVec2 center(row_top.x - px(14), row_top.y + px(24));
            if (file.result == FileCheck::Result::Good) {
                ui::check_mark(center, px(12), p.success);
            } else if (file.usable()) {
                ui::check_mark(center, px(12), p.accent);
            } else {
                ui::cross_mark(center, px(12), p.danger);
            }
        }
        ImGui::PopID();
    }
    games.end();
    // (what went wrong with each game's last start)
    for (const auto& one : slots_) {
        if (one->play_error.empty() && !one->game.running() && one->game.exit_code() != 0) {
            stopped_note(*one, width);
            continue;
        }
        std::string text = !one->play_error.empty() ? one->name + ": " + one->play_error : std::string();
        if (!text.empty()) {
            ui::gap(10);
            ui::text(text.c_str(), Font::Regular, ui::size::kDetail, p.danger, width);
        }
    }
    tools_card(width);
    global_display_card(width);
    language_card(width);
    startup_card(width);
    files_card(width);
}

// A Tool's job for every game (Tool::each_game): the games whose file is set up and whose program is there, queued
void App::tool_start(const launcher::Tool& tool) {
    tool_run_ = ToolRun{};
    tool_run_.tool = &tool;
    for (size_t i : order_) {
        Slot& one = *slots_[i];
        if (!one.has_program() || !one.about->check(read_file(prefs_.get(one.file_section, one.about->file_key))).usable()) {
            continue;
        }
        tool_run_.waiting.push_back(&one);
    }
    std::reverse(tool_run_.waiting.begin(), tool_run_.waiting.end());  // (taken from the back: the sidebar's order)
    tool_run_.total = static_cast<int>(tool_run_.waiting.size());
}

// Each frame while it runs: the games that ended counted, and more started, `at_once` at a time
void App::tool_step() {
    ToolRun& run = tool_run_;
    if (!run.tool) {
        return;
    }
    for (auto it = run.running.begin(); it != run.running.end();) {
        if (it->second->running()) {
            ++it;
            continue;
        }
        const int code = it->second->exit_code();
        (code == 0 ? run.done : code == run.tool->none_code ? run.none : run.failed)++;
        it = run.running.erase(it);
    }
    while (!run.waiting.empty() && static_cast<int>(run.running.size()) < std::max(1, run.tool->at_once)) {
        Slot& one = *run.waiting.back();
        run.waiting.pop_back();
        Target target;
        target.about = one.about;
        target.file_section = one.file_section;
        target.video_section = one.video_section;
        target.folder = one.folder;
        std::error_code error;
        if (one.about->saves_folder) {
            std::filesystem::create_directories(one.folder / "saves", error);
        }
        std::filesystem::create_directories(one.folder / "logs", error);
        std::vector<std::string> arguments = arguments_for(prefs_, target);
        arguments.insert(arguments.end(), run.tool->each_game.begin(), run.tool->each_game.end());
        auto game = std::make_unique<GameProcess>();
        std::string message;
        if (game->start(one.program(), arguments, one.folder, message, one.folder / "logs" / "tool.log")) {
            run.running.emplace_back(&one, std::move(game));
        } else {
            run.failed++;
        }
    }
    if (run.waiting.empty() && run.running.empty()) {
        run.finished = TrFormat("Done: {} of {} games", {std::to_string(run.done), std::to_string(run.total - run.none)});
        if (run.failed) {
            run.finished += " " + TrFormat("({} could not be done: each one's logs/tool.log says why)", {std::to_string(run.failed)});
        }
        run.finished_tool = run.tool;
        run.tool = nullptr;
    }
}

// A collection's Tools (Collection::tools): each a file shipped beside the games, opened by the system, or a job done
// for every game (each_game)
void App::tools_card(float width) {
#ifndef __ANDROID__
    std::vector<std::pair<const launcher::Tool*, std::filesystem::path>> found;
    for (const launcher::Tool& tool : collection_->tools) {
        if (!tool.each_game.empty()) {
            found.push_back({&tool, {}});
            continue;
        }
        std::error_code error;
        const std::filesystem::path places[] = {program_folder_ / tool.file, program_folder_ / ".." / "Resources" / tool.file};
        for (const std::filesystem::path& place : places) {
            if (std::filesystem::is_regular_file(place, error)) {
                found.push_back({&tool, std::filesystem::weakly_canonical(place, error)});
                break;
            }
        }
    }
    if (found.empty() && !collection_->clip_argument) {
        return;
    }
    ui::gap(24);
    ui::text("TOOLS", Font::Semibold, ui::size::kDetail, ui::palette().secondary);
    ui::gap(10);
    Card card(width);
    bool first = true;
    if (collection_->clip_argument) {
        clips_row(width);
        first = false;
    }
    for (const auto& [tool, path] : found) {
        if (!first) {
            inset_separator(width);
        }
        first = false;
        ImGui::PushID(tool->title);
        if (!tool->each_game.empty()) {
            const bool mine = tool_run_.tool == tool;
            const int ended = tool_run_.done + tool_run_.failed + tool_run_.none;
            std::string detail = tool->detail;
            if (mine) {
                detail = TrFormat("{} of {} games", {std::to_string(ended), std::to_string(tool_run_.total)});
                for (const auto& [one, game] : tool_run_.running) {
                    detail += " · " + one->name;
                }
            } else if (tool_run_.finished_tool == tool && !tool_run_.finished.empty()) {
                detail = std::string(Tr(tool->detail)) + "\n" + tool_run_.finished;
            }
            layout::row_more(
                width, tool->title, detail.c_str(), 150.0f, 36.0f,
                [&] {
                    if (mine) {
                        if (ui::button(tool_run_.waiting.empty() ? "Finishing..." : "Stop", Kind::Secondary, 150.0f)) {
                            tool_run_.waiting.clear();  // (no more started; those running finish)
                        }
                    } else if (ui::button(tool->button, Kind::Secondary, 150.0f) && !tool_run_.tool) {
                        tool_start(*tool);
                    }
                },
                [&](float text_width) {
                    if (mine) {  // (the bar under the count)
                        ui::gap(8);
                        ui::progress_bar(ImHashStr("tool-progress"), tool_run_.total ? static_cast<float>(ended) / tool_run_.total : 0.0f,
                                         text_width / ui::scale(), 6.0f);
                    }
                });
        } else {
            row(width, tool->title, tool->detail, 150.0f, 36.0f, [&] {
                if (ui::button(tool->button, Kind::Secondary, 150.0f)) {
                    SDL_OpenURL(file_url(path).c_str());
                }
            });
        }
        ImGui::PopID();
    }
    card.end();
#else
    (void)width;
#endif
}

// ---- Videos for Big Picture (clips.h) ------------------------------------------------------------

// Every game shown (each version, and each mod) given a few seconds of its show, a game at a time, each its own
// program's run with no window; one it already has is made again
void App::start_clips() {
    if (clips_.running || !collection_->clip_argument) {
        return;
    }
    if (clips_.thread.joinable()) {
        clips_.thread.join();
    }
    struct Job {
        std::string name;
        std::filesystem::path program, folder;
        std::vector<std::string> arguments;
    };
    std::vector<Job> jobs;
    for (size_t which : titled()) {
        const Slot& one = *slots_[which];
        if (!one.has_program()) {
            continue;
        }
        std::vector<std::string> arguments = preview_arguments(which);
        arguments.back() = collection_->clip_argument;
        jobs.push_back({one.name, one.program(), one.folder, arguments});
    }
    clips_.total = static_cast<int>(jobs.size());
    clips_.done = clips_.failed = clips_.progress = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        clips_.note.clear();
        clips_.on.clear();
    }
    if (jobs.empty()) {
        return;
    }
    clips_.stop = false;
    clips_.running = true;
    clips_.thread = std::thread([this, jobs] {
        std::string last_why;
        for (const Job& job : jobs) {
            if (stopping_ || clips_.stop) {
                break;
            }
            {
                std::lock_guard<std::mutex> lock(mutex_);
                clips_.on = job.name;
            }
            std::error_code error;
            std::filesystem::create_directories(job.folder, error);
            std::string why;
            if (launcher::clips::make(job.program, job.arguments, job.folder, job.folder / launcher::clips::kFile, clips_.stop,
                                      clips_.progress, why)) {
                clips_.done++;
            } else if (!clips_.stop) {
                clips_.failed++;
                last_why = job.name + ": " + why;
            }
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            clips_.on.clear();
            if (clips_.stop) {
                clips_.note = TrFormat("Stopped: {} made", {std::to_string(clips_.done.load())});
            } else if (clips_.failed) {
                clips_.note = TrFormat("{} made, {} not ({})", {std::to_string(clips_.done.load()), std::to_string(clips_.failed.load()), last_why});
            } else {
                clips_.note = TrFormat("{} made", {std::to_string(clips_.done.load())});
            }
        }
        clips_.running = false;
        wake();
    });
}

void App::clips_row(float width) {
    const bool running = clips_.running;
    std::string detail = Tr("A few seconds of each game's attract show, for Big Picture to play the moment a game is chosen (without them, it starts the game's show live). Each game is run unseen for half a minute of its own show, faster than that where the computer can; each video takes about 15 MB in its game's folder.");
    float done = 0.0f;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (running) {
            const int at = clips_.done + clips_.failed;
            detail = TrFormat("{} of {} games", {std::to_string(at), std::to_string(clips_.total.load())});
            if (!clips_.on.empty()) {
                detail += " · " + clips_.on;
            }
            done = clips_.total ? (at + static_cast<float>(clips_.progress) / launcher::clips::kTo) / clips_.total : 0.0f;
        } else if (!clips_.note.empty()) {
            detail += "\n" + clips_.note;
        }
    }
    layout::row_more(
        width, "Videos for Big Picture", detail.c_str(), 150.0f, 36.0f,
        [&] {
            ImGui::PushID("clips");
            if (running) {
                if (ui::button(clips_.stop ? "Stopping..." : "Stop", Kind::Secondary, 150.0f)) {
                    clips_.stop = true;
                }
            } else if (ui::button("Make videos", Kind::Secondary, 150.0f)) {
                start_clips();
            }
            ImGui::PopID();
        },
        [&](float text_width) {
            if (running) {
                ui::gap(8);
                ui::progress_bar(ImHashStr("clips-progress"), done, text_width / ui::scale(), 6.0f);
                ui::request_frames(2);
            }
        });
}

// ---- Covers (covers.h) ---------------------------------------------------------------------------

// Downloads every game's cover from where the collection says (Collection::covers_url) that it has none of (`again`:
// every downloaded one again), a game at a time, on a thread of its own; the player's own covers are never fetched over
void App::start_covers(bool again) {
    if (covers_running_ || !collection_ || !collection_->covers_url) {
        return;
    }
    if (covers_thread_.joinable()) {
        covers_thread_.join();
    }
    const std::filesystem::path covers = launcher::covers_folder(folder_);
    std::vector<std::pair<std::filesystem::path, std::string>> games;  // (where it goes, its cover's address)
    for (const auto& one : slots_) {
        if (one->id.empty() || !one->mod_of.empty() || one->cover_name.empty() || launcher::own_cover(covers, one->id)) {
            continue;  // (a mod or a version shows its game's; the player's own is the one shown)
        }
        // (each of its covers to choose from, those not downloaded yet)
        const std::vector<std::string> names = launcher::cover_names(one->cover_name);
        for (size_t n = 0; n < names.size(); n++) {
            const std::filesystem::path to = launcher::downloaded_cover(covers, one->id, static_cast<int>(n));
            std::error_code error;
            if (again || !std::filesystem::is_regular_file(to, error)) {
                games.emplace_back(to, launcher::cover_url(collection_->covers_url, names[n]));
            }
        }
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        covers_note_.clear();
    }
    covers_done_ = covers_got_ = covers_missing_ = 0;
    covers_total_ = static_cast<int>(games.size());
    if (games.empty()) {
        return;
    }
    covers_stop_ = false;
    covers_running_ = true;
    covers_thread_ = std::thread([this, games] {
        std::string stopped;
        for (const auto& game : games) {
            if (stopping_ || covers_stop_) {
                break;
            }
            std::string error;
            const launcher::Downloaded got = launcher::download_cover(game.second, game.first, error, launcher::jpeg_to_png);
            if (got == launcher::Downloaded::Got) {
                covers_got_++;
            } else if (got == launcher::Downloaded::NotFound) {
                covers_missing_++;
            } else {
                stopped = error;  // (no answer: the rest would be the same)
                break;
            }
            covers_done_++;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            covers_note_ = stopped;
        }
        covers_running_ = false;
    });
}

// The download's thread, ended; the tiles' pictures looked for again while it downloads. The first time in a run that
// the Library shows covers, those missing are downloaded by themselves.
void App::covers_step() {
    // (Android too: its curl is the app's, Curl.java, which -o and -w as this asks for)
    if (interactive_ && !covers_asked_ && cover_pictures() && collection_->covers_url) {
        covers_asked_ = true;
        start_covers(false);
    }
    if (covers_done_ != covers_seen_) {
        covers_seen_ = covers_done_;
        for (auto& picture : pictures_) {
            picture.second.looked = 0;
        }
    }
    if (!covers_running_ && covers_thread_.joinable()) {
        covers_thread_.join();
        for (auto& picture : pictures_) {
            picture.second.looked = 0;
        }
    }
}

// The Tools tab's Covers card: the folder of the player's own covers, and the download of the others
void App::covers_card(float width) {
    if (!collection_) {
        return;
    }
    const ui::Palette& p = ui::palette();
    const std::filesystem::path covers = launcher::covers_folder(folder_);
    ui::gap(24);
    ui::text("COVERS", Font::Semibold, ui::size::kDetail, p.secondary);
    ui::gap(10);
    Card card(width);
#ifndef __ANDROID__
    row(width, "Your own covers",
        "A PNG named after a game (the folder's games.txt lists each one's name, as sf2.png) is its cover, in place of any other. "
        "Tall ones look best, 2:3, as 600 x 900. Shown with Filter & Sort > Pictures > Cover.",
        110.0f, 36.0f, [&] {
            if (ui::button("Show", Kind::Secondary, 110.0f) && interactive_) {
                std::error_code error;
                std::filesystem::create_directories(covers, error);
                std::ofstream list(covers / "games.txt");
                list << "Each game's cover file. Shown with Filter & Sort > Pictures > Cover.\n\n";
                for (size_t which : order_) {
                    const Slot& one = *slots_[which];
                    if (!one.id.empty() && one.mod_of.empty()) {
                        list << one.id << ".png  " << one.name << "\n";
                    }
                }
                SDL_OpenURL(file_url(covers).c_str());
            }
        });
#else
    // (no file manager: the covers folder, filled from a computer over USB)
    std::string shown = ui::fit_start(covers.u8string(), Font::Regular, ui::size::kDetail, width - px(18 * 2));
    row(width, "Your own covers", shown.c_str(), 0.0f, 0.0f, [] {});
#endif
    if (collection_->covers_url) {
        inset_separator(width);
        std::string detail = TrFormat("The games' covers are downloaded from {} when the Library first shows covers. They are "
                                      "not part of this launcher.",
                                      {Tr(collection_->covers_from)});
        std::string note;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            note = covers_note_;
        }
        if (covers_running_) {
            detail = TrFormat("{} of {} games", {std::to_string(covers_done_.load()), std::to_string(covers_total_.load())});
        } else if (covers_total_ > 0 || !note.empty()) {
            detail = TrFormat("Downloaded {} covers; {} games have none there.", {std::to_string(covers_got_.load()), std::to_string(covers_missing_.load())});
            if (!note.empty()) {
                detail += " " + TrFormat("Stopped: {}.", {Tr(note)});
            }
        }
        layout::row_more(
            width, "Download covers", detail.c_str(), 150.0f, 36.0f,
            [&] {
                if (covers_running_) {
                    if (ui::button(covers_stop_ ? "Stopping..." : "Stop", Kind::Secondary, 150.0f)) {
                        covers_stop_ = true;  // (after the game it is on)
                    }
                } else if (ui::button("Download", Kind::Secondary, 150.0f) && interactive_) {
                    start_covers(ImGui::GetIO().KeyShift);  // (with Shift: every downloaded one again)
                }
            },
            [&](float text_width) {
                if (covers_running_) {
                    ui::gap(8);
                    ui::progress_bar(ImHashStr("covers-progress"),
                                     covers_total_ ? static_cast<float>(covers_done_) / static_cast<float>(covers_total_) : 0.0f,
                                     text_width / ui::scale(), 6.0f);
                }
            });
    }
    card.end();
}

// ---- The Tools tab -------------------------------------------------------------------------------

// Every game's saved scenes and replays, looked for again every few seconds while the tab shows
void App::saved_look() {
    const Uint64 now = SDL_GetTicks();
    if (saved_looking_.valid() || (saved_looked_ && now - saved_looked_ < 5000)) {
        return;
    }
    saved_looked_ = now ? now : 1;
    // (a game keeps them in the saves folder the launcher gives it, --saves, or in its own folder: tile_picture)
    std::vector<std::pair<size_t, std::filesystem::path>> folders;
    std::set<std::filesystem::path> seen;
    for (size_t which = 0; which < slots_.size(); which++) {
        if (!slots_[which]->has_program() || !seen.insert(slots_[which]->folder).second) {
            continue;
        }
        folders.push_back({which, slots_[which]->folder / "saves"});
        folders.push_back({which, slots_[which]->folder});
    }
    const bool scenes = collection_->scene_viewer != nullptr;
    const auto replays = collection_->replay_argument ? collection_->replays : nullptr;
    saved_looking_ = std::async(std::launch::async, [folders = std::move(folders), scenes, replays] {
        SavedThings found;
        for (const auto& [which, folder] : folders) {
            if (scenes) {
                for (recomp::scenes::Saved& one : recomp::scenes::List(folder / "exports")) {
                    found.scenes.push_back({which, std::move(one)});
                }
            }
            if (replays) {
                for (launcher::SavedReplay& one : replays(folder)) {
                    found.replays.push_back({which, std::move(one)});
                }
            }
        }
        std::stable_sort(found.scenes.begin(), found.scenes.end(),
                         [](const SavedScene& a, const SavedScene& b) { return a.scene.when > b.scene.when; });
        std::stable_sort(found.replays.begin(), found.replays.end(),
                         [](const SavedReplay& a, const SavedReplay& b) { return a.replay.when > b.replay.when; });
        wake();
        return found;
    });
}

// Each frame: what the threads have done (a scene opened goes on to the browser whichever tab shows)
void App::saved_step() {
    const auto ready = [](const auto& future) {
        return future.valid() && future.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    };
    if (ready(saved_looking_)) {
        saved_ = saved_looking_.get();
        videos_made_.clear();
        saved_known_ = true;
    } else if (saved_looking_.valid() || scene_opening_.valid()) {
        ui::request_frames(2);
    }
    if (ready(scene_opening_)) {
        const Opened opened = scene_opening_.get();
        scene_opened_.clear();
        scene_error_ = opened.why;
        if (opened.why.empty()) {
            if (!interactive_) {  // (pictures for a test open nothing)
                std::fprintf(stderr, "scene viewer: %s\n", opened.page.u8string().c_str());
            } else if (!SDL_OpenURL(file_url(opened.page).c_str())) {
                scene_error_ = SDL_GetError();
            }
        }
    }
}

void App::open_scene(const recomp::scenes::Saved& scene) {
    if (scene_opening_.valid()) {
        return;
    }
    scene_error_.clear();
    scene_opened_ = scene.folder;
    scene_opening_ = std::async(std::launch::async, [viewer = recomp::scenes::Shipped(program_folder_, collection_->scene_viewer), folder = scene.folder] {
        Opened opened;
        opened.page = folder.parent_path().parent_path() / recomp::scenes::kPageFile;  // (beside scenes/ and stages/)
        recomp::scenes::WritePage(viewer, folder, opened.page, opened.why);
        wake();
        return opened;
    });
}

SDL_Texture* App::scene_picture(const std::filesystem::path& path) {
    const auto known = scene_pictures_.find(path);
    if (known != scene_pictures_.end()) {
        return known->second;
    }
    SDL_Texture* texture = nullptr;
    const auto name = path.u8string();
    if (SDL_Surface* surface = path.empty() ? nullptr : SDL_LoadPNG(reinterpret_cast<const char*>(name.c_str()))) {
        texture = SDL_CreateTextureFromSurface(SDL_GetRenderer(window_), surface);
        SDL_DestroySurface(surface);
    }
    scene_pictures_[path] = texture;
    return texture;
}

// How many rows of each list show before Show all
static constexpr size_t kSavedRows = 6;

// "2026-12-03 21:40", in the player's time
static std::string saved_when(std::time_t when) {
    char text[32] = "";
    if (const std::tm* local = std::localtime(&when)) {
        std::strftime(text, sizeof text, "%Y-%m-%d %H:%M", local);
    }
    return text;
}

void App::scenes_card(float width) {
    const ui::Palette& p = ui::palette();
    ui::text("SAVED SCENES", Font::Semibold, ui::size::kDetail, p.secondary);
    ui::gap(10);
    Card card(width);
    std::vector<const SavedScene*> list;
    for (const SavedScene& one : saved_.scenes) {
        if (saved_shown(one.slot)) {
            list.push_back(&one);
        }
    }
    if (list.empty()) {
        row(width, saved_known_ ? "No scenes saved yet" : "Looking…", saved_known_ ? collection_->scenes_hint : "", 0.0f, 0.0f, [] {});
    }
    const size_t shown = all_scenes_ ? list.size() : std::min(list.size(), kSavedRows);
    const ImVec2 size(px(80), px(60));
    for (size_t n = 0; n < shown; n++) {
        const SavedScene& one = *list[n];
        if (n) {
            inset_separator(width);
        }
        ImGui::PushID(one.scene.folder.u8string().c_str());
        // (its picture at the left, as on a 4:3 screen: the middle of one wider than the board's, a whole stage say)
        const ImVec2 top = ImGui::GetCursorScreenPos();
        const ImVec2 at = top + ImVec2(px(18), px(10));
        const float across = size.x + px(18);
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(at, at + size, p.control, px(6));
        if (ImGui::IsRectVisible(at, at + size)) {
            float w = 0, h = 0;
            SDL_Texture* texture = scene_picture(one.scene.picture);
            if (texture && SDL_GetTextureSize(texture, &w, &h) && w > 0 && h > 0) {
                constexpr float kBoard = 384.0f / 224.0f;
                const float shape = w / h;
                const float cut = shape > kBoard ? (1.0f - kBoard / shape) / 2 : 0.0f;
                const float inset = shape < 1.0f ? (size.x - size.y * shape) / 2 : 0.0f;  // (an upright board's)
                draw->AddImageRounded(reinterpret_cast<ImTextureID>(texture), at + ImVec2(inset, 0), at + ImVec2(size.x - inset, size.y),
                                      ImVec2(cut, 0), ImVec2(1 - cut, 1), IM_COL32_WHITE, px(6));
            }
        }
        std::string what = Tr("Scene");
        if (one.scene.kind == recomp::scenes::Saved::Clip) {
            char seconds[16];
            std::snprintf(seconds, sizeof seconds, "%.1f", one.scene.seconds);
            what = TrFormat("Clip, {} seconds", {seconds});
        } else if (one.scene.kind == recomp::scenes::Saved::Stage) {
            what = one.scene.stage.empty() ? Tr("Whole stage") : TrFormat("Whole stage: {}", {one.scene.stage});
        }
        what += " · " + saved_when(one.scene.when);
        ImGui::SetCursorScreenPos(top + ImVec2(across, px(8)));  // (its two lines beside the picture's middle)
        const bool opening = scene_opened_ == one.scene.folder;
        row(width - across, slots_[one.slot]->name.c_str(), what.c_str(), 110.0f, 36.0f, [&] {
            if (ui::button(opening ? "Opening…" : "Open", Kind::Secondary, 110.0f, !scene_opening_.valid())) {
                open_scene(one.scene);
            }
        });
        const float bottom = std::max(ImGui::GetItemRectMax().y, at.y + size.y + px(10));
        ImGui::SetCursorScreenPos(top);
        ImGui::Dummy(ImVec2(width, bottom - top.y));
        ImGui::PopID();
    }
    if (list.size() > kSavedRows) {
        inset_separator(width);
        row(width, TrFormat("{} of {} shown", {std::to_string(shown), std::to_string(list.size())}).c_str(), "", 110.0f, 28.0f, [&] {
            if (ui::button(all_scenes_ ? "Show fewer##scenes" : "Show all##scenes", Kind::Secondary, 110.0f, true, 28.0f)) {
                all_scenes_ = !all_scenes_;
            }
        });
    }
    card.end();
    if (!scene_error_.empty()) {
        ui::gap(10);
        ui::text(scene_error_.c_str(), Font::Regular, ui::size::kDetail, p.danger, width);
    }
    ui::gap(24);
}

void App::replays_card(float width) {
    const ui::Palette& p = ui::palette();
    ui::text("REPLAYS", Font::Semibold, ui::size::kDetail, p.secondary);
    ui::gap(10);
    Card card(width);
    std::vector<const SavedReplay*> list;
    for (const SavedReplay& one : saved_.replays) {
        if (saved_shown(one.slot)) {
            list.push_back(&one);
        }
    }
    if (list.empty()) {
        row(width, saved_known_ ? "No matches kept yet" : "Looking…", saved_known_ ? collection_->replays_hint : "", 0.0f, 0.0f, [] {});
    }
    const size_t shown = all_replays_ ? list.size() : std::min(list.size(), kSavedRows);
    for (size_t n = 0; n < shown; n++) {
        const SavedReplay& one = *list[n];
        Slot& game = *slots_[one.slot];
        if (n) {
            inset_separator(width);
        }
        ImGui::PushID(one.replay.path.u8string().c_str());
        std::string detail = one.replay.detail;
        const bool running = game.game.running();
        const bool playable = one.replay.playable && (running || can_play(one.slot));
        if (one.replay.playable && !playable) {
            detail += "\n" + std::string(Tr("This game isn't set up: choose its file first."));
        }
        const bool exporting = exporting_.slot == one.slot && running;
        const bool exportable = playable && collection_->export_argument;
        row(
            width, game.name.c_str(), detail.c_str(), playable ? (exportable ? 230.0f : 110.0f) : 0.0f, 36.0f,
            [&] {
                if (playable && ui::button(exporting ? "Exporting##watch" : running ? "Running" : "Watch", Kind::Secondary, 110.0f, !running)) {
                    replay_slot_ = one.slot;
                    play(one.slot, {collection_->replay_argument, one.replay.path.u8string()});
                }
                if (exportable) {
                    ImGui::SameLine(0.0f, px(10));
                    export_button(one, running);
                }
            },
            !playable);
        ImGui::PopID();
    }
    if (list.size() > kSavedRows) {
        inset_separator(width);
        row(width, TrFormat("{} of {} shown", {std::to_string(shown), std::to_string(list.size())}).c_str(), "", 110.0f, 28.0f, [&] {
            if (ui::button(all_replays_ ? "Show fewer##replays" : "Show all##replays", Kind::Secondary, 110.0f, true, 28.0f)) {
                all_replays_ = !all_replays_;
            }
        });
    }
    card.end();
    if (replay_slot_ < slots_.size()) {
        Slot& game = *slots_[replay_slot_];
        if (!game.play_error.empty()) {
            ui::gap(10);
            ui::text((game.name + ": " + game.play_error).c_str(), Font::Regular, ui::size::kDetail, p.danger, width);
        } else if (!game.game.running() && game.game.exit_code() != 0) {
            stopped_note(game, width);
        }
    }
    ui::gap(24);
}

// Where a replay's video goes: the saves folder's videos/ (beside replays/, where the game's own videos go), named as
// the replay is
std::filesystem::path App::replay_video(const std::filesystem::path& replay) {
    std::filesystem::path name = replay.filename();
    name.replace_extension(".mp4");
    return replay.parent_path().parent_path() / "videos" / name;
}

// A replay's Export button: the match made into a video by its game's program with no window (how far it is, from
// what the program prints into its log), then Show video, which opens it
void App::export_button(const SavedReplay& one, bool running) {
    const std::filesystem::path video = replay_video(one.replay.path);
    Slot& game = *slots_[one.slot];
    if (exporting_.slot == one.slot && exporting_.replay == one.replay.path) {
        if (game.game.running()) {
            const Uint64 now = SDL_GetTicks();
            if (now - exporting_.read >= 500) {
                // (the last "export: FRAME/FRAMES" line in the end of its log)
                exporting_.read = now;
                std::ifstream log(game.folder / "logs" / "game.log", std::ios::binary);
                log.seekg(0, std::ios::end);
                const std::streamoff size = log.tellg();
                log.seekg(std::max<std::streamoff>(0, size - 4096));
                const std::string tail((std::istreambuf_iterator<char>(log)), std::istreambuf_iterator<char>());
                const size_t at = tail.rfind("export: ");
                unsigned done = 0, all = 0;
                if (at != std::string::npos && std::sscanf(tail.c_str() + at, "export: %u/%u", &done, &all) == 2 && all) {
                    exporting_.percent = static_cast<int>(std::min<unsigned long long>(99, done * 100ull / all));
                }
            }
            ui::button((std::to_string(exporting_.percent) + "%##export").c_str(), Kind::Secondary, 110.0f, false);
            return;
        }
        exporting_ = {};  // (over: made, or it says why on the card, as a replay that would not play does)
        videos_made_.clear();
    }
    auto made = videos_made_.find(one.replay.path);
    if (made == videos_made_.end()) {
        std::error_code error;
        made = videos_made_.emplace(one.replay.path, std::filesystem::exists(video, error)).first;
    }
    if (made->second) {
        if (ui::button("Show video", Kind::Secondary, 110.0f)) {
            SDL_OpenURL(file_url(video).c_str());
        }
    } else if (ui::button("Export", Kind::Secondary, 110.0f, !running && exporting_.slot == std::string::npos)) {
        replay_slot_ = one.slot;
        exporting_ = {};
        exporting_.slot = one.slot;
        exporting_.replay = one.replay.path;
        exporting_.video = video;
        play(one.slot, {collection_->replay_argument, one.replay.path.u8string(), collection_->export_argument, video.u8string()});
        if (!slots_[one.slot]->game.running()) {
            exporting_ = {};  // (it did not start: the card says why)
        }
    }
}

void App::tools_page(float width) {
    const bool scenes = collection_->scene_viewer && !recomp::scenes::Shipped(program_folder_, collection_->scene_viewer).empty();
    const bool replays = collection_->replays && collection_->replay_argument;
    if (scenes || replays) {
        saved_look();
        // (one game's, or every game's: those that have any)
        std::set<size_t> have;
        for (const SavedScene& one : saved_.scenes) {
            have.insert(one.slot);
        }
        for (const SavedReplay& one : saved_.replays) {
            have.insert(one.slot);
        }
        std::vector<std::string> labels = {Tr("All games")}, ids = {""};
        for (size_t which : order_) {
            if (have.count(which)) {
                labels.push_back(slots_[which]->name);
                ids.push_back(slots_[which]->id);
            }
        }
        const auto chosen = std::find(ids.begin(), ids.end(), saved_game_);
        int index = chosen == ids.end() ? 0 : static_cast<int>(chosen - ids.begin());
        saved_game_ = ids[static_cast<size_t>(index)];
        if (ids.size() > 2) {
            if (ui::dropdown("##saved-game", labels, index, 300.0f)) {
                saved_game_ = ids[static_cast<size_t>(index)];
                all_scenes_ = all_replays_ = false;
            }
            ui::gap(20);
        }
    }
    if (scenes) {
        scenes_card(width);
    }
    if (replays) {
        replays_card(width);
    }
    find_card(width);
    tools_card(width);
    covers_card(width);
    files_card(width);
}

// Where the player's things are, and portable mode (folders.h)
void App::files_card(float width) {
    const std::filesystem::path portable = recomp::PortableFolder(program_folder_);
    const bool home = std::getenv(LAUNCHER_HOME_ENV) && *std::getenv(LAUNCHER_HOME_ENV);
    // (a collection's games each have a folder beside its own: on each game's page)
    const std::filesystem::path where = !portable.empty() && !home ? portable : folder_;
    folder_card("YOUR FILES", where, !portable.empty() && !home, false, width);
    if (!collection_) {  // (a collection's games each have theirs on their page)
        log_card(*slots_[0], width);
    }
}

// One game of a collection's folder, on its page: its settings, saves, save states and logs
void App::game_files_card(const Slot& one, float width) {
    const bool portable = !recomp::PortableFolder(program_folder_).empty();
    folder_card("THIS GAME'S FILES", one.folder, portable, true, width);
    log_card(one, width);
}

// A folder of the player's, with a button that shows it, and what is kept there (`game`: one game's)
void App::folder_card(const char* title, const std::filesystem::path& where, bool portable, bool game, float width) {
    const ui::Palette& p = ui::palette();
    ui::gap(36);
    ui::text(title, Font::Semibold, ui::size::kDetail, p.secondary);
    ui::gap(10);
    Card card(width);
#ifdef __ANDROID__
    (void)portable;
    // (no file manager to show it in: a computer sees it over USB)
    std::string shown = ui::fit_start(where.u8string(), Font::Regular, ui::size::kDetail, width - px(18 * 2));
    row(width, "Kept in the app's folder", shown.c_str(), 0.0f, 0.0f, [] {});
    card.end();
    ui::gap(10);
    ui::text(game ? "This game's settings, save states, its board's memory and its logs. A computer sees them over USB, in Android/data."
                  : "Settings, save states, each board's memory, the logs, and the ROM sets you added. A computer sees them over USB, in "
                    "Android/data.",
             Font::Regular, ui::size::kDetail, p.secondary, width);
#else
    std::string shown = ui::fit_start(where.u8string(), Font::Regular, ui::size::kDetail, width - px(18 * 2 + 110 + 24));
    row(width, portable ? "Kept with the launcher (portable)" : "Kept in your user folder", shown.c_str(), 110.0f, 36.0f, [&] {
        if (ui::button("Show", Kind::Secondary, 110.0f) && interactive_) {  // (pictures for a test open nothing)
            std::error_code error;
            std::filesystem::create_directories(where, error);  // (a game not played yet has none)
            SDL_OpenURL(file_url(where).c_str());
        }
    });
    card.end();
    ui::gap(10);
    std::string about;
    if (game) {
        about = Tr("This game's settings, saves, save states and logs. Copy the folder to keep them, or send it with a report.");
    } else {
#ifdef __APPLE__
        const char* beside = "beside the app (in the folder it is in)";
#else
        const char* beside = "beside the launcher";
#endif
        about = portable ? TrFormat("Settings, saves, save states and the logs. Take portable.txt away from {} to use "
                                    "your user folder again; nothing is moved.",
                                    {Tr(beside)})
                         : TrFormat("Settings, saves, save states and the logs. To keep them with the launcher instead, "
                                    "on a drive you carry, put a file named portable.txt {}.",
                                    {Tr(beside)});
    }
    ui::text(about.c_str(), Font::Regular, ui::size::kDetail, p.secondary, width);
#endif
}

// The system, for a report: its name and version, the processor, its cores and memory
static std::string system_text() {
    std::string os = SDL_GetPlatform();
#if defined(__APPLE__)
    char version[64] = {};
    size_t size = sizeof version;
    if (sysctlbyname("kern.osproductversion", version, &size, nullptr, 0) == 0) {
        os += std::string(" ") + version;
    }
#elif defined(__ANDROID__)
    os += " (API " + std::to_string(SDL_GetAndroidSDKVersion()) + ")";
#elif defined(__linux__)
    // (SteamOS, a distribution: its own name)
    std::ifstream release("/etc/os-release");
    for (std::string line; std::getline(release, line);) {
        if (line.rfind("PRETTY_NAME=", 0) == 0) {
            std::string name = line.substr(12);
            name.erase(std::remove(name.begin(), name.end(), '"'), name.end());
            os += " (" + name + ")";
        }
    }
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
    os += ", arm64";
#elif defined(__x86_64__) || defined(_M_X64)
    os += ", x86_64";
#endif
    os += ", " + std::to_string(SDL_GetNumLogicalCPUCores()) + " cores, " +
          std::to_string((SDL_GetSystemRAM() + 512) / 1024) + " GB";
    return os;
}

// What a report starts with: the port and its version, the game, the system, the language
std::string App::log_about(const Slot& one) const {
    std::string text = LAUNCHER_GAME_NAME;
    if (*own_version()) {
        text += std::string(" ") + own_version();
    }
    if (collection_) {
        text += " - " + one.name;
    }
    text += "\n" + system_text() + "\n";
    text += std::string("Language: ") + recomp::i18n::Current() + "\n";
    return text;
}

// A log to send for help (report.h): copied, for Discord or an issue, or saved as a file to attach
void App::log_card(const Slot& one, float width) {
    const ui::Palette& p = ui::palette();
    ui::gap(36);
    ui::text("SEND A LOG", Font::Semibold, ui::size::kDetail, p.secondary);
    ui::gap(10);
    ImGui::PushID("log-card");
    Card card(width);
    row(width, "Copy the log", "The version, your system, and the last lines of the last three runs, to paste in Discord or a GitHub issue.",
        110.0f, 36.0f, [&] {
            if (ui::button("Copy", Kind::Secondary, 110.0f) && interactive_) {
                const std::string text = launcher::support_report(log_about(one), one.folder, false);
                log_said_for_ = one.id;
                log_said_ = SDL_SetClipboardText(text.c_str()) ? Tr("Copied. Paste it in your message.")
                                                               : Tr("It couldn't be copied. Save it as a file instead.");
            }
        });
#ifndef __ANDROID__
    // (Android: no folder of downloads the launcher can write to; Copy instead)
    inset_separator(width);
    row(width, "Save the log as a file", "All of it, in your Downloads folder, to attach to a message.", 110.0f, 36.0f, [&] {
        if (ui::button("Save", Kind::Secondary, 110.0f) && interactive_) {
            namespace fs = std::filesystem;
            fs::path where;
            for (SDL_Folder kind : {SDL_FOLDER_DOWNLOADS, SDL_FOLDER_DESKTOP}) {
                std::error_code error;
                if (const char* folder = SDL_GetUserFolder(kind); folder && fs::is_directory(fs::u8path(folder), error)) {
                    where = fs::u8path(folder);
                    break;
                }
            }
            if (where.empty()) {
                where = one.folder / "logs";
            }
            // (its name: the game's, without what a file name can't have, and when)
            std::string name = collection_ ? one.name : std::string(LAUNCHER_GAME_NAME);
            for (char& c : name) {
                if (std::strchr("/\\:*?\"<>|", c)) {
                    c = '-';
                }
            }
            std::time_t now = std::time(nullptr);
            std::tm parts{};
#ifdef _WIN32
            localtime_s(&parts, &now);
#else
            localtime_r(&now, &parts);
#endif
            char when[32];
            std::strftime(when, sizeof when, "%Y-%m-%d %H%M", &parts);
            const fs::path file = where / fs::u8path(name + " log " + when + ".txt");
            log_said_for_ = one.id;
            std::ofstream out(file, std::ios::binary);
            out << launcher::support_report(log_about(one), one.folder, true);
            out.close();
            if (!out) {
                log_said_ = TrFormat("It couldn't be saved in {}.", {where.u8string()});
            } else {
                log_said_ = TrFormat("Saved as {}.", {launcher::without_home(file.u8string(), launcher::home_folder())});
                // (the file shown, chosen, where the system can; its folder where not)
#if defined(__APPLE__)
                launcher::run_program("/usr/bin/open", {"-R", file.u8string()}, nullptr);
#elif defined(_WIN32)
                launcher::run_program("C:\\Windows\\explorer.exe", {"/select," + file.u8string()}, nullptr);
#else
                SDL_OpenURL(file_url(where).c_str());
#endif
            }
        }
    });
#endif
    card.end();
    ui::gap(10);
    const bool said = !log_said_.empty() && log_said_for_ == one.id;
    ui::text(!said ? Tr("When asking for help, send this: it says what happened, and what the game was set to.") : log_said_.c_str(),
             Font::Regular, ui::size::kDetail, p.secondary, width);
    ImGui::PopID();
}

#ifdef LAUNCHER_UPDATE_REPO
// The version, whether there is a newer one, and getting it. While there is one (or it is being installed) the card
// is at the top of the first page; otherwise at its end, with the switch for checking when the launcher opens (a
// collection's Games page has it at the top either way: `always`).
void App::update_card(float width, bool top, bool always, bool titled) {
    using State = launcher::Updater::State;
    const ui::Palette& p = ui::palette();
    const launcher::Updater::Status status = updater_->status();
    const bool news = update_news();
    if (news != top && !always) {
        return;
    }
    if (news && titled && tabbed()) {
        return;  // (the banner under the tabs says it, on this page too: update_banner)
    }
    if (!top) {
        ui::gap(36);
    }
    if (titled) {
        ui::text(news ? "NEW VERSION" : "UPDATES", Font::Semibold, ui::size::kDetail, news ? p.accent : p.secondary);
        ui::gap(10);
    }
    Card card(width, news);
    const bool running = any_running();
    std::string title = status.state == State::Installed ? TrFormat("Version {}, installed", {status.version})
                        : news                            ? TrFormat("Version {} is out", {status.version})
                                                          : TrFormat("Version {}", {LAUNCHER_VERSION});
    std::string detail = status.state == State::Idle ? Tr("Not checked yet.") : Tr(status.message);
    if ((status.state == State::Available || status.state == State::Downloaded) && running) {
        detail += Tr(" Quit the games that are running first.");
    }
    row(width, title.c_str(), detail.c_str(), news ? 250.0f : 150.0f, 36.0f, [&] {
        switch (status.state) {
        case State::Available:
        case State::NotInstalled:
        case State::Downloaded:
            // (the release's page: what is new, and its downloads)
            if (ui::button(status.state == State::NotInstalled ? "Releases" : "What's new", Kind::Secondary, 120.0f, !status.notes_url.empty()) &&
                interactive_) {  // (pictures for a test open nothing)
                SDL_OpenURL(status.notes_url.c_str());
            }
            ImGui::SameLine(0.0f, px(10));
            if (status.state == State::NotInstalled && !status.download_url.empty()) {
                // (Android, a release without checksums: the new APK, which the browser downloads, for the system's installer)
                if (ui::button("Download", Kind::Primary, 120.0f) && interactive_) {
                    SDL_OpenURL(status.download_url.c_str());
                }
            } else if (status.state == State::Downloaded) {
                // (Android: the installer again, if the player said not now or had to allow it in Settings first)
                if (ui::button("Install", Kind::Primary, 120.0f, !running)) {
                    updater_->install();
                }
            } else if (ui::button("Update", Kind::Primary, 120.0f, status.state == State::Available && !running)) {
                updater_->install();
            }
            break;
        case State::Installing:
        case State::Installed:
            ImGui::SetCursorScreenPos(ImGui::GetCursorScreenPos() + ImVec2(0, px(15)));
            ui::progress_bar(ImHashStr("update-progress"), static_cast<float>(status.fraction), 250.0f, 6.0f);
            break;
        default:
            if (ui::button(status.state == State::Checking ? "Checking…###check" : "Check now###check", Kind::Secondary, 150.0f, !updater_->busy())) {
                updater_->check();
            }
            break;
        }
    });
    if (!news) {
        inset_separator(width);
        bool on = prefs_.get("update", "check") != "0";
        row(width, "Check when the launcher opens", "Asks GitHub for the list of releases and any message from the developer, once each time the launcher opens. No update is downloaded until you choose Update.",
            42.0f, 24.0f, [&] {
                if (ui::toggle("##update-check", on)) {
                    prefs_.set("update", "check", on ? "0" : "1");
                    prefs_.save();
                }
            });
    }
    card.end();
    if (top) {
        ui::gap(24);
    }
}

// A strip of notice_color() under the tabs, with its words and, at the right (`roomy`) or under them where there's no
// room beside them, its controls, `controls` wide and drawn by `draw` from their top left corner. Returns its height.
float App::notice_strip(const char* name, float width, const std::string& title, const std::string& detail, bool roomy, float controls,
                        float control_height, const std::function<void(ImVec2)>& draw) {
    const float open = ui::animate(ImHashStr(name), 1.0f, 10.0f);
    const float side = roomy ? px(24) : px(16);
    const float words = roomy ? width - side * 2 - controls - px(24) : width - side * 2;
    const ImVec2 title_size = ui::text_size(title.c_str(), Font::Semibold, 16.0f, words);
    const ImVec2 detail_size = detail.empty() ? ImVec2(0, -px(2)) : ui::text_size(detail.c_str(), Font::Regular, ui::size::kDetail, words);
    const float text_height = title_size.y + px(2) + detail_size.y;
    const float height = std::round(roomy ? std::max(text_height, std::max(px(36), control_height)) + px(22) : text_height + px(10) + control_height + px(22));
    const float visible = std::round(height * open);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 at = origin - ImVec2(0, height - visible);  // (it comes down from behind the tabs)
    ImGui::PushClipRect(origin, origin + ImVec2(width, visible), true);
    ImGui::GetWindowDrawList()->AddRectFilled(at, at + ImVec2(width, height), ui::notice_color());
    const float text_top = roomy ? std::round((height - text_height) / 2) : px(11);
    ImGui::SetCursorScreenPos(at + ImVec2(side, text_top));
    ui::text(title.c_str(), Font::Semibold, 16.0f, ui::notice_ink(), words);
    if (!detail.empty()) {
        ImGui::SetCursorScreenPos(at + ImVec2(side, text_top + title_size.y + px(2)));
        ui::text(detail.c_str(), Font::Regular, ui::size::kDetail, ui::notice_ink(), words);
    }
    const ImVec2 control = at + (roomy ? ImVec2(width - side - controls, std::round((height - control_height) / 2)) : ImVec2(side, px(11) + text_height + px(10)));
    ImGui::SetCursorScreenPos(control);
    ImGui::PushID(name);
    draw(control);
    ImGui::PopID();
    ImGui::PopClipRect();
    return visible;
}

// The Tabs layout's word of a new version: in a drawer of the Library's, or a card, players didn't notice it
float App::update_banner(float width) {
    using State = launcher::Updater::State;
    const launcher::Updater::Status status = updater_->status();
    if (status.state == State::Installing) {
        update_tried_ = true;
    } else if (status.state != State::Failed) {
        update_tried_ = false;
    }
    const bool failed = status.state == State::Failed && update_tried_;
    const bool shown = update_news() || failed;
    if (!shown) {
        ui::set_value(ImHashStr("update-banner"), 0.0f);
        return 0.0f;
    }
    const bool running = any_running();
    const bool working = status.state == State::Installing || status.state == State::Installed;
    const std::string title = failed                             ? std::string(Tr("The update didn't work"))
                              : status.state == State::Installed ? TrFormat("Version {}, installed", {status.version})
                                                                 : TrFormat("Version {} is out", {status.version});
    std::string detail = Tr(status.message);
    if ((status.state == State::Available || status.state == State::Downloaded) && running) {
        detail += Tr(" Quit the games that are running first.");
    } else if (status.state == State::Available && collection_ && own_page(std::clamp(page_, 0, page_count() - 1)) == Page::Online) {
        detail = Tr("Both players of a match need the same version. Update to play the players who have the new one.");
    }
    const float controls = px(working ? 250 : failed ? 130 : 250);
    const float control_height = working ? px(6) : px(36);
    return notice_strip("update-banner", width, title, detail, width >= px(760), controls, control_height, [&](ImVec2 control) {
        if (working) {
            const float filled = std::clamp(static_cast<float>(status.fraction), 0.0f, 1.0f) * controls;
            ImDrawList* list = ImGui::GetWindowDrawList();
            list->AddRectFilled(control, control + ImVec2(controls, control_height), ui::fade(ui::notice_ink(), 0.25f), control_height / 2);
            if (filled > 0.0f) {
                list->AddRectFilled(control, control + ImVec2(std::max(filled, control_height), control_height), ui::notice_ink(), control_height / 2);
            }
        } else if (failed) {
            if (ui::button("Check now", Kind::Notice, 130.0f, !updater_->busy())) {
                updater_->check();
            }
        } else {
            const bool releases = status.state == State::NotInstalled;
            if (ui::button(releases ? "Releases" : "What's new", Kind::NoticeQuiet, 120.0f, !status.notes_url.empty()) && interactive_) {
                SDL_OpenURL(status.notes_url.c_str());  // (pictures for a test open nothing)
            }
            ImGui::SameLine(0.0f, px(10));
            if (releases) {
                // (Android, a release without checksums: the new APK, for the browser to download)
                if (!status.download_url.empty() && ui::button("Download", Kind::Notice, 120.0f) && interactive_) {
                    SDL_OpenURL(status.download_url.c_str());
                }
            } else if (ui::button(status.state == State::Downloaded ? "Install" : "Update", Kind::Notice, 120.0f, !running)) {
                updater_->install();
            }
        }
    });
}

#ifdef LAUNCHER_MESSAGES_URL
// The maintainer's messages (messages.h), one at a time in the file's order: Dismiss shows the next. One dismissed comes
// back when the launcher is next opened, unless "Do not show again" was ticked: that is kept by its id, so it says
// nothing about the messages after it.
float App::message_banner(float width, bool below_another) {
    const std::vector<launcher::Message>& list = messages_->list();
    const auto found = std::find_if(list.begin(), list.end(), [&](const launcher::Message& one) {
        return !messages_closed_.count(one.id) && !prefs_.has("messages", one.id);
    });
    if (found == list.end()) {
        return 0.0f;
    }
    const launcher::Message& message = *found;
    const std::string name = "message-" + message.id;
    if (message_shown_ != message.id) {
        message_shown_ = message.id;
        message_never_ = false;
        ui::set_value(ImHashStr(name.c_str()), 0.0f);  // (each slides in)
    }
    const launcher::Message::Words words = message.in(recomp::i18n::Current());
    const std::string link = message.link.empty() ? "" : words.button.empty() ? std::string(Tr("Read more")) : words.button;
    const float gap = px(10);
    const float link_width = link.empty() ? 0.0f : std::max(px(120), ui::text_size(link.c_str(), Font::Semibold, ui::size::kBody).x + px(36));
    const float dismiss_width = std::max(px(120), ui::text_size(Tr("Dismiss"), Font::Semibold, ui::size::kBody).x + px(36));
    const float buttons = dismiss_width + (link.empty() ? 0.0f : link_width + gap);
    const float never = ui::check_box_width("Do not show again");
    // (the box beside the buttons, or over them on a screen too narrow for all three)
    const float row_width = never + px(18) + buttons;
    const bool one_row = row_width <= width - px(32);
    const float controls = one_row ? row_width : std::max(never, buttons);
    const bool roomy = width - controls - px(72) >= px(340);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float height = notice_strip(name.c_str(), width, words.title, words.text, roomy, controls, one_row ? px(36) : px(72), [&](ImVec2 at) {
        // (under the words, the buttons come first and the box after them, as the words are at the left)
        const bool box_first = roomy || !one_row;
        ImGui::SetCursorScreenPos(at + ImVec2(box_first ? 0.0f : buttons + px(18), 0));
        if (ui::check_box("##never", "Do not show again", message_never_, ui::notice_ink())) {
            message_never_ = !message_never_;
        }
        ImGui::SetCursorScreenPos(at + (!one_row ? ImVec2(0, px(36)) : ImVec2(box_first ? never + px(18) : 0.0f, 0)));
        if (!link.empty()) {
            if (ui::button((link + "###link").c_str(), Kind::NoticeQuiet, link_width / ui::scale()) && interactive_) {
                SDL_OpenURL(message.link.c_str());  // (pictures for a test open nothing)
            }
            ImGui::SameLine(0.0f, gap);
        }
        if (ui::button("Dismiss", Kind::Notice, dismiss_width / ui::scale())) {
            messages_closed_.insert(message.id);
            if (message_never_) {
                prefs_.set("messages", message.id, "hidden");
                prefs_.save();
            }
            if (ui::focus_shown()) {
                focus_sidebar_ = true;  // (the ring was on a button that is gone: to the tab)
            }
            ui::request_frames(2);
        }
    });
    if (below_another) {
        ImGui::GetWindowDrawList()->AddRectFilled(origin, origin + ImVec2(width, std::min(height, px(1))), ui::fade(ui::notice_ink(), 0.35f));
    }
    return height;
}
#endif

void App::show_update() {
    page_ = 0;
    update_open_ = true;  // (the Tabs layout's Library: its Update drawer)
}
#endif

bool App::update_news() const {
#ifdef LAUNCHER_UPDATE_REPO
    using State = launcher::Updater::State;
    const State state = updater_->status().state;
    return state == State::Available || state == State::Installing || state == State::Installed || state == State::NotInstalled ||
           state == State::Downloaded;
#else
    return false;
#endif
}

// A collection's page for one game: its file, Display and Sound, Play, and the features that are its alone
// A game's own board settings (Description::board_category: its difficulty, continue, the round's timer), set for it
// alone, as the operator would set the board
void App::board_card(size_t which, float width) {
    Slot& one = *slots_[which];
    if (!about_.board_category || !one.features_error.empty()) {
        return;
    }
    std::vector<int> values = recomp::FeatureValues(one.settings, one.features);
    std::vector<FeatureRow> rows;
    for (size_t i = 0; i < one.features.size(); i++) {
        const recomp::FeatureInfo& info = one.features[i];
        if (info.category == about_.board_category && !(info.flags & recomp::kFeatureSession) &&
            (!one.about->feature_shown || one.about->feature_shown(info.name, one.file_path))) {
            rows.push_back({&one.features[i], values[i], "", i, hidden_choices(one, i)});
        }
    }
    if (rows.empty()) {
        return;
    }
    ui::gap(28);
    own_shader_slots_ = {&one};
    feature_list(
        width, rows, "",
        [&](const FeatureRow& feature, int value) { set_feature(one, feature.index, value); },
        [&](const FeatureRow& feature) { return recomp::MenuChoices(one.settings, one.features[feature.index]); },
        [&](const FeatureRow& feature, const std::vector<bool>& offered) { set_menu_choices(one, feature.index, offered); }, false);
}

// The features the Controllers page has (Description::controller_features: Keyboard only, for a controller-to-keys
// mapper, which has to be on before a mapped gamepad plays), set for every game that has them
void App::controller_features_card(float width) {
    if (about_.controller_features.empty()) {
        return;
    }
    std::vector<FeatureRow> rows;
    const auto wanted = [&](const std::string& name) {
        return std::any_of(about_.controller_features.begin(), about_.controller_features.end(), [&](const char* n) { return name == n; });
    };
    // (a collection: for every game, or one game's own, its autofire off where the others have it, say)
    size_t own_game = slots_.size();
    if (collection_) {
        const ui::Palette& p = ui::palette();
        std::vector<std::string> names = {Tr("Every game")};
        std::vector<size_t> games = {slots_.size()};
        for (size_t which : titled()) {
            const Slot& one = *slots_[which];
            // (its versions and mods too, each a game with its own settings: Guwange Blue Label's autofire, off as Guwange's)
            if (std::any_of(one.features.begin(), one.features.end(), [&](const recomp::FeatureInfo& f) { return wanted(f.name); })) {
                names.push_back(own_controls(one, "") ? TrFormat("{} (its own)", {one.name}) : one.name);
                games.push_back(which);
            }
        }
        if (controls_for_ != slots_.size() && std::find(games.begin(), games.end(), controls_for_) == games.end()) {
            controls_for_ = slots_.size();
        }
        int index = static_cast<int>(std::find(games.begin(), games.end(), controls_for_) - games.begin());
        ui::text("WHICH GAMES", Font::Semibold, ui::size::kDetail, p.secondary);
        ui::gap(10);
        Card card(width);
        row(width, "Set for", "Every game, or one game that keeps its own: autofire off in one game, say, where holding the button does something of its own.", 300.0f,
            36.0f, [&] {
                if (ui::dropdown("##controls-for", names, index, 300.0f)) {
                    controls_for_ = games[static_cast<size_t>(index)];
                }
            });
        if (controls_for_ != slots_.size()) {
            Slot& one = *slots_[controls_for_];
            const bool own = own_controls(one, "");
            inset_separator(width);
            row(width, "Its own", own ? "This game keeps these below, whatever is set for every game. Off: back to every game's."
                                      : "Off: this game has every game's. Changing one below gives it its own.",
                42.0f, 24.0f, [&] {
                    if (ui::toggle("##controls-own", own)) {
                        set_own_controls(one, !own);
                    }
                });
            own_game = controls_for_;
        }
        card.end();
        ui::gap(24);
    }
    if (own_game != slots_.size()) {
        Slot& one = *slots_[own_game];
        std::vector<int> values = recomp::FeatureValues(one.settings, one.features);
        for (size_t i = 0; i < one.features.size(); i++) {
            if (wanted(one.features[i].name)) {
                rows.push_back({&one.features[i], values[i], "", i});
            }
        }
        if (rows.empty()) {
            return;
        }
        feature_list(
            width, rows, "",
            [&](const FeatureRow& feature, int value) {
                if (!own_controls(one, "")) {
                    set_own_controls(one, true);
                }
                set_feature(one, feature.index, value);
            },
            [&](const FeatureRow& feature) { return recomp::MenuChoices(one.settings, one.features[feature.index]); },
            [&](const FeatureRow& feature, const std::vector<bool>& offered) { set_menu_choices(one, feature.index, offered); }, false);
    } else if (collection_) {
        for (size_t i = 0; i < shared_.size(); i++) {
            if (wanted(shared_[i].info.name) && !shared_[i].where.empty()) {
                const auto& [which, index] = shared_[i].where[0];
                rows.push_back({&shared_[i].info, recomp::FeatureValues(slots_[which]->settings, slots_[which]->features)[index], "", i});
            }
        }
        if (rows.empty()) {
            return;
        }
        feature_list(
            width, rows, "", [&](const FeatureRow& feature, int value) { set_shared(feature.index, value); },
            [&](const FeatureRow& feature) {
                const auto& [which, index] = shared_[feature.index].where[0];
                return recomp::MenuChoices(slots_[which]->settings, slots_[which]->features[index]);
            },
            [&](const FeatureRow& feature, const std::vector<bool>& offered) {
                for (const auto& [which, index] : shared_[feature.index].where) {
                    set_menu_choices(*slots_[which], index, offered);
                }
            },
            false);
    } else {
        Slot& one = slot();
        std::vector<int> values = recomp::FeatureValues(one.settings, one.features);
        for (size_t i = 0; i < one.features.size(); i++) {
            if (wanted(one.features[i].name)) {
                rows.push_back({&one.features[i], values[i], "", i});
            }
        }
        if (rows.empty()) {
            return;
        }
        feature_list(
            width, rows, "", [&](const FeatureRow& feature, int value) { set_feature(one, feature.index, value); },
            [&](const FeatureRow& feature) { return recomp::MenuChoices(one.settings, one.features[feature.index]); },
            [&](const FeatureRow& feature, const std::vector<bool>& offered) { set_menu_choices(one, feature.index, offered); }, false);
    }
    ui::gap(24);
}

void App::title_page(size_t which, float width) {
    const ui::Palette& p = ui::palette();
    Slot& one = *slots_[which];
    if (tabbed()) {
        if (ui::button("< Library", Kind::Ghost, 120.0f)) {
            picked_game_ = which;
            page_ = 0;
        }
        ui::gap(12);
    }
    layout::heading(one.name.c_str(), one.about->fileIntro().c_str(), width);
    bool ready = play_button(which, width);
    ui::gap(28);
    file_card(which, width);
    display_cards(which, width);
    play_cards(which, width, ready);
    // Its place in the sidebar's list (which can be dragged there too), or in its series'
    std::vector<std::vector<size_t>> places = units();
    std::vector<size_t> list;
    for (const std::vector<size_t>& unit : places) {
        if (grouped(unit) && std::find(unit.begin(), unit.end(), which) != unit.end()) {
            list = unit;
        }
    }
    bool in_series = !list.empty();
    if (!in_series) {
        for (const std::vector<size_t>& unit : places) {
            list.push_back(unit.front());
        }
    }
    // (a mod has no place of its own: it is under its game's row, and moves with it)
    // (the Sidebar layout's own order: the Tabs layout's Library has its sorts instead)
    if (!tabbed() && list.size() > 1 && mod_parent(which) == std::string::npos) {
        int place = static_cast<int>(std::find(list.begin(), list.end(), which) - list.begin());
        ui::gap(36);
        ui::text("YOUR GAMES", Font::Semibold, ui::size::kDetail, p.secondary);
        ui::gap(10);
        Card card(width);
        std::string detail =
            in_series ? TrFormat("{} of {} in {}. Its row there can be dragged up or down among them too.",
                                 {std::to_string(place + 1), std::to_string(list.size()), one.series})
                      : TrFormat("{} of {} in the sidebar. Its row there can be dragged up or down too.", {std::to_string(place + 1), std::to_string(list.size())});
        row(width, "Its place in the list", detail.c_str(), 230.0f, 36.0f, [&] {
            if (ui::button("Move up", Kind::Secondary, 110.0f, place > 0)) {
                move_game(which, place - 1);
            }
            ImGui::SameLine(0.0f, px(10));
            if (ui::button("Move down", Kind::Secondary, 110.0f, place + 1 < static_cast<int>(list.size()))) {
                move_game(which, place + 1);
            }
        });
        card.end();
    }
    game_files_card(one, width);  // (above its features, which can be a long list)
    board_card(which, width);
    if (about_.launcher_features_only) {
        // (its own features the launcher shows, if it has any: the rest are its menu's)
        std::vector<int> values = recomp::FeatureValues(one.settings, one.features);
        std::vector<FeatureRow> rows;
        for (size_t i = 0; i < one.features.size(); i++) {
            bool shared = std::any_of(shared_.begin(), shared_.end(), [&](const Shared& s) {
                return std::any_of(s.where.begin(), s.where.end(), [&](const auto& at) { return at.first == which && at.second == i; });
            });
            if (!shared && feature_shown(one, i)) {
                rows.push_back({&one.features[i], values[i], "", i, hidden_choices(one, i)});
            }
        }
        ui::gap(28);
        ui::text("Training, cheats, stages, the modes and every other option are in the game's own menu while playing: Esc, or the "
                 "menu button on a gamepad.",
                 Font::Regular, ui::size::kDetail, p.secondary, width);
        if (rows.empty()) {
            return;
        }
        ui::gap(18);
        own_shader_slots_ = {&one};
        feature_list(
            width, rows, "",
            [&](const FeatureRow& feature, int value) { set_feature(one, feature.index, value); },
            [&](const FeatureRow& feature) { return recomp::MenuChoices(one.settings, one.features[feature.index]); },
            [&](const FeatureRow& feature, const std::vector<bool>& offered) { set_menu_choices(one, feature.index, offered); });
        return;
    }
    ui::gap(36);
    ui::text("THIS GAME'S FEATURES", Font::Semibold, ui::size::kDetail, p.secondary);
    ui::gap(6);
    ui::text("What only this game has. What the games share is on the Features page, set for all of them.", Font::Regular, ui::size::kDetail,
             p.secondary, width);
    ui::gap(18);
    if (!one.features_error.empty()) {
        ui::text(one.features_error.c_str(), Font::Regular, ui::size::kBody, p.danger, width);
        return;
    }
    std::vector<int> values = recomp::FeatureValues(one.settings, one.features);
    std::vector<FeatureRow> rows;
    for (size_t i = 0; i < one.features.size(); i++) {
        bool shared = std::any_of(shared_.begin(), shared_.end(), [&](const Shared& s) {
            return std::any_of(s.where.begin(), s.where.end(), [&](const auto& at) { return at.first == which && at.second == i; });
        });
        if (!shared && feature_shown(one, i)) {
            rows.push_back({&one.features[i], values[i], "", i, hidden_choices(one, i)});
        }
    }
    own_shader_slots_ = {&one};
    feature_list(
        width, rows, "Nothing of its own: every feature it has is on the Features page.",
        [&](const FeatureRow& feature, int value) { set_feature(one, feature.index, value); },
        [&](const FeatureRow& feature) { return recomp::MenuChoices(one.settings, one.features[feature.index]); },
        [&](const FeatureRow& feature, const std::vector<bool>& offered) { set_menu_choices(one, feature.index, offered); });
}

// A series' page: its games, each to play or go to, and the series' place in the sidebar's list
void App::series_page(size_t which, float width) {
    const std::string series = slots_[which]->series;
    std::vector<std::vector<size_t>> places = units();
    size_t unit = 0;
    while (unit + 1 < places.size() && slots_[places[unit].front()]->series != series) {
        unit++;
    }
    const std::vector<size_t> games = with_mods(places[unit]);  // (each game's mods after it)
    std::string intro = TrFormat("{} of your games are {} games. Play one here, or go to its page for its ROM set, its Display switches and "
                                 "what only it has.",
                                 {std::to_string(games.size()), series});
    layout::heading(series.c_str(), intro.c_str(), width);
    layout::label("ITS GAMES");
    Card card(width);
    for (size_t i = 0; i < games.size(); i++) {
        Slot& one = *slots_[games[i]];
        if (i > 0) {
            inset_separator(width);
        }
        ImGui::PushID(one.id.c_str());
        std::string status;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            status = one.file.message;
        }
        const size_t parent = mod_parent(games[i]);
        if (parent != std::string::npos) {
            status = TrFormat(one.version ? "A version of {}." : "A mod of {}.", {slots_[parent]->name}) + (status.empty() ? "" : " " + status);
        }
        row(width, one.name.c_str(), status.c_str(), 230.0f, 36.0f, [&] {
            if (ui::button(one.game.running() ? "Playing…" : "Play", Kind::Primary, 110.0f, can_play(games[i]))) {
                play(games[i]);
            }
            ImGui::SameLine(0.0f, px(10));
            if (ui::button("Its page", Kind::Secondary, 110.0f)) {
                set_page(one.id);
            }
        });
        ImGui::PopID();
    }
    card.end();
    if (!tabbed() && places.size() > 1) {  // (the Sidebar layout's own order)
        ui::gap(36);
        layout::label("YOUR GAMES");
        Card place(width);
        std::string detail = TrFormat("{} of {} in the sidebar, its games with it. Its row there can be dragged up or down too.",
                                      {std::to_string(unit + 1), std::to_string(places.size())});
        row(width, "Its place in the list", detail.c_str(), 230.0f, 36.0f, [&] {
            if (ui::button("Move up", Kind::Secondary, 110.0f, unit > 0)) {
                move_unit(unit, static_cast<int>(unit) - 1);
            }
            ImGui::SameLine(0.0f, px(10));
            if (ui::button("Move down", Kind::Secondary, 110.0f, unit + 1 < places.size())) {
                move_unit(unit, static_cast<int>(unit) + 1);
            }
        });
        place.end();
    }
}

// ---- Multi game ------------------------------------------------------------------------------

int App::multi_value(size_t mode, size_t choice) const {
    const launcher::MultiMode& m = collection_->multi[mode];
    const launcher::MultiChoice& c = m.choices[choice];
    std::string value = prefs_.get(std::string("multi.") + m.key, c.key);
    int chosen = value.empty() ? c.initial : std::atoi(value.c_str());
    return std::clamp(chosen, 0, std::max(0, static_cast<int>(c.choices.size()) - 1));
}

std::vector<size_t> App::multi_games(size_t mode) const {
    const launcher::MultiMode& m = collection_->multi[mode];
    std::vector<size_t> list;
    for (size_t which : titled()) {
        if (std::any_of(m.games.begin(), m.games.end(), [&](const char* id) { return slots_[which]->id == id; })) {
            list.push_back(which);
        }
    }
    return list;
}

bool App::multi_chosen(size_t mode, size_t which) const {
    std::stringstream ids(prefs_.get(std::string("multi.") + collection_->multi[mode].key, "off"));
    for (std::string id; std::getline(ids, id, ',');) {
        if (id == slots_[which]->id) {
            return false;
        }
    }
    return true;
}

void App::set_multi_chosen(size_t mode, size_t which, bool chosen) {
    const std::string section = std::string("multi.") + collection_->multi[mode].key;
    std::stringstream ids(prefs_.get(section, "off"));
    std::string off;
    for (std::string id; std::getline(ids, id, ',');) {
        if (!id.empty() && id != slots_[which]->id) {
            off += (off.empty() ? "" : ",") + id;
        }
    }
    if (!chosen) {
        off += (off.empty() ? "" : ",") + slots_[which]->id;
    }
    prefs_.set(section, "off", off);
    prefs_.save();
}

bool App::multi_shuffled(size_t mode) const {
    return prefs_.get(std::string("multi.") + collection_->multi[mode].key, "order") == "1";
}

void App::start_multi(size_t mode) {
    multi_ = MultiRun();
    multi_message_.clear();
    for (size_t which : multi_games(mode)) {
        if (multi_chosen(mode, which)) {
            multi_.games.push_back(which);
        }
    }
    if (multi_.games.empty()) {
        return;
    }
    if (multi_shuffled(mode)) {
        std::shuffle(multi_.games.begin(), multi_.games.end(), std::mt19937(std::random_device()()));
    }
    multi_.mode = static_cast<int>(mode);
    multi_play_next();
}

bool App::multi_play_next() {
    const launcher::MultiMode& m = collection_->multi[static_cast<size_t>(multi_.mode)];
    std::vector<int> values;
    for (size_t choice = 0; choice < m.choices.size(); choice++) {
        values.push_back(multi_value(static_cast<size_t>(multi_.mode), choice));
    }
    std::vector<std::string> extra = m.arguments ? m.arguments(values) : std::vector<std::string>();
    // (a game that will not start, or is running already, is passed over)
    for (size_t tries = 0; tries < multi_.games.size(); tries++) {
        Slot& one = *slots_[multi_.games[multi_.at]];
        if (!one.game.running()) {
            play(multi_.games[multi_.at], extra);
            if (one.game.running()) {
                multi_.played++;
                return true;
            }
        }
        multi_.at = (multi_.at + 1) % multi_.games.size();
    }
    multi_message_ = "None of the games would start.";
    multi_.mode = -1;
    return false;
}

void App::multi_after(bool done) {
    Slot& one = *slots_[multi_.games[multi_.at]];
    if (!done) {
        int code = one.game.exit_code();
        multi_message_ = code == 0 ? TrFormat("{} was quit: the run is over.", {one.name})
                                   : TrFormat("{} stopped with code {}: the run is over.", {one.name, std::to_string(code)});
        multi_.mode = -1;
        return;
    }
    if (++multi_.at >= multi_.games.size()) {
        // (round again: shuffled anew, not starting with the game just played)
        multi_.at = 0;
        if (multi_shuffled(static_cast<size_t>(multi_.mode)) && multi_.games.size() > 1) {
            size_t last = multi_.games.back();
            std::mt19937 random(std::random_device{}());
            do {
                std::shuffle(multi_.games.begin(), multi_.games.end(), random);
            } while (multi_.games.front() == last);
        }
    }
    multi_play_next();
}

void App::multi_page(float width) {
    const ui::Palette& p = ui::palette();
    layout::heading("Multi game", collection_->multi_intro, width);
    if (multi_.mode >= 0) {
        const launcher::MultiMode& m = collection_->multi[static_cast<size_t>(multi_.mode)];
        layout::label("NOW PLAYING");
        Card card(width);
        const Slot& one = *slots_[multi_.games[multi_.at]];
        std::string detail = TrFormat("{}: game {} of {}", {one.name, std::to_string(multi_.at + 1), std::to_string(multi_.games.size())}) +
                             (multi_.played > multi_.games.size()
                                  ? TrFormat(" (round {})", {std::to_string((multi_.played - 1) / multi_.games.size() + 1)})
                                  : "") +
                             Tr(". Quit the game (its menu's Quit game, or close its window) to stop, or stop after this game.");
        row(width, m.title, detail.c_str(), 200.0f, 36.0f, [&] {
            if (ui::button("Stop after this game", Kind::Secondary, 200.0f)) {
                multi_.mode = -1;
                multi_message_ = TrFormat("Stopped: {} is the last.", {one.name});
            }
        });
        multi_buttons(m, width, true);
        card.end();
        ui::gap(28);
    } else if (!multi_message_.empty()) {
        ui::text(multi_message_.c_str(), Font::Regular, ui::size::kDetail, p.secondary, width);
        ui::gap(20);
    }
    for (size_t mode = 0; mode < collection_->multi.size(); mode++) {
        ImGui::PushID(static_cast<int>(mode));
        multi_card(mode, width);
        ImGui::PopID();
    }
}

// A mode's keys and buttons for while it plays: a row each, with keycaps (after a separator: under another row)
void App::multi_buttons(const launcher::MultiMode& m, float width, bool after) {
    constexpr float kKeys = 230.0f;
    for (size_t n = 0; n < m.buttons.size(); n++) {
        if (after || n > 0) {
            inset_separator(width);
        }
        const launcher::MultiButton& b = m.buttons[n];
        row(width, b.title, b.detail, kKeys, 24.0f, [&] {
            float keys = 0.0f;  // (at the right, as the other rows' controls end)
            for (size_t k = 0; k < b.keys.size(); k++) {
                keys += std::max(ui::text_size(b.keys[k], Font::Semibold, ui::size::kSmall).x + px(14), px(30)) + (k > 0 ? px(8) : 0.0f);
            }
            ImGui::SetCursorScreenPos(ImGui::GetCursorScreenPos() + ImVec2(std::max(0.0f, px(kKeys) - keys), 0.0f));
            for (size_t k = 0; k < b.keys.size(); k++) {
                if (k > 0) {
                    ImGui::SameLine(0, px(8));
                }
                ui::keycap(b.keys[k]);
            }
        });
    }
}

void App::multi_card(size_t mode, float width) {
    const ui::Palette& p = ui::palette();
    const launcher::MultiMode& m = collection_->multi[mode];
    const std::string section = std::string("multi.") + m.key;
    std::string upper = m.title;
    std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    layout::label(upper.c_str());
    ui::text(m.detail, Font::Regular, ui::size::kDetail, p.secondary, width);
    ui::gap(12);
    Card card(width);
    bool first = true;
    for (size_t choice = 0; choice < m.choices.size(); choice++) {
        const launcher::MultiChoice& c = m.choices[choice];
        if (c.shown_with) {
            auto with = std::find_if(m.choices.begin(), m.choices.end(), [&](const launcher::MultiChoice& other) { return std::strcmp(other.key, c.shown_with) == 0; });
            if (with != m.choices.end() && multi_value(mode, static_cast<size_t>(with - m.choices.begin())) != c.shown_value) {
                continue;
            }
        }
        if (!first) {
            inset_separator(width);
        }
        first = false;
        ImGui::PushID(c.key);
        int chosen = multi_value(mode, choice);
        row(width, c.title, c.detail, 190.0f, 36.0f, [&] {
            if (ui::dropdown("##choice", c.choices, chosen, 190.0f)) {
                prefs_.set(section, c.key, std::to_string(chosen));
                prefs_.save();
            }
        });
        ImGui::PopID();
    }
    if (!first) {
        inset_separator(width);
    }
    int order = multi_shuffled(mode) ? 1 : 0;
    static const std::vector<std::string> kOrders = {"As in the sidebar", "Shuffled"};
    row(width, "Order of the games", "As the games are in the sidebar (drag them there to change it), or shuffled, anew each time round.", 190.0f, 36.0f, [&] {
        if (ui::dropdown("##order", kOrders, order, 190.0f)) {
            prefs_.set(section, "order", order ? "1" : "0");
            prefs_.save();
        }
    });
    card.end();
    if (!m.buttons.empty()) {
        ui::gap(24);
        layout::label("WHILE IT PLAYS");
        Card keys(width);
        multi_buttons(m, width, false);
        keys.end();
    }
    ui::gap(24);
    layout::label("GAMES");
    std::vector<size_t> games = multi_games(mode);
    size_t chosen_count = 0;
    if (games.empty()) {
        ui::text("None of your games has it yet: choose the ROM set of a game that does on the Games page.", Font::Regular, ui::size::kDetail, p.secondary, width);
    } else {
        Card list(width);
        for (size_t n = 0; n < games.size(); n++) {
            if (n > 0) {
                inset_separator(width);
            }
            bool on = multi_chosen(mode, games[n]);
            chosen_count += on;
            ImGui::PushID(slots_[games[n]]->id.c_str());
            row(width, slots_[games[n]]->name.c_str(), nullptr, 42.0f, 24.0f, [&] {
                if (ui::toggle("##on", on)) {
                    set_multi_chosen(mode, games[n], !on);
                }
            });
            ImGui::PopID();
        }
        list.end();
    }
    ui::gap(20);
    std::string start = std::string(multi_.mode == static_cast<int>(mode) ? "Playing…" : "Start") + "###start";
    if (ui::button(start.c_str(), Kind::Primary, 200.0f, multi_.mode < 0 && chosen_count > 0, 48.0f)) {
        start_multi(mode);
    }
    ui::gap(36);
}

// ---- the game file, chosen with a gamepad --------------------------------------------------

void App::open_browser(size_t which, bool folders) {
    browse_for_ = which;
    browse_folders_ = folders;
    browse_choice_ = -1;
    std::error_code error;
    std::string from = which < slots_.size() ? slots_[which]->file_path : std::string();
    if (from.empty()) {  // (a collection's: where another game's file is)
        for (const auto& one : slots_) {
            from = from.empty() ? one->file_path : from;
        }
    }
    std::filesystem::path start = from.empty() ? std::filesystem::path() : std::filesystem::u8path(from).parent_path();
    if (start.empty() || !std::filesystem::is_directory(start, error)) {
        const char* home = SDL_GetUserFolder(SDL_FOLDER_HOME);
        start = home ? std::filesystem::u8path(home) : std::filesystem::current_path(error);
    }
    list_folder(start);
    browse_open_ = true;
}

// The folders in a folder and the files the port's filter takes ("*", or endings: "zip;bin"), folders first.
void App::list_folder(const std::filesystem::path& folder) {
    std::vector<std::string> endings;
    const launcher::Description& about = browse_for_ < slots_.size() ? *slots_[browse_for_]->about : about_;
    std::string pattern = about.file_filter.pattern ? about.file_filter.pattern : "*";
    std::transform(pattern.begin(), pattern.end(), pattern.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    std::stringstream parts(pattern);
    for (std::string ending; std::getline(parts, ending, ';');) {
        endings.push_back(ending);
    }
    bool any = std::find(endings.begin(), endings.end(), "*") != endings.end();
    browse_folder_ = folder.lexically_normal();
    if (!browse_folder_.has_filename() && browse_folder_.has_parent_path() && browse_folder_ != browse_folder_.root_path()) {
        browse_folder_ = browse_folder_.parent_path();  // ("a/b/" is "a/b")
    }
    browse_entries_.clear();
    std::error_code error;
    std::filesystem::directory_iterator each(browse_folder_, std::filesystem::directory_options::skip_permission_denied, error);
    for (; !error && each != std::filesystem::directory_iterator(); each.increment(error)) {
        std::string name = each->path().filename().u8string();
        if (name.empty() || name[0] == '.') {
            continue;
        }
        std::error_code unreadable;
        bool is_folder = each->is_directory(unreadable);
        if (!is_folder && !any) {
            std::string ending = each->path().extension().u8string();
            std::transform(ending.begin(), ending.end(), ending.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (ending.empty() || std::find(endings.begin(), endings.end(), ending.substr(1)) == endings.end()) {
                continue;
            }
        }
        browse_entries_.push_back({name, is_folder});
    }
    auto lower = [](std::string text) {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return text;
    };
    std::sort(browse_entries_.begin(), browse_entries_.end(), [&](const BrowseEntry& a, const BrowseEntry& b) {
        return a.folder != b.folder ? a.folder : lower(a.name) < lower(b.name);
    });
    browse_moved_ = true;
}

void App::browser() {
    const ui::Palette& p = ui::palette();
    if (browse_open_) {
        ImGui::OpenPopup("##browse");
        browse_open_ = false;
    }
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImVec2 size(std::min(px(640), viewport->Size.x - px(48)), std::min(px(520), viewport->Size.y - px(48)));
    float inner = size.x - px(36);
    ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(px(18), px(18)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, px(14));
    if (ImGui::BeginPopupModal("##browse", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings)) {
        ui::text(browse_choice_ >= 0  ? "Choose the folder"
                 : browse_folders_    ? "Choose the folder your games are in"
                                      : "Choose the file",
                 Font::Semibold, 17.0f, p.text);
        ui::gap(4);
        std::string where = ui::fit_start(browse_folder_.u8string(), Font::Regular, ui::size::kDetail, inner);
        ui::text(where.c_str(), Font::Regular, ui::size::kDetail, p.secondary);
        ui::gap(12);
        bool up = browse_folder_.has_parent_path() && browse_folder_.parent_path() != browse_folder_;
        int chosen = -2;  // -1: the folder above
        ImGui::BeginChild("##list", ImVec2(inner, ImGui::GetContentRegionAvail().y - px(36 + 12)), ImGuiChildFlags_NavFlattened);
        bool moved = browse_moved_;
        browse_moved_ = false;
        if (moved) {
            ImGui::SetScrollY(0.0f);
        }
        float row = inner - px(14);
        if (up) {
            if (ui::list_item("..", false, row)) {
                chosen = -1;
            }
            if (moved) {
                ui::focus_item();
            }
        }
        // (only the rows in view are drawn: a folder of a full ROM collection has thousands of files)
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(browse_entries_.size()));
        if (moved && !up && !browse_entries_.empty()) {
            clipper.IncludeItemByIndex(0);
        }
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; i++) {
                const BrowseEntry& entry = browse_entries_[static_cast<size_t>(i)];
                ImGui::PushID(i);
                std::string label = ui::fit_start(entry.folder ? entry.name + "/" : entry.name, Font::Regular, ui::size::kBody, row - px(24));
                if (ui::list_item(label.c_str(), false, row)) {
                    chosen = i;
                }
                if (moved && !up && i == 0) {
                    ui::focus_item();
                }
                ImGui::PopID();
            }
        }
        if (browse_entries_.empty()) {
            ui::gap(8);
            ui::text("Nothing here to choose.", Font::Regular, ui::size::kBody, p.secondary);
        }
        ImGui::EndChild();
        ui::gap(12);
        bool close = ui::button("Cancel", Kind::Secondary, 110.0f) || ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
                     ImGui::IsKeyPressed(pad_back_key(), false);
        if (browse_folders_) {
            ImGui::SameLine(0.0f, px(10));
            if (ui::button("Use this folder", Kind::Primary, 160.0f)) {
                if (browse_choice_ >= 0) {
                    set_folder_choice(browse_for_, browse_choice_, browse_folder_.u8string());
                } else {
                    find_in(browse_folder_.u8string());
                }
                close = true;
            }
        }
        if (chosen == -1) {
            list_folder(browse_folder_.parent_path());
        } else if (chosen >= 0 && browse_entries_[static_cast<size_t>(chosen)].folder) {
            list_folder(browse_folder_ / std::filesystem::u8path(browse_entries_[static_cast<size_t>(chosen)].name));
        } else if (chosen >= 0 && browse_choice_ < 0) {  // (a file: not what a folder of the Sound card's takes)
            std::string path = (browse_folder_ / std::filesystem::u8path(browse_entries_[static_cast<size_t>(chosen)].name)).u8string();
            if (browse_for_ < slots_.size()) {
                use_game_file(browse_for_, path);
            } else {
                find_in(path);
            }
            close = true;
        }
        if (close) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2);
}

// Whose a setting is, the same in every place that says it: a game's own (amber, a cartridge) or every game's (the
// accent, a globe)
static ImU32 scope_own_color() {
    return IM_COL32(242, 177, 82, 255);
}

static ImU32 with_alpha(ImU32 colour, int alpha) {
    return (colour & ~IM_COL32_A_MASK) | (static_cast<ImU32>(alpha) << IM_COL32_A_SHIFT);
}

static void draw_scope_icon(ImDrawList* list, ImVec2 centre, float radius, ImU32 colour, bool every) {
    const float line = std::max(1.0f, ui::px(1.3f));
    if (every) {
        list->AddCircle(centre, radius, colour, 20, line);
        list->AddLine(centre - ImVec2(radius, 0), centre + ImVec2(radius, 0), colour, line);
        list->AddEllipse(centre, ImVec2(radius * 0.45f, radius), colour, 0.0f, 16, line);
    } else {
        const ImVec2 half(radius * 0.8f, radius);
        list->AddRect(centre - half, centre + half, colour, ui::px(1.5f), line);
        list->AddLine(centre + ImVec2(-half.x * 0.5f, -radius * 0.35f), centre + ImVec2(half.x * 0.5f, -radius * 0.35f), colour, line);
        list->AddLine(centre + ImVec2(-half.x * 0.5f, radius * 0.2f), centre + ImVec2(half.x * 0.5f, radius * 0.2f), colour, line);
    }
}

// ---- Features ----------------------------------------------------------------------------

void App::features_page(float width) {
    const ui::Palette& p = ui::palette();
    std::string intro = about_.features_intro
                            ? std::string(about_.features_intro)
                            : TrFormat("Pure plays the game exactly as it was {}. Enhanced turns on the improvements; or pick your own.",
                                       {Tr(about_.original)});
    if (collection_) {
        intro = TrFormat("For every game that has them. Pure plays each game exactly as it was {}. Enhanced turns on the improvements; or "
                         "pick your own. What only one game has is on that game's page.",
                         {Tr(about_.original)});
    }
    if (about_.launcher_features_only) {
        intro = TrFormat("Where every game starts: Pure plays it exactly as it was {}, Enhanced with the improvements. Everything else "
                         "is in the game's own menu (Esc, or the menu button), where it can be tried on the picture; what you change "
                         "there stays that way for that game.",
                         {Tr(about_.original)});
    }
    layout::heading(about_.features_name, intro.c_str(), width);
    if (features_loading_) {
        ui::gap(8);
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ui::spinner(at + ImVec2(px(8), px(8)), px(6.5f), p.accent);
        ImGui::SetCursorScreenPos(at + ImVec2(px(24), 0));
        ui::text(Tr("Loading game features…"), Font::Regular, ui::size::kDetail, p.secondary);
        ui::gap(6);
    }
    if (tabbed() && collection_) {
        // (whose these are: every game's, as the Library pane's EVERY GAME box says; a game's own are in its pane)
        int game_count = 0;
        for (size_t i = 0; i < slots_.size(); i++) {
            game_count += slots_[i]->has_program() && shown(i) ? 1 : 0;
        }
        ui::gap(14);
        ImDrawList* list = ImGui::GetWindowDrawList();
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float text_w = width - px(56);
        list->ChannelsSplit(2);
        list->ChannelsSetCurrent(1);
        draw_scope_icon(list, at + ImVec2(px(22), px(21)), px(6.5f), p.accent, true);
        ImGui::SetCursorScreenPos(at + ImVec2(px(40), px(13)));
        ui::text(Tr("For every game"), Font::Semibold, ui::size::kBody, p.text, text_w);
        ImGui::SetCursorScreenPos(ImVec2(at.x + px(40), ImGui::GetCursorScreenPos().y + px(2)));
        const std::string line = TrFormat("Everything on this page is shared by all {} games. A game's own settings are in the THIS GAME "
                                          "ONLY box beside it in the Library, and in its in-game menu.",
                                          {std::to_string(game_count)});
        ui::text(line.c_str(), Font::Regular, ui::size::kDetail, p.secondary, text_w);
        const ImVec2 end(at.x + width, ImGui::GetCursorScreenPos().y + px(13));
        list->ChannelsSetCurrent(0);
        list->AddRectFilled(at, end, with_alpha(p.accent, 20), px(12));
        list->AddRect(at, end, with_alpha(p.accent, 80), px(12), std::max(1.0f, px(1)));
        list->ChannelsMerge();
        ImGui::SetCursorScreenPos(ImVec2(at.x, end.y));
        ui::gap(12);
    }
    // (the search first, at the top of the page: above the cards and the preset, not under them)
    feature_search_box(width);
    ui::gap(20);
    ui_scale_card(width);
    if (tabbed() && collection_) {
#ifdef LAUNCHER_UPDATE_REPO
        if (!update_news()) {
            ui::gap(36);
        }
        update_card(width, true, true);  // (near the top, new version or not: below the features nobody saw it)
#endif
        language_card(width);  // (every game's: at the top, not below the features)
        startup_card(width);
    }
    ui::gap(24);

    if (about_.presets) {
        std::vector<std::string> labels = {TrFormat("Pure: as {}", {Tr(about_.original)}), "Enhanced: recommended", "Custom"};
        // (a collection's: the one every game has, or Custom where they differ)
        std::string preset;
        for (const auto& one : slots_) {
            if (!collection_ || one->has_program()) {
                std::string its = recomp::Preset(one->settings);
                preset = preset.empty() || preset == its ? its : "custom";
            }
            if (!collection_) {
                break;
            }
        }
        int index = 0;
        for (int i = 0; i < 3; i++) {
            if (preset == kPresetNames[i]) {
                index = i;
            }
        }
        if (ui::dropdown("##preset", labels, index, 280.0f)) {
            set_preset(kPresetNames[index]);
        }
        ui::gap(26);
    }

    if (!collection_) {
        Slot& one = slot();
        if (!one.features_error.empty()) {
            ui::text(one.features_error.c_str(), Font::Regular, ui::size::kBody, p.danger, width);
            return;
        }
        std::vector<int> values = recomp::FeatureValues(one.settings, one.features);
        std::vector<FeatureRow> rows;
        for (size_t i = 0; i < one.features.size(); i++) {
            if (!feature_shown(one, i)) {
                continue;
            }
            rows.push_back({&one.features[i], values[i], "", i, hidden_choices(one, i)});
        }
        own_shader_slots_ = {&one};
        feature_list(
            width, rows, "No optional features yet.", [&](const FeatureRow& feature, int value) { set_feature(one, feature.index, value); },
            [&](const FeatureRow& feature) { return recomp::MenuChoices(one.settings, one.features[feature.index]); },
            [&](const FeatureRow& feature, const std::vector<bool>& offered) { set_menu_choices(one, feature.index, offered); }, true,
            false);
        return;
    }
    // A collection's: each as the first game that has it has it (a note where the games differ, or not every
    // game has it)
    std::vector<std::vector<int>> values(slots_.size());
    for (size_t which = 0; which < slots_.size(); which++) {
        values[which] = recomp::FeatureValues(slots_[which]->settings, slots_[which]->features);
    }
    // (the games shown: with only the player's games, a feature none of them has is left out, and the notes name
    // theirs alone; what is chosen is still set for every game that has it)
    size_t here = 0;
    for (size_t which = 0; which < slots_.size(); which++) {
        here += shown(which);
    }
    std::vector<FeatureRow> rows;
    for (size_t i = 0; i < shared_.size(); i++) {
        const Shared& shared = shared_[i];
        if (!in_launcher(shared.info)) {
            continue;
        }
        std::vector<std::pair<size_t, size_t>> where;
        for (const auto& at : shared.where) {
            if (shown(at.first)) {
                where.push_back(at);
            }
        }
        if (where.empty()) {
            continue;
        }
        int value = values[where[0].first][where[0].second];
        bool differ = std::any_of(where.begin(), where.end(), [&](const auto& at) { return values[at.first][at.second] != value; });
        std::string note;
        if (where.size() < here) {
            // (the games named when there are a few, on either side; else only how many: a list of fifty names buried
            // the row)
            constexpr size_t kNamed = 3;
            std::vector<size_t> in, out;
            for (size_t which = 0; which < slots_.size(); which++) {
                if (shown(which)) {
                    (std::any_of(where.begin(), where.end(), [&](const auto& at) { return at.first == which; }) ? in : out).push_back(which);
                }
            }
            const auto list = [&](const std::vector<size_t>& games) {
                std::string names;
                for (size_t k = 0; k < games.size(); k++) {
                    names += (k == 0 ? "" : k + 1 == games.size() ? Tr(" and ") : ", ") + slots_[games[k]]->name;
                }
                return names;
            };
            note = in.size() <= kNamed    ? TrFormat("Only in {}.", {list(in)})
                   : out.size() <= kNamed ? TrFormat("Not in {}.", {list(out)})
                                          : TrFormat("In {} of the {} games.", {std::to_string(in.size()), std::to_string(here)});
        }
        if (differ) {
            note += std::string(note.empty() ? "" : " ") + Tr("Not the same in every game yet: what you choose here is.");
        }
        rows.push_back({&shared.info, value, note, i, hidden_choices(*slots_[where[0].first], where[0].second)});
    }
    // (the player's own shader preset: set for every game that has the feature, shown as the first has it)
    own_shader_slots_.clear();
    for (const Shared& shared : shared_) {
        if (own_shader_feature(shared.info)) {
            for (const auto& at : shared.where) {
                own_shader_slots_.push_back(slots_[at.first].get());
            }
        }
    }
    // (the menu's choices: as the first game that has the feature has them, and set for every one)
    feature_list(
        width, rows,
        about_.launcher_features_only ? ""
        : here < 2                    ? "With one game, its features are on its own page."
                                      : "The games have no features in common.",
        [&](const FeatureRow& feature, int value) { set_shared(feature.index, value); },
        [&](const FeatureRow& feature) {
            const auto& [which, index] = shared_[feature.index].where[0];
            return recomp::MenuChoices(slots_[which]->settings, slots_[which]->features[index]);
        },
        [&](const FeatureRow& feature, const std::vector<bool>& offered) {
            for (const auto& [which, index] : shared_[feature.index].where) {
                set_menu_choices(*slots_[which], index, offered);
            }
        },
        true, false);
}

// Under a kFeatureMenuChoices feature: how many of its choices the game's menu offers, and (opened) a switch for each
template <typename SetOffered>
void App::menu_choices(float width, const FeatureRow& feature, std::vector<bool> offered, SetOffered set_offered) {
    const std::vector<std::string>& choices = feature.info->choices;
    const int all = static_cast<int>(choices.size()) - 1;
    const int count = static_cast<int>(std::count(offered.begin() + 1, offered.end(), true));
    auto open = std::find(menu_choices_open_.begin(), menu_choices_open_.end(), feature.info->name);
    const bool is_open = open != menu_choices_open_.end();
    std::string label = count == all ? TrFormat("In the game's menu: all {}", {std::to_string(all)})
                                     : TrFormat("In the game's menu: {} of {}", {std::to_string(count), std::to_string(all)});
    inset_separator(width);
    ImGui::PushID("menu choices");
    row(width, label.c_str(), "The ones Left and Right go through in the game's own menu, for a shorter list there. Off always is.", 120.0f,
        36.0f, [&] {
            if (ui::button(is_open ? "Done" : "Choose", Kind::Secondary, 120.0f)) {
                if (is_open) {
                    menu_choices_open_.erase(open);
                } else {
                    menu_choices_open_.push_back(feature.info->name);
                }
            }
        });
    if (is_open) {
        for (int choice = 1; choice <= all; choice++) {
            inset_separator(width);
            ImGui::PushID(choice);
            const bool on = offered[static_cast<size_t>(choice)];
            row(width, choices[static_cast<size_t>(choice)].c_str(), "", 42.0f, 24.0f, [&] {
                if (ui::toggle("##offered", on)) {
                    offered[static_cast<size_t>(choice)] = !on;
                    set_offered(offered);
                }
            });
            ImGui::PopID();
        }
    }
    ImGui::PopID();
}

// The rows under their categories, narrowed by the search box: only those whose name, description, category or
// choices have every word typed (Ctrl+F or Cmd+F goes into it)
template <typename Set, typename Offered, typename SetOffered>
void App::feature_row(float width, const FeatureRow& feature, Set set, Offered offered, SetOffered set_offered) {
    const recomp::FeatureInfo& info = *feature.info;
    // (by its name and its place: two rows can have one name, a collection's Slowdown with each set of choices, and their
    // dropdowns would be one to ImGui, the second never opening)
    ImGui::PushID(info.name.c_str());
    ImGui::PushID(static_cast<int>(feature.index));
    // (in the player's language before anything is put after it: the whole is not in the tables)
    std::string detail = Tr(info.description);
    if (!feature.note.empty()) {
        detail += " " + feature.note;
    }
    if (own_shader_feature(info)) {
        detail += std::string(" ") + Tr("Your own presets: see Shaders folder below.");  // (its path is there, once)
    }
    if (!info.choices.empty() && (info.flags & recomp::kFeatureSlider)) {
        // A slider: the first choice at its right end (settings.h's kFeatureSlider)
        const int last = static_cast<int>(info.choices.size()) - 1;
        const int chosen = std::clamp(feature.value, 0, last);
        int at = last - chosen;
        row(width, info.title.c_str(), detail.c_str(), 240.0f, 24.0f, [&] {
            if (ui::slider("##slider", at, 0, last, 1, 240.0f, info.choices[static_cast<size_t>(chosen)].c_str())) {
                set(feature, last - at);
            }
        });
    } else if (info.choices.empty()) {
        bool on = feature.value != 0;
        row(width, info.title.c_str(), detail.c_str(), 42.0f, 24.0f, [&] {
            if (ui::toggle("##on", on)) {
                set(feature, on ? 0 : 1);
            }
        });
    } else {
        // One of several things: the first means off
        int chosen = feature.value;
        // (the choices the port leaves out are not listed, but for the one chosen now)
        std::vector<std::string> labels;
        std::vector<int> numbers;
        for (size_t c = 0; c < info.choices.size(); c++) {
            if (c >= feature.hidden.size() || !feature.hidden[c] || static_cast<int>(c) == chosen) {
                labels.push_back(info.choices[c]);
                numbers.push_back(static_cast<int>(c));
            }
        }
        int at = static_cast<int>(std::find(numbers.begin(), numbers.end(), chosen) - numbers.begin());
        row(width, info.title.c_str(), detail.c_str(), 190.0f, 36.0f, [&] {
            if (ui::dropdown("##choice", labels, at, 190.0f) && at >= 0 && at < static_cast<int>(numbers.size())) {
                set(feature, numbers[static_cast<size_t>(at)]);
            }
        });
        if (own_shader_feature(info)) {
            own_shader_rows(width, feature, [&](int value) { set(feature, value); });
        }
        if (info.flags & recomp::kFeatureMenuChoices) {
            menu_choices(width, feature, offered(feature), [&](const std::vector<bool>& to) { set_offered(feature, to); });
        }
    }
    ImGui::PopID();
    ImGui::PopID();
}

// ---- the player's own shader presets (own_shaders.h) ---------------------------------------

bool App::own_shader_feature(const recomp::FeatureInfo& info) const {
    const launcher::OwnShaders& own = about_.own_shaders;
    return own.feature && !own_shaders_.empty() && info.name == own.feature && own.choice > 0 &&
           own.choice < static_cast<int>(info.choices.size());
}

void App::set_own_shader(const std::string& name) {
    for (Slot* one : own_shader_slots_) {
        recomp::shaders::Choose(one->settings, name);
        one->settings.save();
    }
}

// Under the feature's row: Your own preset (the presets in the shared folder, built anew as it changes: chosen, the
// feature's own choice is chosen too), and the folder's row with its path and Open shaders folder
void App::own_shader_rows(float width, const FeatureRow& feature, const std::function<void(int)>& set_choice) {
    namespace shaders = recomp::shaders;
    const auto now = std::chrono::steady_clock::now();
    if (own_looked_ == std::chrono::steady_clock::time_point{} || now - own_looked_ > std::chrono::seconds(2)) {
        own_found_ = shaders::Scan(own_shaders_);
        own_looked_ = now;
    }
    const std::string chosen = own_shader_slots_.empty() ? std::string() : shaders::Chosen(own_shader_slots_.front()->settings);
    const shaders::Choices list = shaders::MakeChoices(own_found_, chosen);
    const bool differ = std::any_of(own_shader_slots_.begin(), own_shader_slots_.end(),
                                    [&](const Slot* one) { return shaders::Chosen(one->settings) != chosen; });
    ImGui::PushID("own shaders");
    inset_separator(width);
    std::string detail =
        own_found_.empty()
            ? Tr("None yet. Put a .slangp preset in the shaders folder below with the files it uses beside it (a RetroArch shader "
                 "pack can go in whole, in a folder of its own), and choose it here. Until then, Your own draws without one.")
            : Tr("What Your own draws with: a .slangp preset in the shaders folder below or a folder in it. Choosing one chooses Your "
                 "own. A game's own shaders folder, beside its settings, comes first in its menu, and its preset of the same name is "
                 "used instead.");
    if (differ) {
        detail += std::string(" ") + Tr("Not the same in every game yet: what you choose here is.");
    }
    int at = list.IndexOf(chosen);
    row(width, "Your own preset", detail.c_str(), 190.0f, 36.0f, [&] {
        if (ui::dropdown("##own preset", list.labels, at, 190.0f)) {
            set_own_shader(list.NameAt(at));
            if (feature.value != about_.own_shaders.choice) {
                set_choice(about_.own_shaders.choice);
            }
            own_looked_ = {};  // (looked at again)
        }
    });
    inset_separator(width);
#ifdef __ANDROID__
    // (no file manager reaches the app's own folder from the phone, and no import here: a computer over USB can)
    const std::string where =
        TrFormat("{}. One folder for every game, left alone by updates. On Android it is in the app's own storage: the phone's file "
                 "manager usually can't open it, a computer connected over USB usually can (Android/data). There is no import here yet.",
                 {own_shaders_.u8string()});
    row(width, "Shaders folder", where.c_str(), 0.0f, 0.0f, [] {});
#else
    const std::string where = TrFormat("{}. One folder for every game, left alone by updates.", {own_shaders_.u8string()});
    row(width, "Shaders folder", where.c_str(), 190.0f, 36.0f, [&] {
        if (ui::button("Open shaders folder", Kind::Secondary, 190.0f)) {
            std::error_code error;
            std::filesystem::create_directories(own_shaders_, error);  // (taken away since the launcher started)
            SDL_OpenURL(file_url(own_shaders_).c_str());
        }
    });
#endif
    ImGui::PopID();
}

// The box the Features page is narrowed by (feature_list's words), Ctrl+F or Cmd+F going into it
void App::feature_search_box(float width) {
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_F) || ImGui::IsKeyChordPressed(ImGuiMod_Super | ImGuiKey_F)) {
        focus_search_ = true;
    }
    if (focus_search_) {
        ImGui::SetKeyboardFocusHere();
        focus_search_ = false;
    }
    ui::search_box("##search", feature_search_, sizeof(feature_search_), "Search features", width / ui::scale());
}

template <typename Set, typename Offered, typename SetOffered>
void App::feature_list(float width, const std::vector<FeatureRow>& rows, const char* none, Set set, Offered offered, SetOffered set_offered,
                       bool whole, bool search_here) {
    const ui::Palette& p = ui::palette();
    if (rows.empty()) {
        ui::text(none, Font::Regular, ui::size::kBody, p.secondary, width);
        return;
    }
    // (`whole`: a page of features, with the search box and a heading for each category; else a few, as one card.
    // `search_here`: the box over the list; else it is drawn higher up, at the top of the page: features_page)
    if (whole && search_here) {
        feature_search_box(width);
    }
    std::vector<std::string> words;
    if (whole) {
        std::istringstream typed(lower(feature_search_));
        for (std::string word; typed >> word;) {
            words.push_back(word);
        }
    }
    std::vector<bool> shown(rows.size(), true);
    size_t matches = rows.size();
    if (!words.empty()) {
        matches = 0;
        for (size_t i = 0; i < rows.size(); i++) {
            const recomp::FeatureInfo& feature = *rows[i].info;
            std::string text = feature.title + "\n" + feature.description + "\n" + feature.category + "\n" + feature.name;
            for (const std::string& choice : feature.choices) {
                text += "\n" + choice;
            }
            text = lower(text);
            shown[i] = std::all_of(words.begin(), words.end(), [&](const std::string& word) { return text.find(word) != std::string::npos; });
            matches += shown[i];
        }
        ui::gap(8);
        std::string count = matches == 0 ? Tr("No features match.")
                                         : TrFormat("{} of {} features", {std::to_string(matches), std::to_string(rows.size())});
        ui::text(count.c_str(), Font::Regular, ui::size::kDetail, p.secondary);
    }
    if (whole) {
        ui::gap(20);
    }
    std::vector<std::string> categories;
    for (size_t i = 0; i < rows.size(); i++) {
        const std::string& category = rows[i].info->category;
        if (shown[i] && std::find(categories.begin(), categories.end(), category) == categories.end()) {
            categories.push_back(category);
        }
    }
    for (const std::string& category : categories) {
        std::string upper = category;
        std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        if (whole) {
            ui::text(upper.c_str(), Font::Semibold, ui::size::kDetail, p.secondary);
            ui::gap(10);
        }
        Card card(width);
        bool first = true;
        for (size_t i = 0; i < rows.size(); i++) {
            const recomp::FeatureInfo& feature = *rows[i].info;
            if (feature.category != category || !shown[i]) {
                continue;
            }
            if (!first) {
                inset_separator(width);
            }
            first = false;
            feature_row(width, rows[i], set, offered, set_offered);
        }
        card.end();
        ui::gap(24);
    }
}
// ---- Controllers -------------------------------------------------------------------------

namespace {

// A gamepad's button, trigger or stick as the page names it (SDL's own names are "a", "dpup", ...).
// A gamepad input as the player sees it. The four face buttons are kept by where they are (SDL's south, east, west,
// north: "a", "b", "x", "y" in settings.ini), but their letters are not the same on every gamepad: a Nintendo one has
// B at the bottom and A on the right, a PlayStation one shapes. Given the type of the player's gamepad they are named
// as it prints them; with none known (no gamepad connected, or one SDL cannot tell), every name and the place.
std::string pad_label(recomp::PadInput input, SDL_GamepadType type = SDL_GAMEPAD_TYPE_UNKNOWN) {
    static const char* const kPlaces[] = {"bottom", "right", "left", "top"};  // (south, east, west, north)
    if (input.button >= SDL_GAMEPAD_BUTTON_SOUTH && input.button <= SDL_GAMEPAD_BUTTON_NORTH && type != SDL_GAMEPAD_TYPE_UNKNOWN &&
        type != SDL_GAMEPAD_TYPE_STANDARD) {
        const char* name = nullptr;
        switch (SDL_GetGamepadButtonLabelForType(type, static_cast<SDL_GamepadButton>(input.button))) {
        case SDL_GAMEPAD_BUTTON_LABEL_A: name = "A"; break;
        case SDL_GAMEPAD_BUTTON_LABEL_B: name = "B"; break;
        case SDL_GAMEPAD_BUTTON_LABEL_X: name = "X"; break;
        case SDL_GAMEPAD_BUTTON_LABEL_Y: name = "Y"; break;
        case SDL_GAMEPAD_BUTTON_LABEL_CROSS: name = "Cross"; break;
        case SDL_GAMEPAD_BUTTON_LABEL_CIRCLE: name = "Circle"; break;
        case SDL_GAMEPAD_BUTTON_LABEL_SQUARE: name = "Square"; break;
        case SDL_GAMEPAD_BUTTON_LABEL_TRIANGLE: name = "Triangle"; break;
        default: break;
        }
        if (name) {
            return std::string(name) + " (" + kPlaces[input.button - SDL_GAMEPAD_BUTTON_SOUTH] + ")";
        }
    }
    static const struct {
        const char* name;
        const char* label;
    } kLabels[] = {
        {"a", "A / Cross (bottom)"},     {"b", "B / Circle (right)"},      {"x", "X / Square (left)"},      {"y", "Y / Triangle (top)"},
        {"leftshoulder", "Left shoulder"}, {"rightshoulder", "Right shoulder"}, {"lefttrigger", "Left trigger"}, {"righttrigger", "Right trigger"},
        {"dpup", "D-pad up"},            {"dpdown", "D-pad down"},         {"dpleft", "D-pad left"},        {"dpright", "D-pad right"},
        {"start", "Start"},              {"back", "Back / Select"},        {"guide", "Guide"},              {"leftstick", "Left stick click"},
        {"rightstick", "Right stick click"}, {"none", "Not set"},
    };
    if (const char* stick = recomp::StickInputTitle(input.axis)) {
        return stick;
    }
    std::string name = recomp::PadText(input);
    for (const auto& known : kLabels) {
        if (name == known.name) {
            return known.label;
        }
    }
    return name;
}

std::string key_label(SDL_Scancode key) {
    return key == SDL_SCANCODE_UNKNOWN ? "Not set" : recomp::KeyText(key);
}

}  // namespace

const recomp::BindTable& App::shared_table() const {
    return collection_ && collection_->bindings.count > 0 ? collection_->bindings : about_.bindings;
}

bool App::has_own_layout(size_t which) const {
    return collection_ && which < slots_.size() && slots_[which]->about->bindings.count > 0;
}

bool App::own_layout(size_t which) const {
    return has_own_layout(which) && prefs_.get("controls", slots_[which]->id) == "own";
}

// A game given a layout of its own starts from what every game has (each of its actions as the shared action of
// that name is, or as its own usual layout has it where there is none); one given back has every game's again
void App::set_own_layout(size_t which, bool own) {
    if (!has_own_layout(which) || own == own_layout(which)) {
        return;
    }
    Slot& one = *slots_[which];
    prefs_.set("controls", one.id, own ? "own" : "");
    prefs_.save();
    if (own) {
        const recomp::BindTable& table = one.about->bindings;
        const recomp::BindTable& shared = shared_table();
        recomp::Bindings& b = own_bindings_[which];
        b = recomp::DefaultBindings(table);
        for (int action = 0; action < table.count; action++) {
            for (int other = 0; other < shared.count; other++) {
                if (std::strcmp(table.actions[action].name, shared.actions[other].name) == 0) {
                    for (int player = 0; player < table.players && player < shared.players; player++) {
                        b.key[player][action] = bindings_.key[player][other];
                        b.pad[player][action] = bindings_.pad[player][other];
                    }
                }
            }
        }
        write_bindings(one, table, b);
    } else {
        write_bindings(one, shared_table(), bindings_);
    }
}

const recomp::BindTable& App::bind_table() const {
    return bind_slot_ >= 0 && own_layout(static_cast<size_t>(bind_slot_)) ? slots_[static_cast<size_t>(bind_slot_)]->about->bindings : shared_table();
}

recomp::Bindings& App::bind_layout() {
    return bind_slot_ >= 0 && own_layout(static_cast<size_t>(bind_slot_)) ? own_bindings_[static_cast<size_t>(bind_slot_)] : bindings_;
}

// One game's settings.ini given a layout (a game's own: what the shared table has that it has not got is "none",
// so that the game, which reads the shared table, has only these)
void App::write_bindings(Slot& slot, const recomp::BindTable& table, const recomp::Bindings& bindings) {
    const recomp::BindTable& shared = shared_table();
    for (int player = 0; player < shared.players; player++) {
        for (int other = 0; collection_ && &table != &shared && other < shared.count; other++) {
            slot.settings.set(recomp::BindingSection(false, player), shared.actions[other].name, "none");
            slot.settings.set(recomp::BindingSection(true, player), shared.actions[other].name, "none");
        }
    }
    for (int player = 0; player < table.players; player++) {
        for (int action = 0; action < table.count; action++) {
            slot.settings.set(recomp::BindingSection(false, player), table.actions[action].name, recomp::KeyText(bindings.key[player][action]));
            slot.settings.set(recomp::BindingSection(true, player), table.actions[action].name, recomp::PadText(bindings.pad[player][action]));
        }
    }
    slot.settings.save();
}

// The layout the Controllers page shows, kept: every game's (a collection's: in each game's settings.ini, but
// those given their own), or one game's own
// A game's menu can set its buttons (button_panel.h's Set up buttons), in its own settings.ini: what it left there is the
// layout now, the Controllers page's, and (a collection's shared one) every other game's too
void App::bindings_after_game(size_t which) {
    Slot& one = *slots_[which];
    if (own_layout(which)) {
        own_bindings_[which] = recomp::LoadBindings(one.settings.path().u8string(), one.about->bindings);
        return;
    }
    const recomp::BindTable& table = shared_table();
    const recomp::Bindings now = recomp::LoadBindings(one.settings.path().u8string(), table);
    bool same = true;
    for (int player = 0; player < table.players && same; player++) {
        for (int action = 0; action < table.count && same; action++) {
            same = now.key[player][action] == bindings_.key[player][action] && now.pad[player][action] == bindings_.pad[player][action];
        }
    }
    if (same) {
        return;
    }
    bindings_ = now;
    for (size_t other = 0; other < slots_.size(); other++) {
        if (other != which && !own_layout(other)) {
            write_bindings(*slots_[other], table, bindings_);
        }
    }
}

void App::save_bindings() {
    if (bind_slot_ >= 0 && own_layout(static_cast<size_t>(bind_slot_))) {
        write_bindings(*slots_[static_cast<size_t>(bind_slot_)], bind_table(), bind_layout());
        return;
    }
    for (size_t which = 0; which < slots_.size(); which++) {
        if (!own_layout(which)) {
            write_bindings(*slots_[which], shared_table(), bindings_);
        }
    }
}

// A key or a gamepad input is given to an action. Whatever had it before gets what the action had (for the
// same player: the two change places), so nothing is ever on two actions. A key is one player's only.
void App::bind(int player, bool gamepad, int action, SDL_Scancode key, recomp::PadInput input) {
    const recomp::BindTable& table = bind_table();
    recomp::Bindings& b = bind_layout();
    if (gamepad) {
        recomp::PadInput was = b.pad[player][action];
        for (int other = 0; other < table.count; other++) {
            if (other != action && input != recomp::PadInput{} && b.pad[player][other] == input) {
                b.pad[player][other] = was;
            }
        }
        b.pad[player][action] = input;
    } else {
        SDL_Scancode was = b.key[player][action];
        for (int who = 0; who < table.players; who++) {
            for (int other = 0; other < table.count; other++) {
                if ((who != player || other != action) && key != SDL_SCANCODE_UNKNOWN && b.key[who][other] == key) {
                    b.key[who][other] = who == player ? was : SDL_SCANCODE_UNKNOWN;
                }
            }
        }
        b.key[player][action] = key;
    }
    save_bindings();
}

// While an action waits to be given a key or a button: the next one pressed is it. Escape leaves things as
// they were; Backspace or Delete leaves the action with nothing.
bool App::capture(const SDL_Event& event) {
    if (event.type == SDL_EVENT_KEY_DOWN) {
        SDL_Scancode key = event.key.scancode;
        if (event.key.repeat) {
            return true;  // (the key that pressed the button here, still held: not the key for it)
        }
        if (key == SDL_SCANCODE_BACKSPACE || key == SDL_SCANCODE_DELETE) {
            bind(bind_player_, capture_gamepad_, capture_action_, SDL_SCANCODE_UNKNOWN, {});
        } else if (key != SDL_SCANCODE_ESCAPE && !capture_gamepad_) {
            bind(bind_player_, false, capture_action_, key, {});
        } else if (key != SDL_SCANCODE_ESCAPE) {
            return true;  // (a key while a gamepad's button is waited for: nothing)
        }
        capture_action_ = -1;
        return true;
    }
    // (a key let go is ImGui's to hear: it may be the Enter or Space that pressed the button here)
    if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        // The button for the action; or, while a key is waited for, any button leaves things as they were
        // (a player with only a gamepad has no Esc). Until it is let go it does nothing else.
        if (capture_gamepad_) {
            bind(bind_player_, true, capture_action_, SDL_SCANCODE_UNKNOWN, {event.gbutton.button, -1});
        }
        capture_action_ = -1;
        nav_hold_ = true;
        return true;
    }
    // A stick pushed one way is taken as a button is. But the left stick pushed the way waited for (an arcade stick's
    // lever, read as it) moves that direction already: said so, and left as it was, so the d-pad goes on working (bindings.h)
    if (capture_gamepad_ && event.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && recomp::StickAxis(event.gaxis.axis)) {
        const int way = capture_sticks_.Event(event.gaxis);
        if (way < 0) {
            return false;
        }
        if (recomp::StickMovesAlready(bind_layout(), bind_table(), bind_player_, capture_action_, way)) {
            bind_note_ = std::string(Tr("The left stick moves this direction already: nothing to set.")) + " " +
                         Tr("To make a lever the d-pad, use Set up buttons above.");
            bind_note_action_ = capture_action_;
        } else {
            bind(bind_player_, true, capture_action_, SDL_SCANCODE_UNKNOWN, {-1, way});
        }
        capture_action_ = -1;
        nav_hold_ = true;
        return true;
    }
    if (capture_gamepad_ && event.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && event.gaxis.value > recomp::kTriggerPressed &&
        (event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || event.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER)) {
        bind(bind_player_, true, capture_action_, SDL_SCANCODE_UNKNOWN, {-1, event.gaxis.axis});
        capture_action_ = -1;
        nav_hold_ = true;
        return true;
    }
    return false;
}

// A gamepad made a player's (or nobody's, or automatic), in every game's settings.ini. Another one chosen for the
// same player before goes back to automatic, so a player is never given two.
void App::choose_pad_player(const std::string& identity, int player) {
    for (auto& [other, theirs] : pad_choices_.player) {
        if (player >= 0 && other != identity && theirs == player) {
            theirs = recomp::kPadAuto;
        }
    }
    pad_choices_.player[identity] = player;
    for (const auto& slot : slots_) {
        for (const auto& [other, theirs] : pad_choices_.player) {
            slot->settings.set(recomp::kPadPlayersSection, other, recomp::PadChoiceText(theirs));
        }
        slot->settings.save();
    }
}

void App::controllers_page(float width) {
    const ui::Palette& p = ui::palette();
    const int players = shared_table().count > 0 ? shared_table().players : 0;
#ifdef __ANDROID__
    // (no keyboard to speak of)
    layout::heading("Controllers",
                    players > 0 ? "Gamepads show up here when connected; press buttons and move the sticks to check they work, and choose which "
                                  "player each one is."
                                : "Gamepads show up here when connected; press buttons and move the sticks to check they work.",
                    width);
#else
    layout::heading("Controllers",
                    players > 0 ? "The keyboard always works. Gamepads show up here when connected; press buttons and move the sticks to check they "
                                  "work, and choose which player each one is."
                                : "The keyboard always works. Gamepads show up here when connected; press buttons and move the sticks to check they work.",
                    width);
#endif

    int count = 0;
    SDL_JoystickID* pads = SDL_GetGamepads(&count);
    int whose[recomp::kBindMaxPlayers];  // (each player's, as the game will give them out)
    recomp::AssignPads(pad_choices_, pads, count, players, whose);
    ui::text("CONNECTED", Font::Semibold, ui::size::kDetail, p.secondary);
    ui::gap(10);
    Card card(width);
    if (count == 0) {
        row(width, "No controllers connected", "", 0.0f, 0.0f, [] {});
    }
    // (the choices: Automatic, Player 1 to the last, Not used)
    std::vector<std::string> choices = {Tr("Automatic")};
    for (int player = 0; player < players; player++) {
        choices.push_back(Tr("Player " + std::to_string(player + 1)));
    }
    choices.push_back(Tr("Not used"));
    for (int i = 0; i < count && i < 8; i++) {
        if (i > 0) {
            inset_separator(width);
        }
        const char* name = SDL_GetGamepadNameForID(pads[i]);
        std::string slot = Tr("Controller " + std::to_string(i + 1));
        if (players > 0) {
            int plays = -1;
            for (int player = 0; player < players; player++) {
                plays = whose[player] == i ? player : plays;
            }
            slot += "  ·  ";
            slot += plays >= 0 ? Tr("Player " + std::to_string(plays + 1)) : Tr("plays nothing");
        }
        // (a button held on it says so, to tell two of the same gamepad apart)
        if (std::find(opened_pads_.begin(), opened_pads_.end(), pads[i]) == opened_pads_.end() && SDL_OpenGamepad(pads[i])) {
            opened_pads_.push_back(pads[i]);  // (stays open while the launcher runs)
        }
        if (SDL_Gamepad* open = SDL_GetGamepadFromID(pads[i])) {
            bool held = false;
            for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT && !held; b++) {
                held = SDL_GetGamepadButton(open, static_cast<SDL_GamepadButton>(b));
            }
            slot += held ? std::string("  ·  ") + Tr("button pressed") : "";  // (kept live by the gamepad's own events)
        }
        ImGui::PushID(i);
        const float control = players > 0 ? 300.0f : 110.0f;
        row(width, name ? name : "?", slot.c_str(), control, 36.0f, [&] {
            if (players > 0) {
                const std::string identity = recomp::PadIdentity(pads[i]);
                const int chosen = pad_choices_.of(identity);
                int index = chosen == recomp::kPadNobody ? players + 1 : chosen >= 0 && chosen < players ? chosen + 1 : 0;
                if (ui::dropdown("##player", choices, index, 180.0f)) {
                    choose_pad_player(identity, index == 0 ? recomp::kPadAuto : index > players ? recomp::kPadNobody : index - 1);
                }
                ImGui::SameLine(0.0f, px(10));
            }
            // (Test: the test below is this gamepad's, and its buttons move nothing else until it stops; Stop test: it stops)
            const bool testing = testing_pad_ == pads[i];
            if (ui::button(testing ? "Stop test" : "Test", testing ? Kind::Primary : Kind::Secondary, 110.0f)) {
                selected_pad_ = i;
                testing_pad_ = testing ? 0 : pads[i];
                test_back_since_ = 0;
            }
        });
        // (Set up buttons: each direction and button pressed in turn, for a controller whose buttons do the wrong things)
        inset_separator(width);
        const bool setting_up = pad_setup_on_ && pad_setup_.id() == pads[i];
        if (setting_up) {
            pad_setup_shown_ = true;
            const std::string asking = std::string(Tr("Press")) + ": " + Tr(pad_setup_.asking());
            const std::string detail = std::string(Tr("Step")) + " " + std::to_string(pad_setup_.step() + 1) + "/" + std::to_string(recomp::kPadStepCount) +
                                       "  ·  " + Tr("Esc cancels, Space skips; or wait 10 seconds.");
            row(width, asking.c_str(), detail.c_str(), 230.0f, 36.0f, [&] {
                if (ui::button("Skip", Kind::Primary, 110.0f)) {
                    pad_setup_.Skip();
                    pad_setup_since_ = SDL_GetTicks();
                    if (pad_setup_.done()) {
                        end_pad_setup(true);
                    }
                }
                ImGui::SameLine(0.0f, px(10));
                if (ui::button("Cancel", Kind::Secondary, 110.0f)) {
                    end_pad_setup(false);
                }
            });
        } else {
            const bool saved = has_saved_pad_mapping(pads[i]);
            const std::string note = pad_setup_note_pad_ == pads[i] && !pad_setup_note_.empty() ? Tr(pad_setup_note_) : "";
            row(width, "Set up buttons",
                note.empty() ? "Press each direction and button of this controller in turn, if its buttons do the wrong things."
                             : note.c_str(),
                saved ? 330.0f : 150.0f, 36.0f, [&] {
                    if (saved) {
                        if (ui::button("Reset to default", Kind::Secondary, 170.0f)) {
                            reset_pad_setup(pads[i]);
                        }
                        ImGui::SameLine(0.0f, px(10));
                    }
                    if (ui::button("Set up", Kind::Secondary, 150.0f)) {
                        begin_pad_setup(pads[i]);
                    }
                });
        }
        ImGui::PopID();
    }
    card.end();
    if (players > 0 && count > 0) {
        ui::gap(8);
        ui::text("Automatic: the first player without a gamepad, in the order they were connected. Not used: it plays nothing (a Steam "
                 "Deck's own controls, say, so two gamepads plugged into it play each other).",
                 Font::Regular, ui::size::kDetail, p.secondary, width);
    }
    ui::gap(24);

    // (the face buttons in Buttons are named as the gamepad of the player shown prints them: theirs, or the first one
    // connected when they have none)
    const int bind_pad = bind_player_ >= 0 && bind_player_ < players && whose[bind_player_] >= 0 ? whose[bind_player_] : 0;
    const SDL_GamepadType bind_type = bind_pad < count ? SDL_GetGamepadTypeForID(pads[bind_pad]) : SDL_GAMEPAD_TYPE_UNKNOWN;

    // (each key and button: right after Connected, where a gamepad is set up, before its test)
    if (bind_slot_ >= static_cast<int>(slots_.size()) || (bind_slot_ >= 0 && !slots_[static_cast<size_t>(bind_slot_)]->has_program())) {
        bind_slot_ = -1;
    }
    if (shared_table().count > 0) {
        // Every gamepad is opened (and stays open while the launcher runs), so that its buttons are heard
        // when one is being chosen below.
        {
            int all = 0;
            SDL_JoystickID* ids = SDL_GetGamepads(&all);
            for (int i = 0; i < all; i++) {
                if (std::find(opened_pads_.begin(), opened_pads_.end(), ids[i]) == opened_pads_.end() && SDL_OpenGamepad(ids[i])) {
                    opened_pads_.push_back(ids[i]);
                }
            }
            SDL_free(ids);
        }

        // What each key and button does (bindings.h; the game reads the same settings.ini).
        ui::text("BUTTONS", Font::Semibold, ui::size::kDetail, p.secondary);
        ui::gap(10);
        // A collection's: every game's layout, or a game's, which may be one of its own
        std::vector<size_t> own_able;
        for (size_t which : order_) {
            if (has_own_layout(which) && shown(which)) {
                own_able.push_back(which);
            }
        }
        if (bind_slot_ >= 0 && !shown(static_cast<size_t>(bind_slot_))) {
            bind_slot_ = -1;  // (a game left out since)
        }
        if (!own_able.empty()) {
            Card games(width);
            std::vector<std::string> labels = {"Every game"};
            int index = 0;
            for (size_t i = 0; i < own_able.size(); i++) {
                labels.push_back(own_layout(own_able[i]) ? TrFormat("{}  (its own)", {slots_[own_able[i]]->name}) : slots_[own_able[i]]->name);
                index = bind_slot_ == static_cast<int>(own_able[i]) ? static_cast<int>(i) + 1 : index;
            }
            row(width, "Layout for", "Every game has the same keys and buttons, unless it is given a layout of its own.", 280.0f, 36.0f, [&] {
                if (ui::dropdown("##layout-for", labels, index, 280.0f)) {
                    bind_slot_ = index == 0 ? -1 : static_cast<int>(own_able[static_cast<size_t>(index - 1)]);
                    capture_action_ = -1;
                }
            });
            if (bind_slot_ >= 0) {
                const size_t which = static_cast<size_t>(bind_slot_);
                const bool own = own_layout(which);
                inset_separator(width);
                row(width, "Its own layout",
                    own ? "This game has keys and buttons of its own, with its own names for its buttons. Off: every game's again."
                        : "Off: this game has every game's layout (Every game, above). On: keys and buttons of its own, starting as every game's are.",
                    42.0f, 24.0f, [&] {
                        if (ui::toggle("##own-layout", own)) {
                            set_own_layout(which, !own);
                            capture_action_ = -1;
                        }
                    });
            }
            games.end();
            ui::gap(10);
        }
        // (a game with every game's layout: only its switch; the buttons are every game's, set there)
        if (bind_slot_ < 0 || own_layout(static_cast<size_t>(bind_slot_))) {
            const recomp::BindTable& table = bind_table();
            recomp::Bindings& layout_shown = bind_layout();
            bind_player_ = std::min(bind_player_, table.players - 1);
            if (capture_action_ >= 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                capture_action_ = -1;  // (a click anywhere: not waiting any more; on another button, waiting for that one)
            }
            for (int player = 0; table.players > 1 && player < table.players; player++) {
                if (player > 0) {
                    ImGui::SameLine(0.0f, px(8));
                }
                std::string label = "Player " + std::to_string(player + 1);
                if (ui::button(label.c_str(), bind_player_ == player ? Kind::Primary : Kind::Secondary, 110.0f)) {
                    bind_player_ = player;
                    capture_action_ = -1;
                }
            }
            if (table.players > 1) {
                ImGui::SameLine(0.0f, px(8));
            }
            if (ui::button("Back to the usual layout", Kind::Ghost, 200.0f)) {
                recomp::Bindings usual = recomp::DefaultBindings(table);
                for (int action = 0; action < table.count; action++) {
                    layout_shown.key[bind_player_][action] = usual.key[bind_player_][action];
                    layout_shown.pad[bind_player_][action] = usual.pad[bind_player_][action];
                }
                // (a key the usual layout gives this player is taken from the others)
                for (int who = 0; who < table.players; who++) {
                    for (int action = 0; who != bind_player_ && action < table.count; action++) {
                        for (int other = 0; other < table.count; other++) {
                            SDL_Scancode& theirs = layout_shown.key[who][other];
                            if (theirs != SDL_SCANCODE_UNKNOWN && theirs == layout_shown.key[bind_player_][action]) {
                                theirs = SDL_SCANCODE_UNKNOWN;
                            }
                        }
                    }
                }
                capture_action_ = -1;
                save_bindings();
            }
#ifdef __ANDROID__
            constexpr bool kKeys = false;  // (a phone has no keyboard to give keys: only the gamepad's buttons are chosen here)
#else
            constexpr bool kKeys = true;
#endif
            // Every key of this player's taken off (Not set), the gamepad's left as it is: a player who plays on a
            // gamepad, and types in the chat or the lobby, throws no punches doing it
            if (kKeys) {
                ImGui::SameLine(0.0f, px(8));
                if (ui::button("Clear keyboard", Kind::Ghost, 150.0f)) {
                    for (int action = 0; action < table.count; action++) {
                        layout_shown.key[bind_player_][action] = SDL_SCANCODE_UNKNOWN;
                    }
                    capture_action_ = -1;
                    save_bindings();
                }
            }
            ui::gap(10);
            constexpr float kChip = 170.0f, kChipGap = 10.0f;
            constexpr float kChips = kKeys ? kChip * 2 + kChipGap : kChip;
            Card buttons(width);
            const std::string whose = "Player " + std::to_string(bind_player_ + 1);
            const std::string what = !kKeys ? TrFormat("Player {}'s gamepad (Connected, above). Click a button here, then press the button for it.",
                                                       {std::to_string(bind_player_ + 1)})
                                     : TrFormat("The keyboard and player {}'s gamepad (Connected, above). Click a button here, then press the key or "
                                              "the gamepad button for it.",
                                              {std::to_string(bind_player_ + 1)});
            row(width, table.players < 2 ? "Buttons" : whose.c_str(),
                table.players < 2 ? (kKeys ? "The keyboard and the gamepad. Click a button here, then press the key or the gamepad button for it."
                                          : "Your gamepad. Click a button here, then press the button for it.")
                                  : what.c_str(),
                kChips, 18.0f, [&] {
                    ImVec2 at = ImGui::GetCursorScreenPos();
                    if (kKeys) {
                        ui::text("Keyboard", Font::Semibold, ui::size::kDetail, p.secondary);
                    }
                    ImGui::SetCursorScreenPos(at + ImVec2(kKeys ? px(kChip + kChipGap) : 0.0f, 0));
                    ui::text("Gamepad", Font::Semibold, ui::size::kDetail, p.secondary);
                });
            for (int action = 0; action < table.count; action++) {
                inset_separator(width);
                ImGui::PushID(action);
                // (said where the player looks, by the control that was pressed for: it is left as it was, with no other sign)
                row(width, table.actions[action].title, bind_note_action_ == action ? bind_note_.c_str() : "", kChips, 34.0f, [&] {
                    ImVec2 at = ImGui::GetCursorScreenPos();
                    for (int gamepad = kKeys ? 0 : 1; gamepad < 2; gamepad++) {
                        bool waiting = capture_action_ == action && capture_gamepad_ == (gamepad != 0);
                        std::string label = waiting ? (gamepad ? "Press a button..." : "Press a key...")
                                            : gamepad ? pad_label(layout_shown.pad[bind_player_][action], bind_type)
                                                      : key_label(layout_shown.key[bind_player_][action]);
                        ImRect rect;
                        ImGui::SetCursorScreenPos(at + ImVec2(gamepad && kKeys ? px(kChip + kChipGap) : 0.0f, 0));
                        if (ui::key_chip(gamepad ? "##pad" : "##key", label.c_str(), waiting, kChip, rect)) {
                            capture_action_ = action;
                            capture_gamepad_ = gamepad != 0;
                            capture_sticks_.Begin();
                            bind_note_.clear();
                            bind_note_action_ = -1;
                        }
                    }
                });
                ImGui::PopID();
            }
            buttons.end();
            ui::gap(8);
            ui::text(kKeys ? "While a button waits: Esc leaves it as it was, Backspace leaves it with nothing. Giving a key or a button that is in use "
                             "swaps the two. Clear keyboard leaves every key of this player's Not set. A gamepad's left stick works as the "
                             "directions, but for a way of it given to something else."
                           : "While a button waits: Back on the phone leaves it as it was. Giving a button that is in use swaps the two. A gamepad's "
                             "left stick works as the directions, but for a way of it given to something else.",
                     Font::Regular, ui::size::kDetail, p.secondary, width);
            ui::gap(24);
            if (capture_action_ >= 0) {
                ui::request_frames(2);
            }
        } else {
            ui::gap(14);
        }
    }

    if (count > 0) {
        int index = std::min(selected_pad_, count - 1);
        SDL_Gamepad* pad = SDL_OpenGamepad(pads[index]);  // stays open while the launcher runs
        if (pad) {
            ui::text("TEST", Font::Semibold, ui::size::kDetail, p.secondary);
            ui::gap(10);
            Card test(width);
            const bool testing = testing_pad_ == pads[index];
            test_shown_ = test_shown_ || testing;
            row(width, SDL_GetGamepadNameForID(pads[index]) ? SDL_GetGamepadNameForID(pads[index]) : "?",
                testing ? "Being tested: its buttons only show here, and move nothing else. Hold B (Circle) for a second to stop."
                        : "Press Test (above) to try every button without moving around the launcher.",
                0.0f, 0.0f, [] {});
            inset_separator(width);
            std::string pressed;
            for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT; b++) {
                if (SDL_GetGamepadButton(pad, static_cast<SDL_GamepadButton>(b))) {
                    pressed += pressed.empty() ? "" : "  ";
                    pressed += Tr(pad_label({b, -1}, SDL_GetGamepadType(pad)));
                }
            }
            // (a trigger is pressed where a game counts it pressed: past halfway, as bindings.h's kTriggerPressed)
            for (const SDL_GamepadAxis trigger : {SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER}) {
                if (SDL_GetGamepadAxis(pad, trigger) > recomp::kTriggerPressed) {
                    pressed += pressed.empty() ? "" : "  ";
                    pressed += SDL_GetGamepadStringForAxis(trigger);
                }
            }
            row(width, "Buttons", pressed.empty() ? "(press any button)" : pressed.c_str(), 0.0f, 0.0f, [] {});
            inset_separator(width);
            auto axis = [&](SDL_GamepadAxis a) { return static_cast<float>(SDL_GetGamepadAxis(pad, a)) / 32767.0f; };
            char triggers[64];
            std::snprintf(triggers, sizeof triggers, "left %.2f   right %.2f", axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER), axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER));
            row(width, "Triggers", triggers, 0.0f, 0.0f, [] {});
            inset_separator(width);
            char sticks[128];
            std::snprintf(sticks, sizeof sticks, "left %+.2f %+.2f   right %+.2f %+.2f", axis(SDL_GAMEPAD_AXIS_LEFTX), axis(SDL_GAMEPAD_AXIS_LEFTY),
                          axis(SDL_GAMEPAD_AXIS_RIGHTX), axis(SDL_GAMEPAD_AXIS_RIGHTY));
            row(width, "Sticks", sticks, 0.0f, 0.0f, [] {});
            test.end();
            ui::gap(24);  // (the readings kept live by the gamepad's own events, each of which draws frames: main.cpp)
        }
    }
    SDL_free(pads);

    // Which of a gamepad's buttons open the in-game menu (menu_buttons.h), in every game: Start and Select together
    // always do (Steam often takes Guide), and the keyboard's Esc and F1 are not this choice's
    ui::text("IN-GAME MENU", Font::Semibold, ui::size::kDetail, p.secondary);
    ui::gap(10);
    {
        Card menu(width);
        std::vector<std::string> names;
        int index = 0;
        const recomp::MenuButtons chosen = chosen_menu_buttons(prefs_);
        for (const recomp::MenuButtonsChoice& choice : recomp::kMenuButtonsChoices) {
            index = choice.value == chosen ? static_cast<int>(names.size()) : index;
            names.push_back(choice.name);
        }
        row(width, "Menu button",
#ifdef __ANDROID__
            "The gamepad buttons that open the in-game menu. Start and Select together always do; so do the Menu button on the touch controls and the phone's Back key.",
#else
            "The gamepad buttons that open the in-game menu. Start and Select together always do; Esc and F1 on the keyboard too. "
            "Any other key or button can as well: give one to Open the menu above.",
#endif
            300.0f, 36.0f, [&] {
                if (ui::dropdown("##menu-button", names, index, 300.0f)) {
                    prefs_.set("launcher", "menu_button", recomp::kMenuButtonsChoices[static_cast<size_t>(index)].key);
                    prefs_.save();
                    use_menu_buttons(prefs_);
                }
            });
        inset_separator(width);
        // (on, as it always was; off for an arcade cabinet's encoder that gives two of the game's buttons as LB and RB)
        const bool tabs = shoulder_tabs(prefs_);
        row(width, "Shoulder buttons change tabs",
            "LB and RB go to the tab before or after, here and in the in-game menu. Switch it off if your stick or "
            "cabinet has game buttons wired as LB and RB. Q and E on the keyboard always do.",
            42.0f, 24.0f, [&] {
                if (ui::toggle("##menu-tabs", tabs)) {
                    prefs_.set("launcher", "menu_tabs", tabs ? "0" : "1");
                    prefs_.save();
                    use_menu_buttons(prefs_);
                }
            });
        inset_separator(width);
        // (for a player used to Nintendo's games, where the right button is A and confirms)
        const bool east = confirm_east(prefs_);
        row(width, "Right face button confirms",
            "In the menus (here and in the game) the right face button chooses and the bottom one goes back, as in "
            "Nintendo's games. Off: the bottom one chooses, as on Xbox and PlayStation. The game's own buttons are "
            "set above.",
            42.0f, 24.0f, [&] {
                if (ui::toggle("##menu-confirm", east)) {
                    prefs_.set("launcher", "menu_confirm", east ? "south" : "east");
                    prefs_.save();
                    use_menu_buttons(prefs_);
                }
            });
#ifndef __ANDROID__
        inset_separator(width);
        // (for an arcade cabinet or a TV: no pointer over the game, even when a mouse is knocked; idle_cursor.h)
        const bool hide = prefs_.get("launcher", "hide_pointer") == "1";
        row(width, "Hide the mouse pointer",
            "In the game the pointer stays hidden even when the mouse moves, and shows only while the in-game menu is "
            "open. Off: it hides after two seconds still and comes back when the mouse moves.",
            42.0f, 24.0f, [&] {
                if (ui::toggle("##hide-pointer", hide)) {
                    prefs_.set("launcher", "hide_pointer", hide ? "0" : "1");
                    prefs_.save();
                    use_menu_buttons(prefs_);
                }
            });
#endif
        menu.end();
    }
    ui::gap(24);
    controller_features_card(width);

    if (!about_.controls.empty()) {
        ui::text(about_.controls_heading, Font::Semibold, ui::size::kDetail, p.secondary);
        ui::gap(10);
        Card layout(width);
        bool first = true;
        for (const launcher::InfoRow& info : about_.controls) {
            if (!first) {
                inset_separator(width);
            }
            first = false;
            row(width, info.label, info.text, 0.0f, 0.0f, [] {});
        }
        layout.end();
    }
}

// ---- The Tabs layout (Description::layout) ------------------------------------------------------------

// The tabs: a collection's fixed pages (Games, Online, Settings, Controllers, Multi game, Tools), a port's every page
int App::tab_count() const {
    return collection_ ? fixed_pages() : page_count();
}

// Along the top: the launcher's name, the tabs (LB and RB between them, a game's page being the Library tab's)
SDL_Texture* App::icon_texture() {
    if (!icon_tried_) {
        icon_tried_ = true;
        if (SDL_Surface* surface = recomp::sdl::LoadIcon(about_.icon_png, about_.icon_png_size)) {
            icon_ = SDL_CreateTextureFromSurface(SDL_GetRenderer(window_), surface);
            SDL_DestroySurface(surface);
        }
    }
    return icon_;
}

void App::top_bar(float width) {
    const ui::Palette& p = ui::palette();
    ImVec2 origin = ImGui::GetMainViewport()->Pos;
    const float height = px(64);
    ImDrawList* list = ImGui::GetWindowDrawList();
    list->AddRectFilled(origin, origin + ImVec2(width, height), p.sidebar);
    list->AddRectFilled(origin + ImVec2(0, height - std::max(1.0f, px(1))), origin + ImVec2(width, height), p.separator);
    // (a narrow window, a phone's: the tabs alone)
    const bool named = width >= px(760);
    // (the port's icon, then its name)
    float left = px(22);
    if (SDL_Texture* icon = named ? icon_texture() : nullptr) {
        const float side = px(40);
        float tw = 1, th = 1;
        SDL_GetTextureSize(icon, &tw, &th);
        const float w = tw >= th ? side : side * tw / th, h = th >= tw ? side : side * th / tw;  // (its own shape kept)
        const ImVec2 at = origin + ImVec2(px(18) + (side - w) / 2, (height - h) / 2);
        list->AddImage(ImTextureRef(static_cast<ImTextureID>(reinterpret_cast<intptr_t>(icon))), at, at + ImVec2(w, h));
        left = px(18) + side + px(12);
    }
    ImGui::SetCursorScreenPos(origin + ImVec2(left, px(13)));
    if (named) {
        ui::text(LAUNCHER_GAME_NAME, Font::Semibold, 16.0f, p.text);
    }
    ImGui::SetCursorScreenPos(origin + ImVec2(left, px(34)));
    int titled_count = 0;
    for (size_t which = 0; which < slots_.size(); which++) {
        titled_count += collection_ && slots_[which]->has_program() && shown(which) ? 1 : 0;
    }
#ifdef LAUNCHER_VERSION
    const std::string under = collection_ ? TrFormat("{} games · {}", {std::to_string(titled_count), LAUNCHER_VERSION}) : std::string(LAUNCHER_VERSION);
#else
    const std::string under = collection_ ? TrFormat("{} games", {std::to_string(titled_count)}) : std::string(about_.subtitle);
#endif
    if (named) {
        ui::text(under.c_str(), Font::Regular, ui::size::kSmall, p.secondary);
    }
    const char* own[] = {"Game", about_.features_name, "Controllers", "Library", "", "Multi game", "Online", "", "Tools", ""};
    float x = origin.x + (named ? std::max(left + px(198), left + ui::text_size(LAUNCHER_GAME_NAME, Font::Semibold, 16.0f).x + px(34)) : px(8));
    // (a chip naming the shoulder button, where a gamepad is in use)
    const bool pad = ui::gamepad_in_use() && shoulder_tabs(prefs_);  // (none when LB and RB do not change tab)
    const auto chip = [&](const char* label) {
        const ImVec2 size = ui::text_size(label, Font::Semibold, ui::size::kSmall) + ImVec2(px(14), px(6));
        const ImVec2 at(x, origin.y + (height - size.y) / 2);
        list->AddRectFilled(at, at + size, p.control, px(6));
        ImGui::SetCursorScreenPos(at + ImVec2(px(7), px(3)));
        ui::text(label, Font::Semibold, ui::size::kSmall, p.secondary);
        x += size.x + px(6);
    };
    if (pad) {
        chip("LB");
    }
    const int tabs = tab_count();
    // (a game's page, or a series', is the Library tab's)
    const int shown_tab = page_ < tabs ? page_ : 0;
    const auto tab_label = [&](int i) -> std::string {
        const int port = port_page(i);
        return port >= 0 ? Tr(about_.pages[static_cast<size_t>(port)].name) : Tr(own[static_cast<int>(own_page(i))]);
    };
    // (the room round each tab's name: less in a narrow window, so that the last does not go under the close button)
    const float close_side = px(56);
    float names = 0.0f;
    for (int i = 0; i < tabs; i++) {
        names += ui::text_size(tab_label(i).c_str(), i == shown_tab ? Font::Semibold : Font::Regular, 15.0f).x;
    }
    const float after = pad ? ui::text_size("RB", Font::Semibold, ui::size::kSmall).x + px(26) : 0.0f;
    const float tab_room = std::clamp((origin.x + width - close_side - x - after - names) / static_cast<float>(std::max(tabs, 1)), px(8), px(32));
    for (int i = 0; i < tabs; i++) {
        const std::string label = tab_label(i);
        const bool active = i == shown_tab;
        const ImVec2 text = ui::text_size(label.c_str(), active ? Font::Semibold : Font::Regular, 15.0f);
        const float w = text.x + tab_room;
        ImGui::SetCursorScreenPos(ImVec2(x, origin.y));
        ImGui::PushID(i + 7000);
        ImGui::PushStyleColor(ImGuiCol_NavCursor, IM_COL32(0, 0, 0, 0));  // (no box round a tab: its underline is the one mark)
        const bool pressed = ImGui::InvisibleButton("##tab", ImVec2(w, height), ImGuiButtonFlags_EnableNav);
        ImGui::PopStyleColor();
        const bool hovered = ImGui::IsItemHovered();
        if (focus_sidebar_ && active) {
            ui::focus_item();  // (Back from a page: onto its tab, as the Sidebar layout's rows)
            focus_sidebar_ = false;
        }
        if (pressed && page_ != i) {
            page_ = i;
        }
        if (hovered) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
        ImGui::PopID();
        ImGui::SetCursorScreenPos(ImVec2(x + tab_room / 2, origin.y + (height - text.y) / 2));
        ui::text(label.c_str(), active ? Font::Semibold : Font::Regular, 15.0f, active || hovered ? p.text : p.secondary);
        if (active) {
            list->AddRectFilled(ImVec2(x + tab_room / 4, origin.y + height - px(3)), ImVec2(x + w - tab_room / 4, origin.y + height), p.accent);
        }
        x += w;
    }
    if (pad) {
        x += px(6);
        chip("RB");
    }
    // (at the right end: the close button. The ring goes to it from along the bar alone: Right in a page would else find
    // it, far off, and the next press close the launcher)
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    const ImGuiContext& context = *ImGui::GetCurrentContext();
    const bool in_bar = context.NavId != 0 && context.NavWindow == window && window->NavRectRel[ImGuiNavLayer_Main].Min.y < height;
    close_button(origin + ImVec2(width - close_side, 0), ImVec2(close_side, height), in_bar);
    float right = width - close_side + px(8);
    // (a collection's: Big Picture, at the right)
    if (collection_) {
        const char* big = Tr("Big Picture");
        const ImVec2 big_text = ui::text_size(big, Font::Semibold, ui::size::kDetail);
        const ImVec2 big_size(big_text.x + px(28), px(36));
        const ImVec2 big_at = origin + ImVec2(right - px(12) - big_size.x, (height - big_size.y) / 2);
        if (big_at.x > x + px(16)) {
            ImGui::SetCursorScreenPos(big_at);
            const bool pressed = ImGui::InvisibleButton("##big-picture", big_size, ImGuiButtonFlags_EnableNav);
            const bool hovered = ImGui::IsItemHovered();
            list->AddRectFilled(big_at, big_at + big_size, hovered ? p.control_hover : p.control, px(8));
            if (ImGui::IsItemFocused() && ui::focus_shown()) {
                list->AddRect(big_at - ImVec2(px(3), px(3)), big_at + big_size + ImVec2(px(3), px(3)), p.accent, px(11), px(2));
            }
            ImGui::SetCursorScreenPos(big_at + ImVec2(px(14), (big_size.y - big_text.y) / 2));
            ui::text(big, Font::Semibold, ui::size::kDetail, p.text);
            if (hovered) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                ImGui::SetTooltip("%s", Tr("The games alone, full screen, for a TV or a cabinet"));
            }
            if (pressed) {
                open_big_picture();
            }
            right = big_at.x - origin.x - px(4);
        }
    }
    // (the Start up card's Restart and shut down on: Shut down here too, at the right, always to hand; a second press
    // does it, and the ring or the mouse leaving it puts it down)
    // (where there's room right of the tabs: in a narrow window, the Start up card's alone)
    const bool armed = power_armed_ == 3;
    const char* label = armed ? Tr("Press again: shut down") : Tr("Shut down");
    const ImVec2 text = ui::text_size(label, Font::Semibold, ui::size::kDetail);
    const ImVec2 size(text.x + px(48), px(36));
    const ImVec2 at = origin + ImVec2(right - px(12) - size.x, (height - size.y) / 2);
    if (prefs_.get("launcher", "power_menu") == "1" && at.x > x + px(16)) {
        ImGui::SetCursorScreenPos(at);
        const bool pressed = ImGui::InvisibleButton("##top-shutdown", size, ImGuiButtonFlags_EnableNav);
        const bool hovered = ImGui::IsItemHovered();
        const bool focused = ImGui::IsItemFocused() && ui::focus_shown();
        list->AddRectFilled(at, at + size, armed ? p.danger : hovered ? p.control_hover : p.control, px(8));
        if (focused) {
            list->AddRect(at - ImVec2(px(3), px(3)), at + size + ImVec2(px(3), px(3)), p.accent, px(11), px(2));
        }
        const ImU32 ink = armed ? IM_COL32(255, 255, 255, 255) : p.danger;
        // (the power sign: a ring open at the top, a bar through the gap)
        const ImVec2 mid = at + ImVec2(px(18), size.y / 2);
        // (in short lines: PathStroke's and AddPolyline's arguments are in another order in each Dear ImGui)
        for (int i = 0; i < 16; i++) {
            const float a0 = -1.5707963f + 0.75f + i * (6.2831853f - 1.5f) / 16, a1 = a0 + (6.2831853f - 1.5f) / 16;
            list->AddLine(mid + ImVec2(std::cos(a0), std::sin(a0)) * px(7), mid + ImVec2(std::cos(a1), std::sin(a1)) * px(7), ink, px(2));
        }
        list->AddLine(mid - ImVec2(0, px(9)), mid - ImVec2(0, px(2)), ink, px(2));
        ImGui::SetCursorScreenPos(at + ImVec2(px(34), (size.y - text.y) / 2));
        ui::text(label, Font::Semibold, ui::size::kDetail, ink);
        if (hovered) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            if (!startup_error_.empty()) {
                ImGui::SetTooltip("%s", startup_error_.c_str());  // (it couldn't: why)
            }
        }
        if (pressed) {
            power_armed_ = armed ? 0 : 3;
            if (armed && interactive_) {
                startup_error_.clear();
                launcher::power(launcher::Power::Shutdown, startup_error_);
            }
        } else if (armed && !hovered && !ImGui::IsItemFocused()) {
            power_armed_ = 0;
        }
        right = at.x - origin.x - px(4);
    }
    // (right of the tabs: where the players talk and the code, where there's room)
    if (collection_ && (collection_->community_url || collection_->repo_url)) {
        const float links = library_links_width();
        const float at = origin.x + right - px(24) - links;
        if (at > x + px(16)) {
            ImGui::SetCursorScreenPos(ImVec2(at, origin.y + (height - ui::text_size("Ag", Font::Regular, ui::size::kDetail).y) / 2));
            library_links(links);
        }
    }
}

// A game's own page (its file, its board's settings, its place in the list): from the grid's pane
void App::open_details(size_t which) {
    open_to(which);
    for (int i = fixed_pages(); i < page_count(); i++) {
        size_t at = 0;
        if (own_page(i, &at) == Page::Title && at == which) {
            page_ = i;
            focus_page_ = true;
            return;
        }
    }
}

// The Pictures choice: launcher.ini's [games] pictures, or, with no such key, the collection's default ("cover"
// unless the collection overrides it). A key set to empty is the player's choice of Last screen.
std::string App::pictures_choice() const {
    if (!prefs_.has("games", "pictures") && collection_) {
        return collection_->default_pictures ? collection_->default_pictures : "cover";
    }
    return prefs_.get("games", "pictures");
}

// Filter & Sort > Pictures (launcher.ini's [games] pictures=title): the games' titles on their tiles
bool App::title_pictures() const {
    return collection_ && collection_->title_picture && pictures_choice() == "title";
}

// Filter & Sort > Pictures > Cover ([games] pictures=cover): tall tiles, each game's cover (covers.h)
bool App::cover_pictures() const {
    return collection_ && pictures_choice() == "cover";
}

// Which of a game's downloaded covers the player chose (launcher.ini's [covers] <id>, from 1; 0 here: the first)
int App::cover_choice(const std::string& id) const {
    return std::max(0, std::atoi(prefs_.get("covers", id).c_str()) - 1);
}

// A game's covers to choose from in its pane: those of its downloaded covers that are there (none while the player has
// their own, or while the Library shows other pictures)
int App::covers_to_choose(const Slot& game) const {
    if (!cover_pictures() || game.cover_name.empty()) {
        return 0;
    }
    const std::filesystem::path covers = launcher::covers_folder(folder_);
    if (launcher::own_cover(covers, game.id)) {
        return 0;
    }
    int count = 0;
    std::error_code error;
    const int names = static_cast<int>(launcher::cover_names(game.cover_name).size());
    for (int n = 0; n < names; n++) {
        if (std::filesystem::is_regular_file(launcher::downloaded_cover(covers, game.id, n), error)) {
            count = n + 1;
        }
    }
    return count;
}

// A title picture's pixel's width over its height: the folder's side-art.txt, a line for each picture ("title.png 0.7778")
double title_aspect(const std::filesystem::path& picture) {
    std::ifstream in(picture.parent_path() / "side-art.txt");
    for (std::string line; std::getline(in, line);) {
        std::istringstream words(line);
        std::string file;
        double aspect = 1;
        if (words >> file >> aspect && file == picture.filename().string() && aspect > 0.2 && aspect < 5) {
            return aspect;
        }
    }
    return 1;
}

// A game's picture for its tile: picture.png in its saves folder (or its folder) (the game leaves its last screen there), else its newest
// screenshot; none: the tile draws its name. Looked for again every few seconds, and loaded again when it changed.
SDL_Texture* App::tile_picture(size_t which, int& w, int& h) {
    Slot& one = *slots_[which];
    Picture& picture = pictures_[one.id];
    const Uint64 now = SDL_GetTicks();
    if (picture.looked == 0 || now - picture.looked > 5000) {
        picture.looked = now ? now : 1;
        std::filesystem::path best;
        std::filesystem::file_time_type best_time{};
        const auto consider = [&](const std::filesystem::path& path) {
            std::error_code error;
            if (!std::filesystem::is_regular_file(path, error)) {
                return;
            }
            const auto time = std::filesystem::last_write_time(path, error);
            if (!error && (best.empty() || time > best_time)) {
                best = path;
                best_time = time;
            }
        };
        std::error_code error;
        // (Pictures: Title screen: the title the game's side art was made with, in place of the others where it is there)
        double aspect = 1;
        bool title = false, cover = false;
        // (Pictures: Cover: the game's, else its game's (a mod's or a version's); else the others, whole)
        if (cover_pictures()) {
            const std::filesystem::path covers = launcher::covers_folder(folder_);
            consider(launcher::find_cover(covers, one.id, cover_choice(one.id)));
            const size_t base = mod_base(which);
            if (best.empty() && base != std::string::npos) {
                consider(launcher::find_cover(covers, slots_[base]->id, cover_choice(slots_[base]->id)));
            }
            cover = !best.empty();
        }
        if (best.empty() && (title_pictures() || (cover_pictures() && collection_->title_picture))) {
            for (const std::filesystem::path& in : {one.folder / "saves", one.folder}) {
                consider(in / collection_->title_picture);
                if (!best.empty()) {
                    title = true;
                    aspect = title_aspect(best);
                    break;
                }
            }
        }
        // (where the game keeps them: the saves folder the launcher gives it, --saves; the game's folder itself too,
        // for a port that writes them there)
        for (const std::filesystem::path& in : {one.folder / "saves", one.folder}) {
            if (best.empty() && std::filesystem::exists(in / "picture.png", error)) {
                consider(in / "picture.png");
                break;
            }
        }
        if (best.empty()) {
            for (const std::filesystem::path& in : {one.folder / "saves" / "screenshots", one.folder / "screenshots"}) {
                for (std::filesystem::directory_iterator it(in, error), end; !error && it != end; it.increment(error)) {
                    if (it->path().extension() == ".png") {
                        consider(it->path());
                    }
                }
                error.clear();
            }
        }
        // (the same file shown another way, after Pictures changed: made again too)
        const bool whole = title || (cover_pictures() && !cover);
        if (best != picture.path || best_time != picture.time || whole != picture.whole || cover != picture.cover) {
            if (!best.empty() && interactive_ && picture_loads_this_frame_ >= 4) {
                picture.looked = 0;  // (budgeted: try again on the next frame so the grid stays smooth)
                ui::request_frames(2);
                w = picture.w;
                h = picture.h;
                return picture.texture;
            }
            if (!best.empty()) {
                picture_loads_this_frame_++;
            }
            if (picture.texture) {
                SDL_DestroyTexture(picture.texture);
                picture.texture = nullptr;
            }
            if (picture.behind) {
                SDL_DestroyTexture(picture.behind);
                picture.behind = nullptr;
            }
            picture.path = best;
            picture.time = best_time;
            picture.title = title;
            picture.cover = cover;
            picture.whole = whole;
            picture.wide = false;
            if (!best.empty()) {
                const auto name = best.u8string();  // (UTF-8, as SDL takes paths)
                if (SDL_Surface* surface = SDL_LoadPNG(reinterpret_cast<const char*>(name.c_str()))) {
                    picture.texture = SDL_CreateTextureFromSurface(SDL_GetRenderer(window_), surface);
                    picture.w = std::max(1, static_cast<int>(std::lround(surface->w * aspect)));
                    picture.h = surface->h;
                    // (a cover far wider than 2:3, a landscape flyer: whole too, not cut)
                    picture.wide = cover && surface->w * 10 > surface->h * 8;
                    if (picture.whole || picture.wide) {
                        // (what is behind a title narrower or lower than its tile: itself, blurred, by halving it to a few pixels)
                        SDL_Surface* small = SDL_ConvertSurface(surface, SDL_PIXELFORMAT_RGBA32);
                        while (small && (small->w > 16 || small->h > 16)) {
                            SDL_Surface* half = SDL_ScaleSurface(small, std::max(1, small->w / 2), std::max(1, small->h / 2), SDL_SCALEMODE_LINEAR);
                            SDL_DestroySurface(small);
                            small = half;
                        }
                        if (small) {
                            // (and back up, for a renderer that does not smooth what it stretches)
                            SDL_Surface* smooth = SDL_ScaleSurface(small, 240, 140, SDL_SCALEMODE_LINEAR);
                            if (smooth) {
                                SDL_DestroySurface(small);
                                small = smooth;
                            }
                            picture.behind = SDL_CreateTextureFromSurface(SDL_GetRenderer(window_), small);
                            SDL_DestroySurface(small);
                            if (picture.behind) {
                                SDL_SetTextureScaleMode(picture.behind, SDL_SCALEMODE_LINEAR);
                            }
                        }
                    }
                    SDL_DestroySurface(surface);
                    if (picture.texture) {
                        // (the board's pixels, sharp; a cover, an illustration made smaller, smooth)
                        SDL_SetTextureScaleMode(picture.texture, cover ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
                    }
                }
            }
        }
    }
    w = picture.w;
    h = picture.h;
    return picture.texture;
}

// The links' width on one line (library_links)
float App::library_links_width() const {
    float x = 0;
    const auto one = [&](const char* url, const char* title, const char* fallback) {
        if (url) {
            x += (x > 0 ? px(14) : 0) + ui::text_size(Tr(std::string(title && *title ? title : fallback)).c_str(), Font::Regular, ui::size::kDetail).x + px(8);
        }
    };
    one(collection_->community_url, collection_->community_title, "Join the community");
    one(collection_->repo_url, collection_->repo_title, "Source code");
    return x;
}

// A row of text links in the top bar, right of the tabs: where the players talk (Collection::community_url) and the code
// (Collection::repo_url)
void App::library_links(float width) {
    (void)width;
    if (!collection_) {
        return;
    }
    const ImVec2 start = ImGui::GetCursorScreenPos();
    float x = 0;
    const auto one = [&](const char* id, const char* url, const char* title) {
        if (!url) {
            return;
        }
        if (x > 0) {
            ImGui::SetCursorScreenPos(ImVec2(start.x + x, start.y));
            ImGui::SetCursorScreenPos(ImVec2(start.x + x, start.y + px(3)));
            ui::text("·", Font::Regular, ui::size::kDetail, ui::palette().tertiary);
            x += px(14);
        }
        ImGui::SetCursorScreenPos(ImVec2(start.x + x, start.y));
        if (ui::link(id, title) && interactive_) {  // (pictures for a test open nothing)
            SDL_OpenURL(url);
        }
        x += ui::text_size(title, Font::Regular, ui::size::kDetail).x + px(8);
    };
    const char* community = collection_->community_title && *collection_->community_title ? collection_->community_title : "Join the community";
    const std::string community_text = Tr(community);
    one("##community", collection_->community_url, community_text.c_str());
    const char* repo = collection_->repo_title && *collection_->repo_title ? collection_->repo_title : "Source code";
    const std::string repo_text = Tr(repo);
    one("##repo", collection_->repo_url, repo_text.c_str());
    if (x > 0) {
        ImGui::SetCursorScreenPos(ImVec2(start.x, start.y + px(28)));
    } else {
        ImGui::SetCursorScreenPos(start);
    }
}

// The game a mod is a mod of, whether or not that game is set up (mod_parent() is of the games that are); npos: not a mod
size_t App::mod_base(size_t which) const {
    return slots_[which]->base_index;
}

std::vector<size_t> App::mods_in_library(size_t which) const {
    std::vector<size_t> list;
    for (size_t one : slots_[which]->mod_children) {
        if (shown(one)) {
            list.push_back(one);
        }
    }
    return list;
}

bool App::fold_versions() const {
    return prefs_.get("games", "versions_as_tiles") != "1";
}

// (the one the search found, else the one chosen in the Version list, else the game; the game not shown, as with
// Only installed games: its first version or mod that is)
size_t App::tile_choice(size_t base) const {
    const std::vector<size_t> others = mods_in_library(base);
    const auto find = [&](const std::string& id) {
        if (id == slots_[base]->id && shown(base)) {
            return base;
        }
        for (size_t one : others) {
            if (slots_[one]->id == id) {
                return one;
            }
        }
        return std::string::npos;
    };
    if (const auto found = search_choice_.find(slots_[base]->id); found != search_choice_.end()) {
        if (const size_t one = find(found->second); one != std::string::npos) {
            return one;
        }
    }
    if (const size_t one = find(prefs_.get("games", "version." + slots_[base]->id)); one != std::string::npos) {
        return one;
    }
    return shown(base) || others.empty() ? base : others.front();
}

// (word by word, what it has past its game's name: "DoDonPachi Dai-Fukkatsu Ver 1.0" of "... Ver 1.5": "Ver 1.0";
// its whole name when it shares none, or nothing is left)
std::string App::short_name(size_t which) const {
    const size_t base = mod_base(which);
    const std::string& own = slots_[which]->name;
    if (base == std::string::npos) {
        return own;
    }
    const std::string& game = slots_[base]->name;
    size_t cut = 0;
    for (size_t i = 0; i < own.size() && i < game.size() && own[i] == game[i]; i++) {
        if (own[i] == ' ') {
            cut = i + 1;
        }
    }
    if (own.size() > game.size() && own.compare(0, game.size(), game) == 0 && own[game.size()] == ' ') {
        cut = game.size() + 1;  // (all of the game's name, then more)
    }
    return cut == 0 || cut >= own.size() ? own : own.substr(cut);
}

// The Library's order (launcher.ini [games] library_sort): "" the collection's (each series together, as order_ has
// it), "name", "played" (by its log's time; never played last), "released" (when it came out; not known last) or
// "added" (when it was added to the collection, the newest first; not known last); library_sort_down=1 the other way.
// A game's mods stay right after it.
std::string App::library_sort_by() const {
    const std::string by = prefs_.get("games", "library_sort");
    return by == "name" || by == "played" || by == "released" || by == "added" ? by : std::string();
}

bool App::library_sort_down() const {
    const std::string down = prefs_.get("games", "library_sort_down");
    const std::string by = library_sort_by();
    return down.empty() ? by == "played" || by == "added" : down == "1";
}

void App::library_sort(std::vector<size_t>& games) {
    const std::string by = library_sort_by();
    const bool down = library_sort_down();
    if (by.empty()) {
        return;
    }
    if (by == "played" && ImGui::GetTime() >= played_checked_) {
        played_checked_ = ImGui::GetTime() + 3.0;  // (looked at again every few seconds: a game just quit moves up)
        for (const auto& one : slots_) {
            std::error_code error;
            const auto when = std::filesystem::last_write_time(one->folder / "logs" / "game.log", error);
            played_[one->id] = error ? 0 : static_cast<long long>(when.time_since_epoch().count());
        }
    }
    // (each game with its mods after it: one unit; a mod whose game isn't shown is one by itself)
    std::vector<std::vector<size_t>> units;
    for (size_t which : games) {
        const size_t base = mod_base(which);
        if (base != std::string::npos && !units.empty() && units.back().front() == base) {
            units.back().push_back(which);
        } else {
            units.push_back({which});
        }
    }
    const auto lower = [](std::string text) {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return text;
    };
    // (a game's tile holds its versions and mods while they are folded in: when any of them was played)
    const bool fold = fold_versions();
    const auto last = [&](const std::vector<size_t>& unit) {
        long long most = 0;
        const auto take = [&](size_t which) {
            const auto at = played_.find(slots_[which]->id);
            most = std::max(most, at == played_.end() ? 0LL : at->second);
        };
        for (size_t which : unit) {
            take(which);
            if (fold) {
                for (size_t one : mods_in_library(which)) {
                    take(one);
                }
            }
        }
        return most;
    };
    // (`down`: the other way; a game never played last either way)
    std::stable_sort(units.begin(), units.end(), [&](const std::vector<size_t>& a, const std::vector<size_t>& b) {
        const Slot &x = *slots_[a.front()], &y = *slots_[b.front()];
        if (by == "played") {
            const long long p = last(a), q = last(b);
            if ((p == 0) != (q == 0)) {
                return q == 0;
            }
            if (p != q) {
                return down ? p > q : p < q;
            }
        } else if (by == "released") {
            if (x.released.empty() != y.released.empty()) {
                return y.released.empty();
            }
            if (x.released != y.released) {
                return down ? x.released > y.released : x.released < y.released;
            }
        } else if (by == "added") {
            if (x.added.empty() != y.added.empty()) {
                return y.added.empty();
            }
            if (x.added != y.added) {
                return down ? x.added > y.added : x.added < y.added;
            }
        } else if (lower(x.name) != lower(y.name)) {
            return down ? lower(x.name) > lower(y.name) : lower(x.name) < lower(y.name);
        }
        return lower(x.name) < lower(y.name);
    });
    games.clear();
    for (const auto& unit : units) {
        games.insert(games.end(), unit.begin(), unit.end());
    }
}

// The Library tab: the games as a grid of pictures, the one chosen beside it (Play, its switches, its page)
// A five-pointed star (a favourite's mark): filled, or its outline
static void draw_star(ImDrawList* list, ImVec2 centre, float radius, ImU32 colour, bool filled, float thickness = 1.5f) {
    ImVec2 points[10];
    for (int i = 0; i < 10; i++) {
        const float r = i % 2 ? radius * 0.45f : radius;
        const float angle = -1.5707963f + i * 0.6283185f;
        points[i] = ImVec2(centre.x + std::cos(angle) * r, centre.y + std::sin(angle) * r);
    }
    if (filled) {
        for (int i = 0; i < 10; i++) {
            list->AddTriangleFilled(centre, points[i], points[(i + 1) % 10], colour);
        }
    } else {
        for (int i = 0; i < 10; i++) {
            list->AddLine(points[i], points[(i + 1) % 10], colour, thickness);
        }
    }
}

void App::library_grid(float width) {
    const ui::Palette& p = ui::palette();
    ImDrawList* list = ImGui::GetWindowDrawList();
    // Above the grid: the links, then two drawers, closed until opened: Update (the update card) and Filter (search; every board's games or one's; only those set up; a series,
    // or Other: the games in none of those)
    {
        const ImVec2 start = ImGui::GetCursorScreenPos();
        float line_x = 0, line_y = 0;
        // (`caret`: -1 none; 0 up, 1 down: a sort's direction, after its name; `notice`: pink attention highlight)
        const auto pill = [&](const char* id, const std::string& label, bool on, int caret = -1, bool notice = false) {
            const float caret_room = caret >= 0 ? px(16) : 0;
            const ImVec2 size = ui::text_size(label.c_str(), Font::Semibold, ui::size::kDetail) + ImVec2(px(26) + caret_room, px(14));
            if (line_x > 0 && line_x + size.x > width) {
                line_x = 0;
                line_y += px(42);
            }
            const ImVec2 at = start + ImVec2(line_x, line_y);
            ImGui::SetCursorScreenPos(at);
            const bool pressed = ImGui::InvisibleButton(id, size, ImGuiButtonFlags_EnableNav);
            const bool hovered = ImGui::IsItemHovered();
            const ImU32 fill = notice ? (hovered ? ui::mix(ui::notice_color(), IM_COL32(255, 255, 255, 255), 0.14f) : ui::notice_color())
                                      : on ? p.accent : hovered ? p.control_hover : p.control;
            const ImU32 ink = notice ? ui::notice_ink() : on ? p.primary_text : p.text;
            list->AddRectFilled(at, at + size, fill, size.y / 2);
            if (ImGui::IsItemFocused() && ui::focus_shown()) {
                list->AddRect(at - ImVec2(px(3), px(3)), at + size + ImVec2(px(3), px(3)), notice ? ui::notice_color() : p.accent, size.y / 2 + px(3), px(2));
            }
            if (hovered) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            }
            ImGui::SetCursorScreenPos(at + ImVec2(px(13), px(7)));
            ui::text(label.c_str(), Font::Semibold, ui::size::kDetail, ink);
            if (caret >= 0) {
                ui::chevron(at + ImVec2(size.x - px(13) - px(4), size.y / 2), px(8), ink, caret == 1);
            }
            line_x += size.x + px(8);
            return pressed;
        };
        const auto newline = [&] {
            line_x = 0;
            line_y += px(42);
        };
        const auto heading = [&](const char* label) {
            if (line_x > 0) {
                newline();
            }
            ImGui::SetCursorScreenPos(start + ImVec2(0, line_y + px(9)));
            ui::text(label, Font::Semibold, ui::size::kSmall, p.secondary);
            line_x = px(78);
        };
        // A drawer's header: its name and a chevron (down while closed, up while open); `lit`: in the accent colour
        // (a new version; a filter on while the drawer is closed)
        // (the drawers' headers side by side on one line: `drawer_x` along it)
        float drawer_x = 0;
        const auto drawer = [&](const char* id, const char* label, bool& open, bool lit) {
            const ImVec2 text = ui::text_size(label, Font::Semibold, ui::size::kDetail);
            const ImVec2 size(text.x + px(40), px(28));
            const ImVec2 at = start + ImVec2(drawer_x, line_y);
            ImGui::SetCursorScreenPos(at);
            if (ImGui::InvisibleButton(id, size, ImGuiButtonFlags_EnableNav)) {
                open = !open;
            }
            const bool hovered = ImGui::IsItemHovered();
            list->AddRectFilled(at, at + size, hovered ? p.control_hover : p.control, px(8));
            if (ImGui::IsItemFocused() && ui::focus_shown()) {
                list->AddRect(at - ImVec2(px(3), px(3)), at + size + ImVec2(px(3), px(3)), p.accent, px(11), px(2));
            }
            if (hovered) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            }
            const ImU32 ink = lit ? p.accent : p.text;
            ImGui::SetCursorScreenPos(at + ImVec2(px(12), (size.y - text.y) / 2));
            ui::text(label, Font::Semibold, ui::size::kDetail, ink);
            ui::chevron(at + ImVec2(size.x - px(16), size.y / 2), px(8), ink, !open);
            drawer_x += size.x + px(8);
        };
#ifdef LAUNCHER_UPDATE_REPO
        drawer("##update-drawer", Tr("Update"), update_open_, update_news());
#endif
        const bool filtering = library_search_[0] != 0 || !library_series_.empty() || !hardware_chosen().empty() || !orientation_chosen().empty() || library_mods_ || library_favorites_;
        drawer("##filter-drawer", Tr("Filter & Sort"), filter_open_, filtering && !filter_open_);
        line_y += px(28 + 10);
#ifdef LAUNCHER_UPDATE_REPO
        if (update_open_) {
            ImGui::SetCursorScreenPos(start + ImVec2(0, line_y));
            const float top = ImGui::GetCursorScreenPos().y;
            update_card(std::min(width, px(kContentMaxWidth)), true, true, false);  // (the drawer's name is its title)
            line_y += ImGui::GetCursorScreenPos().y - top - px(14);
        }
#endif
        if (filter_open_) {
            // The search (by name or series; Esc empties it)
            ImGui::SetCursorScreenPos(start + ImVec2(0, line_y));
            const float box = std::min(px(300), width * 0.45f);
            ImGui::PushID("##library-search");
            ui::search_box("##search", library_search_, sizeof library_search_, "Search games", box / ui::scale());
            ImGui::PopID();
            line_x = box + px(12);
            // (every filter off and the search emptied; the sort and Versions as tiles, which hide nothing, stay;
            // placed first beside the search box and highlighted in the notice pink so it is easy to spot)
            if (pill("##reset", Tr("Reset filters"), false, -1, true)) {
                library_search_[0] = 0;
                library_series_.clear();
                library_mods_ = false;
                library_favorites_ = false;
                prefs_.set("games", "hardware", "");
                prefs_.set("games", "orientation", "");
                prefs_.set("games", "installed_only", "0");
                forget_filters();
                prefs_.save();
                group_order();
            }
            if (!titled().empty()) {
                const bool only = installed_only();
                if (pill("##mine", Tr("Only installed games"), only)) {
                    prefs_.set("games", "installed_only", only ? "0" : "1");
                    forget_filters();
                    prefs_.save();
                }
            }
            // (with mods in the collection: only the games that have one; with versions or mods: a tile for each of them,
            // as the sidebar's rows are, instead of each folded into its game's tile)
            bool any_mod = false, any_other = false;
            for (size_t which = 0; which < slots_.size(); which++) {
                if (slots_[which]->has_program() && mod_base(which) != std::string::npos) {
                    any_other = true;
                    any_mod = any_mod || !slots_[which]->version;
                }
            }
            // (Favorites: the games starred in their panes, there being any)
            if (!prefs_.get("games", "favorites").empty() || library_favorites_) {
                if (pill("##favorites", Tr("Favorites"), library_favorites_)) {
                    library_favorites_ = !library_favorites_;
                }
            }
            if (any_mod && pill("##mods", Tr("Has mods"), library_mods_)) {
                library_mods_ = !library_mods_;
            }
            if (!any_mod) {
                library_mods_ = false;
            }
            if (any_other) {
                const bool tiles = !fold_versions();
                if (pill("##tiles", Tr("Versions as tiles"), tiles)) {
                    prefs_.set("games", "versions_as_tiles", tiles ? "" : "1");
                    prefs_.save();
                }
            }
            // Hardware: a pill for each arcade board, where the games name more than one
            if (const std::vector<std::string> boards = hardwares(); !boards.empty()) {
                const std::string now = hardware_chosen();
                const auto choose = [&](const std::string& board) {
                    prefs_.set("games", "hardware", board);
                    forget_filters();
                    prefs_.save();
                    group_order();
                };
                heading("HARDWARE");
                if (pill("##all", Tr("All"), now.empty())) {
                    choose("");
                }
                for (size_t i = 0; i < boards.size(); i++) {
                    ImGui::PushID(static_cast<int>(i));
                    if (pill("##board", boards[i], now == boards[i])) {
                        choose(boards[i]);
                    }
                    ImGui::PopID();
                }
            }
            // Screen: Tate or Yoko games only, where the games have both
            if (const std::vector<std::string> ways = orientations(); !ways.empty()) {
                const std::string now = orientation_chosen();
                const auto choose = [&](const std::string& way) {
                    prefs_.set("games", "orientation", way);
                    forget_filters();
                    prefs_.save();
                    group_order();
                };
                heading("SCREEN");
                if (pill("##all-screens", Tr("All"), now.empty())) {
                    choose("");
                }
                for (size_t i = 0; i < ways.size(); i++) {
                    ImGui::PushID(static_cast<int>(100 + i));
                    if (pill("##screen", Tr(ways[i].c_str()), now == ways[i])) {
                        choose(ways[i]);
                    }
                    ImGui::PopID();
                }
            }
            // Series: a pill for each one two or more games share, one at a time, and Other for the rest
            std::vector<std::string> serieses;
            std::map<std::string, int> in_series;
            for (size_t which : order_) {
                const Slot& one = *slots_[which];
                if (!one.has_program() || mod_base(which) != std::string::npos) {
                    continue;
                }
                if (!one.series.empty() && in_series[one.series]++ == 0) {
                    serieses.push_back(one.series);
                }
            }
            serieses.erase(std::remove_if(serieses.begin(), serieses.end(), [&](const std::string& name) { return in_series[name] < 2; }), serieses.end());
            listed_series_ = serieses;
            if (library_series_ != kOtherSeries && std::find(serieses.begin(), serieses.end(), library_series_) == serieses.end()) {
                library_series_.clear();
            }
            if (serieses.size() >= 2) {
                heading("SERIES");
                if (pill("##all-series", Tr("All"), library_series_.empty())) {
                    library_series_.clear();
                }
                for (size_t i = 0; i < serieses.size(); i++) {
                    ImGui::PushID(static_cast<int>(i));
                    if (pill("##series", serieses[i], library_series_ == serieses[i])) {
                        library_series_ = serieses[i];
                    }
                    ImGui::PopID();
                }
                if (pill("##other-series", Tr("Other"), library_series_ == kOtherSeries)) {
                    library_series_ = kOtherSeries;
                }
            } else if (library_series_ == kOtherSeries) {
                library_series_.clear();
            }
            // Sort: the collection's order (each series together), by name, by when last played;
            // the chosen one pressed again goes the other way (its caret: up ascending, down descending)
            static const char* const kSorts[][2] = {{"", "Series"}, {"name", "Name"}, {"played", "Last played"}, {"released", "Date released"}, {"added", "Date added"}};
            const std::string sort = library_sort_by();
            const bool down = library_sort_down();
            heading("SORT");
            for (const auto& one : kSorts) {
                ImGui::PushID(one[0]);
                const bool chosen = sort == one[0];
                if (pill("##sort", Tr(one[1]), chosen, *one[0] ? (chosen ? (down ? 1 : 0) : -1) : -1)) {
                    // (another sort: its own first way, Last played and Date added the latest first; the same: the other way)
                    const bool now_down = chosen ? !down : std::string(one[0]) == "played" || std::string(one[0]) == "added";
                    prefs_.set("games", "library_sort", one[0]);
                    prefs_.set("games", "library_sort_down", now_down ? "1" : "0");
                    prefs_.save();
                }
                ImGui::PopID();
            }
            // Pictures: what a game's tile shows: its last screen, its title where the port makes the games' titles
            // (Collection::title_picture), or its cover (covers.h), on a tall tile
            if (collection_) {
                std::string pictures = pictures_choice();
                if (pictures == "title" && !collection_->title_picture) {
                    pictures.clear();
                }
                heading("PICTURES");
                static const char* const kPictures[][2] = {{"", "Last screen"}, {"title", "Title screen"}, {"cover", "Cover"}};
                for (const auto& one : kPictures) {
                    if (std::string(one[0]) == "title" && !collection_->title_picture) {
                        continue;
                    }
                    ImGui::PushID(one[0]);
                    if (pill("##pictures", Tr(one[1]), pictures == one[0]) && pictures != one[0]) {
                        prefs_.set("games", "pictures", one[0]);
                        prefs_.save();
                        for (auto& picture : pictures_) {
                            picture.second.looked = 0;  // (looked for again now)
                        }
                    }
                    ImGui::PopID();
                }
            }
            // Card size: the games' tiles extra small, small (as they always were), medium or large ([games] card_size)
            {
                static const char* const kSizes[][2] = {{"xsmall", "Extra small"}, {"", "Small"}, {"medium", "Medium"}, {"large", "Large"}};
                const std::string size = prefs_.get("games", "card_size");
                heading("CARD SIZE");
                for (const auto& one : kSizes) {
                    ImGui::PushID(one[0]);
                    if (pill("##card-size", Tr(one[1]), size == one[0]) && size != one[0]) {
                        prefs_.set("games", "card_size", one[0]);
                        prefs_.save();
                    }
                    ImGui::PopID();
                }
            }
            line_y += px(48);
        }
        ImGui::SetCursorScreenPos(ImVec2(start.x, start.y + line_y + px(6)));
    }
    // Games appear immediately while any uncached ROM sets finish checking in the background.
    const bool any_checking = std::any_of(slots_.begin(), slots_.end(), [](const auto& one) { return one->checking.load(); });
    if (any_checking) {
        ui::gap(6);
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ui::spinner(at + ImVec2(px(8), px(8)), px(6.5f), p.accent);
        ImGui::SetCursorScreenPos(at + ImVec2(px(24), 0));
        ui::text(Tr("Checking games…"), Font::Regular, ui::size::kDetail, p.secondary);
        ui::gap(6);
    }
    // (no game set up yet: the way to find them, over every game the collection has, dimmed, so a new player sees
    // what is in it; each tile's pane has its own Choose ROM set…)
    if (collection_ && !any_checking && titled().empty()) {
        ui::gap(8);
        find_card(std::min(width, px(kContentMaxWidth)));
        ui::gap(16);
    }
    // (each game, then its versions and mods: folded into its tile (a game whose own set is not shown is there for
    // theirs), or each a tile of its own after it)
    const bool fold = fold_versions();
    if (fold && picked_game_ < slots_.size() && mod_base(picked_game_) != std::string::npos) {
        // (one chosen elsewhere, as its page's Back to the Library: its game's tile, with it chosen there)
        const size_t base = mod_base(picked_game_);
        if (tile_choice(base) != picked_game_) {
            prefs_.set("games", "version." + slots_[base]->id, slots_[picked_game_]->id);
            prefs_.save();
        }
        picked_game_ = base;
    }
    std::vector<size_t> games;
    for (size_t which : order_) {
        if (mod_base(which) != std::string::npos) {
            continue;
        }
        const std::vector<size_t> others = mods_in_library(which);
        if (fold) {
            if (shown(which) || !others.empty()) {
                games.push_back(which);
            }
        } else if (shown(which)) {
            games.push_back(which);
            for (size_t mod : others) {
                if (std::find(games.begin(), games.end(), mod) == games.end()) {
                    games.push_back(mod);
                }
            }
        }
    }
    if (games.empty()) {
        if (!any_checking) {
            find_card(width);
        }
        return;
    }
    // (the series, or Other, Has mods, and what is typed: the games that are all of them; a folded tile is kept for
    // a version or mod of its that the search finds, which its tile then plays)
    search_choice_.clear();
    {
        std::string search = library_search_;
        std::transform(search.begin(), search.end(), search.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        const auto lower = [](std::string text) {
            std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return text;
        };
        const auto found = [&](size_t which) {
            const Slot& one = *slots_[which];
            const size_t base = mod_base(which);
            const std::string base_name = base == std::string::npos ? std::string() : slots_[base]->name;
            return search.empty() || lower(one.name).find(search) != std::string::npos || lower(one.series).find(search) != std::string::npos ||
                   lower(base_name).find(search) != std::string::npos || lower(one.id).find(search) != std::string::npos ||
                   lower(one.mod_author).find(search) != std::string::npos;
        };
        const auto has_mod = [&](size_t which) {
            const std::vector<size_t> others = mods_in_library(which);
            return std::any_of(others.begin(), others.end(), [&](size_t one) { return !slots_[one]->version; });
        };
        games.erase(std::remove_if(games.begin(), games.end(),
                                   [&](size_t which) {
                                       const Slot& one = *slots_[which];
                                       const bool listed = std::find(listed_series_.begin(), listed_series_.end(), one.series) != listed_series_.end();
                                       if (library_series_ == kOtherSeries ? listed : !library_series_.empty() && one.series != library_series_) {
                                           return true;
                                       }
                                       const size_t base = mod_base(which);
                                       if (library_mods_ && (base == std::string::npos ? !has_mod(which) : one.version)) {
                                           return true;
                                       }
                                       if (library_favorites_ && !favorite(which)) {
                                           return true;
                                       }
                                       if (found(which)) {
                                           return false;
                                       }
                                       if (fold) {
                                           for (size_t other : mods_in_library(which)) {
                                               if (found(other)) {
                                                   search_choice_[one.id] = slots_[other]->id;
                                                   return false;
                                               }
                                           }
                                       }
                                       return true;
                                   }),
                    games.end());
        if (games.empty()) {
            ui::gap(8);
            ui::text("No game matches. Clear the search or the filters above.", Font::Regular, ui::size::kBody, p.secondary);
            return;
        }
    }
    library_sort(games);
    if (picked_game_ >= slots_.size() || std::find(games.begin(), games.end(), picked_game_) == games.end()) {
        picked_game_ = games.front();
    }
    // The grid and the pane side by side, each scrolling by itself; in a narrow, upright window the pane over the
    // grid. (A phone held sideways is narrow and short: the pane over the grid there took all the room and pushed the
    // grid off the screen, the first game the only one to be had. Sideways it is beside, and over the grid the pane
    // takes at most half the height.)
    const ImVec2 screen = ImGui::GetMainViewport()->Size;
    const float avail = std::max(px(160), ImGui::GetContentRegionAvail().y - px(8));
    const bool beside = width >= px(820) || screen.x >= screen.y * 1.3f;
    const float pane = beside ? std::round(std::min(px(380), width * 0.34f)) : width;
    const float grid = beside ? width - pane - px(20) : width;
    const float pane_h = beside ? avail : std::round(std::min(px(300), (avail - px(16)) * 0.5f));
    const ImVec2 top = ImGui::GetCursorScreenPos();
    if (!beside) {
        ImGui::BeginChild("##pane", ImVec2(pane, pane_h), ImGuiChildFlags_NavFlattened);
        library_pane(fold ? tile_choice(picked_game_) : picked_game_, pane, pane_h);
        ImGui::EndChild();
        ImGui::SetCursorScreenPos(ImVec2(top.x, top.y + pane_h + px(16)));
    }
    ImGui::BeginChild("##grid", ImVec2(grid, beside ? avail : avail - pane_h - px(16)), ImGuiChildFlags_NavFlattened);
    {
        const float gap = px(14);
        // (the narrowest a tile may be: Small, as tiles always were, then Medium and Large ([games] card_size); a Large tile
        // fills a column alone where two would not fit. Extra small: many to a row, for a short screen (a phone held
        // sideways, where covers' tall tiles showed a row or two at a time); only the name and how it stands under it.)
        const std::string card_size = prefs_.get("games", "card_size");
        const bool tiny = card_size == "xsmall";
        // (with Pictures > Cover, tall tiles: a cover's 2:3, narrower so as many show)
        const bool covers = cover_pictures();
        float least = covers ? (card_size == "large" ? px(300) : card_size == "medium" ? px(220) : tiny ? px(96) : px(160))
                             : (card_size == "large" ? px(440) : card_size == "medium" ? px(320) : tiny ? px(150) : px(230));
        if (tiny) {
            // (and narrower still where two rows would not fit the grid's height, as on a short screen)
            const float grid_h = beside ? avail : avail - pane_h - px(16);
            const float two_rows = (grid_h - px(8) - gap) / 2 - px(50);
            least = std::min(least, std::max(px(64), std::floor(two_rows / (covers ? 1.5f : 0.58f))));
        }
        const int columns = std::max(tiny ? 3 : card_size.empty() ? 2 : 1, static_cast<int>((grid - px(12) + gap) / (least + gap)));
        const float tile_w = std::floor((grid - px(12) - gap * (columns - 1)) / columns);
        const float picture_h = std::round(tile_w * (covers ? 1.5f : 0.58f));
        // (under the picture: its name, its series, how it stands; Extra small: its name smaller, and how it stands)
        const float name_size = tiny ? 14.0f : 18.0f;
        const float tile_h = picture_h + (tiny ? px(50) : px(78));
        const ImVec2 origin = ImGui::GetCursorScreenPos() + ImVec2(px(4), px(4));
        const float grid_top = ImGui::GetWindowPos().y;
        const float grid_bottom = grid_top + ImGui::GetWindowHeight();
        ImDrawList* draw = ImGui::GetWindowDrawList();
        for (size_t k = 0; k < games.size(); k++) {
            const size_t which = games[k];
            const int col = static_cast<int>(k) % columns, row_at = static_cast<int>(k) / columns;
            const ImVec2 at = origin + ImVec2(col * (tile_w + gap), row_at * (tile_h + gap));
            const bool visible = at.y + tile_h >= grid_top && at.y <= grid_bottom;
            ImGui::SetCursorScreenPos(at);
            ImGui::PushID(static_cast<int>(which));
            ImGui::PushStyleColor(ImGuiCol_NavCursor, IM_COL32(0, 0, 0, 0));  // (the one ring is ours, drawn below)
            ImGui::SetNextItemAllowOverlap();  // (the favourite's star is a button over it)
            const bool pressed = ImGui::InvisibleButton("##tile", ImVec2(tile_w, tile_h), ImGuiButtonFlags_EnableNav);
            const bool by_nav = pressed && ImGui::GetCurrentContext()->NavActivateId == ImGui::GetItemID();
            ImGui::PopStyleColor();
            if (focus_tile_ && picked_game_ == which) {
                ui::focus_item();  // (Back from the pane: onto the tile it shows)
                ImGui::ScrollToItem();
                focus_tile_ = false;
            }
            const bool hovered = ImGui::IsItemHovered();
            const bool focused = ImGui::IsItemFocused() && ui::focus_shown();
            if (focused && picked_game_ != which) {
                picked_game_ = which;  // (the ring on it chooses it: the pane follows)
            }
            if (by_nav) {
                picked_game_ = which;  // (a gamepad's A, or Enter: into the pane, onto Play, for the game's switches too)
                focus_pane_ = true;
            }
            if (!visible) {
                ImGui::PopID();
                // Preload covers one row outside the viewport without emitting clipped geometry.
                if (at.y + tile_h >= grid_top - tile_h && at.y <= grid_bottom + tile_h) {
                    int pw = 0, ph = 0;
                    tile_picture(fold ? tile_choice(which) : which, pw, ph);
                }
                continue;
            }
            // (`which` the tile's game; `chosen` what it plays: the game, or the version or mod chosen in its pane)
            const size_t chosen = fold ? tile_choice(which) : which;
            const Slot& game = *slots_[which];
            Slot& one = *slots_[chosen];
            FileCheck file;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                file = one.file;
            }
            const bool usable = !one.checking && !one.file_path.empty() && file.usable();
            if (pressed && !by_nav) {
                if (picked_game_ == which && usable && !one.game.running()) {
                    play(chosen);  // (a second press on the one chosen plays it)
                } else {
                    picked_game_ = which;
                }
            }
            if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && usable && !one.game.running()) {
                play(chosen);
            }
            // (the star at the picture's top right: a press makes the game a favourite, or no longer one; the mouse's
            // only, a gamepad has the pane's)
            // (on a pixel's middle: the disc and the star's lines spread evenly round it)
            // (Extra small: a smaller disc, nearer the corner, less of a small cover under it)
            const float star_in = tiny ? px(15) : px(20);
            const ImVec2 star_centre(std::round(at.x + tile_w - star_in) + 0.5f, std::round(at.y + star_in) + 0.5f);
            ImGui::SetCursorScreenPos(star_centre - ImVec2(px(16), px(16)));
            const bool star_pressed = ImGui::InvisibleButton("##star", ImVec2(px(32), px(32)));
            const bool star_hovered = ImGui::IsItemHovered();
            if (star_pressed) {
                set_favorite(which, !favorite(which));
            }
            if (star_hovered) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            }
            ImGui::PopID();
            const bool picked = picked_game_ == which;
            draw->AddRectFilled(at, at + ImVec2(tile_w, tile_h), hovered ? p.control : p.surface, px(12));
            // (its picture, or its name on a plain ground)
            int pw = 0, ph = 0;
            SDL_Texture* texture = tile_picture(chosen, pw, ph);
            const ImVec2 pic_min = at, pic_max = at + ImVec2(tile_w, picture_h);
            if (texture && pw > 0 && ph > 0) {
                // (cut to the tile's shape, from the middle; a title's: whole, over that, blurred and dimmed)
                const Picture& picture = pictures_[slots_[chosen]->id];
                const bool title = picture.whole || picture.wide;
                const ImTextureRef image(static_cast<ImTextureID>(reinterpret_cast<intptr_t>(texture)));
                const float want = tile_w / picture_h, have = static_cast<float>(pw) / static_cast<float>(ph);
                ImVec2 uv0(0, 0), uv1(1, 1);
                if (have > want) {
                    const float keep = want / have;
                    uv0.x = (1 - keep) / 2;
                    uv1.x = 1 - uv0.x;
                } else {
                    const float keep = have / want;
                    uv0.y = (1 - keep) / 2;
                    uv1.y = 1 - uv0.y;
                }
                const ImU32 tint = usable ? IM_COL32_WHITE : IM_COL32(255, 255, 255, 110);
                const ImTextureRef ground(static_cast<ImTextureID>(reinterpret_cast<intptr_t>(picture.behind ? picture.behind : texture)));
                draw->AddImageRounded(ground, pic_min, pic_max, uv0, uv1, title ? IM_COL32(110, 110, 110, usable ? 255 : 110) : tint, px(12),
                                      ImDrawFlags_RoundCornersTop);
                if (title) {
                    const float scale = std::min(tile_w / static_cast<float>(pw), picture_h / static_cast<float>(ph));
                    const ImVec2 size(std::round(pw * scale), std::round(ph * scale));
                    const ImVec2 from(at.x + std::round((tile_w - size.x) / 2), at.y + std::round((picture_h - size.y) / 2));
                    const bool whole = size.y >= picture_h - px(12);  // (as tall as the tile: its corners at the tile's)
                    draw->AddImageRounded(image, from, from + size, ImVec2(0, 0), ImVec2(1, 1), tint, whole && size.x >= tile_w - px(12) ? px(12) : 0,
                                          ImDrawFlags_RoundCornersTop);
                }
            } else {
                // (a ground of its own colour, from its name, and the name large on it)
                unsigned hash = 2166136261u;
                for (char c : game.id) {
                    hash = (hash ^ static_cast<unsigned char>(c)) * 16777619u;
                }
                const ImVec4 tint = ImColor::HSV(static_cast<float>(hash % 360) / 360.0f, 0.32f, usable ? 0.24f : 0.15f);
                draw->AddRectFilled(pic_min, pic_max, ImGui::ColorConvertFloat4ToU32(tint), px(12), ImDrawFlags_RoundCornersTop);
            }
            // (a pill: a label on a dark, see-through ground with round ends, as the picture's tags; its width returned)
            const auto pill = [&](ImVec2 where, const char* label, ImU32 ink) {
                const ImVec2 size = ui::text_size(label, Font::Semibold, ui::size::kSmall) + ImVec2(px(14), px(6));
                draw->AddRectFilled(where, where + size, IM_COL32(8, 10, 14, 200), size.y / 2);
                ImGui::SetCursorScreenPos(where + ImVec2(px(7), px(3)));
                ui::text(label, Font::Semibold, ui::size::kSmall, ink);
                return size.x;
            };
            {
                // (the favourite's star, on a dark disc: filled for a favourite, an outline to make one)
                const bool on = favorite(which);
                draw->AddCircleFilled(star_centre, tiny ? px(11) : px(14), IM_COL32(8, 10, 14, star_hovered ? 230 : 200));
                draw_star(draw, star_centre, tiny ? px(7) : px(9),
                          on ? IM_COL32(255, 200, 60, 255) : IM_COL32(255, 255, 255, star_hovered ? 230 : 140), on);
            }
            if (!one.hardware.empty()) {
                const ImVec2 tag = ui::text_size(one.hardware.c_str(), Font::Semibold, ui::size::kSmall) + ImVec2(px(12), px(6));
                const ImVec2 tag_at = pic_max - tag - ImVec2(px(8), px(8));
                draw->AddRectFilled(tag_at, tag_at + tag, IM_COL32(8, 10, 14, 200), px(6));
                ImGui::SetCursorScreenPos(tag_at + ImVec2(px(6), px(3)));
                ui::text(one.hardware.c_str(), Font::Semibold, ui::size::kSmall, p.secondary);
            }
            // (how it stands, at the tile's foot, when there is more to say than that it is ready: playing, being
            // checked, no ROM set, or the version or mod it starts)
            const std::string status = one.game.running() ? std::string(Tr("Playing…"))
                                       : one.checking     ? std::string(Tr("Checking…"))
                                       : !usable          ? std::string(Tr("No ROM set"))
                                       : fold && chosen != which ? short_name(chosen)
                                       : mod_base(which) != std::string::npos
                                           ? TrFormat(one.version ? "Version of {}" : "Mod of {}", {slots_[mod_base(which)]->name})
                                           : std::string();
            // (a folded tile's versions and mods at the picture's top left, each a badge of its own)
            if (fold) {
                int versions = 0, mods = 0;
                for (size_t other : mods_in_library(which)) {
                    (slots_[other]->version ? versions : mods)++;
                }
                float x = px(8);
                if (tiny && versions + mods > 0) {
                    // (Extra small: one short badge, clear of the star)
                    pill(pic_min + ImVec2(x, px(8)), ("+" + std::to_string(versions + mods)).c_str(), p.text);
                } else if (versions > 0) {
                    const std::string label = versions == 1 ? std::string(Tr("+1 version")) : TrFormat("+{} versions", {std::to_string(versions)});
                    x += pill(pic_min + ImVec2(x, px(8)), label.c_str(), p.text) + px(6);
                }
                if (mods > 0 && !tiny) {
                    const std::string label = mods == 1 ? std::string(Tr("+1 mod")) : TrFormat("+{} mods", {std::to_string(mods)});
                    pill(pic_min + ImVec2(x, px(8)), label.c_str(), p.text);
                }
            }
            // Under the picture: its name, its series, and how it stands
            float y = picture_h + px(10);
            const float side = tiny ? px(7) : px(12);  // (the words' margin each side)
            ImGui::SetCursorScreenPos(at + ImVec2(side, y));
            ui::text(ui::fit_end(game.name, Font::Semibold, name_size, tile_w - 2 * side).c_str(), Font::Semibold, name_size,
                     usable ? p.text : p.secondary);
            y += ui::text_size("A", Font::Semibold, name_size).y + px(tiny ? 2 : 6);
            if (!one.series.empty() && !tiny) {
                ImGui::SetCursorScreenPos(at + ImVec2(px(12), y));
                const std::string series = TrFormat("Series: {}", {one.series});
                ui::text(ui::fit_end(series, Font::Regular, ui::size::kDetail, tile_w - px(24)).c_str(), Font::Regular, ui::size::kDetail,
                         usable ? p.secondary : p.tertiary);
                y += px(22);
            }
            if (!status.empty()) {
                ImGui::SetCursorScreenPos(at + ImVec2(side, y));
                ui::text(ui::fit_end(status, Font::Regular, ui::size::kDetail, tile_w - 2 * side).c_str(), Font::Regular, ui::size::kDetail,
                         usable ? p.secondary : p.tertiary);
            }
            if (picked) {
                draw->AddRect(at - ImVec2(px(2), px(2)), at + ImVec2(tile_w, tile_h) + ImVec2(px(2), px(2)), p.accent, px(14), px(3));
            } else if (focused) {
                draw->AddRect(at - ImVec2(px(2), px(2)), at + ImVec2(tile_w, tile_h) + ImVec2(px(2), px(2)), p.accent_soft, px(14), px(2));
            }
        }
        focus_tile_ = false;  // (its tile not in the grid now: no ring to move)
        const int rows = static_cast<int>((games.size() + columns - 1) / columns);
        ImGui::SetCursorScreenPos(origin + ImVec2(0, rows * (tile_h + gap)));
        ImGui::Dummy(ImVec2(1, px(8)));
    }
    ImGui::EndChild();
    if (beside) {
        ImGui::SetCursorScreenPos(ImVec2(top.x + grid + px(20), top.y));
        ImGui::BeginChild("##pane", ImVec2(pane, avail), ImGuiChildFlags_NavFlattened);
        library_pane(fold ? tile_choice(picked_game_) : picked_game_, pane, avail);
        ImGui::EndChild();
    }
}

// Beside the grid: the game chosen, to play, with its switches and the way to its own page
void App::library_pane(size_t which, float width, float height) {
    const ui::Palette& p = ui::palette();
    Slot& one = *slots_[which];
    ImDrawList* list = ImGui::GetWindowDrawList();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    list->AddRectFilled(at, at + ImVec2(width, height), p.sidebar, px(14));
    const float inner = width - px(44);
    ImGui::SetCursorScreenPos(at + ImVec2(px(22), px(20)));
    ImGui::BeginGroup();
    ui::text(one.name.c_str(), Font::Semibold, 21.0f, p.text, inner);
    // (whether the ring is in the pane, for Back: navigation)
    pane_focused_now_ = false;
    auto noted = [&](bool result) {
        pane_focused_now_ = pane_focused_now_ || (ImGui::IsItemFocused() && ui::focus_shown());
        return result;
    };
    // (its first button takes the ring when the tile was pressed with a gamepad or the keyboard)
    auto first = [&](bool result) {
        if (focus_pane_) {
            ui::focus_item();
            focus_pane_ = false;
        }
        return noted(result);
    };
    FileCheck file;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        file = one.file;
    }
    const bool usable = !one.checking && !one.file_path.empty() && file.usable();
    std::string facts;
    for (const std::string& part : {one.hardware, one.released, one.series}) {
        if (!part.empty()) {
            facts += (facts.empty() ? "" : "  ·  ") + part;
        }
    }
    if (!facts.empty()) {
        ui::gap(4);
        ui::text(facts.c_str(), Font::Regular, ui::size::kDetail, p.secondary, inner);
    }
    const size_t base = mod_base(which);
    const bool fold = fold_versions();
    if (base != std::string::npos && !fold) {
        ui::gap(4);
        ui::text(TrFormat(one.version ? "Version of {}" : "Mod of {}", {slots_[base]->name}).c_str(), Font::Regular, ui::size::kDetail,
                 p.secondary, inner);
    }
    // (a mod's maker, and its page: where its patch is had)
    if (!one.mod_author.empty()) {
        ui::gap(4);
        ui::text(TrFormat("By {}", {one.mod_author}).c_str(), Font::Regular, ui::size::kDetail, p.secondary, inner);
    }
    if (!one.mod_url.empty()) {
        ui::gap(4);
        const ImVec2 line = ImGui::GetCursorScreenPos();
        if (noted(ui::link("##mod-url", Tr("Get the patch"))) && interactive_) {
            SDL_OpenURL(one.mod_url.c_str());
        }
        ImGui::SetCursorScreenPos(ImVec2(line.x, line.y + px(22)));  // (a link leaves the cursor beside it)
    }
    if (const size_t game = base == std::string::npos ? which : base; fold && !mods_in_library(game).empty()) {
        // (the tile's Version list: the game, then its versions, then its mods; the one chosen is what the tile plays)
        std::vector<size_t> choices = {game};
        for (const bool versions : {true, false}) {
            for (size_t other : mods_in_library(game)) {
                if (slots_[other]->version == versions) {
                    choices.push_back(other);
                }
            }
        }
        std::vector<std::string> labels;
        int now = 0;
        for (size_t i = 0; i < choices.size(); i++) {
            const Slot& choice = *slots_[choices[i]];
            labels.push_back(i == 0 ? choice.name : choice.version ? short_name(choices[i]) : TrFormat("{} (mod)", {short_name(choices[i])}));
            if (choices[i] == which) {
                now = static_cast<int>(i);
            }
        }
        ui::gap(12);
        ui::text("Version", Font::Semibold, ui::size::kSmall, p.secondary);
        ui::gap(4);
        if (noted(ui::dropdown("##version", labels, now, inner / ui::scale()))) {
            prefs_.set("games", "version." + slots_[game]->id, slots_[choices[static_cast<size_t>(now)]]->id);
            prefs_.save();
            search_choice_.erase(slots_[game]->id);
        }
    } else if (const std::vector<size_t> mods = mods_in_library(which); !mods.empty()) {
        // (its mods: names that choose their tiles)
        ui::gap(8);
        ui::text("Mods", Font::Semibold, ui::size::kSmall, p.secondary);
        for (size_t mod : mods) {
            const ImVec2 line = ImGui::GetCursorScreenPos();
            ImGui::PushID(static_cast<int>(mod));
            if (noted(ui::link("##mod", ui::fit_end(slots_[mod]->name, Font::Regular, ui::size::kDetail, inner - px(8)).c_str()))) {
                picked_game_ = mod;
            }
            ImGui::PopID();
            ImGui::SetCursorScreenPos(ImVec2(line.x, line.y + px(22)));
        }
    }
    if (usable && file.versions.size() > 1) {
        // (the file's own versions: its regions, say)
        std::vector<std::string> labels;
        for (const launcher::FileVersion& version : file.versions) {
            labels.push_back(version.name);
        }
        int now = static_cast<int>(file_version(one, file));
        ui::gap(12);
        ui::text(one.about->file_versions, Font::Semibold, ui::size::kSmall, p.secondary);
        ui::gap(4);
        if (noted(ui::dropdown("##file-version", labels, now, inner / ui::scale()))) {
            set_file_version(one, file.versions[static_cast<size_t>(now)].id);
        }
    }
    ui::gap(12);
    {
        const std::string status = one.checking ? std::string(Tr("Checking…")) : one.file_path.empty() ? one.about->fileEmpty() : file_message(one, file);
        const ImVec2 dot = ImGui::GetCursorScreenPos() + ImVec2(px(4), px(8));
        list->AddCircleFilled(dot, px(4), usable ? p.success : one.file_path.empty() ? p.tertiary : p.danger);
        ImGui::SetCursorScreenPos(ImGui::GetCursorScreenPos() + ImVec2(px(16), 0));
        ui::text(status.c_str(), Font::Regular, ui::size::kDetail, p.secondary, inner - px(16));
    }
    ui::gap(16);
    if (usable || one.game.running()) {
        if (first(ui::button(one.game.running() ? "Playing…" : "Play", Kind::Primary, inner / ui::scale(), !one.game.running(), 50.0f))) {
            play(which);
        }
        const launcher::Online& online = one.about->online;
        if (online.host_argument) {
            ui::gap(10);
            if (noted(ui::button("Host online", Kind::Secondary, inner / ui::scale(), !one.game.running() && !online_elsewhere(which)))) {
                play(which, host_arguments(online));
            }
        }
    } else {
        if (first(ui::button("Choose ROM set…", Kind::Primary, inner / ui::scale(), !one.checking, 50.0f))) {
            if (ui::gamepad_in_use()) {
                open_browser(which, false);
            } else {
                choose_game_file(which);
            }
        }
    }
    // (a collection's pane in two boxes, so it is plain whose a setting is: THIS GAME ONLY (its star, its cover, its
    // own switches, its page) and EVERY GAME (the global switches, Toggle::global, which change every game at once))
    const bool split = collection_ != nullptr;
    const float pad = split ? px(12) : 0.0f;
    const float row_w = inner - 2 * pad;
    int game_count = 0;
    for (size_t i = 0; i < slots_.size(); i++) {
        game_count += collection_ && slots_[i]->has_program() && shown(i) ? 1 : 0;
    }
    ImVec2 box_at;
    auto box_begin = [&](const char* label, ImU32 color, bool every) {
        ui::gap(16);
        const ImVec2 head = ImGui::GetCursorScreenPos();
        draw_scope_icon(list, head + ImVec2(px(6), px(7)), px(5.5f), color, every);
        ImGui::SetCursorScreenPos(head + ImVec2(px(17), 0));
        ui::text(label, Font::Semibold, ui::size::kSmall, color);
        ImGui::SetCursorScreenPos(ImVec2(head.x, ImGui::GetCursorScreenPos().y));
        ui::gap(6);
        box_at = ImGui::GetCursorScreenPos();
        list->ChannelsSplit(2);
        list->ChannelsSetCurrent(1);
        ImGui::SetCursorScreenPos(box_at + ImVec2(pad, px(8)));
    };
    auto box_end = [&](ImU32 color) {
        const ImVec2 end(box_at.x + inner, ImGui::GetCursorScreenPos().y + px(6));
        list->ChannelsSetCurrent(0);
        list->AddRectFilled(box_at, end, with_alpha(color, 16), px(10));
        list->AddRect(box_at, end, with_alpha(color, 70), px(10), std::max(1.0f, px(1)));
        list->ChannelsMerge();
        ImGui::SetCursorScreenPos(ImVec2(box_at.x, end.y));
    };
    const ImU32 own_color = scope_own_color();
    const ImU32 every_color = p.accent;
    auto switch_row = [&](const launcher::Toggle& toggle) {
        const bool on = toggle_on(one, toggle);
        const ImVec2 row_at = ImGui::GetCursorScreenPos();
        ImGui::SetCursorScreenPos(row_at + ImVec2(0, px(8)));
        ui::text(Tr(toggle.title), Font::Regular, ui::size::kBody, p.text);
        ImGui::SetCursorScreenPos(row_at + ImVec2(row_w - px(44), 0));
        ImGui::PushID(toggle.key);
        if (noted(ui::toggle("##pane-toggle", on))) {
            set_toggle(one, toggle, !on);
        }
        ImGui::PopID();
        ImGui::SetCursorScreenPos(ImVec2(row_at.x, row_at.y + px(40)));
    };
    if (split) {
        box_begin(Tr("THIS GAME ONLY"), own_color, false);
    } else {
        ui::gap(18);
    }
    // (Favorite: its star, for the Favorites pill and Start up's Random favorite)
    {
        const bool on = favorite(which);
        const ImVec2 row_at = ImGui::GetCursorScreenPos();
        draw_star(list, row_at + ImVec2(px(9), px(19)), px(8), on ? IM_COL32(255, 200, 60, 255) : p.secondary, on);
        ImGui::SetCursorScreenPos(row_at + ImVec2(px(26), px(8)));
        ui::text("Favorite", Font::Regular, ui::size::kBody, p.text);
        ImGui::SetCursorScreenPos(row_at + ImVec2(row_w - px(44), 0));
        if (noted(ui::toggle("##pane-favorite", on))) {
            set_favorite(which, !on);
        }
        ImGui::SetCursorScreenPos(ImVec2(row_at.x, row_at.y + px(40)));
    }
    // (Cover: which of its game's covers its tile shows, where there are several to choose from: Pictures > Cover)
    {
        const size_t base = mod_base(which) != std::string::npos ? mod_base(which) : which;
        const Slot& game = *slots_[base];
        const int count = covers_to_choose(game);
        if (count > 1) {
            const int chosen = std::min(cover_choice(game.id), count - 1);
            const ImVec2 row_at = ImGui::GetCursorScreenPos();
            ImGui::SetCursorScreenPos(row_at + ImVec2(0, px(8)));
            ui::text("Cover", Font::Regular, ui::size::kBody, p.text);
            const std::string shown = TrFormat("{} of {}", {std::to_string(chosen + 1), std::to_string(count)});
            const float label_w = ui::text_size(shown.c_str(), Font::Regular, ui::size::kBody).x;
            int to = -1;
            ImGui::SetCursorScreenPos(row_at + ImVec2(row_w - px(48 * 2 + 16) - label_w, 0));
            if (noted(ui::button("<##cover-back", Kind::Secondary, 48.0f, true, 32.0f))) {
                to = (chosen + count - 1) % count;
            }
            ImGui::SetCursorScreenPos(row_at + ImVec2(row_w - px(48 + 8) - label_w, px(6)));
            ui::text(shown.c_str(), Font::Regular, ui::size::kBody, p.secondary);
            ImGui::SetCursorScreenPos(row_at + ImVec2(row_w - px(48), 0));
            if (noted(ui::button(">##cover-next", Kind::Secondary, 48.0f, true, 32.0f))) {
                to = (chosen + 1) % count;
            }
            if (to >= 0) {
                prefs_.set("covers", game.id, std::to_string(to + 1));
                prefs_.save();
                for (auto& picture : pictures_) {
                    picture.second.looked = 0;  // (its tile, and its mods' and versions', shown again now)
                }
            }
            ImGui::SetCursorScreenPos(ImVec2(row_at.x, row_at.y + px(40)));
        }
    }
    // (its own Display switches; a port's launcher of one game: all of them)
    for (const launcher::Toggle& toggle : one.about->display) {
        if (!split || !toggle.global) {
            switch_row(toggle);
        }
    }
    if (split) {
        // (its page: ROM set, board and the rest of what is its own)
        ImGui::SetCursorScreenPos(ImVec2(box_at.x + pad, ImGui::GetCursorScreenPos().y + px(4)));
        if (noted(ui::button("Game settings", Kind::Secondary, row_w / ui::scale()))) {
            open_details(which);
        }
        ui::gap(6);
        box_end(own_color);
        // (the switches every game shares: here for the game about to be played, but they are every game's)
        if (std::any_of(one.about->display.begin(), one.about->display.end(), [](const launcher::Toggle& t) { return t.global; })) {
            box_begin(Tr("EVERY GAME"), every_color, true);
            for (const launcher::Toggle& toggle : one.about->display) {
                if (toggle.global) {
                    switch_row(toggle);
                }
            }
            const ImVec2 foot = ImGui::GetCursorScreenPos();
            const std::string changes = TrFormat("Changes all {} games.", {std::to_string(game_count)});
            ui::text(changes.c_str(), Font::Regular, ui::size::kDetail, p.secondary, row_w * 0.55f);
            const char* more = Tr("More in Settings");
            const float more_w = ui::text_size(more, Font::Regular, ui::size::kDetail).x;
            const float under = ImGui::GetCursorScreenPos().y;
            ImGui::SetCursorScreenPos(ImVec2(foot.x + row_w - more_w, foot.y));
            if (noted(ui::link("##pane-settings", more))) {
                page_ = place_of(Page::Features);
                focus_page_ = ui::gamepad_in_use();
            }
            ImGui::SetCursorScreenPos(ImVec2(foot.x, std::max(under, ImGui::GetCursorScreenPos().y) + px(4)));
            box_end(every_color);
        }
        ui::gap(12);
        ui::text("Training, cheats, stages, the modes and every other option are in the game's own menu while playing (Esc, or the "
                 "menu button on a gamepad), and what you change there is kept for this game.",
                 Font::Regular, ui::size::kDetail, p.secondary, inner);
    } else {
        ui::gap(14);
        ui::text("Training, cheats, stages, the modes and every other option are in the game's own menu while playing: Esc, or the menu "
                 "button on a gamepad.",
                 Font::Regular, ui::size::kDetail, p.secondary, inner);
        ui::gap(16);
        if (noted(ui::button("Game settings", Kind::Secondary, inner / ui::scale()))) {
            open_details(which);
        }
    }
    if (!one.play_error.empty() || (!one.game.running() && one.game.exit_code() != 0)) {
        ui::gap(12);
        if (!one.play_error.empty()) {
            ui::text((one.name + ": " + one.play_error).c_str(), Font::Regular, ui::size::kDetail, p.danger, inner);
        } else {
            stopped_note(one, inner);
        }
    }
    ImGui::EndGroup();
    pane_focused_ = pane_focused_now_;
}
