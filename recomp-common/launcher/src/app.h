// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
// The launcher's pages: the player's game file, the optional features, controllers, Play. What is about one
// port comes from launcher::describe() (launcher.h) and the LAUNCHER_* definitions; a collection's launcher
// (LAUNCHER_COLLECTION) has several games, from launcher::describe_collection().
//
// All of it works with the arrow keys and Space or Enter, and with a gamepad (the d-pad or the left stick,
// A to press, B to go back to the sidebar or close a list, the shoulder buttons for the page before and
// after, the right stick to scroll), as well as with the mouse. A ring is round what they are on.
#pragma once

#include <SDL3/SDL.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <condition_variable>
#include <future>
#include <mutex>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "game_process.h"
#include "launcher.h"
#include "online.h"

#include <cstdint>
#include "own_shaders.h"
#include "clips.h"
#include "preview.h"
#include "start_cache.h"
#include "scene_page.h"
#include "pad_setup.h"
#include "settings.h"
#ifdef LAUNCHER_UPDATE_REPO
#include "update.h"
#endif
#ifdef LAUNCHER_MESSAGES_URL
#include "messages.h"
#endif

struct ImVec2;

// The launcher's own pages. A port's: Game, Features, Controllers. A collection's: Games (Library), Features and
// Controllers (for all the games), Multi game (if it has modes that play several games: launcher.h, MultiMode), then
// one page for each game whose file is chosen (Title). With the Tabs layout, Tools after Multi game.
enum class Page { Game, Features, Controllers, Library, Title, Multi, Online, Series, Tools, Count };

// A run that stopped with an error: its log, kept (logs/stopped-<when>.log), and what the runtime said stopped it
struct StoppedLog {
    std::filesystem::path path;
    std::string reason;
};
StoppedLog keep_stopped_log(const std::filesystem::path& folder);

// --play: straight into the game set up earlier (a collection's: --play ID), with `extra` after the launcher's
// own arguments for it. With needs_setup, return to the UI if the saved file is missing or unusable.
int play_directly(const std::string& id, const std::vector<std::string>& extra = {}, bool* needs_setup = nullptr);

// Portable mode (folders.h), before anything is read: its folder made, or the player told that it cannot be, and
// false (the launcher then stops: their things never go elsewhere without their knowing). The first time, the
// player is asked (`ask`) whether what the system's folders have is copied there; nothing is moved or written over.
bool prepare_folders(bool ask);

// The launcher's start, while its games' programs are asked for their features (App::App): the window's whole page a
// "Loading games…" line, so the window shows at once (on Windows each program's first start is scanned, and a
// collection's dozens took half a minute, with no window until they were done)
void draw_loading_screen();

// The player's UI scale multiplier from launcher.ini ([launcher] ui_scale; 1.0 when unset or unknown), read before
// App is constructed so the loading screen uses it too.
float saved_ui_scale();

// A title picture's pixel's width over its height (the folder's side-art.txt; 1 when it does not say)
double title_aspect(const std::filesystem::path& picture);

class App {
public:
    // waiting: called again and again while the games' programs are asked for their features, on the main thread
    // (the window drawn meanwhile: draw_loading_screen); none, for pictures, which wait without drawing
    explicit App(SDL_Window* window, const std::function<void()>& waiting = {});
    ~App();
    // Window events the launcher handles itself (dropped files, a key or button being chosen); false: pass to ImGui.
    bool consume(const SDL_Event& event);
    void frame();
    // The pages in the sidebar's order: the port's own, then the launcher's
    int page_count() const;
    void set_page(int page) { page_ = page; }
    // A collection's: the page of the game with this id (--page ID), if it has one; "multi": the Multi game page
    void set_page(const std::string& id);
    bool busy() const;
    bool any_running() const;
    // Called in place of a frame while the window is minimized: a player in the waiting room stays in it
    void minimized();
    // --press: the next key may be pressed (a port's launcher: nothing is busy; a collection's: nothing but its
    // games, so that a second can be started while one runs)
    bool ready_for_keys() const;
    // A window the player sees (not pictures for a test): with a gamepad connected the ring shows from the start
    void set_interactive();
    // While a key or a button is being chosen for an action (and until that button is let go), and while
    // the game runs (its gamepad is the game's), the arrow keys and the gamepad do not move the ring:
    // main.cpp switches them off for those frames. (A collection's launcher, whose games can run several at
    // once, is paused only while one runs and the launcher's window is not the one in front.)
    bool navigation_paused() const;
    // The gamepad being tested on the Controllers page (0: none): its buttons and sticks only show in the test there,
    // and move nothing in the launcher (main.cpp leaves it out of ImGui's gamepads), until its B is held for a second,
    // the test is stopped with the mouse or another gamepad, or the page is left
    SDL_JoystickID testing_pad() const { return testing_pad_; }
    // A finger dragged on a touch screen (main.cpp): over the sidebar (x, in the window's points, is in it) its list is
    // scrolled by `by` points, as the mouse wheel scrolls it; false where it is not the sidebar's
    bool scroll_sidebar(float x, float by);
    // Big Picture (big_picture.cpp): a collection's games full screen, for a TV or a cabinet, with a stick and buttons
    // alone. Opened from the top bar, the Start up card ([launcher] big_picture) or --big-picture; Esc leaves it.
    void open_big_picture();
    bool in_big_picture() const { return big_picture_.on; }
    // Text and UI scale multiplier chosen on the Settings page ([launcher] ui_scale); main.cpp multiplies the
    // display's content scale by it before each frame so changes apply immediately.
    float ui_scale() const { return ui_scale_; }

private:
    // Big Picture's: what is shown and how it is moved through
    struct BigPictureGame {
        size_t base;                  // the game
        std::vector<size_t> versions; // it and its versions and mods that can be played, it first
    };
    struct BigPicturePicture {
        SDL_Texture* texture = nullptr;
        SDL_Texture* blur = nullptr;  // (a picture's, behind it)
        float w = 0, h = 0;           // (its shape, its pixels' own shape counted)
        std::filesystem::file_time_type time{};
        Uint64 looked = 0;
    };
    struct BigPictureState {
        bool on = false;
        bool was_full_screen = false;  // (the window before it: as it was again after)
        std::string id;                // the game shown ([big_picture] game)
        unsigned held = 0;             // (the gamepads' directions held, and when they next repeat)
        Uint64 repeat_at = 0;
        std::map<std::filesystem::path, BigPicturePicture> pictures;
        std::map<size_t, std::pair<std::filesystem::path, Uint64>> screens;  // (a game's picture's file, and when it was looked for)
        // The live picture (Collection::preview_argument): the game's program run unseen for the game shown, once it
        // has been shown a moment; its frames in `live`
        launcher::Preview preview;
        launcher::clips::Player clip;  // (the game's video, made by Tools' Videos for Big Picture: shown before the live one)
        Uint64 clip_started = 0;
        std::map<size_t, std::pair<bool, Uint64>> clip_files;  // (whether a game has one, and when it was looked for)
        size_t preview_for = static_cast<size_t>(-1);
        Uint64 chosen_at = 0;                // (when the game or version shown last changed)
        std::set<size_t> preview_failed;     // (whose program ended without a frame: not started again)
        SDL_Texture* live = nullptr;
        int live_w = 0, live_h = 0;
        uint64_t live_serial = 0;
        std::vector<uint32_t> live_pixels;
    };
    enum { kBigLeft, kBigRight, kBigUp, kBigDown, kBigPlay, kBigVersion };
    BigPictureState big_picture_;
    void close_big_picture();
    void big_picture_frame();
    bool big_picture_event(const SDL_Event& event);
    void big_picture_pads();
    void big_picture_live(size_t which);  // (the live picture kept to the game shown: started, stopped, its frame taken)
    void stop_live_picture();
    SDL_Texture* big_picture_clip(size_t which, int& w, int& h);
    std::vector<std::string> preview_arguments(size_t which) const;
    std::vector<BigPictureGame> big_picture_games() const;
    size_t big_picture_place(const std::vector<BigPictureGame>& games) const;
    size_t big_picture_version(const BigPictureGame& game) const;
    std::string big_picture_base_label(const BigPictureGame& game) const;
    std::string big_picture_name(const BigPictureGame& game) const;
    void big_picture_move(int games_by, int versions_by);
    void big_picture_play();
    int big_picture_action(SDL_Scancode key, int button) const;
    const BigPicturePicture* big_picture_picture(const std::filesystem::path& path, double aspect, bool blurred);
    const BigPicturePicture* big_picture_title(size_t which);
    const BigPicturePicture* big_picture_screen(size_t which);

