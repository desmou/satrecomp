// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
#include "jpeg_to_png.h"

#include <SDL3/SDL.h>

#include <fstream>
#include <iterator>
#include <vector>

// (stb_image's JPEG reader alone: the PNGs are SDL's)
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#include "stb_image.h"

namespace launcher {

bool jpeg_to_png(const std::filesystem::path& from, const std::filesystem::path& to, std::string& error) {
    std::ifstream in(from, std::ios::binary);
    const std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    int w = 0, h = 0, channels = 0;
    stbi_uc* pixels = bytes.empty() ? nullptr : stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &w, &h, &channels, 4);
    if (!pixels) {
        error = "not a picture that could be read";
        return false;
    }
    SDL_Surface* surface = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGBA32, pixels, w * 4);
    const auto name = to.u8string();  // (UTF-8, as SDL takes paths)
    const bool saved = surface && SDL_SavePNG(surface, reinterpret_cast<const char*>(name.c_str()));
    if (!saved) {
        error = std::string("it could not be kept: ") + SDL_GetError();
    }
    SDL_DestroySurface(surface);
    stbi_image_free(pixels);
    return saved;
}

}  // namespace launcher
