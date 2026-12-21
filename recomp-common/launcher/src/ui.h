// SPDX-License-Identifier: GPL-3.0-or-later
// From the launcher of wiiparty-recomp by arelkair (https://github.com/arelkair/wiiparty-recomp,
// launcher/src/ui.h), which is licensed GPL-3.0-or-later; as it was there but for the four functions about
// the arrow keys and a gamepad, and search_box.
// Part of recomp-common (https://github.com/tmcleroy/recomp-common); see THIRD_PARTY_NOTICES.md.
#pragma once

#include <string>
#include <vector>

#include "imgui.h"
#include "imgui_internal.h"

namespace ui {

struct Palette {
    ImU32 background;
    ImU32 sidebar;
    ImU32 surface;
    ImU32 text;
    ImU32 secondary;
    ImU32 tertiary;
    ImU32 separator;
    ImU32 control;
    ImU32 control_hover;
    ImU32 control_active;
    ImU32 primary;
    ImU32 primary_hover;
    ImU32 primary_text;
    ImU32 accent;
    ImU32 accent_soft;
    ImU32 danger;
    ImU32 success;
    ImU32 overlay;
};

// (Notice, NoticeQuiet: buttons on a strip of notice_color(), the first filled, the second only outlined)
enum class Kind { Primary, Secondary, Ghost, Notice, NoticeQuiet, Danger };
enum class Font { Regular, Semibold };

namespace size {
constexpr float kDisplay = 40.0f;
constexpr float kHeading = 28.0f;
constexpr float kLead = 15.0f;
constexpr float kBody = 14.0f;
constexpr float kDetail = 12.5f;
constexpr float kSmall = 11.5f;
}

void set_dark(bool dark);
bool dark();
// The in-game menu's palette (dark, a blue accent) in place of the system's light or dark one: the Tabs layout's
void set_menu_look(bool on);
const Palette& palette();
// The launcher's first accent colour, a pink: what must not be missed (a new version's banner), and the ink on it
ImU32 notice_color();
ImU32 notice_ink();
void apply_style(float scale);
void load_fonts();
float scale();
float px(float value);

void begin_frame(float delta);
bool animating();
void request_frames(int count);
float animate(ImGuiID id, float target, float rate = 16.0f);
void set_value(ImGuiID id, float value);
float ease_out(float t);
ImU32 mix(ImU32 from, ImU32 to, float t);
ImU32 fade(ImU32 color, float alpha);

void push_font(Font font, float size);
void pop_font();
void text(const char* value, Font font, float size, ImU32 color, float wrap = 0.0f);
// Pieces of text one after another, `between` each two, wrapped at `wrap` between pieces (never inside one): each in
// `color`, or the ones marked strong in the semibold font and `strong_color`. Pieces marked `clickable` act as links
// (hand cursor, highlight and underline on hover, reachable by keyboard and gamepad); returns the index of the piece
// clicked, or -1. The words as given (not looked up: names)
struct Piece {
    std::string text;
    bool strong = false;
    bool clickable = false;
};
int pieces(const std::vector<Piece>& list, const char* between, float size, ImU32 color, ImU32 strong_color, float wrap);
ImVec2 text_size(const char* value, Font font, float size, float wrap = 0.0f);
void gap(float value);

// The arrow keys and a gamepad (as well as the mouse): the last item drawn becomes the one they are on;
// the ring round that one is shown; whether it is shown; whether it is a gamepad that moves it.
void focus_item();
void focus_next_item();  // the next one drawn in this frame that they can be on
void show_focus();
bool focus_shown();
bool gamepad_in_use();

// Text as a link: the accent colour, underlined, a hand over it, and on the ring's way (arrow keys, a gamepad). True when pressed.
bool link(const char* id, const char* label, float size = size::kDetail);

bool button(const char* label, Kind kind, float width = 0.0f, bool enabled = true, float height = 36.0f);
bool toggle(const char* id, bool value);
// A slider from `lo` to `hi` in steps of `step`, `width` wide with `label` (else the value as a percentage) at its right; dragged with
// the mouse, or Left and Right (a gamepad's too) while the ring is on it. True when `value` changed.
bool slider(const char* id, int& value, int lo, int hi, int step, float width, const char* label = nullptr);
// Whether the item is one that takes Left and Right for itself (a slider with the ring on it), not to leave the page
bool takes_arrows(ImGuiID id);
// A box to tick, as tall as a button, with its words after it, all of it pressed as one; `ink`: the colour of both
bool check_box(const char* id, const char* label, bool value, ImU32 ink);
float check_box_width(const char* label);
// A list to choose one of. Longer than kDropdownSearchFrom, it opens with a search field at its top.
inline constexpr size_t kDropdownSearchFrom = 12;
bool dropdown(const char* id, const std::vector<std::string>& labels, int& index, float width);
// A field to type in, with a magnifying glass and (when it is not empty) a cross that empties it; Esc empties
// it too, and a second Esc (or a gamepad's B, which keeps what was typed) leaves it. True when what is in it
// changed.
bool search_box(const char* id, char* buffer, size_t size, const char* hint, float width);
// A field to type in (an address, say), with `hint` in it while it is empty; a gamepad's B leaves it. True when
// what is in it changed.
bool text_field(const char* id, char* buffer, size_t size, const char* hint, float width);
// (`reachable`: false keeps the arrow keys and a gamepad off it)
// `indent`: its words further in (a row under another's). `fold`: a row that opens and closes the rows under it shows a
// chevron at its end, pointing right while it is closed (0) and down while it is open (1); -1: none.
bool nav_item(const char* label, bool active, float width, bool reachable = true, float indent = 0.0f, int fold = -1);
bool list_item(const char* label, bool active, float width);
bool key_chip(const char* id, const char* label, bool capturing, float width, ImRect& rect);
float keycap(const char* key);
std::string fit_start(const std::string& value, Font font, float size, float width);
// ... and its end ("Super Puzzle Fi…")
std::string fit_end(const std::string& value, Font font, float size, float width);
void separator(float width);
void progress_bar(ImGuiID id, float fraction, float width, float height);
void spinner(ImVec2 center, float radius, ImU32 color);
void check_mark(ImVec2 center, float size, ImU32 color);
void cross_mark(ImVec2 center, float size, ImU32 color);
void die(ImVec2 origin, float size);
void chevron(ImVec2 center, float size, ImU32 color, bool down);

}
