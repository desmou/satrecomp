// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
//
// The tabbed menu's colours as the player chose them (the cog in its command row: menu.cpp): one of the themes below, one
// from a JSON file, or colours of their own, every one of them (Role) set by itself.
//
// One theme for the program: every menu in it and what is drawn in the menu's look (button_panel.h) has it. The cog is
// there once a port calls Offer, which menu_theme_file.h's KeepTheme does: the choice kept in a file, themes written as
// JSON files and read from them. Header only, C++17, no dependencies but text.h.
#pragma once

#include "text.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace recomp::theme {
using text::Color;

// What each colour is for. Its key is its name in the files, never changed; its name and description the menu shows.
enum Role {
    kAccent, kBackground, kText, kTitle, kDescription, kDim, kValue, kChanged, kOnAccent, kChosen, kBars, kPane, kLine,
    kButton, kSwitch, kBadge, kDanger, kDangerFill, kRoles
};
struct RoleInfo {
    const char *key, *name, *description;
};
inline constexpr RoleInfo kRoleInfo[kRoles] = {
    {"accent", "Accent", "What is chosen or on: the ring around a row, a switch that is on, Resume."},
    {"background", "Background", "The menu itself."},
    {"text", "Text", "The rows' names and the commands."},
    {"title", "Titles", "The name of the row chosen, beside the rows, and of the tab shown."},
    {"description", "Descriptions", "What the row chosen does."},
    {"dim", "Quiet text", "Headings, the other tabs and the line of buttons at the bottom."},
    {"value", "Values", "What an option is set to, when it is not off."},
    {"changed", "Changed mark", "The mark by an option that is not as it first was."},
    {"on_accent", "Text on the accent", "The words on Resume, and on the row chosen on a CRT."},
    {"chosen", "Row chosen", "The ground of the row chosen (on a CRT: the accent)."},
    {"bars", "Bars", "The row of tabs, and on a CRT the commands and the bottom line."},
    {"pane", "Side panel", "The panel beside the rows."},
    {"line", "Lines", "The lines between the menu's parts."},
    {"button", "Buttons", "The command under the pointer, and small boxes."},
    {"switch", "Switches off", "A switch that is off, and a slider's track."},
    {"badge", "Badges", "The ground of a tab's count and of the choice that is on."},
    {"danger", "Warnings", "Quit game, Reset all options and the like."},
    {"danger_fill", "Warning asked", "The ground of Quit game when it asks for a second press."},
};
using Colours = std::array<Color, kRoles>;

struct Theme {
    std::string id;   // as the choice is kept (a file's: "file:" and its name)
    std::string name; // as the menu shows it (translated there)
    Colours colours;
};
constexpr const char *kStandard = "standard", *kCustom = "custom";

inline bool Same(Color a, Color b) {
    return a.r == b.r && a.g == b.g && a.b == b.b;
}
inline bool Same(const Colours &a, const Colours &b) {
    return std::equal(a.begin(), a.end(), b.begin(), [](Color x, Color y) { return Same(x, y); });
}

// Hue (0 to 360), saturation and brightness (0 to 1)
struct Hsv {
    float h = 0, s = 0, v = 0;
};

inline Hsv ToHsv(Color c) {
    const float r = c.r / 255.0f, g = c.g / 255.0f, b = c.b / 255.0f;
    const float most = std::max({r, g, b}), least = std::min({r, g, b}), span = most - least;
    Hsv out;
    out.v = most;
    out.s = most > 0 ? span / most : 0;
    if (span > 0) {
        out.h = 60 * (most == r ? (g - b) / span : most == g ? 2 + (b - r) / span : 4 + (r - g) / span);
        if (out.h < 0) {
            out.h += 360;
        }
    }
    return out;
}

inline Color FromHsv(Hsv c) {
    const auto channel = [&c](float n) {
        const float k = std::fmod(n + c.h / 60, 6.0f);
        const float value = c.v - c.v * c.s * std::max(0.0f, std::min({k, 4 - k, 1.0f}));
        return static_cast<uint8_t>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255));
    };
    return {channel(5), channel(3), channel(1), 255};
}

