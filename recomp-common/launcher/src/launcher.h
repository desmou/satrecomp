// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
//
// What a port tells the shared launcher about itself. The launcher (the Game, Features and Controllers
// pages, Play) is the same program for every port; a port adds one file that defines launcher::describe()
// and, with it, the check of the player's game file. The names every part needs as text in the program
// (the game's name, its program, its app id, the variable naming a folder for tests, the disclaimer) are
// compile definitions set by launcher.cmake: LAUNCHER_GAME_NAME, LAUNCHER_GAME_EXE, LAUNCHER_APP_ID,
// LAUNCHER_HOME_ENV, LAUNCHER_DISCLAIMER.
#pragma once
#define RECOMP_LAUNCHER_SPECTATORS 1

#include <SDL3/SDL.h>

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "bindings.h"
#include "pad_setup.h"
#include "settings.h"

namespace launcher {

// One of the versions of the game a game file can be played as (another region's, say, in the same archive or beside it)
struct FileVersion {
    std::string id;   // kept in launcher.ini beside the file, and given to the game (Launch::file_version)
    std::string name; // in the list: "Japan 980123"
    std::string full; // what the check's message says with it chosen, or "" (the message as it is)
};

// What the port found the player's game file to be. The file is only ever read.
struct FileCheck {
    enum class Result {
        Good,      // the file the port was made from
        Usable,    // another release, or a kind this check cannot look into: the game may run
        NotUsable, // another game, not a game file, not there
    };
    Result result = Result::NotUsable;
    std::string message; // for the player
    // Optional: the versions the player may choose from with this file. Two or more: a list of them is shown with the
    // file, headed Description::file_versions. `version` is the one it is played as while none is chosen.
    std::vector<FileVersion> versions;
    size_t version = 0;
    bool usable() const { return result != Result::NotUsable; }
};

// A switch of the Display card, kept in launcher.ini under [video]
struct Toggle {
    const char *key;
    const char *title;
    const char *detail;
    bool on_by_default = false;
    // Another switch this one needs: switching this on switches that on, switching that off switches this off
    const char *needs = nullptr;
    // (a collection's launcher) one setting for every game, kept in launcher.ini under [video] and shown once, on the
    // Games page, instead of on each game's page and kept for each. A game that has no use for it (its `arguments`
    // never asks for it, or its program ignores it) is unaffected. Off: the switch is the game's own ([video.<id>]).
    // A port's launcher of one game has one page of settings already: no difference there.
    // A game's program that changes the switch itself (in its menu) finds launcher.ini in $RECOMP_LAUNCHER_INI, the
    // keys that are global, comma separated, in $RECOMP_LAUNCHER_GLOBAL, and the section of the others, which are the
    // game's own, in $RECOMP_LAUNCHER_VIDEO.
    bool global = false;
};

// What Play starts the game with
struct Launch {
    std::string file;                        // the player's game file
    std::string file_version;                // the version of it chosen (FileVersion::id), or "": the file decides. The
                                             // version's own file may be gone since: the game then plays what there is
    std::filesystem::path folder;            // the player's folder: settings.ini is in it, saves/ if asked for
    std::function<bool(const char *)> on;    // a Display switch's state, by its key
    // (a collection) the file chosen for another of its games, by the game's id: empty if none (a game that reads
    // another's files too, say)
    std::function<std::string(const char *)> file_of;
};

// A folder the player may choose for the game (a custom soundtrack's music files, say): a row of the Sound card with
// Choose… and Clear, kept in launcher.ini beside the game's file, given to the game as `argument FOLDER` while one
// is chosen (after the port's own arguments). The folder is only ever read by the launcher.
struct FolderChoice {
    const char *key;      // in launcher.ini, under the game's section
    const char *title;
    const char *detail;   // what it is for (shown while none is chosen)
    const char *argument; // "--soundtrack"
    // Optional: a button that makes the folder from a file of the player's (a soundtrack from the game's CD, say). It
    // asks for the file (`make_filter`), then starts the game unseen as Play does with `make_argument FILE FOLDER` after
    // its arguments, FOLDER being `make_folder` in the game's folder; the row shows each line the game writes as it
    // works, and once it ends with 0 the folder is the row's choice (else the row says its last line: why not). Its
    // output is kept in the game's logs/make.log. Not on Android. nullptr: no button.
    const char *make_button = nullptr;   // "From a Neo Geo CD…"
    const char *make_argument = nullptr; // "--soundtrack-from-disc"
    const char *make_folder = nullptr;   // "Neo Geo CD soundtrack"
    SDL_DialogFileFilter make_filter = {"File", "*"};
    const char *make_detail = nullptr;   // what it makes it from (the row's words while no folder is chosen, after `detail`)
    // Optional, Android only: in place of Choose… (which needs the port's activity to have pickFolder, and its game to
    // read a tree), a button that copies the files the player picks into `add_folder` in the game's folder, as Add ROM
    // sets… does into the launcher's. `add_folder` is where the game looks with no folder chosen. nullptr: Choose….
    const char *add_button = nullptr; // "Add music…"
    const char *add_folder = nullptr; // "soundtrack"
    const char *add_detail = nullptr; // the row's words there, in place of `detail` (nullptr: `detail`)
};

// Online play: two players, each on their own machine, one hosting and the other joining it. The game page gets an
// Online card under Play: Host starts the game with `host_argument` (it waits for the other player; the card says
// this machine's addresses to give them), Join with `join_argument ADDRESS` (the address typed, kept in launcher.ini
// under [online]). The game does the rest. nullptr: no card.
struct Online {
    const char *host_argument = nullptr; // "--host"
    const char *join_argument = nullptr; // "--join"
    int port = 0;                        // the UDP port the host waits on, as the card says it (0: none said)
    bool codes = false;                  // the game gives a host a code to hand out, which Join takes as well as an address
    const char *detail = "";             // the card's first lines: what a match is
    // A lobby: the matches hosts have listed, shown on the card to join with a press. `lobby` is the URL of the
    // game's list (JSON: {"matches": [{"code", "name", "waiting"}]}); a host lists its match when the player has
    // switched that on, with `list_argument`, and its name with `name_argument NAME` (given to Host and Join whenever the
    // player has a name, lobby or not: the game shows it to the other player). nullptr: no lobby.
    const char *lobby = nullptr;
    const char *list_argument = nullptr; // "--net-list"
    const char *name_argument = nullptr; // "--net-name"
    // Arcade while waiting: when the player switches it on ([online] arcade), Host adds `arcade_argument`, and the
    // host plays the game alone until the other player comes, who joins the game as it is. nullptr: no such switch.
    const char *arcade_argument = nullptr; // "--net-arcade"
    // Input delay: the host's choice of frames each player's controls wait ([online] delay, 0 to 8, under Host), which
    // Host and Invite add as `delay_argument N` when the player has chosen one (the game's own default otherwise); the
    // game tells the one joining. nullptr: no such choice.
    const char *delay_argument = nullptr; // "--net-delay"
    // ... or each player's own (delay_own): Join adds it too, and the row says so (the game tells the others its own)
    bool delay_own = false;
    // The delay the row shows, and Host, Invite and Join add, until the player chooses one (the game's own default)
    int delay_default = 2;
    // Inviting a player from the waiting room (Collection::room): Host with `invite_argument THEIRS:MINE` (the two
    // players' ids) and `invite_name_argument NAME` (theirs), and the player's own name with `name_argument`; the match
    // isn't listed. nullptr: no Invite.
    const char *invite_argument = nullptr;      // "--net-invite"
    const char *invite_name_argument = nullptr; // "--net-invite-name"
    // The waiting room for a launcher of one game (a collection's is Collection::room, on its Online page): the URL a
    // launcher checks in at every few seconds while the Game page, with this card, is open, and the protocol said with
    // it. The card then has the invitations waiting for this player and the room's players to invite (with
    // `invite_argument`). nullptr: none.
    const char *room = nullptr;
    int room_protocol = 0;
    // The game's id as the online service knows it (the invitations a game hosts say it), for a launcher of one game:
    // its game in the waiting room. A collection's games have theirs (CollectionGame::id).
    const char *game = nullptr;
    const char *watch_argument = nullptr; // watch a running match by code
    const char *spectators_argument = nullptr; // host opt-in to spectators
    // Whether Allow spectators is on until the player switches it ([online] spectators)
    bool spectators_default = false;
};

// The player's own shader presets (own_shaders.h): the choice of a feature's (a Shader feature's "Your own") that draws
// through a .slangp preset the player put in the shared shaders folder, shaders/ in the launcher's own folder. The
// launcher makes that folder when it starts and tells the games it starts where it is (RECOMP_SHADERS). Under the
// feature's row: Your own preset, a list of every preset found there (in its folders too), built anew as the folder
// changes, whose choice is kept by name in each game's settings.ini ([shader] own) and chooses `choice` too; and the
// folder's row, with its path and Open shaders folder (not on Android, where the row says why). nullptr: none.
struct OwnShaders {
    const char *feature = nullptr; // "shader"
    int choice = 0;                // its choice that draws through the player's own ("Your own")
};

struct InfoRow {
    const char *label;
    const char *text;
};

// Something the player should do before playing and might not know of (a file of the port's that an earlier release
// built, to build again, say): a card at the top of the Game page, in the accent, as an invitation's is
struct Notice {
    std::string heading; // over the card, in capitals ("REBUILD NEEDED")
    std::string title;   // "" for none: no card
    std::string detail;
    std::string button;  // a button that opens the port's own page named `page`; "" for none
    std::string page;
};

// What a page of the port's own is drawn with (ui.h and layout.h are the launcher's look)
struct PageContext {
    float width;                                 // of the page's column
    SDL_Window *window;                          // for file dialogs
    recomp::Ini &prefs;                          // launcher.ini
    recomp::Ini &settings;                       // settings.ini, which the game reads too
    const std::filesystem::path &folder;         // the player's folder
    const std::filesystem::path &program_folder; // where the launcher (and the game program) is
    bool playing;                                // the game is running
    int exit_code;                               // of its last run
    const std::string &play_error;               // why it did not start, or ""
    std::function<void()> play;                  // starts the game with the port's `arguments`
};

// A page of the port's own, in the sidebar before the launcher's pages
struct CustomPage {
    const char *name;
    void (*draw)(PageContext &page) = nullptr;
    // Optional: a file dropped on the window (to the page shown if it takes files, else to the first that does)
    void (*drop)(PageContext &page, const char *path) = nullptr;
    // Optional: true while the page has work on another thread, so that the window keeps being drawn
    bool (*busy)() = nullptr;
};

struct Description {
    // Under the game's name in the sidebar
    const char *subtitle = "native port";

