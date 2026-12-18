// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
//
// A game's program run unseen for its picture (preview_frames.h): started with the arguments given, its standard output
// read on a thread of its own, the newest frame kept. Big Picture shows it as the game's live attract show.
#pragma once

#include <SDL3/SDL.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace launcher {

// A game's program started with its standard output for this program to read (nullptr: it could not be); one frame
// read from it, waiting for it (false: the output ended, or what came is no frame)
SDL_Process* start_with_output(const std::filesystem::path& program, const std::vector<std::string>& arguments,
                               const std::filesystem::path& folder);
bool read_frame(SDL_IOStream* output, std::vector<uint32_t>& pixels, uint32_t& width, uint32_t& height);

class Preview {
public:
    ~Preview() { stop(); }
    // The program started (one running before is ended first); false: it could not be
    bool start(const std::filesystem::path& program, const std::vector<std::string>& arguments, const std::filesystem::path& folder);
    // Ended, and its thread with it
    void stop();
    bool running() const { return process_ != nullptr; }
    // The newest frame, copied to `pixels` when it is newer than `serial` (which is then its serial); false: none newer
    bool frame(uint64_t& serial, std::vector<uint32_t>& pixels, int& width, int& height);
    // Whether it has sent a frame since it started, and whether it ended by itself
    bool any() const { return serial_.load() != 0; }
    bool ended() const { return ended_.load(); }

private:
    void read();
    SDL_Process* process_ = nullptr;
    SDL_IOStream* output_ = nullptr;
    std::thread reader_;
    std::mutex mutex_;
    std::vector<uint32_t> pixels_;  // (under mutex_)
    int width_ = 0, height_ = 0;    // (under mutex_)
    std::atomic<uint64_t> serial_{0};
    std::atomic<bool> ended_{false};
};

}  // namespace launcher
