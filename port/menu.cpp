// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of satrecomp: https://github.com/tmcleroy/satrecomp
// The in-game menu (menu.h): the shared menu told what a Saturn game's is made of.
#include "menu.h"

#include "game.h"
#include "pictures.h"
#include "port.h"
#include "settings_standard.h"

#include "../recomp-common/menu_sdl.h"
#ifdef SATRECOMP_ICON
#include "../recomp-common/icon.h"
#include "icon_png.h" // (the game's icon: its repository's assets/icon)
#endif
#include "../recomp-common/settings.h"

#include <algorithm>
#include <iterator>
#include <string>

namespace port {

namespace {
    // Hotkeys for the in-game menu's options (recomp-common hotkey.h): off for now, as in cps2recomp; the code is kept
    constexpr bool kHotkeys = false;
    // What the in-game menu leaves out: what is not a setting (a developer's export, a picture size for recording).
    // Every setting is in it, as on the launcher and in RecompLauncher (the recomp launchers' standard): those the game
    // takes only as it starts (Window size, the CRT's) say so (settings_standard.h, NextStart)
    bool InGameMenu(const satrecomp::Feature &feature) {
        const std::string name = feature.name;
        for (const char *one : {"display_picture", "skip_intro", "export_svg", "video_size"}) {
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
    // The order a tab's rows come in: the launcher's, tab by tab (the rest after them, as the game lists them)
    int MenuRank(const std::string &name) {
        static const char *const kOrder[] = {
            "rewind", "music_carries_on", "quick_rounds", "free_camera",                                       // Gameplay
            "analog_pad", "control_pad", "rumble", "run_ahead", "touch_controls",                              // Controls
            "window_mode", "window_size", "scaling_mode", "smooth_motion", "widescreen", "display_shape",       // Display
            "display_vsync", "zoom", "crt_output", "crt_display",
            "scaling_filter", "mesh_transparency", "movie_pictures",                                          // Graphics
            "custom_soundtrack", "japanese_voices",                                                           // Audio
            "fps_counter",                                                                                    // Interface
        };
        for (size_t i = 0; i < std::size(kOrder); i++) {
            if (name == kOrder[i]) {
                return static_cast<int>(i);
            }
        }
        return static_cast<int>(std::size(kOrder));
    }
    // The first page's own rows
    enum { kSetResetPoint = 1, kGoToResetPoint, kCrtPicture };
} // namespace

void Menu::Open(bool withStates) {
    Configure(withStates);
    m_menu.Open();
}

void Menu::Configure(bool withStates) {
    m_configured = true;
    m_withStates = withStates;
    namespace layout = recomp::layout;
    recomp::MenuConfig config;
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
    m_menuChoices.clear();
    for (const size_t i : m_of) {
        const satrecomp::Feature &feature = all[i];
        m_ids.push_back(feature.name);
        std::vector<std::string> choices(feature.choices.begin(), feature.choices.end());
        if (const std::vector<int> &order = ShownOrder(feature.name); !order.empty() && order.size() == choices.size()) {
            for (size_t shown = 0; shown < order.size(); shown++) {
                choices[shown] = feature.choices[static_cast<size_t>(order[shown])];
            }
        }
        m_menuChoices.push_back(choices);
        config.features.push_back({feature.category, feature.title, feature.description, choices});
    }
    // (what the player chose: a training aid shows as chosen outside a training session too, where it does nothing)
    // (a row whose choices are shown in another order than numbered: ShownOrder; the menu counts in the order shown)
    const auto shown = [](const char *name, int value) {
        const std::vector<int> &order = ShownOrder(name);
        const auto at = std::find(order.begin(), order.end(), value);
        return at == order.end() ? value : static_cast<int>(at - order.begin());
    };
    const auto numbered = [](const char *name, int value) {
        const std::vector<int> &order = ShownOrder(name);
        return value >= 0 && static_cast<size_t>(value) < order.size() ? order[static_cast<size_t>(value)] : value;
    };
    config.value = [this, shown](size_t row) {
        if (row >= m_of.size()) {
            return 0;
        }
        const char *name = satrecomp::TheGame().features[m_of[row]].name;
        return shown(name, satrecomp::FeatureSetting(name));
    };
    config.setValue = [this, numbered](size_t row, int value) {
        if (row < m_of.size() && !ReadOnly(satrecomp::TheGame().features[m_of[row]].name)) {
            const satrecomp::Feature &feature = satrecomp::TheGame().features[m_of[row]];
            satrecomp::SetFeatureValue(feature.name, numbered(feature.name, value));
            if (NextStart(feature.name)) {
                // (the standard's words for a setting the game takes as it starts)
                const std::vector<std::string> &choices = m_menuChoices[row];
                m_menu.Note(std::string(feature.title) + ": " + (value >= 0 && static_cast<size_t>(value) < choices.size() ? choices[static_cast<size_t>(value)] : "") +
                            ", used when the game next starts");
            }
        }
    };
    // (a best: only the one it is, Left and Right pass it by)
    config.offered = [this](size_t row, int choice) {
        (void)choice;
        return !(row < m_of.size() && ReadOnly(satrecomp::TheGame().features[m_of[row]].name));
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
        config.defaultValue = [this, shown, defaults = std::move(defaults)](size_t row) {
            return row < m_of.size() && m_of[row] < defaults.size() ? shown(satrecomp::TheGame().features[m_of[row]].name, defaults[m_of[row]]) : 0;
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
    // The tabs of the recomp launchers' standard (settings_standard.h), in its order and with its names, in place of
    // the shared layout's Game, Display and Sound: Gameplay (the Game page: Speed, Mute, the game's own; the reset
    // point and Reset all options, last), Controls, Display, Graphics, Audio, Interface, Accessibility; then the
    // shared layout's others (a tab with nothing on it is left out)
    {
        const std::vector<std::string> own = {kTabControls, kTabGraphics, kTabAudio, kTabInterface, kTabAccessibility};
        std::vector<recomp::MenuTab> tabs;
        for (recomp::MenuTab &tab : config.tabs) {
            if (tab.name == layout::kTabGame) {
                tab.name = kTabGameplay;
                // (the standard's tabs are tabs, not rows of Gameplay that open them)
                tab.rows.erase(std::remove_if(tab.rows.begin(), tab.rows.end(),
                                              [&](const recomp::MenuRow &row) {
                                                  return row.kind == recomp::MenuRow::Page &&
                                                         std::find(own.begin(), own.end(), row.title) != own.end();
                                              }),
                               tab.rows.end());
                tabs.push_back(tab);
                tabs.push_back({kTabControls, {kTabControls}});
            } else if (tab.name == layout::kTabDisplay) {
#ifndef __ANDROID__
                // After the CRT's settings: the CRT picture, the picture's size and place on the CRT, set on a test grid
                // (the frontend's: recomp-common's crt_picture.h)
                tab.rows.push_back({recomp::MenuRow::Action, kCrtPicture, "CRT picture",
                                    "The picture's size and place on the CRT, set on the CRT itself: a test grid in place of the game, "
                                    "the d-pad or the arrows moving it, the shoulders or Q and E making it narrower or wider (the "
                                    "mode's own timings, never scaled). Kept for every game on this computer. Only with the CRT "
                                    "output on, on Windows."});
#endif
                tabs.push_back(tab);
                tabs.push_back({kTabGraphics, {kTabGraphics}});
            } else if (tab.name == layout::kTabSound) {
                tabs.push_back({kTabAudio, {kTabAudio}});
                tabs.push_back({kTabInterface, {kTabInterface}});
                tabs.push_back({kTabAccessibility, {kTabAccessibility}});
            } else {
                tabs.push_back(tab);
            }
        }
        config.tabs = std::move(tabs);
    }
    for (recomp::MenuTab &tab : config.tabs) {
        if (modesPage && tab.name == layout::kTabModes) {
            tab.pages.push_back("Modes"); // (its rows, not a row that leads to them)
        }
    }
    m_commands.clear();
    m_commandDisc.clear();
    if (touchEditable) {
        // The touch pad's layout editor, on the Controls page beside the Touch controls setting
        config.commands.push_back({"Controls", "Edit touch layout",
                                   "Move and resize the touch buttons and set how strong they show: drag a button, pinch it or use "
                                   "Size - and +, then Done. Reset puts them back. Saved on this device."});
        m_commands.push_back(Action::EditTouch);
    }
#ifndef __ANDROID__
    // (the CRT picture: an action row of the Display tab, after the CRT's settings, below)
#endif
    // A game of several discs: a Change disc page under Game, a row for each disc given that is not in the drive
    // (the drive's tray opens, the disc goes in, and the game sees the change as on a Saturn)
    if (discs) {
        const std::vector<std::pair<int, std::string>> given = discs();
        if (given.size() > 1) {
            config.pages.push_back({"Change disc", layout::kGame,
                                    "Puts another of the game's discs in the drive (" + given.front().second + " is in now). Where "
                                    "the port knows when the game asks for one, it changes the disc by itself.", false});
            for (size_t i = 1; i < given.size(); i++) {
                config.commands.push_back({"Change disc", "Put in " + given[i].second,
                                           "Opens the drive, puts " + given[i].second + " in and closes it, as you would on a Saturn. "
                                           "What the game does then is its own: many go back to the CD player and "
                                           "start the new disc."});
                m_commands.push_back(Action::ChangeDisc);
                m_commandDisc.resize(m_commands.size(), 0);
                m_commandDisc.back() = given[i].first;
            }
        }
    }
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
    // (the shared menu's place in the list, which is -1 until the menu is first told of the list: full speed)
    const int at = m_menu.Speed();
    return recomp::layout::SpeedOf(at < 0 ? recomp::layout::kFull : at);
}

void Menu::Faster(int by) {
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
    case recomp::Menu::Chosen::Command:
        if (chosen.id < 0 || chosen.id >= static_cast<int>(m_commands.size())) {
            return Action::None;
        }
        m_chosenDisc = static_cast<size_t>(chosen.id) < m_commandDisc.size() ? m_commandDisc[static_cast<size_t>(chosen.id)] : 0;
        return m_commands[static_cast<size_t>(chosen.id)];
    case recomp::Menu::Chosen::Action:
        return chosen.id == kCrtPicture ? Action::CrtPicture : chosen.id == kSetResetPoint ? Action::SetResetPoint : Action::GoToResetPoint;
    default: return Action::None;
    }
}

} // namespace port