    // The port's icon, a PNG in the program (tools/make_icons.sh's icon_png.h: kIconPng, kIconPngSize): the window's,
    // and beside the name in the top bar or the sidebar. A collection: its first game's. docs/ICONS.md.
    const unsigned char *icon_png = nullptr;
    size_t icon_png_size = 0;

    // The port's own pages (none: the launcher's three)
    std::vector<CustomPage> pages;
    // true: the launcher opens on the Game page (not on the first of the port's own, which stay above it in the
    // sidebar), and a dropped file goes to a page of the port's own only while that page is shown (else it is the
    // game file): for pages that are extras, not the way in
    bool open_on_game_page = false;
    // Online play on a page of its own after Game (hosting, joining, the lobby, the waiting room, as a collection's
    // Online page has them), rather than a card on the Game page. With Online::host_argument and join_argument.
    bool online_page = false;
    // The port's own pages after Game (and Online), before Features, rather than first
    bool own_pages_after_game = false;
    // A link to where the players talk (a Discord server, say), as Collection::community_url has it: at the top of
    // the Online page (online_page), else on the Game page under Play. nullptr: none.
    const char *community_url = nullptr;
    const char *community_title = "";
    const char *community_detail = "";
    const char *community_button = "Open";
    // Optional: the Game page's notice (Notice above), asked each time the page is drawn, with the player's folder
    std::function<Notice(const std::filesystem::path &folder)> notice;
    // false: no Game page (and no game file, check or Display card): the port's pages have Play
    bool game_page = true;

