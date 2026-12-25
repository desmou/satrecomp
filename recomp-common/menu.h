// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
// The in-game menu shared by recomp ports (native ports of games made by static recompilation): save states
// (save, load, slot), the speed the game runs at, what the game itself offers (rows the host names, and its
// optional features and commands, a page for each of their categories), and leaving the game.
//
// It knows nothing of any game or system, and nothing of SDL. The host (a port's frontend) says what the
// rows are, opens it, stops the game while it is open, gives it the player's presses as the bits below and
// carries out what Buttons returns; the menu draws itself over a copy of the game's picture.
//
// C++17, no dependencies. C hosts use menu_c.h.
#pragma once

#include "text.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace recomp {

// The menu's own buttons. The host turns its system's into these (several of the system's may be one).
enum : unsigned {
    kMenuUp = 1,
    kMenuDown = 2,
    kMenuLeft = 4,
    kMenuRight = 8,
    kMenuConfirm = 16, // chooses a row, changes it, goes into a page (as Right does)
    kMenuBack = 32,    // leaves a page for the one it was reached from; on the first page, closes the menu
    // The tabbed menu's (MenuConfig::tabs; the page menu passes over them)
    kMenuTabPrev = 64,  // the tab before (LB, Q), around
    kMenuTabNext = 128, // the tab after (RB, E), around
    kMenuDefault = 256, // the option chosen back to its default (X, Delete)
    kMenuHotkey = 512,  // a hotkey for the option chosen (Y, H): the host listens for it (Menu::Listening)
};

// What the mouse did (Menu::Mouse), at a place in the picture the menu was last drawn over
enum class MenuMouse {
    Move,      // over a row: that row is chosen
    Click,     // the left button: on a row, chooses it and does what Confirm does there
    Back,      // the right button (anywhere): what Back does
    WheelUp,   // the wheel: the row above, as Up
    WheelDown, // the row below, as Down
    Drag,      // moved with the left button held (on the colour wheel; elsewhere nothing)
};

// A row of the first page.
struct MenuRow {
    enum Kind {
        Save,   // "Save state": Buttons returns Chosen::Save
        Load,   // "Load state": Chosen::Load
        Slot,   // the slot (1 to MenuConfig::slots) those two use
        Speed,  // one of MenuConfig::speeds (left out when there are none)
        Pages,  // stands for several rows: the commands of no category, then a row for each category's page
        Page,   // a row for one page, named by `title`, wherever the host wants it; Pages then leaves it out
        Action, // the host's own: Chosen::Action with its id
        Quit,   // "Quit game": Chosen::Quit
        Resume, // closes the menu
        Mute,   // "Mute": off or on, through MenuConfig::muted and setMuted (left out without them)
        Reset,  // "Reset game": Chosen::Reset (the host starts the game again, as if switched off and on)
        ResetOptions, // "Reset all options": first asks "Are you sure?" (No, Yes; No chosen at first, Back is No);
                      // on Yes, the speed back to full, and Chosen::ResetOptions (the host puts every option back as
                      // it first was)
        ResetPage,    // "Reset all": resets every option on this page (and its subpages) back to its default
        Restart,  // "Restart the computer": shown only when the launcher offers it (RECOMP_POWER_FILE, set by its Start up
                  // card's "Shut down from the game's menu"); a first press arms it, a second writes "restart" to that
                  // file and gives Chosen::Quit: the game quits as it always does and the launcher restarts the computer
        Shutdown, // "Shut down the computer": the same, with "shutdown"
    };
    Kind kind;
    int id;                  // Action: handed back when chosen
    std::string title;       // Action; Page: the page's name
    std::string description; // Action; Reset, ResetOptions: in place of the menu's own words (what they leave as it is, say)
    MenuRow(Kind kind, int id = 0, std::string title = {}, std::string description = {})
        : kind(kind), id(id), title(std::move(title)), description(std::move(description)) {}
};

// An optional feature of the game: on or off, or a choice of several things.
struct MenuFeature {
    std::string category; // the page it is on
    std::string title;
    std::string description;
    // For a choice: the names, the first being the one that means off. Empty: on (1) or off (0).
    std::vector<std::string> choices = {};
    // A choice of many (stages, say) whose player keeps favourites (MenuConfig::favourite): Confirm on its row marks the
    // choice shown as one, or not (any of them: a list of stages may have none that means off), and a row under it goes
    // through the favourites alone
    bool favourites = false;
    // A choice drawn as a slider (settings.h's kFeatureSlider): the first choice at its right end, Left goes on to the
    // later ones and Right back, stopping at the ends
    bool slider = false;
};