    // One game the launcher starts: a port's launcher has one, a collection's one for each of its games.
    struct Slot {
        const launcher::Description* about = nullptr;
        std::string id;                  // a collection's game's (a port's: "")
        std::string name;                // its name; its player folder is named by it
        std::string genre;               // a collection's game's genre (launcher::CollectionGame::genre), or ""
        std::string cover_name;          // (launcher::CollectionGame::cover_name, or "": its name)
        std::string series;              // a collection's game's series (launcher::CollectionGame::series), or ""
        std::string released, added, hardware;  // (launcher::CollectionGame's: for sorting and the hardware choice)
        std::string orientation;         // (launcher::CollectionGame's: "Tate", "Yoko" or "", for the screen choice)
        std::string mod_of;              // the id of the game it is a mod or a version of (launcher::CollectionGame::mod_of,
                                         // version_of), or ""
        size_t base_index = std::string::npos;  // cached index of mod_of's base game (npos: not a mod)
        std::vector<size_t> mod_children;       // slots whose base_index is this slot, in order_ order
        bool version = false;            // mod_of names the game it is a version of (version_of), not a mod's
        std::string mod_author, mod_url; // (launcher::CollectionGame's: a mod's maker and page, or "")
        std::string exe;                 // its program, beside the launcher
        std::string file_section;        // launcher.ini: where its file is ("game", or "game.<id>")
        std::string video_section;       // its Display switches ("video", or "video.<id>")
        std::filesystem::path folder;    // the player's folder for it: settings.ini, saves
        recomp::Ini settings;            // its settings.ini: features, controls
        std::vector<recomp::FeatureInfo> features;
        std::string features_error;
        std::string program_note;        // what its program's --list-features says of it (settings.h: FeatureListNote), or ""
        std::string file_path;
        launcher::FileCheck file;        // (under mutex_ when checked on a thread)
        std::atomic<bool> checking{false};
        std::thread checker;
        bool nearby_tried = false;       // (Description::find_nearby was asked: once, when it had no usable file)
        std::vector<int> values_before;  // its features' values when it was started (a collection's: what its menu changed)
        GameProcess game;                // its program, while it runs (a collection's games can run at once)
        bool was_running = false;
        // Started to host a match (Online), or to play one it joined: one online match at a time on a machine (a
        // second host would share the first one's UDP port, and nobody could connect to it)
        enum class Online { None, Hosting, Joined } online_run = Online::None;
        bool online_refused = false;  // (play_error says why a match could not be hosted or joined: the Online page shows it)
        std::string play_error;          // why it did not start, or ""
        std::filesystem::path stopped_log;  // its last run stopped with an error: that run's log, kept, or ""
        std::string stopped_reason;      // and what the log says stopped it ("recomp stop: <this>"), or ""
        // What another game's menu changed of a feature they share while this one was running: set when it
        // ends, unless its own menu changed the same feature
        std::vector<std::pair<std::string, int>> pending;
        // Its own shader preset (own_shaders.h) when it was started, and another game's menu's choice of one while it
        // ran, as `pending` (has_pending_own: there is one)
        std::string own_shader_before, pending_own;
        bool has_pending_own = false;

        explicit Slot(const std::filesystem::path& settings_path) : settings(settings_path) {}
        std::filesystem::path program() const;
        // (looked for on the disk at most every two seconds: the pages ask for each game many times a frame, and
        // a look on the disk is slow on Windows)
        bool has_program() const;
        mutable bool program_here = false;
        mutable std::chrono::steady_clock::time_point program_looked{};
        static std::chrono::steady_clock::time_point program_now;
    };
    // A feature more than one of a collection's games has, set for all of them at once
    struct Shared {
        recomp::FeatureInfo info;                      // as the first game that has it tells it
        std::vector<std::pair<size_t, size_t>> where;  // (game, feature) of each game that has it
    };
    // A row of a page's features: the feature, its value, a note under it
    struct FeatureRow {
        const recomp::FeatureInfo* info;
        int value;
        std::string note;  // ("": none)
        size_t index;      // in the list it came from
        std::vector<bool> hidden = {};  // (its choices left out of the dropdown: the port's choice_shown; empty: none)
    };

