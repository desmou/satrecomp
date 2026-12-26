// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
//
// What a save-state slot holds, kept beside the state so the menu can say it (MenuConfig::slotInfo, MenuSlotInfo):
// when it was saved, where in the game (the port's words), and a small picture of the screen. The state's own file
// is the port's and is not touched; beside "saves/state3.bin" go
//   saves/state3.bin.info    text: "when=<seconds since 1970>" and "where=<words>" lines
//   saves/state3.bin.thumb   "RCTHUMB1", width and height (2 bytes each, little-endian), then its pixels as R G B
// A state saved before these existed (or by a port that writes none) still shows when its file was written.
//
//   after saving:  recomp::slots::Write(path, "Stage 3", frame, width, height, pitch, recomp::slots::Pixels::Abgr);
//                  menu.ForgetSlots();
//   the menu:      config.slotInfo = [&](int slot) { return recomp::slots::Read(statePath(slot)); };
// Header only, no SDL.
#pragma once

#include "menu.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

namespace recomp::slots {

// How the port's screen keeps a pixel in a uint32_t: red in the low byte (the menu's, 0xAABBGGRR) or in the third
// (SDL's ARGB8888 and XRGB8888, 0xAARRGGBB). Alpha is not kept.
enum class Pixels { Abgr, Argb };

// The picture's size at most (a slot's picture is a reminder, not a screenshot): 4:3 or the game's own shape inside
inline constexpr int kThumbWidth = 192, kThumbHeight = 192;

// "Dec 15 20:41" in the computer's time zone
inline std::string WhenWords(std::time_t when) {
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &when);
#else
    localtime_r(&when, &local);
#endif
    char words[32];
    return std::strftime(words, sizeof words, "%b %d %H:%M", &local) ? words : "";
}

