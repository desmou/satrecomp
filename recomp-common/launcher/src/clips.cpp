// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
#include "clips.h"

#include <cstdio>
#include <cstring>
#include <fstream>

#include "preview.h"

// (stb_image_write's JPEG writer alone, and stb_image's reader: jpeg_to_png.cpp has its implementation)
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include "stb_image_write.h"
#include "stb_image.h"

namespace launcher::clips {

namespace {

void put32(std::vector<uint8_t>& out, uint32_t value) {
    for (int i = 0; i < 4; i++) {
        out.push_back(static_cast<uint8_t>(value >> (8 * i)));
    }
}

uint32_t get32(const uint8_t* at) {
    return static_cast<uint32_t>(at[0]) | static_cast<uint32_t>(at[1]) << 8 | static_cast<uint32_t>(at[2]) << 16 |
           static_cast<uint32_t>(at[3]) << 24;
}

}  // namespace

bool make(const std::filesystem::path& program, const std::vector<std::string>& arguments, const std::filesystem::path& folder,
          const std::filesystem::path& out, std::atomic<bool>& stop, std::atomic<int>& progress, std::string& why) {
    progress = 0;
    SDL_Process* process = start_with_output(program, arguments, folder);
    if (!process) {
        why = SDL_GetError();
        return false;
    }
    SDL_IOStream* output = SDL_GetProcessOutput(process);
    std::vector<uint8_t> file = {'R', 'C', 'C', 'L'};
    put32(file, 0);  // (the count, written at the end)
    put32(file, kFps);
    std::vector<uint32_t> pixels;
    std::vector<uint8_t> rgb;
    uint32_t w = 0, h = 0;
    int count = 0;
    bool ok = true;
    for (int at = 0; at < kTo; at++) {
        if (stop || !read_frame(output, pixels, w, h)) {
            ok = false;
            why = stop ? "stopped" : at == 0 ? "the game sent no picture" : "the game ended early";
            break;
        }
        progress = at + 1;
        if (at < kFrom) {
            continue;
        }
        rgb.resize(static_cast<size_t>(w) * h * 3);
        for (size_t i = 0; i < pixels.size(); i++) {
            rgb[i * 3] = static_cast<uint8_t>(pixels[i]);
            rgb[i * 3 + 1] = static_cast<uint8_t>(pixels[i] >> 8);
            rgb[i * 3 + 2] = static_cast<uint8_t>(pixels[i] >> 16);
        }
        std::vector<uint8_t> jpeg;
        stbi_write_jpg_to_func([](void* context, void* data, int size) {
            auto* into = static_cast<std::vector<uint8_t>*>(context);
            into->insert(into->end(), static_cast<uint8_t*>(data), static_cast<uint8_t*>(data) + size);
        }, &jpeg, static_cast<int>(w), static_cast<int>(h), 3, rgb.data(), 72);
        put32(file, static_cast<uint32_t>(jpeg.size()));
        file.insert(file.end(), jpeg.begin(), jpeg.end());
        count++;
    }
    SDL_KillProcess(process, true);
    int code = 0;
    SDL_WaitProcess(process, true, &code);
    SDL_DestroyProcess(process);
    if (!ok || count == 0) {
        return false;
    }
    for (int i = 0; i < 4; i++) {
        file[4 + i] = static_cast<uint8_t>(static_cast<uint32_t>(count) >> (8 * i));
    }
    // (written beside, then put in place: a video half written is never one)
    std::filesystem::path part = out;
    part += ".part";
    {
        std::ofstream write(part, std::ios::binary);
        write.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
        if (!write) {
            why = "it could not be written";
            return false;
        }
    }
    std::error_code error;
    std::filesystem::rename(part, out, error);
    if (error) {
        why = error.message();
        return false;
    }
    return true;
}

bool Player::open(const std::filesystem::path& path) {
    close();
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    data_.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    if (data_.size() < 12 || std::memcmp(data_.data(), "RCCL", 4) != 0) {
        data_.clear();
        return false;
    }
    const uint32_t count = get32(data_.data() + 4);
    fps_ = static_cast<int>(get32(data_.data() + 8));
    fps_ = fps_ > 0 && fps_ <= 120 ? fps_ : kFps;
    size_t at = 12;
    for (uint32_t i = 0; i < count && at + 4 <= data_.size(); i++) {
        const size_t size = get32(data_.data() + at);
        at += 4;
        if (at + size > data_.size()) {
            break;
        }
        frames_.push_back({at, size});
        at += size;
    }
    if (frames_.empty()) {
        data_.clear();
        return false;
    }
    path_ = path;
    return true;
}

void Player::close() {
    if (texture_) {
        SDL_DestroyTexture(texture_);
        texture_ = nullptr;
    }
    data_.clear();
    frames_.clear();
    path_.clear();
    shown_ = -1;
    w_ = h_ = 0;
}

SDL_Texture* Player::frame(SDL_Renderer* renderer, Uint64 ms, int& w, int& h) {
    if (frames_.empty()) {
        return nullptr;
    }
    const int index = static_cast<int>((ms * static_cast<Uint64>(fps_) / 1000) % frames_.size());
    if (index != shown_) {
        int fw = 0, fh = 0, channels = 0;
        const auto& [at, size] = frames_[static_cast<size_t>(index)];
        if (uint8_t* rgba = stbi_load_from_memory(data_.data() + at, static_cast<int>(size), &fw, &fh, &channels, 4)) {
            if (!texture_ || fw != w_ || fh != h_) {
                if (texture_) {
                    SDL_DestroyTexture(texture_);
                }
                texture_ = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, fw, fh);
                if (texture_) {
                    SDL_SetTextureScaleMode(texture_, SDL_SCALEMODE_NEAREST);
                }
                w_ = fw;
                h_ = fh;
            }
            if (texture_) {
                SDL_UpdateTexture(texture_, nullptr, rgba, fw * 4);
            }
            stbi_image_free(rgba);
        }
        shown_ = index;
    }
    w = w_;
    h = h_;
    return texture_;
}

}  // namespace launcher::clips