// Something the game can do when asked: Chosen::Command with its place in MenuConfig::commands.
struct MenuCommand {
    std::string category; // the page it is on ("": the first page, where the Pages row is)
    std::string title;
    std::string description;
};

// More about a page than its name, for the pages that need it. A page is a category of features and
// commands; one with a parent is reached from the parent's page, not from the first.
struct MenuPage {
    std::string name;        // the category
    std::string parent;      // the page its row is on ("": the first page)
    std::string description; // what its row says ("": "The page of <name> choices.")
    bool counts = true;      // its row says how many of its features are on
    // Speed and Mute rows at the top of this page, rather than on the first page (other kinds are left out here)
    std::vector<MenuRow::Kind> rows = {};
    // Its commands first, above those rows (the Training mode page's Start, which a player comes to the page for)
    bool commandsFirst = false;
};

// A tab of the tabbed menu (MenuConfig::tabs): the rows of its pages one after another (each page's under a heading of
// its name, when there are more than one), then rows of the first page's kinds. A page under one of them is a
// row that opens it in the tab's place (Back comes out of it). A tab with nothing on it is left out.
struct MenuTab {
    std::string name;
    std::vector<std::string> pages;
    // After the pages: Action, Page, Speed, Mute, Reset, ResetOptions, Save, Load, Slot, Quit; Pages stands for the
    // commands of no category
    std::vector<MenuRow> rows = {};
};

// The port's icon (tools/make_icons.sh; icon.h reads it from the PNG in the program): 0xAABBGGRR pixels, as the
// menu's, any size (the menu scales it down). Shown at the left of the tabbed menu's command row.
struct MenuIcon {
    std::vector<uint32_t> pixels;
    int width = 0, height = 0;
};

// What a save-state slot holds, as the port tells it (MenuConfig::slotInfo; state_slots.h reads and writes it beside the
// state): shown with the command row's Save state, Load state and Slot, so a player knows a slot without loading it.
struct MenuSlotInfo {
    bool used = false;   // a state is kept there
    std::string when;    // when it was saved ("Dec 15 20:41")
    std::string where;   // where in the game, in the port's words ("Stage 3, second loop"; "": the port can't say)
    MenuIcon picture;    // the screen when it was saved (none: empty)
};

struct MenuConfig {
    // The first page, in groups; a line is drawn between groups.
    std::vector<std::vector<MenuRow>> groups;
    std::vector<MenuFeature> features;
    std::vector<MenuCommand> commands;
    // Pages that are under another page, or whose rows say something of their own. A page under another
    // comes on its parent's page after the parent's commands and before its features, in this order.
    std::vector<MenuPage> pages;
    // A feature's value now (by its place in `features`), and changing it
    std::function<int(size_t feature)> value;
    std::function<void(size_t feature, int value)> setValue;
    // Optional: whether the menu offers a choice of a feature (settings.h, MenuChoices): Left, Right and Confirm pass
    // over those it does not. Off (the first) and the one chosen now always are.
    std::function<bool(size_t feature, int choice)> offered;
    // Optional: a favourites feature's (MenuFeature::favourites) choices the player has marked, and marking one or not
    // (the host keeps them). Without these, such a feature is as any other.
    std::function<bool(size_t feature, int choice)> favourite;
    std::function<void(size_t feature, int choice, bool marked)> setFavourite;
    // The Speed row: the speeds' names, slowest first, and what the row's description says; full speed is the one
    // at normalSpeed (the slower ones before it, the faster after), the speed the menu starts at
    std::vector<std::string> speeds;
    int normalSpeed = 0;
    std::string speedDescription;
    // The Mute row: whether the game's sound is off now, and switching it off and on
    std::function<bool()> muted;
    std::function<void(bool muted)> setMuted;
    // What the menu's buttons are called on this system, for the hint line: kMenuConfirm ("a button",
    // "A, B or C") and what closes the menu ("Esc", "Esc or Select")
    std::string confirmName = "a button";
    std::string closeName = "Esc";
    // How many save-state slots the Slot row goes through (1 to slots, around)
    int slots = 9;
    // Optional: what a slot (1 to slots) holds, shown with Save state, Load state and Slot. Asked once a slot each time
    // the menu opens (Menu::ForgetSlots asks again, after a save).
    std::function<MenuSlotInfo(int slot)> slotInfo;
    // The tabbed menu: when there are tabs, the menu is a row of commands (Back at its left, Resume at its right, `bar`
    // between), the tabs under it and the tab's rows under them; `groups` is then not shown. Empty: the page menu.
    std::vector<MenuTab> tabs;
    std::vector<MenuRow> bar; // Save, Load, Slot, Reset, Quit, Mute, Action (Reset and Quit ask for a second press)
    // Optional: a feature's default, which Default (kMenuDefault) puts back and against which a row shows as changed and
    // a tab counts its changes (none: 0, off)
    std::function<int(size_t feature)> defaultValue;
    // The hint line's name for the buttons that change tab, and for Back (tabbed menu)
    std::string tabsName = "LB/RB";
    std::string backName = "B";
    // Optional, the tabbed menu: hotkeys. The name of the key or button the host has given a feature ("": none), shown
    // on its row. With it, Hotkey (kMenuHotkey) on a feature's row has the menu ask for one (Menu::Listening), and the
    // host, given the next key or button, keeps it (hotkey.h) and calls StopListening; in the game the host steps the
    // feature with Menu::Step. hotkeyName: the hint line's name for the Hotkey buttons.
    std::function<std::string(size_t feature)> hotkey;
    std::string hotkeyName = "Y";
    // Optional: the port's icon, at the command row's left (tabbed menu)
    MenuIcon icon;
};

