// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
#pragma once

#include <filesystem>
#include <string>
#if !defined(SDL_MAJOR_VERSION) || SDL_MAJOR_VERSION != 2
#include <SDL3/SDL.h>
#endif
#if SDL_MAJOR_VERSION == 2
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif
#endif

namespace recomp {

// Only a bare game executable asks the adjacent launcher to play it. The launcher
// always passes arguments back, including the player's chosen file and settings.
// Never search PATH or the working directory for a launcher.
inline bool StartLauncher(int argc, const std::string &id, const std::string &collection = {}) {
#ifdef __ANDROID__
    (void)argc;
    (void)id;
    (void)collection;
    return false;
#else
    if (argc != 1 || id.empty() || id.find_first_of("/\\:") != std::string::npos) {
        return false;
    }
    auto base = SDL_GetBasePath();
    if (!base) {
        return false;
    }
    namespace fs = std::filesystem;
    fs::path folder = fs::u8path(base).lexically_normal();
#if SDL_MAJOR_VERSION == 2
    SDL_free(base);
#endif
#ifdef __APPLE__
    // SDL returns Contents/Resources in a bundle.
    if (folder.filename().empty()) {
        folder = folder.parent_path();
    }
    if (folder.filename() == "Resources" && folder.parent_path().filename() == "Contents") {
        folder = folder.parent_path() / "MacOS";
    }
#endif
#ifdef _WIN32
    constexpr auto suffix = ".exe";
#else
    constexpr auto suffix = "";
#endif
    std::error_code error;
    const bool shared = !collection.empty() && fs::is_regular_file(folder / (collection + suffix), error);
    const fs::path launcher = folder / ((shared ? collection : id + "-launcher") + suffix);
    if (!shared && !fs::is_regular_file(launcher, error)) {
        return false;
    }
#if SDL_MAJOR_VERSION == 2
    // Single-game SDL 2 hosts have no SDL_CreateProcess.
#ifdef _WIN32
    const auto quoted = L"\"" + launcher.wstring() + L"\"";
    return _wspawnl(_P_NOWAITO, launcher.c_str(), quoted.c_str(), L"--play-or-setup", nullptr) != -1;
#else
    execl(launcher.c_str(), launcher.c_str(), "--play-or-setup", (char *)nullptr);
    return false;
#endif
#else
    const auto path = launcher.u8string();
    const char *args[] = {reinterpret_cast<const char *>(path.c_str()), "--play-or-setup", shared ? id.c_str() : nullptr, nullptr};
    SDL_Process *process = SDL_CreateProcess(args, false);
    if (!process) {
        return false;
    }
    SDL_DestroyProcess(process);
    return true;
#endif
#endif
}

} // namespace recomp