// a, t of the way to b (a's alpha)
inline Color Mix(Color a, Color b, float t) {
    const auto of = [t](uint8_t x, uint8_t y) { return static_cast<uint8_t>(std::lround(x + (y - x) * t)); };
    return {of(a.r, b.r), of(a.g, b.g), of(a.b, b.b), a.a};
}

// How well one colour reads on another, 1 to 21 (WCAG's contrast ratio)
inline float Luminance(Color c) {
    const auto linear = [](uint8_t v) {
        const float x = v / 255.0f;
        return x <= 0.04045f ? x / 12.92f : std::pow((x + 0.055f) / 1.055f, 2.4f);
    };
    return 0.2126f * linear(c.r) + 0.7152f * linear(c.g) + 0.0722f * linear(c.b);
}
inline float Contrast(Color a, Color b) {
    const float x = Luminance(a), y = Luminance(b);
    return (std::max(x, y) + 0.05f) / (std::min(x, y) + 0.05f);
}

// The ink, taken toward white or black only as far as it must be to read on `on`: so that no choice of colours leaves a
// menu that can't be read, to put them right in
inline Color Readable(Color ink, Color on, float least) {
    const Color white{255, 255, 255, ink.a}, black{0, 0, 0, ink.a};
    const Color end = Contrast(white, on) >= Contrast(black, on) ? white : black;
    for (int step = 0; step < 20; step++) {
        const Color now = Mix(ink, end, step / 20.0f);
        if (Contrast(now, on) >= least) {
            return now;
        }
    }
    return end;
}

inline std::string Hex(Color c) {
    char text[8];
    std::snprintf(text, sizeof text, "#%02X%02X%02X", c.r, c.g, c.b);
    return text;
}
// "#7CC4FF" (or without the #); false, and `to` as it was, for anything else
inline bool ParseHex(const std::string &text, Color &to) {
    const std::string digits = !text.empty() && text[0] == '#' ? text.substr(1) : text;
    if (digits.size() != 6 || digits.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) {
        return false;
    }
    const unsigned long v = std::stoul(digits, nullptr, 16);
    to = {static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v), 255};
    return true;
}

// All the colours from three: the rest mixed from them, each ink made to read where it stands
inline Colours Derive(Color accent, Color background, Color text) {
    const Color black{0, 0, 0, 255}, white{255, 255, 255, 255};
    accent = Readable(accent, background, 3);
    text = Readable(text, background, 5.5f);
    const auto on = [&](float t) { return Mix(background, text, t); };
    Colours c;
    c[kAccent] = c[kChanged] = accent;
    c[kBackground] = background;
    c[kText] = c[kTitle] = text;
    c[kDescription] = Readable(on(0.8f), on(0.03f), 4.5f);
    c[kDim] = Readable(on(0.6f), on(0.07f), 4);
    c[kOnAccent] = Contrast(black, accent) >= Contrast(white, accent) ? Mix(black, accent, 0.08f) : white;
    c[kChosen] = Mix(background, accent, 0.14f);
    c[kBars] = on(0.05f);
    c[kPane] = on(0.03f);
    c[kLine] = on(0.16f);
    c[kButton] = on(0.12f);
    c[kSwitch] = on(0.2f);
    c[kBadge] = Mix(background, accent, 0.2f);
    c[kValue] = Readable(Mix(accent, text, 0.3f), c[kBadge], 4.5f);
    c[kDanger] = Readable({240, 120, 108, 255}, background, 4.5f);
    c[kDangerFill] = {124, 40, 36, 255};
    return c;
}

