// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
#include "startup.h"

#include <cstdlib>
#include <fstream>
#include <sstream>
#include <system_error>
#include <vector>

#include "run_program.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

namespace launcher {

namespace {

#ifdef _WIN32
constexpr const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

std::wstring value_name() {
    return std::filesystem::u8path(LAUNCHER_GAME_NAME).wstring();
}

std::wstring this_program() {
    std::vector<wchar_t> buffer(32768);
    const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    return std::wstring(buffer.data(), length);
}

std::wstring entry() {
    return L"\"" + this_program() + L"\"";
}
#elif !defined(__ANDROID__)
std::filesystem::path this_program() {
#ifdef __APPLE__
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string buffer(size, '\0');
    if (_NSGetExecutablePath(buffer.data(), &size) != 0) {
        return {};
    }
    std::error_code error;
    std::filesystem::path path = std::filesystem::canonical(buffer.c_str(), error);
    return error ? std::filesystem::path(buffer.c_str()) : path;
#else
    // (an AppImage runs from a folder that is gone once it quits: the AppImage itself is what opens again)
    if (const char* image = std::getenv("APPIMAGE"); image && *image) {
        return image;
    }
    std::error_code error;
    return std::filesystem::read_symlink("/proc/self/exe", error);
#endif
}

std::filesystem::path home() {
    const char* home = std::getenv("HOME");
    return home ? home : "";
}

#ifdef __APPLE__
std::filesystem::path entry_path() {
    return home() / "Library" / "LaunchAgents" / (std::string(LAUNCHER_APP_ID) + ".launcher.plist");
}

// The .app the program is in (opened as an app, so that it comes to the front as one), or the program itself
std::vector<std::string> opener() {
    const std::filesystem::path program = this_program();
    const std::filesystem::path contents = program.parent_path().parent_path();
    if (program.parent_path().filename() == "MacOS" && contents.filename() == "Contents" && contents.parent_path().extension() == ".app") {
        return {"/usr/bin/open", "-a", contents.parent_path().u8string()};
    }
    return {program.u8string()};
}

std::string escaped(const std::string& text) {
    std::string out;
    for (char c : text) {
        out += c == '&' ? "&amp;" : c == '<' ? "&lt;" : c == '>' ? "&gt;" : std::string(1, c);
    }
    return out;
}

std::string entry_text() {
    std::string text =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        "<plist version=\"1.0\">\n<dict>\n"
        "    <key>Label</key>\n    <string>" LAUNCHER_APP_ID ".launcher</string>\n"
        "    <key>ProgramArguments</key>\n    <array>\n";
    for (const std::string& argument : opener()) {
        text += "        <string>" + escaped(argument) + "</string>\n";
    }
    text +=
        "    </array>\n"
        "    <key>RunAtLoad</key>\n    <true/>\n"
        "    <key>LimitLoadToSessionType</key>\n    <string>Aqua</string>\n"
        "</dict>\n</plist>\n";
    return text;
}
#else
std::filesystem::path entry_path() {
    const char* config = std::getenv("XDG_CONFIG_HOME");
    const std::filesystem::path folder = config && *config ? std::filesystem::path(config) : home() / ".config";
    return folder / "autostart" / (std::string(LAUNCHER_APP_ID) + "-launcher.desktop");
}

std::string entry_text() {
    std::string program = this_program().u8string();
    std::string quoted;
    for (char c : program) {
        quoted += (c == '"' || c == '\\' || c == '`' || c == '$') ? std::string("\\") + c : std::string(1, c);
    }
    return "[Desktop Entry]\nType=Application\nName=" LAUNCHER_GAME_NAME "\nExec=\"" + quoted +
           "\"\nTerminal=false\nX-GNOME-Autostart-enabled=true\n";
}
#endif

std::string read_all(const std::filesystem::path& path) {
    std::ifstream in(path);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}
#endif

}  // namespace

bool can_start_with_computer() {
#ifdef __ANDROID__
    return false;
#else
    return true;
#endif
}

bool starts_with_computer() {
#ifdef _WIN32
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
        return false;
    }
    const bool there = RegQueryValueExW(key, value_name().c_str(), nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
    RegCloseKey(key);
    return there;
#elif defined(__ANDROID__)
    return false;
#else
    std::error_code error;
    return std::filesystem::exists(entry_path(), error);
#endif
}

bool set_starts_with_computer(bool on, std::string& error) {
#ifdef _WIN32
    HKEY key;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
        error = "Windows would not open its list of what starts at sign-in.";
        return false;
    }
    LSTATUS status;
    if (on) {
        const std::wstring command = entry();
        status = RegSetValueExW(key, value_name().c_str(), 0, REG_SZ, reinterpret_cast<const BYTE*>(command.c_str()),
                                static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
    } else {
        status = RegDeleteValueW(key, value_name().c_str());
        status = status == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : status;
    }
    RegCloseKey(key);
    if (status != ERROR_SUCCESS) {
        error = "Windows would not change its list of what starts at sign-in.";
        return false;
    }
    return true;
#elif defined(__ANDROID__)
    (void)on;
    error = "Android starts apps itself.";
    return false;
#else
    std::error_code code;
    const std::filesystem::path path = entry_path();
    if (!on) {
        std::filesystem::remove(path, code);
        if (code) {
            error = "Could not remove " + path.u8string() + ".";
            return false;
        }
        return true;
    }
    std::filesystem::create_directories(path.parent_path(), code);
    std::ofstream out(path, std::ios::trunc);
    out << entry_text();
    if (!out.flush()) {
        error = "Could not write " + path.u8string() + ".";
        return false;
    }
    return true;
#endif
}

void refresh_starts_with_computer() {
    if (!starts_with_computer()) {
        return;
    }
#ifdef _WIN32
    std::string error;
    set_starts_with_computer(true, error);
#elif !defined(__ANDROID__)
    if (read_all(entry_path()) != entry_text()) {
        std::string error;
        set_starts_with_computer(true, error);
    }
#endif
}

std::filesystem::path power_request_file(const std::filesystem::path& folder) {
    return folder / "power-request.txt";
}

Power take_power_request(const std::filesystem::path& folder) {
    const std::filesystem::path path = power_request_file(folder);
    std::error_code error;
    if (!std::filesystem::exists(path, error)) {
        return Power::None;
    }
    std::string word;
    {
        std::ifstream in(path);
        in >> word;
    }
    std::filesystem::remove(path, error);
    return word == "restart" ? Power::Restart : word == "shutdown" ? Power::Shutdown : Power::None;
}

bool power(Power what, std::string& error) {
    if (what == Power::None) {
        return true;
    }
    const bool restart = what == Power::Restart;
    int code = -1;
#ifdef _WIN32
    wchar_t system[MAX_PATH];
    const UINT length = GetSystemDirectoryW(system, MAX_PATH);
    const std::filesystem::path shutdown = std::filesystem::path(std::wstring(system, length)) / L"shutdown.exe";
    code = run_program(shutdown, {restart ? "/r" : "/s", "/t", "0"}, nullptr);
#elif defined(__APPLE__)
    // (as the Apple menu's Restart and Shut Down do: the other apps are asked to quit, with no dialog first)
    code = run_program("/usr/bin/osascript",
                       {"-e", restart ? "tell application \"loginwindow\" to \xC2\xAB" "event aevtrrst\xC2\xBB"
                                      : "tell application \"loginwindow\" to \xC2\xAB" "event aevtrsdn\xC2\xBB"},
                       nullptr);
#elif defined(__ANDROID__)
    (void)restart;
#else
    std::error_code exists;
    const std::filesystem::path systemctl = std::filesystem::exists("/usr/bin/systemctl", exists) ? "/usr/bin/systemctl" : "/bin/systemctl";
    code = run_program(systemctl, {restart ? "reboot" : "poweroff"}, nullptr);
#endif
    if (code != 0) {
        error = restart ? "The computer would not restart." : "The computer would not shut down.";
        return false;
    }
    return true;
}

}  // namespace launcher