    // A game's feature on the pages: the port's feature_shown, given the game's file if it was found good
    // The Tabs layout (Description::layout): the pages as tabs along the top, a collection's games as a grid
    bool tabbed() const { return about_.layout == launcher::Description::Layout::Tabs; }
    void top_bar(float width);
    void find_card(float width);
    int tab_count() const;
    void library_grid(float width);
    void library_pane(size_t which, float width, float height);
    void open_details(size_t which);
    SDL_Texture* tile_picture(size_t which, int& w, int& h);
    SDL_Texture* icon_texture();  // (Description::icon_png, made once; nullptr: none)
    SDL_Texture* icon_ = nullptr;
    bool icon_tried_ = false;
    bool in_launcher(const recomp::FeatureInfo& info) const;
    void board_card(size_t which, float width);
    void controller_features_card(float width);
    // A Controllers page feature (Description::controller_features); a game that keeps its own of them, not every
    // game's ([games] own_controls; `feature` "": whether it does at all), and making it so or not
    bool controller_feature(const std::string& name) const;
    bool own_controls(const Slot& one, const std::string& feature) const;
    void set_own_controls(Slot& one, bool own);
    size_t controls_for_ = static_cast<size_t>(-1);  // (the Controllers page's Set for: a game, or past the list for every game)
    bool feature_shown(const Slot& one, size_t feature);
    // ... and which of its choices the port's choice_shown leaves out (empty: none)
    std::vector<bool> hidden_choices(const Slot& one, size_t feature);
    Slot& slot() { return *slots_[slot_]; }
    const Slot& slot() const { return *slots_[slot_]; }
    // The collection's games that have a page of their own (their program here, their file chosen and usable), in
    // the player's order
    std::vector<size_t> titled() const;
    std::vector<size_t> by_name(std::vector<size_t> games) const;
    // With "Only the games you have" on (launcher.ini [games] installed_only) and at least one game set up, the
    // Games, Features and Controllers pages leave out the collection's games whose file has not been chosen
    bool installed_only() const;
    // A collection's game on those pages: in this build and, with installed_only(), its file chosen (being
    // checked, or usable)
    bool shown(size_t which) const;
    // The player's favourite games (the star in the Games tab's pane; launcher.ini [games] favorites, ids with a space
    // between): a version or mod is its game's
    std::string favorite_id(size_t which) const;
    bool favorite(size_t which) const;
    void set_favorite(size_t which, bool on);
    // The collection's pages before its games': Games, Features, Controllers and, with modes for it, Multi game
    int fixed_pages() const;
    // A collection's games in the player's order: launcher.ini, [games] order (their ids; a game not in it comes
    // after those that are, in the collection's order). The player changes it by dragging a game's row in the
    // sidebar, or with Move up and Move down on the game's page.
    void load_order();
    // launcher.ini [games] sort: "" (the player's order), "name", "released" or "added" (the newest first): the order load_order() makes, the
    // player's own order kept beneath it (a game dragged while sorted makes what is shown the player's order)
    std::string sort_by() const;
    // The hardware the collection's games name (none, or one: no choice offered), and the one chosen
    // (launcher.ini [games] hardware; "": all)
    std::vector<std::string> hardwares() const;
    std::string hardware_chosen() const;
    // ... and the same for how the games' monitors stood ("Tate", "Yoko"; launcher.ini [games] orientation)
    std::vector<std::string> orientations() const;
    std::string orientation_chosen() const;
    // hardware_chosen() and installed_only(), worked out once a frame (frame() and a change of either forgets
    // them): every game's row on the pages asks for them, and each answer reads launcher.ini and every game
    void forget_filters() { filters_known_ = false; }
    mutable bool filters_known_ = false;
    mutable bool installed_only_ = false;
    mutable std::string hardware_chosen_, orientation_chosen_;
    void know_filters() const;
    // Whether the game is on the list as the hardware and the orientation chosen have it
    bool on_hardware(size_t which) const;
    // order_ with each series' games together, where its first game with a page is (else its first game)
    void group_order();
    // The games with a page as the places of the sidebar's list, in the player's order: a game, or a series' games
    // (two or more of them with a page: launcher::CollectionGame::series), which move together
    std::vector<std::vector<size_t>> units() const;
    bool grouped(const std::vector<size_t>& unit) const;
    // A row of the sidebar after the collection's own pages: a game's, or a series' (its games', shown under it
    // while it is open). A series' row is its page: its games, each to play or go to.
    struct Row {
        size_t game = 0;       // the game's; a series': its first game's
        bool series = false;   // the series' row
        bool inside = false;   // a game's row under its series' (or a mod's under its game's)
        bool mod = false;      // a mod's row under the game it is a mod of (Slot::mod_of)
    };
    std::vector<Row> rows() const;
    // launcher.ini, [games] open: the series whose rows are open (their names)
    bool series_open(const std::string& series) const;
    void open_series(const std::string& series, bool open);
    // A game's mods (Slot::mod_of): the game a mod is of, when that game has a page (else the mod is a game of its
    // own in the list: npos); the mods of a game that have a page, in the player's order; with_mods, a list of
    // games with each one's mods after it. launcher.ini, [games] mods_open: the games whose mods' rows are open (ids)
    size_t mod_parent(size_t which) const;
    size_t mod_base(size_t which) const;  // (the Library tab's: set up or not)
    std::vector<size_t> mods_in_library(size_t which) const;  // (those shown)
    // The Library's tiles: a game's versions and mods (mod_base) folded into its tile, unless launcher.ini [games]
    // versions_as_tiles=1 (a tile each, after the game's); the one of a tile's that is played (the game, or the one
    // chosen in its Version list: [games] version.<the game's id>, or one the search found by name); a version's or
    // mod's name past what it shares with its game's ("Ver 1.0", "CSL Edition")
    bool fold_versions() const;
    size_t tile_choice(size_t base) const;
    std::string short_name(size_t which) const;
    std::vector<size_t> mods_of(size_t which) const;
    std::vector<size_t> with_mods(const std::vector<size_t>& list) const;
    bool mods_open(const std::string& id) const;
    void open_mods(const std::string& id, bool open);
    void open_to(size_t which);  // (its series and its game's mods opened, so that its row and its page are there)
    // A change to the sidebar's rows (a series opened or closed, a game moved), the page shown staying the one it was
    // (a game's in a series that closes: the series')
    void keep_page(const std::function<void()>& change);
    void reorder(const std::vector<size_t>& list);  // titled() in a new order, kept in launcher.ini
    void move_game(size_t which, int place);  // to that place among its series' games (or as move_unit, one of none)
    void move_unit(size_t unit, int place);   // to that place among units()

    // Game file.
    void choose_game_file(size_t which);
    // (`starting`: the launcher's start: checked behind the window, whatever check_on_thread says)
    // (`checked`: the file's check, done already)
    void use_game_file(size_t which, const std::string& path, bool starting = false, const launcher::FileCheck* checked = nullptr);
    void clear_game_file(size_t which);
    // A file the folder the download was unpacked to had for a game, its check already done: its file, unless the
    // player chose one meanwhile, or the game's is usable (Description::find_beside)
    void adopt_file(size_t which, const std::string& path, const launcher::FileCheck& file);
    // That folder looked in, once, for the games that have no usable file (on a thread; frame() takes what it found)
    void look_beside();
    // (full_screen: the game full screen whatever its Display switch says: the Start up card's game)
    void play(size_t which, const std::vector<std::string>& extra = {}, bool full_screen = false);
    // Another game of the collection hosting a match, or playing one it joined, while it runs; or nullptr
    const Slot* online_elsewhere(size_t which) const;
    std::string online_busy(const Slot& other) const;  // why a match can't be hosted or joined while `other` runs
    // A collection's: every game's file looked for in a folder (on a thread), or a file or folder given to
    // whichever game takes it
    void find_in(const std::string& path);
    void choose_folder();
    // A folder of the Sound card's (Description::folders): chosen with the system's dialog or the launcher's browser
    void choose_folder_for(size_t which, int choice);
    void set_folder_choice(size_t which, int choice, const std::string& path);