    // The Features page: its name, its first lines (nullptr: the usual ones about Pure and Enhanced), and
    // whether the player chooses a preset (without: the features alone; the launcher still makes
    // "enhanced" the preset of a new settings file, so kFeatureEnhanced features start on)
    const char *features_name = "Features";
    const char *features_intro = nullptr;
    bool presets = true;
    // Only the features marked kFeatureLauncher (settings.h) on the Features page, a game's page and the Online page:
    // what has to be set before a game starts. The rest are changed in the game's own menu, where they can be tried
    // on the picture (and still saved, and set by the presets).
    bool launcher_features_only = false;
    // How the launcher is laid out: Sidebar (the pages and a collection's games down the left), or Tabs (the in-game
    // menu's look: the pages as tabs along the top, a collection's games as a grid of pictures with the chosen one's
    // Play, switches and details beside it; LB/RB change tab). A collection takes its first game's.
    enum class Layout { Sidebar, Tabs };
    Layout layout = Layout::Sidebar;
    // With it: a small card of this category's features on each game's page, set for that game alone (the board's
    // own settings: "Board"); nullptr: none
    const char *board_category = nullptr;
    // ... and these features, by name, on the Controllers page ("keyboard_only")
    std::vector<const char *> controller_features;
    // The Controllers page's "Set up buttons" asks for these buttons, by these names, right after the directions: the
    // hardware's own (a Neo Geo's A B C D), each with the gamepad button the port's usual layout gives it ({"x", "A"}
    // when A is on West), so a stick's unlabelled buttons are set up as the board names them. The steps not named here
    // follow by their usual names (South button...). Keys: pad_setup.h's kPadSteps'. Empty: the usual order and names.
    std::vector<recomp::PadStep> pad_setup_buttons;

