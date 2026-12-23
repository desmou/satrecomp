// SPDX-License-Identifier: GPL-3.0-only
// The port's settings as the recomp launchers' standard names and groups them (the shared launcher's
// docs/SETTINGS.md): the same names, choices and tabs in the in-game menu, the launcher and RecompLauncher, each
// setting under one key of settings.ini that all three read and write.
#pragma once

#include <string>
#include <vector>

namespace satrecomp {
struct Game;
}

namespace port {

// The tabs, in the standard's order: a feature's category is the tab it is on (the Gameplay tab's features keep
// the category Game, the shared menu's page with Speed and Mute)
constexpr const char *kTabGameplay = "Gameplay";
constexpr const char *kTabControls = "Controls";
constexpr const char *kTabDisplay = "Display";
constexpr const char *kTabGraphics = "Graphics";
constexpr const char *kTabAudio = "Audio";
constexpr const char *kTabInterface = "Interface";
constexpr const char *kTabAccessibility = "Accessibility";

// Makes the game's and the port's features (registered as before) the standard's: each on its tab with its standard
// name and choices; Scaling mode, Scaling filter and Window mode in place of display_scaling, display_shape,
// display_shader and display_borderless; Aspect ratio (widescreen) with Square pixels; Rumble with its strengths.
// Called once the features are registered, before they are read.
void StandardSettings(satrecomp::Game &game);

// settings.ini from before the standard, read once into today's keys: scaling_mode and scaling_filter from
// display_scaling, display_shape and display_shader; Square pixels into widescreen; a borderless full screen into
// window_mode. The old keys are emptied. Before LoadFeatures.
void MoveOldSettings(const std::string &settingsPath, bool wideOffered);

// The picture's settings as video/gpu.h's SetFit takes them: its scaling (0 as large as fits, 1 whole pixels, 2
// smooth) from Scaling mode and Scaling filter's Smooth; its shape (0 its own, 1 square pixels, 2 the whole window)
// from Scaling mode's Stretch and Aspect ratio's Square pixels
int FitScaling();
int FitShape();
// The shader Scaling filter chooses: 0 none, else its place in the presets after Off, as display_shader numbered them
int ShaderChoice();
// Aspect ratio's Widescreen (16:9)
bool WideChosen();
// Window mode: 0 windowed, 1 full screen, 2 borderless
int WindowMode();

// A setting the game takes only as it starts (Window size, the CRT's): the menu says so when it is changed
bool NextStart(const std::string &name);
// A setting whose choices the menu shows in another order than they are numbered in settings.ini (the numbers kept
// from before, the order the standard's): for each place shown, the choice's number. Empty: as numbered.
const std::vector<int> &ShownOrder(const std::string &name);

} // namespace port
