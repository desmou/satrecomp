// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
//
// A shader preset's parameters (RetroArch's `#pragma parameter`: a CRT's scanline strength, its mask, its curve, a
// blur's width), changed while playing in the in-game menu's Shader settings page, and kept for each preset.
//
//   The port reads them from the preset it draws with (librashader's libra_preset_get_runtime_params, or its own slang
//   chain's), gives them here as Parameter, and sets each one's value in the drawing chain (libra_*_filter_chain_
//   set_param) when it loads the preset and when the player changes a row. A row's choices are the parameter's values,
//   from its least to its most by its step (Steps), its own value among them, which Default (the menu's) puts back.
//
//   The player's values are kept in each game's settings.ini, a section for each preset, by the key the port gives it
//   (the Shader feature's choice, "crt-newpixie", or Your own's preset by its name, "own:crt-pack/crt-newpixie.slangp"),
//   so each preset keeps its own and changing back to one finds them again:
//
//     [shader settings: crt-newpixie]
//     blur = 0.75
//     curvature =              (none, or empty: the preset's own value)
//
// Nothing here knows of SDL, librashader or the menu: the port makes its menu's rows (MenuFeature) from Row. Header only,
// C++17.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "i18n.h"
#include "settings.h"

namespace recomp::shaders {

// The menu's page of them (under the port's Display page), and what its row says
constexpr const char *kParametersPage = "Shader settings";
constexpr const char *kParametersPageDescription =
    "The shader's own settings, as its maker named them: how strong its scanlines are, its mask, its curve and the rest. "
    "Kept for each shader.";
constexpr size_t kMostParameters = 400; // (rows at most: the largest of RetroArch's presets have about 300)
constexpr int kMostSteps = 401;         // (a row's values at most: a parameter of finer steps is stepped coarser)

// A parameter of the preset, as the preset's passes declare it
struct Parameter {
    std::string name;        // as the shader knows it ("SCANLINE_WEIGHT")
    std::string description; // as the player is shown it ("Scanline weight"); "" for none
    float initial = 0.0f, minimum = 0.0f, maximum = 0.0f, step = 0.0f;
};

namespace detail {
// The decimals a step needs to be written exactly (0.25: two; 1: none), at most four
inline int Decimals(float step) {
    step = std::fabs(step);
    for (int d = 0; d < 4; d++) {
        const double scaled = step * std::pow(10.0, d);
        if (std::fabs(scaled - std::round(scaled)) < 1e-4 * std::max(1.0, scaled)) {
            return d;
        }
    }
    return 4;
}
inline bool Near(float a, float b, float step) {
    return std::fabs(a - b) <= std::max(std::fabs(step) * 1e-3f, 1e-6f);
}
} // namespace detail

// A value as the rows show it, with `decimals` decimals ("0.75", "3", "-0.10")
inline std::string Format(float value, int decimals) {
    char text[48];
    std::snprintf(text, sizeof text, "%.*f", decimals, static_cast<double>(value));
    // (no "-0")
    if (std::string(text).find_first_not_of("-0.") == std::string::npos && text[0] == '-') {
        return text + 1;
    }
    return text;
}

// A row's choices: the parameter's values, least first, its own value among them
struct Steps {
    std::vector<float> values;
    std::vector<std::string> labels;
    int initial = 0; // (the place of the preset's own value)
    // The place of the value nearest `value`
    int IndexOf(float value) const {
        int best = 0;
        for (size_t i = 1; i < values.size(); i++) {
            if (std::fabs(values[i] - value) < std::fabs(values[static_cast<size_t>(best)] - value)) {
                best = static_cast<int>(i);
            }
        }
        return best;
    }
    float ValueAt(int index) const {
        return values.empty() ? 0.0f : values[static_cast<size_t>(std::clamp(index, 0, static_cast<int>(values.size()) - 1))];
    }
};

inline Steps StepsOf(const Parameter &p) {
    Steps steps;
    const float least = std::min(p.minimum, p.maximum), most = std::max(p.minimum, p.maximum);
    float step = std::fabs(p.step);
    if (!(step > 0.0f) || !std::isfinite(step)) {
        step = most > least ? (most - least) / 100.0f : 1.0f;
    }
    if (most > least && std::isfinite(least) && std::isfinite(most)) {
        long count = std::lround(std::floor((most - least) / step + 1e-3)) + 1;
        long every = 1;
        if (count > kMostSteps) {
            every = (count + kMostSteps - 1) / kMostSteps;
        }
        for (long i = 0; i < count; i += every) {
            steps.values.push_back(least + static_cast<float>(i) * step);
        }
        if (!detail::Near(steps.values.back(), most, step)) {
            steps.values.push_back(most);
        }
    }
    // (the preset's own value, where the steps do not reach it: put in its place)
    const float initial = std::isfinite(p.initial) ? p.initial : least;
    const auto at = std::lower_bound(steps.values.begin(), steps.values.end(), initial - std::max(step * 1e-3f, 1e-6f));
    if (at == steps.values.end() || !detail::Near(*at, initial, step)) {
        steps.values.insert(at, initial);
    }
    steps.initial = steps.IndexOf(initial);
    steps.values[static_cast<size_t>(steps.initial)] = initial;
    // (as many decimals as the step needs, or the preset's own value if it needs more: all alike)
    const int decimals = std::max(detail::Decimals(p.step > 0.0f ? p.step : step), detail::Decimals(initial));
    for (const float value : steps.values) {
        steps.labels.push_back(Format(value, decimals));
    }
    return steps;
}

// A menu row for a parameter: its title, what it says and its choices (the port makes its MenuFeature of these, on
// kParametersPage, with Steps::initial as its default)
struct Row {
    std::string title;
    std::string description;
    Steps steps;
};

inline Row RowOf(const Parameter &p) {
    Row row;
    // (a description often is padded, or a heading made of dashes or brackets: kept as the shader's maker wrote it, trimmed)
    std::string title = p.description;
    const size_t first = title.find_first_not_of(" \t");
    title = first == std::string::npos ? std::string() : title.substr(first, title.find_last_not_of(" \t") - first + 1);
    row.title = title.empty() ? p.name : title;
    row.steps = StepsOf(p);
    row.description = i18n::TrFormat("{} in the shader. Its own value is {}; Default puts it back.",
                                      {p.name, row.steps.labels[static_cast<size_t>(row.steps.initial)]});
    return row;
}

// The rows of all of them, at most kMostParameters
inline std::vector<Row> RowsOf(const std::vector<Parameter> &parameters) {
    std::vector<Row> rows;
    for (const Parameter &p : parameters) {
        if (rows.size() >= kMostParameters) {
            break;
        }
        rows.push_back(RowOf(p));
    }
    return rows;
}

// The settings.ini section of a preset's values, by the port's key for it
inline std::string Section(const std::string &key) {
    std::string section = "shader settings: " + key;
    std::replace(section.begin(), section.end(), ']', ')');
    std::replace(section.begin(), section.end(), '[', '(');
    return section;
}

// The player's value for a parameter of the preset `key`: false (and `value` left as it is) when there is none
inline bool Saved(const Ini &ini, const std::string &key, const std::string &name, float &value) {
    const std::string text = ini.get(Section(key), name);
    if (text.empty()) {
        return false;
    }
    char *end = nullptr;
    const float read = std::strtof(text.c_str(), &end);
    if (end == text.c_str() || !std::isfinite(read)) {
        return false;
    }
    value = read;
    return true;
}

// ... and keeping one (the preset's own value: none kept, so a preset made over keeps its new own value). (The caller
// saves.)
inline void Keep(Ini &ini, const std::string &key, const Parameter &p, float value) {
    if (detail::Near(value, p.initial, p.step > 0.0f ? p.step : 1e-3f)) {
        if (ini.has(Section(key), p.name)) {
            ini.set(Section(key), p.name, "");
        }
        return;
    }
    char text[48];
    std::snprintf(text, sizeof text, "%.6g", static_cast<double>(value));
    ini.set(Section(key), p.name, text);
}

// The values to draw a preset with: each parameter's kept value, or its own. `values` comes out in the order of
// `parameters`.
inline std::vector<float> Values(const Ini &ini, const std::string &key, const std::vector<Parameter> &parameters) {
    std::vector<float> values;
    values.reserve(parameters.size());
    for (const Parameter &p : parameters) {
        float value = p.initial;
        Saved(ini, key, p.name, value);
        values.push_back(value);
    }
    return values;
}

} // namespace recomp::shaders