    // Display switches (launcher.ini, [video]).
    bool toggle_on(const Slot& slot, const launcher::Toggle& toggle) const;
    void set_toggle(Slot& slot, const launcher::Toggle& toggle, bool on);
    // (a collection's: Toggle::global)
    std::vector<std::pair<size_t, const launcher::Toggle*>> global_toggles() const;  // (each by the first game that has it)
    void global_display_card(float width);
    void migrate_global_display();

    // Features (settings.h: the rules the game follows too).
    void load_features(Slot& slot, const std::string* preloaded = nullptr);
    std::vector<std::string> feature_lists_;  // (each game's --list-features output, made at once at the start)
    // Startup caches (features-cache.txt, rom-cache.txt) and background --list-features probe for uncached binaries
    launcher::FeatureCache feature_cache_;
    launcher::RomCache rom_cache_;
    struct RomCacheUpdate {
        std::string key;
        std::string path;
        launcher::FileCheck file;
    };
    std::vector<RomCacheUpdate> rom_cache_pending_;  // (under mutex_)
    bool rom_cache_dirty_ = false;
    Uint64 rom_cache_save_at_ = 0;
    struct FeatureResult {
        std::vector<size_t> slots;
        std::filesystem::path program;
        std::string output;
    };
    std::atomic<bool> features_loading_{false};
    bool features_save_pending_ = false;
    std::thread features_thread_;
    std::vector<FeatureResult> features_ready_;  // (under mutex_)
    void features_step();
    void rom_cache_step(bool force = false);
    std::string rom_cache_key(const Slot& one) const;
    int picture_loads_this_frame_ = 0;
    // (the start's checks: this many at once, behind the window while games appear as they finish)
    std::mutex start_gate_;
    std::condition_variable start_free_;
    int start_checks_ = 4;
    void find_shared();
    void give_shared();  // (a game new to the collection: what the others have of a shared feature)
    void set_preset(const std::string& preset);
    void set_feature(Slot& slot, size_t index, int value);
    void set_shared(size_t index, int value);
    void after_game(Slot& slot);
    void keep_stopped_log(Slot& slot);           // (it stopped with an error: its log kept before the next run)
    void stopped_note(Slot& slot, float width);  // (and what to send, and where)  // (a collection's game has ended: what its menu changed is the others' too)

    // Controls (bindings.h): what each player's keys and gamepad buttons do, kept in settings.ini. A
    // collection's are every game's, but for a game given a layout of its own (launcher.ini, [controls]: its id
    // = own). The Controllers page shows every game's layout or one game's (bind_slot_), and these act on it.
    const recomp::BindTable& shared_table() const;
    bool has_own_layout(size_t which) const;  // (its description has a table to lay out)
    bool own_layout(size_t which) const;
    void set_own_layout(size_t which, bool own);
    const recomp::BindTable& bind_table() const;
    recomp::Bindings& bind_layout();
    void bind(int player, bool gamepad, int action, SDL_Scancode key, recomp::PadInput input);
    void save_bindings();
    void write_bindings(Slot& slot, const recomp::BindTable& table, const recomp::Bindings& bindings);
    void bindings_after_game(size_t which);  // (its menu's Set up buttons: what it left is the layout now)
    bool capture(const SDL_Event& event);

    // The game file chosen with a gamepad: a list of folders and files in the launcher's own window.
    void open_browser(size_t which, bool folders);
    void list_folder(const std::filesystem::path& folder);
    void browser();

