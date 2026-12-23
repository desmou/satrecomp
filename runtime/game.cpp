// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of satrecomp: https://github.com/tmcleroy/satrecomp
#include "game.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace satrecomp {

extern uint8_t *g_ramHigh; // (recomp.cpp)
extern uint8_t *g_ramLow;

Game &TheGame() {
    static Game game;
    return game;
}

uint8_t *Ram(uint32_t address) {
    if ((address & 0xC6000000u) == 0x06000000u) {
        return g_ramHigh ? g_ramHigh + (address & 0xFFFFFu) : nullptr;
    }
    if ((address & 0xC7F00000u) == 0x00200000u) {
        return g_ramLow ? g_ramLow + (address & 0xFFFFFu) : nullptr;
    }
    return nullptr;
}

namespace {
    std::map<std::string, int> g_on;
    std::set<std::string> g_aids; // the features marked kFeatureTraining (LoadFeatures)
    bool g_runningAhead = false;
    std::string g_settingsPath;

    std::string Trim(const std::string &s) {
        const size_t a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
        return a == std::string::npos ? "" : s.substr(a, b - a + 1);
    }
} // namespace

std::vector<recomp::FeatureInfo> FeatureList() {
    std::vector<recomp::FeatureInfo> list;
    for (const Feature &feature : TheGame().features) {
        list.push_back({feature.name, feature.category, feature.title, feature.description, feature.flags,
                        {feature.choices.begin(), feature.choices.end()}});
    }
    return list;
}

std::string DataFilePath(const std::string &name) {
    if (g_settingsPath.empty()) {
        return {};
    }
    const size_t slash = g_settingsPath.find_last_of("/\\");
    return (slash == std::string::npos ? std::string() : g_settingsPath.substr(0, slash + 1)) + name;
}

void LoadFeatures(const std::string &settingsPath, const std::string &list) {
    g_settingsPath = settingsPath;
    g_on.clear();
    g_aids.clear();
    for (const Feature &feature : TheGame().features) {
        if (feature.flags & kFeatureTraining) {
            g_aids.insert(feature.name);
        }
    }
    // (the rules the launcher follows too: recomp-common/settings.h)
    recomp::Ini settings(settingsPath);
    settings.load();
    const std::vector<int> values = recomp::FeatureValues(settings, FeatureList());
    for (size_t i = 0; i < values.size(); i++) {
        g_on[TheGame().features[i].name] = values[i];
    }
    std::stringstream names(list);
    std::string name;
    while (std::getline(names, name, ',')) {
        name = Trim(name);
        if (!name.empty()) {
            // (NAME, -NAME, or NAME=N for one of a feature's choices)
            const bool off = name[0] == '-';
            const size_t equals = name.find('=');
            if (equals != std::string::npos) {
                g_on[name.substr(0, equals)] = atoi(name.c_str() + equals + 1);
            } else {
                g_on[off ? name.substr(1) : name] = off ? 0 : 1;
            }
        }
    }
}

bool FeatureOn(const char *name) {
    return FeatureValue(name) != 0;
}

int FeatureSetting(const char *name) {
    const auto it = g_on.find(name);
    return it == g_on.end() ? 0 : it->second;
}

int FeatureValue(const char *name) {
    const auto it = g_on.find(name);
    if (it == g_on.end() || it->second == 0) {
        return 0;
    }
    // (a training aid, outside a training session: off)
    if (TheGame().inTraining && g_aids.count(it->first) && !TheGame().inTraining()) {
        return 0;
    }
    return it->second;
}

void TrainingAids(std::initializer_list<const char *> names) {
    for (const char *name : names) {
        for (Feature &feature : TheGame().features) {
            if (!strcmp(feature.name, name)) {
                feature.flags |= kFeatureTraining;
                g_aids.insert(feature.name);
            }
        }
    }
}

bool RunningAhead() {
    return g_runningAhead;
}
void SetRunningAhead(bool on) {
    g_runningAhead = on;
}
namespace {
    double g_betweenFraction = -1;
}
double BetweenFraction() {
    return g_betweenFraction;
}
void SetBetweenFraction(double t) {
    g_betweenFraction = t;
}

namespace {
    uint64_t g_frameNumber = 0;
}
uint64_t FrameNumber() {
    return g_frameNumber;
}
void SetFrameNumber(uint64_t frame) {
    g_frameNumber = frame;
}

namespace {
    constexpr int kRumblePlayers = 2;
    RumbleAsk g_rumble[kRumblePlayers];
    bool g_rumbleAsked[kRumblePlayers] = {};
    uint64_t g_stateLoads = 0;
} // namespace

void Rumble(int player, float low, float high, int ms) {
    if (player < 0 || player >= kRumblePlayers || g_runningAhead || TheGame().rumble == nullptr || FeatureSetting("rumble") == 1 || ms <= 0) {
        return;
    }
    // (Rumble: 0 High, the old On; 1 Off; 2 Low; 3 Medium, as port/settings_standard.cpp numbers them)
    const float strength = FeatureSetting("rumble") == 2 ? 0.4f : FeatureSetting("rumble") == 3 ? 0.7f : 1.0f;
    RumbleAsk &ask = g_rumble[player];
    const auto part = [](float v) { return v < 0 ? 0.0f : v > 1 ? 1.0f : v; };
    if (!g_rumbleAsked[player]) {
        ask = {};
    }
    ask.low = std::max(ask.low, part(low) * strength);
    ask.high = std::max(ask.high, part(high) * strength);
    ask.ms = std::max(ask.ms, ms);
    g_rumbleAsked[player] = true;
    // (debugging aid, SATRECOMP_RUMBLE_LOG=1: each ask, for a run with no gamepad)
    static const bool log = getenv("SATRECOMP_RUMBLE_LOG") != nullptr;
    if (log) {
        fprintf(stderr, "rumble: player %d, low %.2f, high %.2f, %d ms\n", player + 1, low, high, ms);
    }
}

