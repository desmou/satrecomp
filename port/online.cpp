// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of satrecomp: https://github.com/tmcleroy/satrecomp
// Online play's game and match (online.h).
#include "online.h"

#include "port.h"

#include "../runtime/game.h"
#include "game_info.h" // generated from games/<id>/game.cfg

#include <zlib.h>
#include <algorithm>
#include <cstring>

namespace port {

uint64_t SaturnNetGame::Frame() const {
    return port.frame;
}

void SaturnNetGame::Keep(std::vector<uint8_t> &data) {
    port.KeepGame(data);
}

void SaturnNetGame::PutBack(const std::vector<uint8_t> &data) {
    port.PutGameBack(data);
}

void SaturnNetGame::Step(const uint16_t players[2], bool drawing, bool picture) {
    port.NetStep(players, drawing, picture);
}

uint32_t SaturnNetGame::StateHash() {
    return port.GameHash();
}

std::vector<uint8_t> SaturnNetGame::BoardMemories() {
    return port.SaveMemory();
}

bool SaturnNetGame::TakeBoardMemories(const std::vector<uint8_t> &memories) {
    return port.TakeSaveMemory(memories);
}

std::string SaturnNetGame::GameId() const {
    return GAME_ID;
}

std::string SaturnNetGame::GameName() const {
    return GAME_NAME;
}

std::string SaturnNetGame::SetName() const {
    return GAME_DISC_NAME;
}

uint32_t SaturnNetGame::BuildHash() const {
    // The game's id and the program's version, and the disc's: its header and start-up program (the product number,
    // the version, the region), the names of its files, and whether the second disc is there (a game reads files from
    // it: Fighting Vipers' Japanese characters)
    uLong h = crc32(0, nullptr, 0);
    auto add = [&](const void *data, size_t size) { h = crc32(h, static_cast<const Bytef *>(data), static_cast<uInt>(size)); };
    add(GAME_ID, strlen(GAME_ID));
    add(kVersion, strlen(kVersion));
    for (const DiscFiles *disc : {&port.discFiles, port.haveExtraDisc ? &port.extraDiscFiles : nullptr}) {
        if (!disc) {
            add("-", 1);
            continue;
        }
        add(disc->SystemArea().data(), disc->SystemArea().size());
        std::vector<uint8_t> first;
        if (disc->ReadFirstFile(first)) {
            add(first.data(), first.size());
        }
        for (const std::string &name : disc->Names()) {
            add(name.data(), name.size() + 1);
        }
    }
    return static_cast<uint32_t>(h);
}

// A disc in words, from its header: its title, product number, version and region ("FIGHTING VIPERS, GS-9101 V1.000, U")
static std::string DiscInWords(const DiscFiles &disc) {
    const std::vector<uint8_t> &area = disc.SystemArea();
    auto field = [&](size_t at, size_t size) {
        std::string text;
        for (size_t i = at; i < at + size && i < area.size(); i++) {
            text += (area[i] >= 0x20 && area[i] < 0x7F) ? static_cast<char>(area[i]) : ' ';
        }
        while (!text.empty() && text.back() == ' ') {
            text.pop_back();
        }
        while (!text.empty() && text.front() == ' ') {
            text.erase(text.begin());
        }
        return text;
    };
    std::string title = field(0x60, 112);
    for (size_t at; (at = title.find("  ")) != std::string::npos;) {
        title.erase(at, 1);
    }
    const std::string region = field(0x40, 10);
    return title + " (" + field(0x20, 10) + " " + field(0x2A, 6) + (region.empty() ? "" : ", region " + region) + ")";
}

std::vector<std::string> SaturnNetGame::BuildParts() const {
    // (BuildHash's discs in words: the game's, then the second, or nothing when it isn't there)
    return {DiscInWords(port.discFiles), port.haveExtraDisc ? DiscInWords(port.extraDiscFiles) : std::string()};
}

int SaturnNetGame::Feature(const std::string &name) const {
    return satrecomp::FeatureSetting(name.c_str());
}

std::string SaturnNetGame::CannotFollow(const std::map<std::string, int> &host) const {
    // (the host's widescreen lays the fights out wider, in the game's memory: this side must too, which needs the GPU
    // video, the only one with widescreen)
    const auto wide = host.find("widescreen");
    if (wide != host.end() && wide->second && !port.gpu) {
        return "The host plays in widescreen, which changes how the game lays out its fights, and this game has no widescreen "
               "with its software video. Start it with the GPU video (the launcher's Display page), or ask the host to turn "
               "widescreen off.";
    }
    return {};
}

void SaturnNetGame::SetFeatureForNow(const std::string &name, int value) {
    satrecomp::SetFeatureForNow(name.c_str(), value);
}

bool SaturnNetGame::CountsSets() const {
    return satrecomp::TheGame().matchResult && satrecomp::TheGame().versus;
}

int SaturnNetGame::MatchResult() {
    return satrecomp::TheGame().matchResult ? satrecomp::TheGame().matchResult() : -1;
}

bool SaturnNetGame::Versus() {
    return satrecomp::TheGame().versus && satrecomp::TheGame().versus();
}

bool Online::Start() {
    net = std::make_unique<Netplay>(settings);
    state = net->Begin(game, why) ? 0 : -1;
    return state == 0;
}

void Online::Wait() {
    if (state == 0) {
        state = net->Waiting(game, why);
    }
}

std::vector<std::string> Online::WaitingText() const {
    std::vector<std::string> text = {net ? net->waiting : std::string()};
    if (net && !net->code.empty()) {
        text.push_back("The match's code: " + net->code);
    }
    if (net && !net->Invited().empty()) {
        text.push_back(net->Invitation() == "declined" ? net->Invited() + " declined." : "Invited: " + net->Invited());
    }
    if (net && net->StrictNetwork() == 1) {
        text.push_back("This network looks strict: the relay is used if nothing else works");
    }
    text.push_back("Esc to stop");
    return text;
}

std::vector<satrecomp::HudLine> Online::Readout() const {
    std::vector<satrecomp::HudLine> lines;
    if (!net || state != 1) {
        return lines;
    }
    // (the names at the bottom corners, unless hidden; the ping and the input delay between them, as the Online page
    // chose; the set's score at the top)
    if (!satrecomp::FeatureOn("online_hide_names")) {
        lines.push_back({0.01f, 0.95f, -1, net->Name(0).empty() ? "PLAYER 1" : net->Name(0)});
        lines.push_back({0.99f, 0.95f, 1, net->Name(1).empty() ? "PLAYER 2" : net->Name(1)});
    }
    std::string words = satrecomp::FeatureOn("online_ping") ? "PING " + std::to_string(net->Ping()) + " MS" : "";
    if (satrecomp::FeatureOn("online_delay")) {
        words += (words.empty() ? "DELAY " : "  DELAY ") + std::to_string(net->Delay());
    }
    if (net->Relayed()) {
        words += words.empty() ? "RELAY" : "  RELAY";
    }
    if (!words.empty()) {
        lines.push_back({0.5f, 0.95f, 0, words});
    }
    if (net->Set().Counting()) {
        const std::string format = net->Set().Target() ? net->Set().Format() : "-";
        lines.push_back({0.5f, 0.08f, 0, std::to_string(net->Set().Score(0)) + "  " + format + "  " + std::to_string(net->Set().Score(1))});
    }
    return lines;
}

} // namespace port
