// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of satrecomp: https://github.com/tmcleroy/satrecomp
// Online play's game (netplay.h's NetGame) made of the port's own pieces, and the match as the window and the headless
// runner have it.
//
// What rollback keeps of the game before a frame run on a guess of the other player's controls is what a save state
// keeps (Port::KeepGame: the machine, the native BIOS, the music, the game sources' own state) and the save memory
// besides (not part of a save state, but the game may write it in a frame that is taken back). Frames run again in a
// rollback are not heard and not drawn, but for the last, whose VDP1 drawing the frame shown next puts on the screen
// (video/renderer.h, SetSkipPicture).
//
// Both sides start the Saturn from its start (frame 0), the joining side with the host's save memory (the game's options
// and unlocks: on a file of its own, thrown away after) and the features that change the game (NetShared): the match's
// two games are then the same, as they are run with the same controls. There is nothing else for them to differ by:
// the machine has no clock of the host's (its RTC is a virtual one, the same on both), no floating point (the SH-2 has
// none), and no thread of its own.
#pragma once

#include "netplay.h"

#include "../runtime/game.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace port {

struct Port;

class SaturnNetGame : public NetGame {
public:
    explicit SaturnNetGame(Port &port) : port(port) {}
    uint64_t Frame() const override;
    void Keep(std::vector<uint8_t> &data) override;
    void PutBack(const std::vector<uint8_t> &data) override;
    void Step(const uint16_t players[2], bool drawing, bool picture) override;
    uint32_t StateHash() override;
    size_t SoundHeld() const override {
        return 0; // (frames run again make no sound: they run as run-ahead's do, satrecomp::RunningAhead)
    }
    void SoundCut(size_t) override {}
    std::vector<uint8_t> BoardMemories() override;
    bool TakeBoardMemories(const std::vector<uint8_t> &memories) override;
    std::string GameId() const override;
    std::string GameName() const override;
    std::string SetName() const override;
    uint32_t BuildHash() const override;
    std::vector<std::string> BuildParts() const override;
    std::string CannotFollow(const std::map<std::string, int> &host) const override;
    int Feature(const std::string &name) const override;
    void SetFeatureForNow(const std::string &name, int value) override;
    bool CountsSets() const override;
    int MatchResult() override;
    bool Versus() override;

private:
    Port &port;
};

// The match: what --host, --join and the --net-* options asked for; then the other player found (Begin and Waiting),
// then the match itself, a frame at a time (Netplay::Ready, Netplay::Frame)
struct Online {
    explicit Online(Port &port) : game(port) {}
    Netplay::Settings settings;
    std::unique_ptr<Netplay> net;
    SaturnNetGame game;
    std::string gameName; // (game.cfg's name, for the window's title and the messages)
    // 0 while the other player is looked for; 1 once the match is on; -1: it did not go, or is over (`why`)
    int state = 0;
    std::string why;
    bool Start();     // Begin (false: it can't, `why`)
    void Wait();      // a step of the looking for (state, why)
    // What the window shows while waiting: the lines, in order
    std::vector<std::string> WaitingText() const;
    // The readout of a match, over the picture: the names, the ping and the input delay, the set
    std::vector<satrecomp::HudLine> Readout() const;
};

} // namespace port
