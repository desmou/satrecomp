// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
//
// The launcher's covers of a game (launcher/src/covers.h: the player's own, or those it downloaded) as the game itself
// finds them, for a port that shows them beside the picture (its Side art). The launcher tells each game it starts
// which they are in RECOMP_COVERS: the files that are there, a line each, the one the Library shows first and then the
// others there are to choose from. A game started on its own, or one with no cover, is told of none. The game only
// reads them: it never downloads, keeps or exports one.
// Header only, C++17; nothing here knows of SDL.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace recomp::covers {

constexpr const char *kEnvironment = "RECOMP_COVERS";

// The covers as the variable has them (the launcher's side)
inline std::string Listed(const std::vector<std::filesystem::path> &files) {
    std::string text;
    for (const std::filesystem::path &file : files) {
        const auto name = file.u8string(); // (of char8_t in C++20)
        text += (text.empty() ? "" : "\n") + std::string(name.begin(), name.end());
    }
    return text;
}

// The game's covers the launcher told of that are there, the one it shows first; none: not told, or it has none
inline std::vector<std::filesystem::path> Given() {
    std::vector<std::filesystem::path> files;
    const char *told = std::getenv(kEnvironment);
    const std::string text = told ? told : "";
    for (size_t at = 0; at < text.size();) {
        const size_t end = std::min(text.find('\n', at), text.size());
        const std::string one = text.substr(at, end - at);
#if defined(__cpp_char8_t)
        const std::filesystem::path file(std::u8string(one.begin(), one.end()));
#else
        const std::filesystem::path file = std::filesystem::u8path(one);
#endif
        std::error_code error;
        if (!one.empty() && std::filesystem::is_regular_file(file, error)) {
            files.push_back(file);
        }
        at = end + 1;
    }
    return files;
}

// A picture (w x h, a byte a channel) made half as large, each pixel the mean of the four it stands for: a cover is
// larger than the side it is shown in, and smoothing between only the four nearest pixels of one made far smaller
// leaves its lettering ragged. Halve it while it is to be shown at half its size or less, then smooth.
inline void Halve(std::vector<uint32_t> &pixels, int &w, int &h) {
    if (w < 2 || h < 2 || pixels.size() < static_cast<size_t>(w) * h) {
        return;
    }
    const int to_w = w / 2, to_h = h / 2;
    std::vector<uint32_t> half(static_cast<size_t>(to_w) * to_h);
    for (int y = 0; y < to_h; y++) {
        const uint32_t *a = &pixels[static_cast<size_t>(y) * 2 * w], *b = a + w;
        for (int x = 0; x < to_w; x++) {
            uint32_t out = 0;
            for (int shift = 0; shift < 32; shift += 8) {
                const uint32_t sum = ((a[2 * x] >> shift) & 0xFF) + ((a[2 * x + 1] >> shift) & 0xFF) + ((b[2 * x] >> shift) & 0xFF) +
                                     ((b[2 * x + 1] >> shift) & 0xFF);
                out |= ((sum + 2) / 4) << shift;
            }
            half[static_cast<size_t>(y) * to_w + x] = out;
        }
    }
    pixels = std::move(half);
    w = to_w;
    h = to_h;
}

} // namespace recomp::covers