// Text in a font of the host's (a smooth one) in place of the menu's dot font, for the window look of the tabbed menu.
// `size` is the height of a capital in pixels; colours are 0xAABBGGRR (red in the low byte, as the pixels).
struct MenuFont {
    virtual ~MenuFont() = default;
    virtual float Width(const char *s, float size) const = 0;
    // Drawn with its capitals' tops at y
    virtual void Draw(uint32_t *pixels, int width, int height, float x, float y, float size, uint32_t color, const char *s) const = 0;
};

// Presses, with the arrows repeating while held, for a host that knows whether each button is down: given what is down
// each frame (kMenu... bits), what is pressed this frame: what has gone down since the last, and Up, Down, Left and
// Right again while held alone (after kRepeatAfter frames, then every kRepeatEvery; faster after kFasterAfter)
struct MenuRepeat {
    static constexpr int kRepeatAfter = 18, kRepeatEvery = 4, kFasterAfter = 60, kFasterEvery = 2;
    unsigned Step(unsigned held);
    unsigned m_held = 0; // (what was down at the last step, and for how many frames the arrows have been)
    int m_frames = 0;
};

class Menu {
public:
    struct Chosen {
        enum Kind { None, Save, Load, Quit, Action, Command, Reset, ResetOptions } kind = None;
        int id = 0; // Action: the row's id. Command: its place in MenuConfig::commands.
    };