// The themes every port has. Standard first: each look's own colours (here the window look's; menu_look.h leaves both
// looks as they are for it).
inline const std::vector<Theme> &BuiltIn() {
    static const std::vector<Theme> themes = {
        {kStandard, "Standard",
         {{{124, 196, 255, 255}, {13, 16, 22, 255}, {232, 236, 242, 255}, {255, 255, 255, 255}, {184, 194, 210, 255}, {141, 151, 168, 255},
           {159, 211, 255, 255}, {124, 196, 255, 255}, {8, 17, 28, 255}, {26, 36, 49, 255}, {15, 19, 26, 255}, {15, 19, 26, 255},
           {37, 44, 56, 255}, {34, 42, 55, 255}, {42, 49, 64, 255}, {29, 51, 71, 255}, {240, 176, 168, 255}, {92, 38, 36, 255}}}},
        {"ember", "Ember", Derive({255, 138, 76, 255}, {26, 18, 16, 255}, {244, 233, 226, 255})},
        {"forest", "Forest", Derive({111, 208, 140, 255}, {14, 23, 18, 255}, {230, 240, 232, 255})},
        {"violet", "Violet", Derive({183, 156, 255, 255}, {20, 16, 31, 255}, {236, 232, 246, 255})},
        {"rose", "Rose", Derive({255, 127, 168, 255}, {28, 16, 22, 255}, {247, 232, 238, 255})},
        {"arcade", "Arcade", Derive({255, 210, 63, 255}, {16, 24, 74, 255}, {244, 244, 244, 255})},
        {"mono", "Black and white", Derive({224, 224, 224, 255}, {18, 18, 18, 255}, {240, 240, 240, 255})},
        {"paper", "Paper", Derive({31, 95, 191, 255}, {241, 238, 230, 255}, {35, 38, 43, 255})},
    };
    return themes;
}

struct Choice {
    std::string id = kStandard;
    Colours custom = BuiltIn().front().colours; // (the player's own, kept while another theme is on)
};
inline bool operator==(const Choice &a, const Choice &b) {
    return a.id == b.id && Same(a.custom, b.custom);
}

// What the port's side does (menu_theme_file.h); any may be empty
struct Files {
    std::function<void(const Choice &)> keep;
    std::function<std::vector<Theme>()> scan;                                // the themes of the player's files
    std::function<std::string(const std::string &name, const Colours &)> write; // a file made: its name ("": it could not be)
    std::function<std::string(const std::string &path)> take;                // a file from elsewhere copied in: its theme's id ("": not one)
    std::function<bool()> open;                                             // their folder shown on the desktop
};

namespace detail {
    struct State {
        bool offered = false;
        Choice now, kept;
        std::vector<Theme> themes = BuiltIn(); // (and the player's files')
        Files files;
    };
    inline State &The() {
        static State state;
        return state;
    }
} // namespace detail

inline const Choice &Current() {
    return detail::The().now;
}
// Changing it: drawn from the next frame, kept at the next Keep
inline void Set(const Choice &choice) {
    detail::The().now = choice;
}
inline const Files &TheFiles() {
    return detail::The().files;
}
// The themes to choose from, but for Custom, which comes after them
inline const std::vector<Theme> &Themes() {
    return detail::The().themes;
}
// The place of a theme among them (Custom: after the last; one that is not there, a file taken away: Standard's)
inline size_t PlaceOf(const std::string &id) {
    const std::vector<Theme> &all = Themes();
    if (id == kCustom) {
        return all.size();
    }
    const auto found = std::find_if(all.begin(), all.end(), [&id](const Theme &one) { return one.id == id; });
    return found == all.end() ? 0 : static_cast<size_t>(found - all.begin());
}
inline const Colours &Now() {
    const size_t at = PlaceOf(Current().id);
    return at < Themes().size() ? Themes()[at].colours : Current().custom;
}
inline bool IsStandard() {
    return PlaceOf(Current().id) == 0;
}
// The player's files looked at again
inline void Scan() {
    detail::State &state = detail::The();
    state.themes = BuiltIn();
    if (state.files.scan) {
        for (Theme &one : state.files.scan()) {
            state.themes.push_back(std::move(one));
        }
    }
}
// The menus show the cog from now on, with the choice the player made before
inline void Offer(const Choice &choice, Files files) {
    detail::State &state = detail::The();
    state.offered = true;
    state.now = state.kept = choice;
    state.files = std::move(files);
    Scan();
}
inline bool Offered() {
    return detail::The().offered;
}
// Has the choice kept when it has changed. The menu calls it when a change is done with (another row, the menu closed),
// not at each step of a colour being moved.
inline void Keep() {
    detail::State &state = detail::The();
    if (!(state.now == state.kept)) {
        state.kept = state.now;
        if (state.files.keep) {
            state.files.keep(state.now);
        }
    }
}

} // namespace recomp::theme
