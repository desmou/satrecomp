// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
//
// Big Picture's videos: a few seconds of each game's attract show, made once (the Tools tab's Videos for Big Picture)
// and played at once when the game is shown, in place of the live picture that takes a moment to start.
//
// Made from the game's live picture (preview_frames.h) with Collection::clip_argument, which runs it as fast as the
// machine goes: the frames from kFrom to kTo of those it sends (two board frames each), kept as JPEGs in the game's
// player folder, big-picture.clip: "RCCL", the count of frames and the frames a second (32-bit, little-endian), then
// each frame: its size in bytes (32-bit) and the JPEG.
#pragma once

#include <SDL3/SDL.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace launcher::clips {

inline constexpr int kFps = 30;
inline constexpr int kFrom = 15 * kFps;  // (past the title, into the show: most games' demonstration is under way)
inline constexpr int kTo = 30 * kFps;
inline constexpr const char* kFile = "big-picture.clip";

// One game's video made: its program run with `arguments` (its preview, fast) until kTo frames, written to `out`.
// `progress` from 0 to kTo as it goes; `stop` set ends it with nothing written. False and `why`: none made.
bool make(const std::filesystem::path& program, const std::vector<std::string>& arguments, const std::filesystem::path& folder,
          const std::filesystem::path& out, std::atomic<bool>& stop, std::atomic<int>& progress, std::string& why);

// A video played: its frames decoded as they are shown, round and round
class Player {
public:
    ~Player() { close(); }
    bool open(const std::filesystem::path& path);
    void close();
    bool is_open() const { return !frames_.empty(); }
    const std::filesystem::path& path() const { return path_; }
    // The frame for `ms` since it began, in a texture of `renderer`'s; its size in w and h; nullptr: none
    SDL_Texture* frame(SDL_Renderer* renderer, Uint64 ms, int& w, int& h);

private:
    std::filesystem::path path_;
    std::vector<uint8_t> data_;
    std::vector<std::pair<size_t, size_t>> frames_;  // (where in data_, and how long)
    int fps_ = kFps;
    int shown_ = -1;
    SDL_Texture* texture_ = nullptr;
    int w_ = 0, h_ = 0;
};

}  // namespace launcher::clips