// After a state is saved at `statePath`: its info and picture beside it. `pixels` the screen as the player saw it,
// `pitch` pixels a line (width when there is no padding); nullptr: no picture (an old one is taken away). `aspect`:
// the shape the screen is shown at (width over height; 0: its pixels' own), so a picture of non-square pixels or of
// a screen on its side looks as it did. Returns false if the info could not be written (the state is still good).
inline bool Write(const std::string &statePath, const std::string &where, const uint32_t *pixels, int width, int height,
                  int pitch, Pixels format, float aspect = 0) {
    std::error_code error;
    const std::filesystem::path info = std::filesystem::u8path(statePath + ".info"), thumb = std::filesystem::u8path(statePath + ".thumb");
    bool good = true;
    {
        std::ofstream out(info, std::ios::binary | std::ios::trunc);
        std::string line = where;
        std::replace(line.begin(), line.end(), '\n', ' ');
        out << "when=" << static_cast<long long>(std::time(nullptr)) << "\n" << "where=" << line << "\n";
        good = static_cast<bool>(out.flush());
    }
    if (!pixels || width <= 0 || height <= 0) {
        std::filesystem::remove(thumb, error);
        return good;
    }
    // (its size: the screen's shape inside kThumbWidth x kThumbHeight, never larger than the screen)
    const float shape = aspect > 0 ? aspect : static_cast<float>(width) / height;
    int tw = kThumbWidth, th = static_cast<int>(kThumbWidth / shape + 0.5f);
    if (th > kThumbHeight) {
        th = kThumbHeight;
        tw = static_cast<int>(kThumbHeight * shape + 0.5f);
    }
    tw = std::clamp(tw, 1, std::max(width, 1));
    th = std::clamp(th, 1, std::max(height, 1));
    std::vector<uint8_t> data;
    data.reserve(12 + static_cast<size_t>(tw) * th * 3);
    for (char c : std::string("RCTHUMB1")) {
        data.push_back(static_cast<uint8_t>(c));
    }
    data.push_back(static_cast<uint8_t>(tw & 0xFF));
    data.push_back(static_cast<uint8_t>(tw >> 8));
    data.push_back(static_cast<uint8_t>(th & 0xFF));
    data.push_back(static_cast<uint8_t>(th >> 8));
    // (each of its pixels the average of the screen's it covers)
    for (int ty = 0; ty < th; ty++) {
        const int y0 = ty * height / th, y1 = std::max(y0 + 1, (ty + 1) * height / th);
        for (int tx = 0; tx < tw; tx++) {
            const int x0 = tx * width / tw, x1 = std::max(x0 + 1, (tx + 1) * width / tw);
            uint32_t r = 0, g = 0, b = 0, count = 0;
            for (int y = y0; y < y1; y++) {
                const uint32_t *line = pixels + static_cast<size_t>(y) * pitch;
                for (int x = x0; x < x1; x++) {
                    const uint32_t c = line[x];
                    const uint32_t lo = c & 0xFF, mid = (c >> 8) & 0xFF, hi = (c >> 16) & 0xFF;
                    r += format == Pixels::Abgr ? lo : hi;
                    g += mid;
                    b += format == Pixels::Abgr ? hi : lo;
                    count++;
                }
            }
            data.push_back(static_cast<uint8_t>(r / count));
            data.push_back(static_cast<uint8_t>(g / count));
            data.push_back(static_cast<uint8_t>(b / count));
        }
    }
    std::ofstream out(thumb, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(out.flush()) && good;
}

// What the slot whose state is (or would be) at `statePath` holds, for MenuConfig::slotInfo
inline MenuSlotInfo Read(const std::string &statePath) {
    MenuSlotInfo slot;
    std::error_code error;
    const std::filesystem::path state = std::filesystem::u8path(statePath);
    if (!std::filesystem::is_regular_file(state, error)) {
        return slot; // (empty)
    }
    slot.used = true;
    long long when = -1;
    {
        std::ifstream in(std::filesystem::u8path(statePath + ".info"), std::ios::binary);
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (line.rfind("when=", 0) == 0) {
                when = std::atoll(line.c_str() + 5);
            } else if (line.rfind("where=", 0) == 0) {
                slot.where = line.substr(6);
            }
        }
    }
    // (the info older than the state, or none: the state's own time, and nothing said of where or how it looked)
    const auto written = std::filesystem::last_write_time(state, error);
    long long stateWhen = -1;
    if (!error) {
        stateWhen = std::chrono::duration_cast<std::chrono::seconds>(
                        std::chrono::time_point_cast<std::chrono::system_clock::duration>(
                            written - std::filesystem::file_time_type::clock::now() + std::chrono::system_clock::now())
                            .time_since_epoch())
                        .count();
    }
    const bool stale = when < 0 || (stateWhen >= 0 && stateWhen > when + 5);
    if (stale) {
        slot.where.clear();
        when = stateWhen;
    }
    if (when >= 0) {
        slot.when = WhenWords(static_cast<std::time_t>(when));
    }
    if (stale) {
        return slot;
    }
    std::ifstream in(std::filesystem::u8path(statePath + ".thumb"), std::ios::binary);
    uint8_t head[12];
    if (!in.read(reinterpret_cast<char *>(head), sizeof head) || std::string(reinterpret_cast<char *>(head), 8) != "RCTHUMB1") {
        return slot;
    }
    const int w = head[8] | head[9] << 8, h = head[10] | head[11] << 8;
    if (w <= 0 || h <= 0 || w > 1024 || h > 1024) {
        return slot;
    }
    std::vector<uint8_t> rgb(static_cast<size_t>(w) * h * 3);
    if (!in.read(reinterpret_cast<char *>(rgb.data()), static_cast<std::streamsize>(rgb.size()))) {
        return slot;
    }
    slot.picture.width = w;
    slot.picture.height = h;
    slot.picture.pixels.resize(static_cast<size_t>(w) * h);
    for (size_t i = 0; i < slot.picture.pixels.size(); i++) {
        slot.picture.pixels[i] = 0xFF000000u | rgb[i * 3] | rgb[i * 3 + 1] << 8 | static_cast<uint32_t>(rgb[i * 3 + 2]) << 16;
    }
    return slot;
}

} // namespace recomp::slots
