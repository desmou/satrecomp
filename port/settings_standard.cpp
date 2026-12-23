// SPDX-License-Identifier: GPL-3.0-only
// The port's settings as the recomp launchers' standard names and groups them (settings_standard.h).
#include "settings_standard.h"

#include "game.h"

#include "../recomp-common/settings.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <string>

namespace port {

namespace {
    // (the composed words of the features below: they must last as long as the features, which hold pointers)
    std::deque<std::string> g_words;
    const char *Kept(std::string text) {
        g_words.push_back(std::move(text));
        return g_words.back().c_str();
    }
    // A text with a sentence taken out (when it is there)
    std::string Without(std::string text, const char *sentence) {
        if (const size_t at = text.find(sentence); at != std::string::npos) {
            text.erase(at, strlen(sentence));
            while (!text.empty() && text.back() == ' ') {
                text.pop_back();
            }
        }
        return text;
    }
    std::string Replaced(std::string text, const char *from, const char *to) {
        if (const size_t at = text.find(from); at != std::string::npos) {
            text.replace(at, strlen(from), to);
        }
        return text;
    }
    satrecomp::Feature *Find(satrecomp::Game &game, const char *name) {
        for (satrecomp::Feature &feature : game.features) {
            if (!strcmp(feature.name, name)) {
                return &feature;
            }
        }
        return nullptr;
    }
    // A value of settings.ini's [features] as a number: -1 none, 0 for an off word, the number, else 1
    int Stored(const recomp::Ini &ini, const char *key) {
        const std::string text = ini.get("features", key);
        if (text.empty()) {
            return -1;
        }
        if (recomp::SettingOff(text)) {
            return 0;
        }
        return isdigit(static_cast<unsigned char>(text[0])) ? atoi(text.c_str()) : 1;
    }
} // namespace

void StandardSettings(satrecomp::Game &game) {
    std::vector<satrecomp::Feature> &features = game.features;
    if (Find(game, "scaling_mode")) {
        return; // (made so already)
    }
    // Each tab's own (a feature not named here keeps its category: the game's, the Gameplay tab's as Game)
    for (satrecomp::Feature &feature : features) {
        const std::string name = feature.name, category = feature.category;
        if (category == "Sound") {
            feature.category = kTabAudio;
        } else if (category == "Arcade monitor") {
            feature.category = kTabDisplay;
        }
        if (name == "run_ahead" || name == "rumble" || name == "analog_pad" || name == "control_pad" || name == "touch_controls") {
            feature.category = kTabControls;
        } else if (name == "fps_counter") {
            feature.category = kTabInterface;
        } else if (name == "custom_soundtrack" || name == "japanese_voices") {
            feature.category = kTabAudio;
        } else if (name == "mesh_transparency" || name == "movie_pictures") {
            feature.category = kTabGraphics;
        } else if (name == "zoom" || name == "window_size" || name == "display_vsync" || name == "crt_output" || name == "crt_display" ||
                   name == "smooth_motion" || name == "widescreen") {
            feature.category = kTabDisplay;
        }
    }
    // Aspect ratio: widescreen, with Square pixels (display_shape's) as its third choice; where the game cannot be wide,
    // display_shape's Square pixels alone
    satrecomp::Feature *wide = Find(game, "widescreen");
    if (wide) {
        wide->title = "Aspect ratio";
        const std::string about = Without(wide->description ? wide->description : "", "The launcher's switch changes with it.");
        wide->description = Kept("Original (4:3): as a television showed it. Widescreen (16:9): " + about +
                                 " Square pixels: each of the Saturn's pixels as wide as it is tall, a little wider than 4:3.");
        wide->choices = {"Original (4:3)", game.wideExperimental ? "Widescreen (16:9, experimental)" : "Widescreen (16:9)", "Square pixels"};
    }
    // Scaling mode and Scaling filter in place of display_scaling, display_shape and display_shader
    std::vector<const char *> filters = {"Sharp", "Smooth"};
    std::string shaders;
    if (satrecomp::Feature *shader = Find(game, "display_shader")) {
        filters.insert(filters.end(), shader->choices.begin() + (shader->choices.empty() ? 0 : 1), shader->choices.end());
        shaders = Replaced(shader->description ? shader->description : "", "The picture drawn through one of", "The others: the picture drawn through one of");
    }
    const satrecomp::Feature scalingMode{"scaling_mode", kTabDisplay, "Scaling mode",
                                         "How the picture fills the window. Fit: as large as fits, in its shape. Whole pixels: as tall as a "
                                         "whole number of the Saturn's lines fits, a border round it. Stretch: the whole window or screen, "
                                         "stretched to it.",
                                         0, {"Fit", "Whole pixels", "Stretch"}};
    const satrecomp::Feature scalingFilter{"scaling_filter", kTabGraphics, "Scaling filter",
                                           Kept("How the picture is enlarged. Sharp: each pixel kept sharp. Smooth: with high resolution off, "
                                                "the Saturn's picture softened up to the size (with it on, polygons are drawn at the window's "
                                                "size either way; not with Whole pixels). " +
                                                shaders),
                                           0, filters};
    satrecomp::Feature windowMode{"window_mode", kTabDisplay, "Window mode",
                                  "Windowed: in a window, as large as Window size says. Fullscreen: the screen taken over. Borderless: "
                                  "an edgeless window as large as the screen, for overlays, recorders and RTX HDR. F11 and Alt+Enter "
                                  "switch between a window and the full screen. A CRT output always takes the screen over.",
                                  0, {"Windowed", "Fullscreen", "Borderless"}};
    std::vector<satrecomp::Feature> made;
    for (satrecomp::Feature &feature : features) {
        const std::string name = feature.name;
        if (name == "display_scaling") {
            made.push_back(scalingMode);
        } else if (name == "display_shape") {
            if (!wide) {
                feature.title = "Aspect ratio";
                feature.description = "Original (4:3): as a television showed it. Square pixels: each of the Saturn's pixels as wide as it "
                                      "is tall, a little wider than 4:3.";
                feature.choices = {"Original (4:3)", "Square pixels"};
                made.push_back(feature);
            }
        } else if (name == "display_shader") {
            made.push_back(scalingFilter);
        } else if (name == "display_borderless") {
            made.push_back(windowMode);
        } else {
            made.push_back(feature);
        }
    }
    features = std::move(made);
    // The rest of the names and choices
    for (satrecomp::Feature &feature : features) {
        const std::string name = feature.name;
        const std::string about = feature.description ? feature.description : "";
        if (name == "smooth_motion") {
            // Frame rate: the game's own rate, or so many pictures a second with those in between
            feature.title = "Frame rate";
            for (const char *&choice : feature.choices) {
                std::string text = choice;
                if (text == "Off") {
                    choice = game.smoothMotion ? "Original (60 fps)" : "Original";
                } else if (const size_t at = text.find(" a second"); at != std::string::npos) {
                    choice = Kept(text.substr(0, at) + " fps");
                }
            }
        } else if (name == "rumble") {
            // (numbered as before, High being the old On and the first; shown Off, Low, Medium, High: ShownOrder)
            feature.choices = {"High", "Off", "Low", "Medium"};
            feature.description = Kept(about + " High: as strong as the game asks. Medium and Low: weaker. Off: none.");
        } else if (name == "window_size") {
            feature.description = "How large the window opens, in times 240 lines (it can be made any size by dragging its edges). "
                                  "Used when the game next starts.";
        } else if (name == "crt_output") {
            feature.description = Kept(Replaced(about, "Set on the launcher.", "Used when the game next starts."));
        } else if (name == "crt_display") {
            feature.description = Kept(about + " Used when the game next starts.");
        } else if (name == "display_vsync") {
            feature.description = Kept(Replaced(about, "; set on the launcher.", "."));
        } else if (name == "movie_pictures") {
            feature.title = "High-quality movies";
        } else if (name == "analog_pad" || name == "control_pad") {
            feature.title = "Controller";
        }
    }
}

void MoveOldSettings(const std::string &settingsPath, bool wideOffered) {
    if (settingsPath.empty()) {
        return;
    }
    recomp::Ini ini(settingsPath);
    ini.load();
    const int scaling = Stored(ini, "display_scaling"), shape = Stored(ini, "display_shape"), shader = Stored(ini, "display_shader");
    const int borderless = Stored(ini, "display_borderless");
    bool changed = false;
    const auto set = [&](const char *key, int value) {
        ini.set("features", key, std::to_string(value));
        changed = true;
    };
    const auto empty = [&](const char *key) {
        if (!ini.get("features", key).empty()) {
            ini.set("features", key, "");
            changed = true;
        }
    };
    if (Stored(ini, "scaling_mode") < 0 && (shape == 2 || scaling == 1)) {
        set("scaling_mode", shape == 2 ? 2 : 1);
    }
    if (Stored(ini, "scaling_filter") < 0 && (shader > 0 || scaling == 2)) {
        set("scaling_filter", shader > 0 ? shader + 1 : 1);
    }
    if (wideOffered) {
        if (shape == 1 && Stored(ini, "widescreen") <= 0) {
            set("widescreen", 2);
        }
        empty("display_shape");
    } else if (shape == 2) {
        empty("display_shape");
    }
    empty("display_scaling");
    empty("display_shader");
    if (borderless >= 0) {
        if (borderless == 1 && Stored(ini, "window_mode") == 1) {
            set("window_mode", 2);
        }
        empty("display_borderless");
    }
    if (changed) {
        ini.save();
    }
}

int FitScaling() {
    if (satrecomp::FeatureValue("scaling_mode") == 1) {
        return 1;
    }
    return satrecomp::FeatureValue("scaling_filter") == 1 ? 2 : 0;
}

int FitShape() {
    if (satrecomp::FeatureValue("scaling_mode") == 2) {
        return 2;
    }
    return satrecomp::FeatureValue("widescreen") == 2 || satrecomp::FeatureValue("display_shape") == 1 ? 1 : 0;
}

int ShaderChoice() {
    const int filter = satrecomp::FeatureValue("scaling_filter");
    return filter >= 2 ? filter - 1 : 0;
}

bool WideChosen() {
    return satrecomp::FeatureValue("widescreen") == 1;
}

int WindowMode() {
    return std::clamp(satrecomp::FeatureValue("window_mode"), 0, 2);
}

bool NextStart(const std::string &name) {
    return name == "window_size" || name == "crt_output" || name == "crt_display";
}

const std::vector<int> &ShownOrder(const std::string &name) {
    static const std::vector<int> none, windowSize = {1, 0, 2, 3, 4}, rumble = {1, 2, 3, 0};
    return name == "window_size" ? windowSize : name == "rumble" ? rumble : none;
}

} // namespace port