    // Where the original ran, as the Features page says it: "in the arcade", "on the console"
    const char *original = "";

    // The game file
    const char *file_heading = "GAME FILE";   // over its card
    const char *file_intro = "";              // the Game page's first lines
    const char *file_empty = "";              // in the card while none is chosen
    // Optional descriptions assembled from names and paths. Resolve them when shown, after any language change.
    std::function<std::string()> file_intro_text, file_empty_text;
    std::string fileIntro() const { return file_intro_text ? file_intro_text() : file_intro; }
    std::string fileEmpty() const { return file_empty_text ? file_empty_text() : file_empty; }
    const char *file_not_set_up = "";         // what --play says when none is chosen
    SDL_DialogFileFilter file_filter = {"Game file", "*"};
    const char *file_key = "file";            // its key in launcher.ini, under [game]
    const char *file_versions = "Version";    // over the list of the file's versions (FileCheck::versions)
    // Android: the game file needs files beside it (a disc image's .cue and its tracks), so the system's picker takes
    // several, all copied into the app's folder; the game file is the first of them with an extension file_filter
    // names (elsewhere the file is read where it is, beside its own)
    bool file_many = false;
    std::function<FileCheck(const std::string &path)> check;
    bool check_on_thread = false;             // for a check that reads a large file
    // Optional: whether a feature is offered with the game file chosen (one that only some releases of the game
    // have, say); false leaves it off the Features page (and a collection's game page). `file` is the chosen file
    // once its check found it good, else "". Called while drawing: keep it quick (remember what `check` found).
    std::function<bool(const std::string &feature, const std::string &file)> feature_shown;
    // Optional: whether one choice of a feature's is offered (by its number; 0, off, always is): one that needs
    // something the player may not have, as feature_shown, but for a choice; given the game's file as feature_shown
    // is, and the game's own folder (its settings, saves...). False leaves it out of the feature's dropdown, unless it
    // is the one chosen now. Called while drawing: keep it quick.
    std::function<bool(const std::string &feature, int choice, const std::string &file, const std::filesystem::path &folder)> choice_shown;
    // Optional: the player's own shader presets, under the feature that uses them (OwnShaders above; a collection's
    // are its first game's)
    OwnShaders own_shaders;
    // Optional: a game file near the program (a build inside the source tree), or ""
    std::function<std::string(const std::filesystem::path &program_folder)> find_nearby;
    // Optional: where in the folder the download was unpacked to (recomp::InstallFolder, folders.h) this game's
    // file may be: looked for when the launcher opens and the game has no file chosen, or the one it remembers is
    // not usable. A release's `roms` folder, say, whose zips are a game's set. Tried in turn with `check`, as
    // `candidates` are in a folder the player chose; the first that is usable becomes the game's file, unless the
    // player chose one meanwhile. Read only. On a thread, once for each game that has none: a port that reads the
    // whole folder should keep what it found.
    std::function<std::vector<std::filesystem::path>(const std::filesystem::path &install_folder)> find_beside;
    // Optional, for a collection: where in a folder the player chose this game's file may be (the names a
    // collection of such files gives it), tried in turn with `check`. Asked for that folder and for each folder in it
    // (folders.h, FoldersWithin), so the sets may be sorted into folders of their own.
    std::function<std::vector<std::filesystem::path>(const std::filesystem::path &folder)> candidates;