    void navigation();
    void sidebar(float height);
    void page(float width, float height);
    Page own_page(int index, size_t* which = nullptr) const;
    launcher::PageContext context(float width);
    void game_page(float width);
    void notice_card(float width);
    void library_page(float width);
    void title_page(size_t which, float width);
    void series_page(size_t which, float width);  // a series' page (`which`: one of its games)
    void features_page(float width);
    void controllers_page(float width);
    // The rows of a page's features under their categories, with the search box over them; set(row, value)
    // sets one
    // (`offered` and `set_offered`: a kFeatureMenuChoices feature's choices in the game's menu, settings.h MenuChoices)
    template <typename SetOffered>
    void menu_choices(float width, const FeatureRow& feature, std::vector<bool> offered, SetOffered set_offered);
    void set_menu_choices(Slot& one, size_t index, const std::vector<bool>& offered);
    // One feature's row in a card (feature_list's, and the Online page's Host a match card's)
    template <typename Set, typename Offered, typename SetOffered>
    void feature_row(float width, const FeatureRow& feature, Set set, Offered offered, SetOffered set_offered);
    template <typename Set, typename Offered, typename SetOffered>
    void feature_list(float width, const std::vector<FeatureRow>& rows, const char* none, Set set, Offered offered, SetOffered set_offered,
                      bool whole = true, bool search_here = true);
    void feature_search_box(float width);
    void file_card(size_t which, float width);
    // The versions of a game's file to choose from (FileCheck::versions): the one chosen, and choosing one ("": none)
    static std::string file_version_key(const Slot& one) { return std::string(one.about->file_key) + "_version"; }
    size_t file_version(const Slot& one, const launcher::FileCheck& file) const;
    std::string file_message(const Slot& one, const launcher::FileCheck& file) const;
    void set_file_version(Slot& one, const std::string& id);
    void display_cards(size_t which, float width);
    // Play, under the page's heading, and why the game didn't start; whether it can be played now (online_card's `ready`)
    bool play_button(size_t which, float width);
    void online_card(size_t which, float width, bool ready);
    // Under the game's other cards: its Online card, and Steam's (Linux)
    void play_cards(size_t which, float width, bool ready);
    // Host's arguments for a game's Online: listed under the player's name if they have one, and arcade while waiting
    // if they switched it on; and the row with that switch
    std::vector<std::string> host_arguments(const launcher::Online& online) const;
    // Join's: the match (a code or an address), and the player's name, which the game shows the other player
    std::vector<std::string> join_arguments(const launcher::Online& online, const std::string& match, bool watching = false) const;
    void arcade_row(float width, const launcher::Online& online, bool first = false);
    // The input delay the player chose for the matches they host (`delay_argument`), added to Host's and Invite's
    void delay_arguments(std::vector<std::string>& args, const launcher::Online& online) const;
    // The player's Allow spectators and Input delay: as chosen, or the game's defaults (Online::spectators_default,
    // delay_default)
    bool spectators_on(const launcher::Online& online) const;
    int delay_chosen(const launcher::Online& online) const;
    void lobby_card(size_t which, float width, bool ready);
    // The matches on this network (launcher::LanListener, no online service: cps2recomp #751), of every game, or of
    // `only`'s; drawn when there are some, or when the online service can't be reached
    void lan_card(float width, size_t only = SIZE_MAX);
    // The Online page (a collection with a lobby: Collection::lobby): host in the lobby in any game, and every game's
    // open matches
    void online_page(float width);
    void community_card(float width, const char* url, const char* title, const char* detail, const char* button);
    void load_online();
    // How often the lobby is fetched and the waiting room checked in at (ms): every 3 seconds (or 5 or 10, the player's
    // [online] refresh), at least 10 while the launcher isn't the window in front (a player in the room is gone 15
    // seconds after their last check-in: online/). With refresh 0 (Off) the room is still checked in at every 10, but
    // the lists shown are fetched again only by Refresh (refresh_lists)
    Uint64 online_every() const;
    int online_refresh() const;  // (seconds: 0, 3, 5 or 10)
    void refresh_lists();
    // The lobby's list from `url`, fetched again every online_every() while it is shown; the Online page's comes with the
    // waiting room's check-in instead (one request), from a service that gives it
    void follow_lobby(const std::string& url);
    // The waiting room (Collection::room): checked in at every online_every() while the Online page is open and no game
    // is running, and left when not; its card, and the invitations' card
    // The waiting room's URL and protocol: the collection's, or the one game's Online card's (nullptr: none)
    const char* room_url() const;
    int room_protocol() const;
    // A game's id in the waiting room: a collection's game's, or the one game's Online::game
    std::string room_game(size_t which) const;
    // A launcher of one game: its sidebar's pages in order, each a port's own page (its place in Description::pages) or
    // -1 - a Page; and the port's own page at a place (-1: none)
    std::vector<int> single_layout() const;
    int port_page(int index) const;
    int place_of(Page kind) const;
    void single_online_page(float width);
    void follow_room(bool here);
    // A card's small capitals, with "Updates every 3 seconds" at the right, and a spinner beside it while `fetching`
    void live_label(const char* text, float width, bool fetching);
    // A card's only row while there is nothing in it: `text`, with a spinner while `looking`
    void empty_row(float width, const char* text, bool looking);
    void country_row(float width);
    // The Online page's last cards: the player's own (name, country, invitations, blocked) and Join with a code
    void you_card(float width);
    void join_code_card(float width);
    void room_card(float width, const std::vector<size_t>& playable);
    void invitations_card(float width);
    std::vector<std::string> invite_arguments(const launcher::Online& online, const launcher::RoomPlayer& player) const;
    void block(const std::string& id);
    // A game that can be started now (its file chosen and good, its program there, not running)
    bool can_play(size_t which) const;
    // This launcher's version (LAUNCHER_VERSION, or ""), and whether a match's is the same (online play's must be)
    static const char* own_version();
    static bool version_matches(const std::string& version);
    void files_card(float width);
    void game_files_card(const Slot& one, float width);
    void folder_card(const char* title, const std::filesystem::path& where, bool portable, bool game, float width);
    void log_card(const Slot& one, float width);  // (a log to send for help: report.h)
    std::string log_about(const Slot& one) const;
    std::string log_said_, log_said_for_;  // (what Copy or Save did, and for which game)
    void tools_card(float width);
    // A Tool with each_game, while it runs (tool_run_): the games still to start, those running, and the count
    struct ToolRun {
        const launcher::Tool* tool = nullptr;
        std::vector<Slot*> waiting;
        std::vector<std::pair<Slot*, std::unique_ptr<GameProcess>>> running;
        int total = 0, done = 0, failed = 0, none = 0;
        std::string finished;  // what the last run did, shown on its row until the next ("" while it runs)
        const launcher::Tool* finished_tool = nullptr;
    };
    ToolRun tool_run_;
    // A Sound card's folder being made from a file (FolderChoice::make_button): the game running unseen, and what it
    // last said (`said`, shown on the row; after it ends, what it did or why it could not)
    struct FolderMake {
        size_t which = 0;
        int choice = -1;
        std::unique_ptr<GameProcess> game;
        std::filesystem::path folder, log;
        std::string said;
        bool failed = false;
        uint64_t looked = 0;  // (when the log was last read: SDL_GetTicks)
    };
    FolderMake folder_make_;
    // Files being added to a Sound card's folder on Android (FolderChoice::add_button), under mutex_: the row, whether
    // the picker is open or the files are being copied, and how many the last time added (-1: none yet)
    struct FolderAdd {
        size_t which = 0;
        int choice = -1;
        bool adding = false;
        int added = -1;
    };
    FolderAdd folder_add_;
    void add_folder_files(size_t which, int choice);
    void choose_make_file(size_t which, int choice);
    void folder_make_start(size_t which, int choice, const std::string& file);
    void folder_make_step();
    void tool_start(const launcher::Tool& tool);
    void tool_step();
    // The Tools tab: every game's saved scenes and replays (looked for on a thread while it shows), then the tools, where
    // the games' files are looked for and the player's folder
    struct SavedScene {
        size_t slot = 0;
        recomp::scenes::Saved scene;
    };
    struct SavedReplay {
        size_t slot = 0;
        launcher::SavedReplay replay;
    };
    struct SavedThings {
        std::vector<SavedScene> scenes;
        std::vector<SavedReplay> replays;
    };
    struct Opened {  // (a scene's page, written on a thread: opened in the browser once it is, by saved_step)
        std::filesystem::path page;
        std::string why;  // (why it could not be, or "")
    };
    void tools_page(float width);
    void scenes_card(float width);
    void replays_card(float width);
    void saved_look();
    void saved_step();
    void open_scene(const recomp::scenes::Saved& scene);
    bool saved_shown(size_t which) const { return saved_game_.empty() || slots_[which]->id == saved_game_; }
    SDL_Texture* scene_picture(const std::filesystem::path& path);
    SavedThings saved_;
    std::future<SavedThings> saved_looking_;
    bool saved_known_ = false;
    Uint64 saved_looked_ = 0;
    std::string saved_game_;                             // (the one game's shown: its id; "": every game's)
    bool all_scenes_ = false, all_replays_ = false;      // (Show all pressed)
    std::future<Opened> scene_opening_;
    std::filesystem::path scene_opened_;                 // (the scene being opened)
    std::string scene_error_;
    size_t replay_slot_ = std::string::npos;             // (the game last started with a replay: why it did not start)
    // A replay being made into a video (Collection::export_argument), by its game's program with no window: one at a time
    struct Exporting {
        size_t slot = std::string::npos;  // (npos: none)
        std::filesystem::path replay, video;
        int percent = 0;
        Uint64 read = 0;                  // (when its log was last read for how far it is)
    };
    Exporting exporting_;
    std::map<std::filesystem::path, bool> videos_made_;  // (a replay's video there or not, as last looked: forgotten when lists change)
    static std::filesystem::path replay_video(const std::filesystem::path& replay);
    void export_button(const SavedReplay& one, bool running);
    std::map<std::filesystem::path, SDL_Texture*> scene_pictures_;  // (nullptr: can't be read)
    void ui_scale_card(float width);
    void language_card(float width);
    // Start up (startup.h): open with the computer, full screen, straight into a game; the computer restarted or shut
    // down from the games' menu and from here
    void startup_card(float width);
    void close_button(ImVec2 at, ImVec2 cell, bool reachable);  // (the launcher's own, red, at the top right)
    void close_launcher();
    void start_game_step();      // (the Start up card's game, started once its file is checked)
    void power_after_game();     // (a game's menu asked for the computer to restart or shut down: done)

