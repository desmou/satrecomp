// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of satrecomp: https://github.com/tmcleroy/satrecomp
// The in-game menu (menu.h): the shared menu told what a Saturn game's is made of.
#include "menu.h"
#include "netplay.h"

#include "game.h"
#include "pictures.h"
#include "port.h"

#include "../recomp-common/menu_sdl.h"
#ifdef SATRECOMP_ICON
#include "../recomp-common/icon.h"
#include "icon_png.h" // (the game's icon: its repository's assets/icon)
#endif
#include "../recomp-common/settings.h"
#include "../recomp-common/state_slots.h"

#include <algorithm>
#include <iterator>
#include <string>

namespace port {

namespace {
    // Hotkeys for the in-game menu's options (recomp-common hotkey.h): off for now, as in cps2recomp; the code is kept
    constexpr bool kHotkeys = false;
    // What the in-game menu leaves out, to keep it to what a player changes while playing: the settings that are set
    // once go to the launcher (port/main.cpp's LauncherFeatureList lists those it shows)
    bool InGameMenu(const satrecomp::Feature &feature) {
        const std::string name = feature.name;
        if (std::string(feature.category) == "Arcade monitor") {
            return false; // (the CRT's: set on the launcher, where a mode the monitor may not take is never chosen while playing)
        }
        for (const char *one : {"window_size", "display_vsync", "display_borderless", "display_picture", "skip_intro", "export_svg", "video_size"}) {
            if (name == one) {
                return false;
            }
        }
        return true;
    }
    // A best score (Survival's): shown, never set in the menu; only beating it changes it
    bool ReadOnly(const std::string &name) {
        return name.size() > 5 && name.compare(name.size() - 5, 5, "_best") == 0;
    }
    // The order a tab's rows come in: those most often changed first (the rest after them, as the game lists them)
    int MenuRank(const std::string &name) {
        static const char *const kOrder[] = {
            "run_ahead", "rewind", "music_carries_on", "quick_rounds",                                         // Game
            "display_shader", "display_shape", "display_scaling", "widescreen", "free_camera", "frame_time_graph",              // Display
            "custom_soundtrack", "custom_soundtrack_volume", "mono_sound",                                                  // Sound
            "touch_controls",
        };
        for (size_t i = 0; i < std::size(kOrder); i++) {
            if (name == kOrder[i]) {
                return static_cast<int>(i);
            }
        }
        return static_cast<int>(std::size(kOrder));
    }
    // The first page's own rows (and the match menu's Leave match)
    enum { kSetResetPoint = 1, kGoToResetPoint, kLeaveMatch };
    constexpr const char *kMatchPage = "Match";
} // namespace

void Menu::Open(bool withStates) {
    m_match = false;
    Configure(withStates);
    m_menu.Open();
}

void Menu::OpenMatch() {
    m_match = true;
    m_configured = false; // (the game's menu configured again the next time it opens)
    recomp::MenuConfig config;
    config.bar = {{recomp::MenuRow::Mute},
                  {recomp::MenuRow::Action, kLeaveMatch, "Leave match",
                   "Ends the match for both players and quits the game (the other player is told)."}};
    config.groups = {{{recomp::MenuRow::Page, 0, kMatchPage}}, {{recomp::MenuRow::Resume}}}; // (not shown when tabbed)
    config.pages.push_back({kMatchPage, "", "Your own settings: how the picture looks to you, and what the match shows you. "
                                            "The game goes on meanwhile; the rest is the host's, set before hosting.", false});
    config.tabs.push_back({kMatchPage, {kMatchPage}});
    // (only this player's own: NetShared says which, each checked to leave the game's memory as it is)
    m_ids.clear();
    m_of.clear();
    const std::vector<satrecomp::Feature> &all = satrecomp::TheGame().features;
    for (size_t i = 0; i < all.size(); i++) {
        if (InGameMenu(all[i]) && !Fixed(all[i]) && NetShared(all[i].name, all[i].category) == NetShare::Own) {
            m_of.push_back(i);
        }
    }
    std::stable_sort(m_of.begin(), m_of.end(), [&all](size_t a, size_t b) { return MenuRank(all[a].name) < MenuRank(all[b].name); });
    for (const size_t i : m_of) {
        m_ids.push_back(all[i].name);
        config.features.push_back({kMatchPage, all[i].title, all[i].description, {all[i].choices.begin(), all[i].choices.end()}});
    }
    config.value = [this](size_t row) { return row < m_of.size() ? satrecomp::FeatureSetting(satrecomp::TheGame().features[m_of[row]].name) : 0; };
    config.setValue = [this](size_t row, int value) {
        if (row < m_of.size()) {
            satrecomp::SetFeatureValue(satrecomp::TheGame().features[m_of[row]].name, value);
        }
    };
    config.muted = [this] { return muted; };
    config.setMuted = [this](bool to) { muted = to; };
    config.confirmName = recomp::sdl::kConfirmName;
    config.closeName = recomp::sdl::kCloseName;
    config.tabsName = recomp::sdl::kTabsName;
    config.backName = recomp::sdl::kBackName;
#ifdef SATRECOMP_ICON
    static const recomp::MenuIcon icon = recomp::sdl::MenuIconOf(kIconPng, kIconPngSize);
    config.icon = icon;
#endif
    m_commands.clear();
    m_menu.Configure(std::move(config));
    m_menu.Open();
}

// (a row that can't be changed: a best)
bool Menu::Fixed(const satrecomp::Feature &feature) const {
    return ReadOnly(feature.name);
}

void Menu::Configure(bool withStates) {
    m_configured = true;
    m_match = false;
    m_withStates = withStates;
    namespace layout = recomp::layout;
    recomp::MenuConfig config;
    if (statePath) {
        config.slotInfo = [this](int slot) { return recomp::slots::Read(statePath(slot)); }; // (when, a picture)
    }
    for (const satrecomp::Page &page : satrecomp::TheGame().pages) {
        // (pages that are ways of running the game: their rows do not count features that are on)
        config.pages.push_back({page.name, page.parent, page.description, false});
    }
    // The standard layout (recomp-common/menu_layout.h), as tabs: the command row (Back, Save state, Load state, Slot,
    // Reset game, Quit game, Resume) and Game, Display, Sound, Online, Training, Modes, Stage, Cheats and Capture. The
    // Saturn's own rows, the reset point's, are on the Game tab with Speed and Mute.
    layout::Rows rows;
    rows.states = withStates;
    for (const satrecomp::Page &page : satrecomp::TheGame().pages) {
        // (the game's other pages at the head of the menu, after Alternative modes)
        if (!*page.parent && std::string(page.name) != layout::kModes) {
            rows.modes.push_back(page.name);
        }
    }
    bool modesPage = false;
    // (a game's mode options, features of the category Modes: a page of their own, on the Modes tab)
    {
        const auto &pages = satrecomp::TheGame().pages;
        const auto &feats = satrecomp::TheGame().features;
        const bool page = std::any_of(pages.begin(), pages.end(), [](const satrecomp::Page &p) { return std::string(p.name) == "Modes"; });
        if (!page && std::any_of(feats.begin(), feats.end(), [](const satrecomp::Feature &f) { return std::string(f.category) == "Modes"; })) {
            config.pages.push_back({"Modes", "", "Options for the game's modes.", false});
            modesPage = true;
        }
    }
    if (withStates) {
        rows.actions.push_back({recomp::MenuRow::Action, kSetResetPoint, "Set reset point",
                                "Keeps the game as it is now as the point to practise from (F2)."});
        rows.actions.push_back({recomp::MenuRow::Action, kGoToResetPoint, "Go to reset point",
                                "Goes back to the reset point (F3, or the right stick's click)."});
    }
    rows.resetDescription = "Starts the game again, as when it was switched on. Your saves are kept.";
    // (the menu's rows are the game's features the in-game menu keeps, InGameMenu, most often changed first, MenuRank;
    // m_of maps a row back to the game's feature)
    m_ids.clear();
    m_of.clear();
    const std::vector<satrecomp::Feature> &all = satrecomp::TheGame().features;
    for (size_t i = 0; i < all.size(); i++) {
        if (InGameMenu(all[i])) {
            m_of.push_back(i);
        }
    }
    std::stable_sort(m_of.begin(), m_of.end(), [&all](size_t a, size_t b) { return MenuRank(all[a].name) < MenuRank(all[b].name); });
    for (const size_t i : m_of) {
        const satrecomp::Feature &feature = all[i];
        m_ids.push_back(feature.name);
        config.features.push_back({feature.category, feature.title, feature.description, {feature.choices.begin(), feature.choices.end()},
                                   false, (feature.flags & recomp::kFeatureSlider) != 0});
    }
    // (what the player chose: a training aid shows as chosen outside a training session too, where it does nothing)
    config.value = [this](size_t row) { return row < m_of.size() ? satrecomp::FeatureSetting(satrecomp::TheGame().features[m_of[row]].name) : 0; };
    config.setValue = [this](size_t row, int value) {
        if (row < m_of.size() && !Fixed(satrecomp::TheGame().features[m_of[row]])) {
            satrecomp::SetFeatureValue(satrecomp::TheGame().features[m_of[row]].name, value);
        }
    };
    // (a best: only the one it is, Left and Right pass it by)
    config.offered = [this](size_t row, int choice) {
        (void)choice;
        return !(row < m_of.size() && Fixed(satrecomp::TheGame().features[m_of[row]]));
    };
    layout::Speeds(config, true);
    config.speedDescription = "Left/Right: slow motion, or faster than the Saturn. While playing, P (or F4) stops the game and starts it "
                              "again; O (or F8) goes on by one frame; - and = change the speed.";
    config.muted = [this] { return muted; };
    config.setMuted = [this](bool to) { muted = to; };
    // (an option's default, which X puts back and against which a row shows as changed: as the launcher's Enhanced
    // preset has it, as Reset all options puts it)
    {
        const std::vector<recomp::FeatureInfo> list = satrecomp::FeatureList();
        recomp::Ini preset("");
        recomp::SetPreset(preset, list, "enhanced");
        std::vector<int> defaults = recomp::FeatureValues(preset, list);
        config.defaultValue = [this, defaults = std::move(defaults)](size_t row) {
            return row < m_of.size() && m_of[row] < defaults.size() ? defaults[m_of[row]] : 0;
        };
    }
    config.confirmName = recomp::sdl::kConfirmName;
    config.closeName = recomp::sdl::kCloseName;
    config.tabsName = recomp::sdl::kTabsName;
    config.backName = recomp::sdl::kBackName;
#ifdef SATRECOMP_ICON
    // (the icon at the command row's left)
    static const recomp::MenuIcon icon = recomp::sdl::MenuIconOf(kIconPng, kIconPngSize);
    config.icon = icon;
#endif
    // (each option's hotkey, shown on its row: H or Y there gives it one)
    LoadHotkeys();
    if (kHotkeys) {
        config.hotkey = [this](size_t feature) { return feature < m_ids.size() ? m_hotkeys.Of(m_ids[feature]).Name() : std::string(); };
        config.hotkeyName = recomp::sdl::kHotkeyName;
    }
    // (as tabs: the command row, then Game, Display, Sound, Online, Training, Modes, Stage, Cheats and Capture;
    // layout::Tabbed lays the pages out as Standard does as well)
    layout::Tabbed(config, rows);
    for (recomp::MenuTab &tab : config.tabs) {
        if (modesPage && tab.name == layout::kTabModes) {
            tab.pages.push_back("Modes"); // (its rows, not a row that leads to them)
        }
    }
    m_commands.clear();
    // Set up buttons (frontend_sdl.cpp, recomp-common's button_panel.h)
    config.commands.push_back({"Game", "Set up buttons",
                               "A picture of a Saturn pad's buttons: press the button on your own stick or pad you want for "
                               "each one as it lights up, so the buttons are set by where they are, whatever they are called "
                               "or labelled. Then try them; Start keeps them. Kept as the launcher's Controllers page keeps them."});
    m_commands.push_back(Action::ButtonSetup);
    if (touchEditable) {
        // The touch pad's layout editor, on the Controls page beside the Touch controls setting
        config.commands.push_back({"Controls", "Edit touch layout",
                                   "Move and resize the touch buttons and set how strong they show: drag a button, pinch it or use "
                                   "Size - and +, then Done. Reset puts them back. Saved on this device."});
        m_commands.push_back(Action::EditTouch);
    }
#ifndef __ANDROID__
    // The Arcade monitor page under Display (its settings are the launcher's) with the CRT picture: the picture's size
    // and place on the CRT, set on a test grid (the frontend's: recomp-common's crt_picture.h)
    config.pages.push_back({"Arcade monitor", layout::kDisplay, "A CRT in a mode of 240 lines at the Saturn's own rate: set on the launcher.", false});
    config.commands.push_back({"Arcade monitor", "CRT picture",
                               "The picture's size and place on the CRT, set on the CRT itself: a test grid in place of the game, "
                               "the d-pad or the arrows moving it, the shoulders or Q and E making it narrower or wider (the "
                               "mode's own timings, never scaled). Kept for every game on this computer. Only with the CRT "
                               "output on, on Windows."});
    m_commands.push_back(Action::CrtPicture);
#endif
    if (satrecomp::TheGame().exportPictures) {
        // A Pictures page under Game (after Cheats and Sound), with its two commands (Press: the first exports, the
        // second shows the folder)
        const std::string folder = PicturesFolder();
        config.pages.push_back({"Pictures", layout::kGame, "Export the game's pictures as PNG files, and show the folder they go to.", false});
        m_commands.push_back(Action::ExportPictures);
        m_commands.push_back(Action::ShowPictures);
        config.commands.push_back({"Pictures", "Export pictures",
                                   "Writes the game's pictures (its gallery and the like) as PNG files to " + folder +
                                       " (the pictures folder in your files: the launcher's Game page, YOUR FILES, Show). "
                                       "Files already there are written over."});
        config.commands.push_back({"Pictures", "Show pictures folder",
                                   "Opens " + folder + " (where Export pictures writes) in your file manager."});
    }
    m_menu.Configure(std::move(config));
}

std::string Menu::SlotLine(int slot) {
    if (!m_configured) {
        Configure(m_withStates); // (the menu's slot words need its slotInfo, before it is first opened)
    }
    return m_menu.SlotLine(slot);
}

void Menu::LoadHotkeys() {
    m_hotkeysLoaded = true;
    if (settingsPath.empty()) {
        return;
    }
    recomp::Ini settings(settingsPath);
    settings.load();
    m_hotkeys.Load(settings.get("menu", "hotkeys"));
}

bool Menu::HotkeyListen(const SDL_Event &event, const std::function<std::string(recomp::Hotkey)> &taken) {
    if (!kHotkeys) {
        return false;
    }
    if (!m_menu.IsOpen()) {
        return false;
    }
    bool changed = false;
    const bool answered = recomp::sdl::HotkeyListen(event, m_menu, m_hotkeys, m_ids, taken, changed);
    if (changed && !settingsPath.empty()) {
        recomp::Ini settings(settingsPath);
        settings.load();
        settings.set("menu", "hotkeys", m_hotkeys.Save());
        settings.save();
    }
    return answered;
}

std::string Menu::HotkeyPress(const SDL_Event &event) {
    if (!kHotkeys) {
        return "";
    }
    if (!m_hotkeysLoaded) {
        LoadHotkeys(); // (before the menu is first opened: those kept from before)
    }
    if (IsOpen() || m_hotkeys.Find(recomp::sdl::HotkeyOf(event)).empty()) {
        return "";
    }
    if (!m_configured) {
        Configure(m_withStates); // (the menu's options, for Step, before it is first opened)
    }
    return recomp::sdl::HotkeyPress(event, m_menu, m_hotkeys, m_ids);
}

void Menu::ConfigureSpeeds() {
    // (the shared menu keeps the speed as a place in the list it was told of, and is otherwise only told when it is
    // first opened: the - and = keys must work before that too)
    if (!m_configured) {
        Configure(true);
    }
}

recomp::layout::Speed Menu::Rate() const {
    if (m_match) {
        return recomp::layout::SpeedOf(recomp::layout::kFull); // (a match's menu has no speeds: the match is at full speed)
    }
    // (the shared menu's place in the list, which is -1 until the menu is first told of the list: full speed)
    const int at = m_menu.Speed();
    return recomp::layout::SpeedOf(at < 0 ? recomp::layout::kFull : at);
}

void Menu::Faster(int by) {
    if (m_match) {
        return;
    }
    ConfigureSpeeds();
    m_menu.SetSpeed(m_menu.Speed() + by);
}

void Menu::SetFullSpeed() {
    ConfigureSpeeds();
    m_menu.SetSpeed(recomp::layout::kFull);
}

Menu::Action Menu::Buttons(uint16_t pressed) {
    unsigned buttons = 0;
    buttons |= (pressed & kPadUp) ? recomp::kMenuUp : 0;
    buttons |= (pressed & kPadDown) ? recomp::kMenuDown : 0;
    buttons |= (pressed & kPadLeft) ? recomp::kMenuLeft : 0;
    buttons |= (pressed & kPadRight) ? recomp::kMenuRight : 0;
    buttons |= (pressed & (kPadA | kPadB | kPadC | kPadStart)) ? recomp::kMenuConfirm : 0;
    // (a press of something else still takes the note away, as it always did)
    if (pressed && !buttons && m_menu.IsOpen()) {
        m_menu.Note("");
    }
    return Press(buttons);
}

Menu::Action Menu::Press(unsigned buttons) {
    return ActionOf(m_menu.Buttons(buttons));
}

Menu::Action Menu::ActionOf(const recomp::Menu::Chosen &chosen) {
    switch (chosen.kind) {
    case recomp::Menu::Chosen::Save: return Action::Save;
    case recomp::Menu::Chosen::Load: return Action::Load;
    case recomp::Menu::Chosen::Quit: return Action::Quit;
    case recomp::Menu::Chosen::Reset: return Action::ResetGame;
    case recomp::Menu::Chosen::ResetOptions: return Action::ResetOptions;
    case recomp::Menu::Chosen::Command: return chosen.id >= 0 && chosen.id < static_cast<int>(m_commands.size()) ? m_commands[static_cast<size_t>(chosen.id)] : Action::None;
    case recomp::Menu::Chosen::Action:
        return chosen.id == kLeaveMatch ? Action::Quit : chosen.id == kSetResetPoint ? Action::SetResetPoint : Action::GoToResetPoint;
    default: return Action::None;
    }
}

} // namespace port
