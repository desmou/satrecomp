// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
#include "preview.h"

#include <cstring>

#include "preview_frames.h"

namespace launcher {

namespace {

// (SDL's paths are UTF-8, on Windows too)
std::string utf8(const std::filesystem::path& path) {
    const auto text = path.u8string();
    return std::string(text.begin(), text.end());
}

}  // namespace

SDL_Process* start_with_output(const std::filesystem::path& program, const std::vector<std::string>& arguments,
                               const std::filesystem::path& folder) {
#ifdef __ANDROID__
    (void)program;
    (void)arguments;
    (void)folder;
    return nullptr;  // (a game there is an activity of its own, not a program with an output to read)
#else
    const std::string path = utf8(program);
    std::vector<std::string> all = {path};
    all.insert(all.end(), arguments.begin(), arguments.end());
    std::vector<const char*> list;
    for (const std::string& one : all) {
        list.push_back(one.c_str());
    }
    list.push_back(nullptr);
    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, list.data());
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDIN_NUMBER, SDL_PROCESS_STDIO_NULL);
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_APP);
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDERR_NUMBER, SDL_PROCESS_STDIO_NULL);
#ifdef _WIN32
    // (no console window: a game's program is a console one, and without this Windows opens a console for it that takes
    // the launcher's place in front. Big Picture then ends the live picture, comes back in front, starts it again, and
    // so on. On Windows alone: elsewhere SDL would make it a daemon, whose end is not waited for)
    SDL_SetBooleanProperty(props, SDL_PROP_PROCESS_CREATE_BACKGROUND_BOOLEAN, true);
#endif
#ifdef SDL_PROP_PROCESS_CREATE_WORKING_DIRECTORY_STRING
    const std::string where = utf8(folder);
    if (!where.empty()) {
        SDL_SetStringProperty(props, SDL_PROP_PROCESS_CREATE_WORKING_DIRECTORY_STRING, where.c_str());
    }
#else
    (void)folder;
#endif
    SDL_Process* process = SDL_CreateProcessWithProperties(props);
    SDL_DestroyProperties(props);
    return process;
#endif
}

bool read_frame(SDL_IOStream* output, std::vector<uint32_t>& pixels, uint32_t& width, uint32_t& height) {
    const auto whole = [&](void* into, size_t bytes) {
        uint8_t* at = static_cast<uint8_t*>(into);
        while (bytes > 0) {
            const size_t got = output ? SDL_ReadIO(output, at, bytes) : 0;
            if (got == 0) {
                if (output && SDL_GetIOStatus(output) == SDL_IO_STATUS_NOT_READY) {
                    SDL_Delay(1);
                    continue;
                }
                return false;
            }
            at += got;
            bytes -= got;
        }
        return true;
    };
    uint8_t head[12];
    if (!whole(head, sizeof head) || std::memcmp(head, recomp::preview::kMagic, 4) != 0) {
        return false;
    }
    width = height = 0;
    for (int i = 0; i < 4; i++) {
        width |= static_cast<uint32_t>(head[4 + i]) << (8 * i);
        height |= static_cast<uint32_t>(head[8 + i]) << (8 * i);
    }
    if (width == 0 || height == 0 || width > recomp::preview::kMaxSide || height > recomp::preview::kMaxSide) {
        return false;
    }
    pixels.resize(static_cast<size_t>(width) * height);
    return whole(pixels.data(), pixels.size() * sizeof(uint32_t));
}

bool Preview::start(const std::filesystem::path& program, const std::vector<std::string>& arguments, const std::filesystem::path& folder) {
    stop();
    process_ = start_with_output(program, arguments, folder);
    if (!process_) {
        return false;
    }
    output_ = SDL_GetProcessOutput(process_);
    serial_ = 0;
    ended_ = false;
    reader_ = std::thread([this] { read(); });
    return true;
}

void Preview::stop() {
    if (!process_) {
        return;
    }
    SDL_KillProcess(process_, true);  // (its output ends with it, and the thread's read with that)
    if (reader_.joinable()) {
        reader_.join();
    }
    int code = 0;
    SDL_WaitProcess(process_, true, &code);
    SDL_DestroyProcess(process_);
    process_ = nullptr;
    output_ = nullptr;
}

bool Preview::frame(uint64_t& serial, std::vector<uint32_t>& pixels, int& width, int& height) {
    if (serial_.load() == serial) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    pixels = pixels_;
    width = width_;
    height = height_;
    serial = serial_.load();
    return width > 0 && height > 0;
}

// (until the program's output ends: each frame read whole, then kept as the newest)
void Preview::read() {
    std::vector<uint32_t> buffer;
    uint32_t w = 0, h = 0;
    while (read_frame(output_, buffer, w, h)) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            pixels_.swap(buffer);
            width_ = static_cast<int>(w);
            height_ = static_cast<int>(h);
        }
        serial_++;
    }
    ended_ = true;
}

}  // namespace launcher
