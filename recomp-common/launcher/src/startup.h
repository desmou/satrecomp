// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
#pragma once
// The launcher's Start up card, for a computer that does nothing but play: the launcher opened when the player signs
// in to the computer (Windows: the Run key of the user's registry; macOS: a LaunchAgent; Linux: an XDG autostart
// entry), full screen, straight into a chosen game; and the computer restarted or shut down from the games' menu or
// the launcher, so that a pad is all it needs.
//
// The games' menu (menu.h, MenuRow::Restart and Shutdown) cannot do that itself: it writes "restart" or "shutdown" to
// the file named by RECOMP_POWER_FILE (which the launcher sets for the games it starts, while the card offers it) and
// quits the game the usual way, which keeps everything as quitting always does; the launcher then finds the file
// (take_power_request) and does it.

#include <filesystem>
#include <string>

namespace launcher {

// Whether the computer opens this launcher when the player signs in (as the system has it: an entry for this program)
bool starts_with_computer();
// Puts this program in the system's list of what opens at sign-in, or takes it out. False, with why: it could not.
bool set_starts_with_computer(bool on, std::string& error);
// The entry made again with this program's path, if there is one (the launcher moved, or updated to another folder)
void refresh_starts_with_computer();
// The system's way in (no entry possible: Android)
bool can_start_with_computer();

enum class Power { None, Restart, Shutdown };
// The file a game's menu writes its request in, in the player's folder
std::filesystem::path power_request_file(const std::filesystem::path& folder);
// The request a game left there, and the file gone
Power take_power_request(const std::filesystem::path& folder);
// Restarts or shuts down the computer. False, with why: the system did not take it.
bool power(Power what, std::string& error);

}  // namespace launcher