    // The game's arguments
    std::function<std::vector<std::string>(const Launch &launch)> arguments;
    bool saves_folder = false;                // make <folder>/saves before starting

    // The Game page's Sound card has one switch, "Muted" (off unless the player switches it on; kept in
    // launcher.ini under [audio]). When it is on the game is started with this argument after the port's
    // own. nullptr: no card (a game with no sound to switch off).
    const char *mute_argument = "--mute";
    // ... and below it, folders the player may choose (none: only the switch)
    std::vector<FolderChoice> folders;

    Online online;                            // the Online card (none unless its arguments are given)

    bool preset_summary = false;              // a line over Play saying which preset is chosen
    std::vector<Toggle> display;              // the Display card's switches (none: no card)

    // Controllers page. With actions, each player's keys and buttons can be chosen (bindings.h).
    recomp::BindTable bindings;
    const char *controls_heading = "WHILE PLAYING";
    std::vector<InfoRow> controls;            // what is fixed, as rows of text
};

// The port's own file defines this.
const Description &describe();

// ---- A collection: one launcher for several games -------------------------------------------------------
//
// A launcher built with LAUNCHER_COLLECTION defined starts any of several games, each a program of its own
// beside it (the ports of one toolkit, say); its file defines describe_collection() instead of describe(). The
// LAUNCHER_* definitions then name the collection (its name, program, folder, test variable, disclaimer).
//
// Its pages: Games (each game's file, which the launcher can find in a folder the player chooses, or which is
// dropped on the window; Play), Features (those that more than one of the games has, set for all of them at
// once, and the preset), Controllers (the same keys and buttons for all of them, or a game's own for a game that is
// given its own layout), Multi game (with modes that play several of the games one after another: MultiMode), and then
// a page for each game whose file has been chosen: Play, its Display switches and the features that are that game's
// alone.
//
// Each game keeps its settings and saves in its own folder (named by its name, as a launcher of its own keeps
// them), and its settings.ini has everything in it: the game started by itself, or from a Steam shortcut, plays
// as the collection set it. A feature changed in a game's own menu is set for the other games too when the game
// ends, if they have it.
struct CollectionGame {
    const char *id;          // short name: --play ID, --page ID, and its sections of the launcher.ini
    const char *name;        // as the player reads it; its folder too, unless `folder` says (as LAUNCHER_GAME_NAME is a port's)
    const char *exe;         // its program, beside the launcher (as LAUNCHER_GAME_EXE); two games may share one, started
                             // differently: one with no file of its own is given the other's, if its check takes it
    const char *home_env;    // a variable naming a folder to use instead of its own, for tests (LAUNCHER_HOME_ENV)
    Description description; // what a launcher of its own is told (its pages, if any, are not shown)
    // The series it is one of, as the player reads it ("Street Fighter Alpha"), or nullptr. Two or more games of a series
    // with a page of their own are under one row of the sidebar, which opens and closes and has a page of the series'
    // games, and are kept together in the player's order and on the Games page.
    const char *series = nullptr;
    // Its folder's name, when that is not `name` (a game given another name on the page, whose folder, with the
    // player's settings and saves in it, stays the one it had); nullptr: `name`.
    const char *folder = nullptr;
    // When it came out, as "YYYY-MM-DD" (or "YYYY-MM", "YYYY"), for sorting the games by it; nullptr: not known (last)
    const char *released = nullptr;
    // When it was added to the collection, as "YYYY-MM-DD" (the day its game first went into the port's main branch),
    // for sorting the games by it ("Date added": the newest first); nullptr: not known (last)
    const char *added = nullptr;
    // The hardware it ran on, as the player reads it ("CV1000"), or nullptr. When the games name two or more, the
    // Games page has a choice of which to list (all, or one of them), and the sidebar follows it.
    const char *hardware = nullptr;
    // The id of the game it is a mod of (a community change of that game's ROM set: "sf2hf"), or nullptr. Its row in
    // the sidebar is under that game's, which opens and closes like a series' row, so that a game's mods don't fill
    // the list; it moves with that game, and is listed after it on the Games page and its series' page.
    const char *mod_of = nullptr;
    // What kind of game it is, as the player reads it ("Fighting", "Shmup", "Beat 'em up"), or nullptr. The Library tab
    // (Layout::Tabs) has a pill for each distinct genre, to list only those games. (Last, so that a port's list of
    // values in order keeps its meaning: set it as `c.games.back().genre = "Fighting"`.)
    const char *genre = nullptr;
    // The id of the game it is another version of (an official revision or region of that game's: "ddpdfk" for its
    // Ver 1.0), or nullptr. Listed as a mod is (under that game's row in the sidebar), and in the Library tab folded
    // into that game's tile with its mods, chosen in the tile's Version list. A new version of a game that players
    // take as a game of its own (a Black Label) is not one: it has a tile of its own. (Set it or mod_of, not both.)
    const char *version_of = nullptr;
    // A mod's maker, as the player reads it ("retromeister"), and its page (where its patch is had: the collection
    // has the patched set's checksums, not the patch), or nullptr. Shown with it in the Library's pane.
    const char *mod_author = nullptr;
    const char *mod_url = nullptr;
    // Its cover's file name at Collection::covers_url, without ".png" ("Final Fight (World)"; covers.h), or nullptr: none
    // is downloaded for it. Several, apart by "||", are each downloaded, for the player to choose from in the game's pane
    // (the first is shown until they do). A mod or a version shows its game's cover.
    const char *cover_name = nullptr;
    // How its monitor stood, as the player reads it: "Tate" (turned on its side, taller than wide) or "Yoko" (as a TV
    // stands), or nullptr: not said. When the games name both, the Games page and the Library's Filter & Sort have a
    // choice of which to list, as for the hardware. (Last, as genre: `c.games.back().orientation = "Tate"`.)
    const char *orientation = nullptr;
};

// A choice of a multi-game mode's: a row of its card on the Multi game page, kept in launcher.ini under
// [multi.<the mode's key>]. One of `choices` (the first unless `initial` says), shown only while the choice
// `shown_with` (another of the mode's, by key; nullptr: always) has the value `shown_value`.
struct MultiChoice {
    const char *key;
    const char *title;
    const char *detail;
    std::vector<std::string> choices;
    int initial = 0;
    const char *shown_with = nullptr;
    int shown_value = 0;
};

// A key or button that does something while a multi-game mode's games play (the next game, say): a row on its card,
// with keycaps for `keys` (a key, a gamepad's button: either does it).
struct MultiButton {
    const char *title;
    const char *detail;
    std::vector<const char *> keys;
};

// A mode that plays several of a collection's games one after another, on its own page (Multi game). The player
// chooses which of the games that have it are played, in the sidebar's order or shuffled, and the mode's choices;
// Start starts the first with what its Play starts it with and the mode's arguments after that. A game that ends with
// `next_code` has had its turn, and the next is started (after the last, the first again: shuffled anew); ended any
// other way (the player quit it), the mode stops.
struct MultiMode {
    const char *key;                 // its section of launcher.ini: [multi.<key>]
    const char *title;               // its card's heading, and Start's row
    const char *detail;              // what it is
    std::vector<const char *> games; // the ids of the games that have it
    std::vector<MultiChoice> choices;
    std::vector<MultiButton> buttons; // what works while it plays (shown under its choices, and while it plays)
    // The arguments for it, by the choices' values (in the order of `choices`)
    std::function<std::vector<std::string>(const std::vector<int> &values)> arguments;
    int next_code = 3;
};

// A file the collection ships beside its games that the player opens in another program (a page for the browser, say):
// a row of the Games page's Tools card, whose button has the system open it. `file` is its name beside the programs
// (Linux, Windows) or in the app's Resources (macOS); a row whose file is in neither is not shown. Not on Android.
// Or, with `each_game`, a job done for every game: its button starts each game whose file is set up (and whose program
// is there) as Play does, with these arguments after its own, `at_once` at a time, the row showing a bar of the games
// done and a Stop button (which starts no more; those running finish). A game is expected to do its job unseen and
// end: 0 done (or nothing to do), `none_code` nothing of the kind for that game; any other code is counted as failed.
struct Tool {
    const char *title;
    const char *detail;
    const char *button;                     // "Open"
    const char *file = nullptr;             // "diorama.html"
    std::vector<const char *> each_game{};  // {"--make-side-art-here"}
    int at_once = 2;
    int none_code = 2;
};

// A match the player's game kept, for the Tools tab's Replays (Collection::replays)
struct SavedReplay {
    std::filesystem::path path;
    std::string detail;       // what the row says under the game's name (when, how long, whom against)
    long long when = 0;       // (the newest first, all the games' together)
    bool playable = true;     // false: greyed, with no button; `detail` says why
};

struct Collection {
    const char *subtitle = "";
    const char *intro = "";       // the Games page's first lines
    // A game's title screen as a picture the game makes, in its saves folder ("side-art/title.png"): Filter & Sort then
    // has Pictures, Last screen or Title screen, and with Title screen a game's tile shows it where it is there (whole,
    // its pixels' shape from the side-art.txt beside it). nullptr: no such choice.
    const char *title_picture = nullptr;
    // The Pictures choice when launcher.ini has no [games] pictures key at all ("cover", "title", ""); a player who
    // chose another option has the key saved and keeps it. nullptr: "cover".
    const char *default_pictures = nullptr;
    // Covers (covers.h): where the games' covers are downloaded from for the player, a game's CollectionGame::cover_name
    // and ".png" after it ("https://raw.githubusercontent.com/libretro-thumbnails/MAME/master/Named_Boxarts/"), and what
    // the Tools tab's Covers card calls that place ("the libretro project's arcade flyers"). nullptr: the player's own alone.
    const char *covers_url = nullptr;
    const char *covers_from = "";
    const char *find_title = "";  // the row that looks in a folder for every game's file, and what it says
    const char *find_detail = "";
    std::vector<CollectionGame> games;
    // The keys and buttons every game shares (no actions: the first game's description's). A game whose
    // description has a table of its own can be given a layout of its own on the Controllers page, with that
    // table's buttons and names; the shared table's actions its own has not got are "none" in its settings.ini.
    recomp::BindTable bindings;
    // Modes that play several of the games one after another (none: no Multi game page)
    std::vector<MultiMode> multi;
    const char *multi_intro = "";  // the Multi game page's first lines
    // Online play's lobby for every game (a game's own is its Online card's: Online::lobby): the URL of every game's
    // open matches ({"matches": [{"game", "code", "name", "waiting"}]}, `game` a CollectionGame's id). With it, an
    // Online page after Multi game: every game's open matches to join, and a match to host in the lobby in any of
    // the games (with its Online's list and name arguments). nullptr: no page.
    const char *lobby = nullptr;
    const char *online_intro = ""; // the Online page's first lines
    // Join with a code, on the Online page: the URL a match's code is put at the end of, which answers which game it is
    // for ({"game", "title"}; 404: none), so that the right game is started with its Online's join argument and the
    // code. nullptr: no such section.
    const char *code_lookup = nullptr;
    // The waiting room, on the Online page: the URL a launcher checks in at every few seconds while the page is open
    // (online.h: room_check_in; `/leave` and `/decline` after it), which lists the other players there to invite to
    // a match (with their game's Online::invite_argument), and gives the invitations waiting for this one, each
    // accepted by joining its code. `protocol` is said with it: only players with the same are listed. nullptr: none.
    const char *room = nullptr;
    int room_protocol = 0;
    const char *file_name = "game file"; // what a game's file is called, as the Online page says it ("ROM set")
    // The Tools card: on the Tools tab (Layout::Tabs), or on the Games page after the games (none: no card)
    std::vector<Tool> tools;
    // The Tools tab's Saved scenes (Layout::Tabs; scene_page.h): every game's saved scenes, clips and whole stages, each
    // opened in the viewer in the browser. The viewer's file, shipped as a Tool's; nullptr (or not there): no such card.
    const char *scene_viewer = nullptr;
    const char *scenes_hint = "";  // (what its card says while there are none: how to save one)
    // The Tools tab's Replays: the matches kept in a game's saves folder (called on a thread of its own), and the argument
    // before the path of the one its game is started with. None: no such card.
    std::function<std::vector<SavedReplay>(const std::filesystem::path &saves)> replays;
    const char *replay_argument = nullptr; // "--match-replay"
    // ... and the one after it that makes the match into a video instead, with no window, the game's picture alone, the
    // path of the MP4 after it (in the saves folder's videos/, named as the replay is): an Export button beside Watch.
    // The program prints "export: FRAME/FRAMES" lines as it goes, for the button to show how far it is, and leaves no
    // file unless the video was all made. nullptr: no such button.
    const char *export_argument = nullptr; // "--export-video"
    // The argument that starts a game's program unseen and unheard in its attract show, its frames sent down its output
    // (preview_frames.h): Big Picture's live picture of the game chosen. nullptr: Big Picture shows still pictures.
    const char *preview_argument = nullptr; // "--preview"
    // ... and the one that runs it the same way as fast as the machine goes: the Tools tab's Videos for Big Picture, a
    // few seconds of each game's show kept to play at once (clips.h). nullptr: no such row.
    const char *clip_argument = nullptr; // "--preview-video"
    const char *replays_hint = "";
    // The category of the features the Online page shows too, as the Features page does (what a match shows: the
    // ping...), or nullptr
    const char *online_features = nullptr;
    // ... and of those, the ones the Online page shows in its Host a match card instead, under Host (the host's choices
    // for the match: "online_set", say), comma-separated, or nullptr
    const char *online_host_features = nullptr;
    // A link at the top of the Online page to where the players talk (a Discord server, say): its row's title and
    // detail, and the button that opens `community_url` in the browser. nullptr: none.
    const char *community_url = nullptr;
    const char *community_title = "";
    const char *community_detail = "";
    const char *community_button = "Open";
    // A link to where the code is (a GitHub repository): the Library tab (Layout::Tabs) shows it as a text link beside
    // the community's, above the filters, and the Games page (Layout::Sidebar) under its heading. `repo_title` is its
    // words ("Source code"). nullptr: none.
    const char *repo_url = nullptr;
    const char *repo_title = nullptr;
};

// A collection's own file defines this (and not describe()).
const Collection &describe_collection();

} // namespace launcher