    // What the menu shows. May be called again at any time (before each Open, say); the page and the row
    // the player was on are kept where they still exist.
    void Configure(MenuConfig config);
    void Open();
    void Close();
    bool IsOpen() const {
        return m_open;
    }
    // Buttons newly pressed (kMenu... bits; MenuRepeat makes them from those held): Up/Down choose, Confirm changes a row
    // or goes into a page (on a favourites feature's row, marks the choice shown a favourite or not),
    // Left/Right change a row with several values, Right on a page's row goes into that page, Left and Back
    // leave a page (for the one it was reached from), Back on the first page closes.
    // Returns what the host is to do (with Slot() for Save and Load); the host closes the menu if that
    // went well. Resume and Back close it themselves.
    Chosen Buttons(unsigned pressed);
    int Slot() const {
        return m_slot;
    }
    void SetSlot(int slot) { // 1 to MenuConfig::slots, around
        const int count = SlotCount();
        m_slot = ((slot - 1) % count + count) % count + 1;
    }
    int SlotCount() const {
        return m_config.slots > 0 ? m_config.slots : 9;
    }
    // What a slot holds (MenuConfig::slotInfo; nothing known without it), kept until the menu opens again or
    // ForgetSlots: call that after saving a state, as the menu or a key did
    const MenuSlotInfo &SlotInfo(int slot) const;
    void ForgetSlots() {
        m_slotInfo.clear();
    }
    // A slot in a line, for the menu's words and for a port's note in the game when a key changes the slot:
    // "Slot 3: Stage 2, Dec 15 20:41" or "Slot 3: empty" (translated)
    std::string SlotLine(int slot) const;
    // The speed chosen, by its place in MenuConfig::speeds (MenuConfig::normalSpeed: full speed)
    int Speed() const {
        return m_speed;
    }
    void SetSpeed(int speed);
    // The mouse: where it is, in the pixels of the picture last given to Draw (the host maps the window's place to
    // that picture's), and what it did. Returns as Buttons does. A press away from the rows does nothing.
    Chosen Mouse(MenuMouse what, float x, float y);
    // A line to tell the player (why not, say), until the next press
    // Hotkeys (MenuConfig::hotkey): the feature a key or button is being asked for (-1: none). The host gives it the
    // next key or button pressed, then calls StopListening; a note (ListenNote) says why one is not taken.
    int Listening() const {
        return m_listen;
    }
    void StopListening() {
        m_listen = -1;
        m_listenNote.clear();
    }
    void ListenNote(const std::string &text) {
        m_listenNote = text;
    }
    // A feature stepped as a hotkey does (1 the next choice, -1 the one before; around, a switch flipped), the menu
    // open or not: "Run-ahead: 2 frames", translated, for the host to show
    std::string Step(size_t feature, int direction);
    // The colour wheel (the cog's: menu_theme.h) is open, and a host hands on what is typed: a digit, a letter of a hex
    // colour, '#', '\b' (the last one away), ',' or '\t' (on to the next box). True when it was taken: the key is then not
    // the game's nor another's. menu_sdl.h's MouseEvent does this.
    bool ColourOpen() const {
        return m_open && m_wheel >= 0;
    }
    bool TypeKey(char c, bool again = false);
    // A whole colour, pasted: "#FF8A4C", "255, 138, 76", "rgb(255 138 76)"
    bool TypeColour(const std::string &text);
    // A theme's file dropped on the menu: taken in and shown. False: not a theme.
    bool TakeTheme(const std::string &path);
    void Note(const std::string &text) {
        m_note = text;
    }
    // Over a picture of 32-bit pixels (red in the low byte)
    void Draw(uint32_t *pixels, int width, int height) const;
    // Compact: the rows in the small letters and close together, for a screen of few lines (an arcade monitor at its
    // 224 or 240): the page's rows all on it at once where they fit, and letters that never run into the next row's.
    // Off: the rows in letters twice as large (the usual)
    void SetCompact(bool compact) {
        m_compact = compact;
    }
    bool Compact() const {
        return m_compact;
    }
    // The tabbed menu: compact is its CRT look (drawn on the board's own picture, the dot font, a solid bar for the row
    // chosen, one tab shown at a time); otherwise its window look, in `font` where the host gives one (it must last as
    // long as the menu; nullptr: the dot font)
    void SetFont(const MenuFont *font) {
        m_font = font;
    }
    const MenuFont *Font() const {
        return m_font;
    }
    bool Tabbed() const {
        return !m_config.tabs.empty();
    }
    // The tab shown, by its place in MenuConfig::tabs (tabbed menu)
    int Tab() const {
        return m_tabsShown.empty() ? 0 : m_tabsShown[static_cast<size_t>(std::clamp(m_tab, 0, static_cast<int>(m_tabsShown.size()) - 1))];
    }

private:
    struct Row {
        int kind;
        size_t index;         // of the feature, the command or the first page's row
        std::string page;     // the page a row leads to
        bool divider = false; // a line above it: the first of a group of rows
        std::string heading = {}; // (tabbed) a heading above it: the first of a page's rows in a tab
    };
    void Fill();
    void PageRows(const std::string &page, bool tabbed);
    Chosen RowButtons(unsigned pressed);
    void Describe(const Row &row, std::string &title, std::string &value, int &valueKind, std::string &description) const;
    // (the tabbed menu)
    void FillTabbed();
    Chosen ButtonsTabbed(unsigned pressed);
    Chosen MouseTabbed(MenuMouse what, float x, float y);
    void DrawTabbed(uint32_t *pixels, int width, int height) const;
    void ShowTab(int tab);
    bool InTab(const std::string &page) const;
    bool TabPageShown(const std::string &page) const;
    bool Changed(size_t feature) const;
    int FeatureDefault(size_t feature) const;
    struct BarItem {
        int kind;     // kRowBack, kRowResume or the bar row's
        size_t index; // the bar row's, in m_config.bar
    };
    std::vector<BarItem> m_bar;
    std::vector<int> m_tabsShown; // (the tabs with something on them, by their place in MenuConfig::tabs)
    std::vector<int> m_tabRow;    // (the row each tab was left on)
    int m_tab = 0;
    enum Zone { kZoneBar, kZoneTabs, kZoneRows };
    int m_zone = kZoneRows;
    int m_barAt = 1;
    int m_armed = -1; // (the bar's item pressed once: Reset and Quit want a second)
    int m_powerArmed = -1, m_powerWas = -1; // (Restart or Shutdown pressed once, by its row kind: they want a second)
    bool m_slotEdit = false; // (the bar's Slot taken up: Left and Right change it)
    const MenuFont *m_font = nullptr;
    // (where DrawTabbed last put each thing the mouse can point at)
    struct Hit {
        int what; // kHit...
        int index;
        float x, y, w, h;
    };
    mutable std::vector<Hit> m_hits;
    mutable int m_firstShown = 0; // (the tab's first row shown, when they do not all fit)
    bool Favourites(size_t feature) const;
    const MenuPage *PageOf(const std::string &name) const;
    std::string Parent(const std::string &page) const;
    bool Exists(const std::string &page) const;
    void Enter(const std::string &page);
    void Leave();
    void EndConfirm();
    // (the colours, the command row's cog: their rows shown in the tab's place, and where the rows were left)
    void StartColours();
    void EndColours();
    void ColourButtons(const Row &row, unsigned pressed);
    bool m_colours = false;
    int m_coloursFrom = 0;
    // (the colour wheel, over the rows: the colour being changed, which part of it the buttons are on, and what it was)
    enum { kOnWheel, kOnBrightness, kOnRed, kOnGreen, kOnBlue, kOnHex, kWheelParts };
    std::array<text::Color, 18> ColoursNow() const; // (theme::Colours)
    void ChooseTheme(size_t at);
    void OpenWheel(size_t role);
    void CloseWheel();
    void WheelButtons(unsigned pressed);
    void WheelMouse(MenuMouse what, float x, float y);
    void WheelTo(float x, float y);
    void WheelSet(uint8_t r, uint8_t g, uint8_t b, bool keepSpot);
    void DrawWheel(uint32_t *pixels, int width, int height) const;
    int m_wheel = -1;    // the colour (menu_theme.h's Role; -1: closed)
    int m_wheelPart = 0;
    float m_spotX = 0, m_spotY = 0, m_light = 1; // (the spot: -1 to 1 each way, up; kept through black and grey)
    uint8_t m_rgb[3] = {}, m_rgbWas[3] = {};
    std::string m_typed;          // (what has been typed on the part, "": nothing yet)
    bool m_movedOn = false;       // (three digits typed: on this box by itself, so a comma after them is not another)
    int m_drag = -1;              // (the part the mouse went down on and has not left)
    mutable unsigned m_typedKeys = 0; // (buttons a typed key also is, not to be taken as those too: until drawn)
    struct WheelPlace {
        float cx = 0, cy = 0, radius = 0, left = 0, top = 0, width = 0, step = 0, x = 0, y = 0, w = 0, h = 0;
    };
    mutable WheelPlace m_place; // (where it was last drawn)
    MenuConfig m_config;
    std::vector<MenuRow> m_first; // the first page's rows as given, groups one after another
    bool m_open = false;
    std::vector<Row> m_rows;
    std::string m_page;     // the category shown ("": the first page)
    int m_selected = 0;
    std::vector<int> m_left; // (the rows the pages above this one were left on, the first page's first)
    int m_speed = -1; // (-1: not chosen yet, so full speed)
    int m_slot = 1;
    mutable std::map<int, MenuSlotInfo> m_slotInfo; // (what slotInfo said, by slot)
    std::string m_note;
    int m_listen = -1;
    std::string m_listenNote;
    // (where Draw last put each row shown, for Mouse: the row, and its top and bottom; and the panel's left and right)
    struct Shown {
        int row;
        float top, bottom;
    };
    mutable std::vector<Shown> m_shown;
    mutable float m_panelLeft = 0, m_panelRight = 0;
    // (Reset all options asked about: the page of No and Yes is shown in place of the one it was chosen on, and the row
    // it was on, to go back to)
    bool m_confirm = false;
    size_t m_confirmIndex = 0;
    int m_confirmFrom = 0;
    bool m_compact = false;
    // (scrolling for ellipsed text on the focused row and overflowing descriptions: resets when selection/value changes)
    mutable std::string m_scrollKey;
    mutable std::chrono::steady_clock::time_point m_scrollFrom{};
    bool FeatureUnderPage(size_t feature, const std::string &page) const;
    bool PageHasFeatures(const std::string &page) const;
    int PageChanges(const std::string &page) const;
};

} // namespace recomp