    // The Multi game page (a collection's MultiModes): a mode's choices and games, and the run of one
    void multi_page(float width);
    void multi_buttons(const launcher::MultiMode& m, float width, bool after);
    void multi_card(size_t mode, float width);
    int multi_value(size_t mode, size_t choice) const;  // (launcher.ini, [multi.<key>])
    // The mode's games the player can play (each with a page of its own), in the sidebar's order, and whether each is
    // chosen (launcher.ini, [multi.<key>] off: the ids of those that are not)
    std::vector<size_t> multi_games(size_t mode) const;
    bool multi_chosen(size_t mode, size_t which) const;
    void set_multi_chosen(size_t mode, size_t which, bool chosen);
    bool multi_shuffled(size_t mode) const;
    void start_multi(size_t mode);
    // The game whose turn it was has ended: the next one's turn (`done`: it ended with the mode's next_code), or the
    // run is over
    void multi_after(bool done);
    bool multi_play_next();  // (the next of the run's games that will start; false: none would)
    struct MultiRun {
        int mode = -1;               // the mode running (-1: none)
        std::vector<size_t> games;   // in the order they are played
        size_t at = 0;               // whose turn it is
        size_t played = 0;           // turns had
    };
    MultiRun multi_;
    std::string multi_message_;      // why the last run stopped
#ifdef LAUNCHER_UPDATE_REPO
    // Updates (update.h): the card on the first page, where it is drawn when there is a new version (`top`) or
    // at the page's end when there is not (`always`: at the top either way)
    void update_card(float width, bool top, bool always = false, bool titled = true);  // (titled: its heading above it)
    // The Tabs layout: a new version said in a strip under the tabs, on every page, with its Update button (and the
    // download's progress, and why it failed). Returns the height it takes, 0 with nothing to say.
    float update_banner(float width);
    float notice_strip(const char* name, float width, const std::string& title, const std::string& detail, bool roomy, float controls,
                       float control_height, const std::function<void(ImVec2)>& draw);
#ifdef LAUNCHER_MESSAGES_URL
    // The maintainer's messages, in a strip of the same kind: the height it takes, 0 with none (`below_another`: a line
    // between it and the strip above)
    float message_banner(float width, bool below_another);
#endif
    bool update_tried_ = false;  // (an install was begun: if it fails, the banner stays to say so)
    void show_update();          // (to the first page, where the update card is)
#endif
    // A newer version is out (or being installed): the Games row's dot, and the Online page's prompt
    bool update_news() const;

    const launcher::Collection* collection_ = nullptr;  // a collection's launcher's (a port's: none)
    SDL_Window* window_;
    int page_ = 0;
    // (the Tabs layout: the game chosen in the grid, and each game's picture: its last screen, picture.png, or its
    // newest screenshot; looked for again now and then)
    size_t picked_game_ = static_cast<size_t>(-1);
    // (the Tabs layout's Library: a gamepad's or the keyboard's press on a tile takes the ring to its pane's first
    // button, and Back from the pane takes it back to the tile)
    bool focus_pane_ = false, focus_tile_ = false, pane_focused_ = false, pane_focused_now_ = false;
    // The Library tab's filters (kept while the launcher is open): the text searched for and the series chosen
    char library_search_[96] = {};
    // The Library's drawers: closed when the launcher opens (a new version is said by update_banner)
    bool update_open_ = false, filter_open_ = false;
    float library_links_width() const;
    void library_sort(std::vector<size_t>& games);
    std::string library_sort_by() const;  // ("" the collection's order, "name", "played", "added")
    bool library_sort_down() const;       // (the other way: Z to A, latest played first)  // (the Filter & Sort drawer's order)
    std::map<std::string, long long> played_;      // (a game's id: its log's time, for Last played; 0: never played)
    double played_checked_ = 0;
    std::string library_series_;  // (a series' name, kOtherSeries, or empty: every game)
    bool library_favorites_ = false;  // (the Favorites pill: only the games starred)
    bool library_mods_ = false;   // (the Has mods pill: only the games with a mod, and their mods)
    std::map<std::string, std::string> search_choice_;  // (a game's id: its version or mod the search found by name)
    std::vector<std::string> listed_series_;  // (the series the Library has pills for, as last drawn)
    static constexpr const char* kOtherSeries = "\x01other";  // (the Other pill: the games in none of those)
    // (the Start up card's Start a game, [launcher] start_game: another game each time, of all or of the favourites)
    static constexpr const char* kRandomGame = "*random";
    static constexpr const char* kRandomFavorite = "*favorite";
    void library_links(float width);  // (the community's and the code's links, as text)
    struct Picture {
        std::filesystem::path path;
        std::filesystem::file_time_type time{};
        SDL_Texture* texture = nullptr;
        SDL_Texture* behind = nullptr;  // (a title's: it blurred, for the rest of the tile)
        int w = 0, h = 0;
        bool title = false;  // (the game's title, Collection::title_picture: shown whole)
        bool whole = false;  // (shown whole on it blurred: a title, or a game's picture with Pictures > Cover and no cover)
        bool cover = false;  // (the game's cover, covers.h)
        bool wide = false;   // (a cover far wider than 2:3: shown whole as well)
        Uint64 looked = 0;
    };
    std::map<std::string, Picture> pictures_;
    std::string pictures_choice() const;  // ([games] pictures, else the collection's default_pictures)
    bool title_pictures() const;
    bool cover_pictures() const;  // (Filter & Sort > Pictures > Cover: tall tiles, covers.h)
    int cover_choice(const std::string& id) const;  // (the game's cover chosen in its pane, from 0)
    int covers_to_choose(const Slot& game) const;   // (how many it has to choose from: 0 or 1, no choice)
    // Covers (covers.h): the Tools tab's card, and the download of the others (Collection::covers_url) on a thread of its own, a game at a time
    void covers_card(float width);
    void start_covers(bool again);
    void covers_step();
    std::thread covers_thread_;
    // The Tools tab's Videos for Big Picture (clips.h): each game's made in turn, on a thread of its own
    struct ClipRun {
        std::thread thread;
        std::atomic<bool> running{false}, stop{false};
        std::atomic<int> done{0}, failed{0}, total{0}, progress{0};
        std::string on, note;  // (the game being made, and what the last run did: under mutex_)
    };
    ClipRun clips_;
    void start_clips();
    void clips_row(float width);
    bool covers_asked_ = false;  // (downloaded once a run by itself, the first time the Library shows covers)
    std::atomic<bool> covers_running_{false}, covers_stop_{false};
    int covers_seen_ = -1;  // (covers_done_ when the tiles last looked again)
    std::atomic<int> covers_done_{0}, covers_got_{0}, covers_missing_{0}, covers_total_{0};
    std::string covers_note_;  // (under mutex_: how the last fetch ended, or why it stopped)
    std::filesystem::path folder_;          // the player's (a collection's: its own, with its launcher.ini)
    recomp::Ini prefs_;     // launcher.ini: where each game's file is, the Display switches
    float ui_scale_ = 1.0f;  // [launcher] ui_scale multiplier (0.75 .. 3.0)
    std::filesystem::path program_folder_;  // the launcher's
    std::vector<std::unique_ptr<Slot>> slots_;
    std::vector<size_t> order_;  // slots_, in the player's order (load_order)
    int dragging_ = -1;          // the game whose sidebar row is being dragged, or -1
    bool dragging_series_ = false;  // (its series' row: the series is being dragged)
    std::string opened_;         // the series opened in the last frame (its games' rows come out from under its row)
    float drag_grab_ = 0.0f;     //   (where in its row it was taken hold of)
    size_t slot_ = 0;       // the game the page shown is about
    const launcher::Description& about_;  // a port's (a collection's: its first game's, for what they all share)
    std::vector<Shared> shared_;