bool TakeRumble(int player, RumbleAsk &ask) {
    if (player < 0 || player >= kRumblePlayers || !g_rumbleAsked[player]) {
        return false;
    }
    ask = g_rumble[player];
    g_rumbleAsked[player] = false;
    return true;
}

namespace {
DiscHooks g_discHooks;
} // namespace

void SetDiscHooks(DiscHooks hooks) {
    g_discHooks = std::move(hooks);
}
int DiscInDrive() {
    return g_discHooks.inDrive ? g_discHooks.inDrive() : 1;
}
std::vector<int> DiscsGiven() {
    return g_discHooks.given ? g_discHooks.given() : std::vector<int>{1};
}
bool ChangeDisc(int number) {
    return g_discHooks.change && g_discHooks.change(number);
}

uint64_t StateLoads() {
    return g_stateLoads;
}
void CountStateLoad() {
    g_stateLoads++;
}

namespace {
    // (a feature whose switch is on the launcher's first page: that switch too, in launcher.ini beside
    // settings.ini, or the launcher would turn it back the next time the game is started)
    void KeepFirstPage(const char *name, int value) {
        if (g_settingsPath.empty()) {
            return;
        }
        for (const Feature &feature : TheGame().features) {
            if ((feature.flags & kFeatureFirstPage) && !strcmp(feature.name, name)) {
                const std::string launcherIni = (std::filesystem::path(g_settingsPath).parent_path() / "launcher.ini").string();
                if (std::filesystem::exists(launcherIni)) {
                    recomp::Ini prefs(launcherIni);
                    prefs.load();
                    prefs.set("video", name, value ? "1" : "0");
                    prefs.save();
                }
            }
        }
    }
} // namespace

void SetFeature(const char *name, bool on) {
    SetFeatureValue(name, on ? 1 : 0);
}

void SetFeatureValue(const char *name, int value) {
    g_on[name] = value;
    // (one of a category's exclusive features at a time, as in the launcher)
    for (const Feature &changed : TheGame().features) {
        if (value && (changed.flags & kFeatureExclusive) && !strcmp(changed.name, name)) {
            for (const Feature &other : TheGame().features) {
                if ((other.flags & kFeatureExclusive) && !strcmp(other.category, changed.category) && strcmp(other.name, name)) {
                    g_on[other.name] = 0;
                }
            }
        }
    }
    if (g_settingsPath.empty()) {
        return;
    }
    // The file as it is but for this feature (and, coming from a preset, the others written down as they
    // were): as the launcher writes it
    const std::vector<recomp::FeatureInfo> features = FeatureList();
    for (size_t i = 0; i < features.size(); i++) {
        if (features[i].name == name) {
            recomp::Ini settings(g_settingsPath);
            settings.load();
            recomp::SetFeature(settings, features, i, value);
            settings.save();
        }
    }
    KeepFirstPage(name, value);
}

void ResetFeatures() {
    // (every feature as the launcher's default preset, Enhanced, has it)
    const std::vector<recomp::FeatureInfo> features = FeatureList();
    recomp::Ini settings(g_settingsPath);
    if (!g_settingsPath.empty()) {
        settings.load();
    }
    recomp::SetPreset(settings, features, "enhanced");
    const std::vector<int> values = recomp::FeatureValues(settings, features);
    for (size_t i = 0; i < values.size(); i++) {
        g_on[features[i].name] = values[i];
    }
    if (g_settingsPath.empty()) {
        return;
    }
    settings.save();
    for (size_t i = 0; i < values.size(); i++) {
        KeepFirstPage(features[i].name.c_str(), values[i]);
    }
}

namespace {
    std::vector<HudLine> g_hud;
    uint64_t g_hudSerial = 0;
} // namespace

void SetHud(std::vector<HudLine> lines) {
    if (lines != g_hud) {
        g_hud = std::move(lines);
        g_hudSerial++;
        // (debugging aid, SATRECOMP_HUD_LOG=1: the readout's lines whenever they change, for tests with no window)
        static const bool log = getenv("SATRECOMP_HUD_LOG") != nullptr;
        if (log) {
            std::string all;
            for (const HudLine &line : g_hud) {
                all += (all.empty() ? "" : " | ") + line.text;
            }
            fprintf(stderr, "hud: %s\n", all.c_str());
        }
    }
}
namespace {
    HudDiagram g_diagram;
} // namespace
void SetHudDiagram(HudDiagram diagram) {
    if (diagram != g_diagram) {
        g_diagram = std::move(diagram);
        g_hudSerial++;
    }
}
const HudDiagram &TheHudDiagram() {
    return g_diagram;
}
namespace {
    std::vector<HudCircle> g_circles;
} // namespace
namespace {
    float g_aspect = 4.0f / 3.0f;
} // namespace
LookInput &Look() {
    static LookInput look;
    return look;
}

float PictureAspect() {
    return g_aspect;
}
void SetPictureAspect(float aspect) {
    g_aspect = aspect;
}
void SetHudCircles(std::vector<HudCircle> circles) {
    if (circles != g_circles) {
        g_circles = std::move(circles);
        g_hudSerial++;
    }
}
const std::vector<HudCircle> &HudCircles() {
    return g_circles;
}
const std::vector<HudLine> &Hud() {
    return g_hud;
}
uint64_t HudSerial() {
    return g_hudSerial;
}

} // namespace satrecomp