    mutable std::mutex mutex_;
    std::string picked_;  // from the file dialog (another thread)
    size_t picked_for_ = 0;
    bool picked_folder_ = false;
    int picked_choice_ = -1;  // (under mutex_) the Sound card's folder the dialog was for (-1: none)
    int picked_make_ = -1;    // (under mutex_) the Sound card's folder the file dialog was to make it from (-1: none)
    int picked_make_choice_ = -1;  // (under mutex_) ... while the dialog is open
    std::atomic<bool> finding_{false};  // looking in a folder for the games' files
    std::thread finder_;
    // A game's file found on a thread, with its check
    struct FoundBeside {
        size_t which;
        std::string path;
        launcher::FileCheck file;  // (the game's own check's, done on that thread)
    };
    std::vector<FoundBeside> found_;  // (under mutex_) what it found
    bool found_ready_ = false;        // (under mutex_)
    std::string find_message_;

    // The folder the download was unpacked to, looked in for the games that have no file (Description::find_beside)
    std::atomic<bool> beside_wanted_{false};  // (a game has find_beside, or candidates and a roms folder is beside, or another's program)
    std::atomic<bool> beside_started_{false};
    std::atomic<bool> beside_running_{false};  // (until frame() has taken what it found)
    std::atomic<bool> stopping_{false};        // (the launcher is closing: the look stops after the game it is on)
    std::thread beside_;
    std::vector<FoundBeside> beside_found_;  // (under mutex_)
    bool beside_ready_ = false;              // (under mutex_)

    char feature_search_[128] = {};  // what the Features page is narrowed to ("": all of them)
    bool focus_search_ = false;      // Ctrl+F (or Cmd+F): into the search box
    std::vector<std::string> menu_choices_open_;  // the features whose choices for the game's menu are shown

    // The player's own shader presets (Description::own_shaders, own_shaders.h): the shared folder ("" for none), what
    // was found in it (looked at again every two seconds while its rows are drawn), and the games the rows set (those
    // of the feature list being drawn)
    std::filesystem::path own_shaders_;
    std::vector<recomp::shaders::Preset> own_found_;
    std::chrono::steady_clock::time_point own_looked_{};
    std::vector<Slot*> own_shader_slots_;
    bool own_shader_feature(const recomp::FeatureInfo& info) const;
    // The rows under the feature: Your own preset and the folder's (set_choice chooses the feature's own choice)
    void own_shader_rows(float width, const FeatureRow& feature, const std::function<void(int)>& set_choice);
    void set_own_shader(const std::string& name);

    std::string steam_message_;  // what Add to Steam did
    char online_address_[256] = {};  // the Online card's Join address (launcher.ini [online] address)
    bool online_loaded_ = false;
    std::vector<std::string> online_here_;  // this machine's addresses, as the Host row says them
    char online_name_[64] = {};
    // (the Online page's Join with a code: what is typed, the lookup of which game it is for, and what it said)
    char join_code_[32] = {};
    bool join_code_open_ = false;  // (shown folded, under the page's other cards: the lobby's matches join without one)
    bool name_up_top_ = false;     // (no name when the page was first opened: its field at the top, until the launcher closes)
    std::future<launcher::CodeLookup> join_lookup_;
    std::string join_said_;
    int join_needs_ = -1;  // (a game whose file must be chosen first: Add…)
    // (an address typed in place of a code: its host asked what it is hosting (launcher::LanListener::ask), and when)
    std::string join_host_;
    int join_port_ = 0;
    uint64_t join_asked_ = 0;
    launcher::LanListener lan_;  // the player's name, as the lobby shows a match they host ([online] name)
    // (the lobby's list: fetched every few seconds while the card is shown, on another thread)
    std::future<std::pair<bool, std::vector<launcher::OpenMatch>>> lobby_fetch_;
    std::vector<launcher::OpenMatch> lobby_;
    std::string lobby_url_;
    bool lobby_failed_ = false;
    Uint64 lobby_at_ = 0;
    // (the waiting room's: the check-in on another thread, its last answer, and the invitations answered here, which
    // the service may still list until its next answer)
    std::future<launcher::Room> room_fetch_;
    launcher::Room room_;
    Uint64 room_at_ = 0;
    bool lists_asked_ = false;  // (Refresh pressed, the lists' refresh Off: the next lobby list and room players shown)
    bool room_in_ = false;
    bool room_lists_ = true; // (the check-in brings the Online page's lobby list too: until a service answers without it)
    std::vector<std::string> room_answered_;
    std::set<std::string> games_shown_; // (the players whose whole games list is open on the Online page)
    std::vector<std::string> room_chimed_;  // (the invitations that have been chimed for)
    // Challenges (a service whose players say `asks`): Invite asks, and no game starts until the player asked accepts.
    // This player's challenge waiting for an answer (`to` empty: none), with what starts the game once it is accepted
    struct Ask {
        std::string to, name, game;
        size_t which = 0;
        Uint64 since = 0;
    } ask_;
    // A challenge this player accepted, or theirs crossed with this player's: joined as soon as the asker's game
    // invites (`from` empty: none)
    struct Accepted {
        std::string from, name, game;
        Uint64 at = 0;
    } accepted_;
    std::future<bool> accept_fetch_;
    std::string room_note_;  // (what became of a challenge, said for a while on the Online page)
    Uint64 room_note_at_ = 0;
    Uint64 input_at_ = 0;    // (the last key, button or mouse press: no input for kAwayAfter, and the player is away)
    void challenge(size_t which, const launcher::RoomPlayer& player);
    void accept_challenge(size_t which, const launcher::Invitation& invitation);
    void follow_challenges();
    bool room_away() const;
    std::string challenge_said(const launcher::RoomPlayer& player) const;
    void challenge_card(float width);
#ifdef LAUNCHER_UPDATE_REPO
    std::unique_ptr<launcher::Updater> updater_;
#ifdef LAUNCHER_MESSAGES_URL
    std::unique_ptr<launcher::Messages> messages_;
    std::set<std::string> messages_closed_;  // (dismissed, until the launcher is next opened)
    std::string message_shown_;              // (the id of the one on the screen)
    bool message_never_ = false;             // (its "Do not show again", kept when it is dismissed)
#endif
    bool relaunched_ = false;  // (the new version has been started: this one quits)
#endif
    bool start_game_pending_ = false;  // (the Start up card's game, to start when the launcher opens)
    int power_armed_ = 0;              // (the Start up card's Restart (1) or Shut down (2), or the top bar's Shut down (3),
                                       // pressed once: they want a second)
    std::string startup_error_;        // (why the Start up card's last change did not take)
    int selected_pad_ = 0;
    SDL_JoystickID testing_pad_ = 0;  // (testing_pad())
    Uint64 test_back_since_ = 0;      // when the tested gamepad's B went down (held a second: the test stops)
    bool test_shown_ = false;         // the Controllers page drew the test in the last frame
    void pad_test_frame();
    // "Set up buttons": a controller's directions and buttons pressed one by one (pad_setup.h), kept for every game
    recomp::PadCapture pad_setup_;
    bool pad_setup_on_ = false;
    bool pad_setup_shown_ = false;    // the Controllers page drew the setup in the last frame
    Uint64 pad_setup_since_ = 0;      // when the step began (ten seconds with nothing pressed skips it)
    std::string bind_note_;           // what a left stick push did while an action waited (App::capture)
    int bind_note_action_ = -1;       //   (that action: said in its row)
    recomp::StickPushes capture_sticks_;  // the sticks, while an action waits
    std::string pad_setup_note_;      // what the last setup did, shown by its row
    SDL_JoystickID pad_setup_note_pad_ = 0;
    std::map<std::string, std::string> pad_defaults_;  // a controller's mapping as it was before a setup (by GUID), to go back to
    void remember_pad_defaults();
    void begin_pad_setup(SDL_JoystickID id);
    void end_pad_setup(bool save);
    void reset_pad_setup(SDL_JoystickID id);
    bool pad_setup_event(const SDL_Event& event);
    bool has_saved_pad_mapping(SDL_JoystickID id) const;
    recomp::PadChoices pad_choices_;  // which gamepad is which player's ([controllers]: every game's settings.ini)
    void choose_pad_player(const std::string& identity, int player);
    recomp::Bindings bindings_{};  // (a collection's are every game's)
    std::vector<recomp::Bindings> own_bindings_;  // (a collection's: each game's own layout, for those that have one)
    int bind_slot_ = -1;          // whose layout the Controllers page shows: every game's (-1), or one game's
    int bind_player_ = 0;         // whose buttons the Controllers page shows
    int capture_action_ = -1;      // the action waiting for a key or a button to be pressed for it, or -1
    bool capture_gamepad_ = false; //   (a gamepad's, or the keyboard's)
    std::vector<SDL_JoystickID> opened_pads_;  // gamepads opened so that their buttons are heard

    // The arrow keys and a gamepad.
    bool interactive_ = false;
    bool show_focus_ = false;      // show the ring as soon as there is something for it to be round
    bool starting_ = true;         // (the first time that is done)
    unsigned start_focus_ = 0;     // what the ring was first on, while it is still there: it goes to Play when Play can be pressed
    bool nav_hold_ = false;        // a button was just chosen for an action: nothing moves until it is let go
    bool focus_sidebar_ = false;   // put the ring on the sidebar's row for the page shown
    bool in_sidebar_ = false;      // the ring was in the sidebar in the last frame
    int focus_row_ = -1;           // ... on this row of it
    float sidebar_scroll_ = 0.0f;  // how far its list is scrolled (a long list, or a small window)
    int scrolled_for_ = -1;        // the page shown when it was last scrolled to
    unsigned focus_seen_ = 0;      // what it was on in the last frame
    bool focus_page_ = false;      // put the ring on the first thing in the page
    bool right_from_sidebar_ = false;  // Right was pressed in the last frame with the ring in the sidebar
    bool focus_close_ = false;     // put the ring on the close button (the Sidebar layout)
    bool close_focused_ = false;   // the ring was on the close button in the last frame
    bool page_at_top_ = true;      // the page is not scrolled
    unsigned up_from_ = 0;         // Up was pressed in the last frame with the ring on this (the Sidebar layout; 0: it was not)
    unsigned left_from_ = 0;       // Left was pressed in the last frame with the ring on this (0: it was not)
    bool popup_was_open_ = false;  // a list was open in the last frame (Back closes that, and does no more)

    struct BrowseEntry {
        std::string name;
        bool folder;
    };
    bool browse_open_ = false;     // open the list in this frame
    bool browse_moved_ = false;    // another folder is listed: back to its top
    bool browse_folders_ = false;  // a folder is being chosen (a collection's, to look in), not a file
    size_t browse_for_ = 0;        // the game a file is being chosen for
    int browse_choice_ = -1;       // ... or the Sound card's folder (Description::folders) being chosen
    std::filesystem::path browse_folder_;
    std::vector<BrowseEntry> browse_entries_;
};
