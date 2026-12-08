// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
#include "covers.h"

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>

#include "run_program.h"

namespace launcher {

std::filesystem::path covers_folder(const std::filesystem::path& player_folder) {
    return player_folder / "covers";
}

std::filesystem::path downloaded_cover(const std::filesystem::path& covers, const std::string& id, int choice) {
    return covers / "downloaded" / (choice > 0 ? id + "-" + std::to_string(choice + 1) + ".png" : id + ".png");
}

bool own_cover(const std::filesystem::path& covers, const std::string& id) {
    std::error_code error;
    return std::filesystem::is_regular_file(covers / (id + ".png"), error);
}

std::filesystem::path find_cover(const std::filesystem::path& covers, const std::string& id, int choice) {
    std::error_code error;
    for (const std::filesystem::path& one : {covers / (id + ".png"), downloaded_cover(covers, id, choice), downloaded_cover(covers, id)}) {
        if (std::filesystem::is_regular_file(one, error)) {
            return one;
        }
    }
    return {};
}

std::vector<std::string> cover_names(const std::string& list) {
    std::vector<std::string> names;
    for (size_t at = 0; at <= list.size();) {
        size_t end = list.find("||", at);
        if (end == std::string::npos) {
            end = list.size();
        }
        std::string one = list.substr(at, end - at);
        one.erase(0, one.find_first_not_of(" \t"));
        one.erase(one.find_last_not_of(" \t") + 1);
        if (!one.empty()) {
            names.push_back(one);
        }
        at = end + 2;
    }
    return names;
}

std::string url_encoded(const std::string& text) {
    static const char* const kHex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : text) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += kHex[c >> 4];
            out += kHex[c & 15];
        }
    }
    return out;
}

std::string cover_url(const std::string& place, const std::string& name) {
    // (a cover named by its whole address, another thumbnail repository's than the collection's: that address's folder
    // and its file's name, which is encoded as any other)
    for (const char* scheme : {"https://", "http://", "file://"}) {
        if (name.rfind(scheme, 0) == 0) {
            const size_t slash = name.find_last_of('/');
            std::string file = name.substr(slash + 1);
            if (file.size() > 4 && file.compare(file.size() - 4, 4, ".png") == 0) {
                file.resize(file.size() - 4);
            }
            return name.substr(0, slash + 1) + url_encoded(file) + ".png";
        }
    }
    return place + (place.empty() || place.back() == '/' ? "" : "/") + url_encoded(name) + ".png";
}

Downloaded download_cover(const std::string& url, const std::filesystem::path& to, std::string& error) {
    std::error_code fs_error;
    std::filesystem::create_directories(to.parent_path(), fs_error);
    std::filesystem::path part = to;
    part += ".part";
    std::string status;
    const int code = run_program(curl_program(), {"-sS", "-L", "--max-time", "60", "-o", part.u8string(), "-w", "%{http_code}", url}, &status);
    int http = std::atoi(status.c_str());
    if (code == 0 && http == 0 && url.rfind("file://", 0) == 0) {
        http = 200;  // (a file, as the tests give: no HTTP status)
    }
    // (a PNG, or nothing: what the tile loads must be one)
    char magic[8] = {};
    std::ifstream(part, std::ios::binary).read(magic, sizeof magic);
    const bool png = std::memcmp(magic, "\x89PNG\r\n\x1a\n", 8) == 0;
    if (code != 0 || http != 200 || !png) {
        std::filesystem::remove(part, fs_error);
        if (code == 0 && (http == 404 || (http == 200 && !png))) {
            error = http == 404 ? "not there" : "not a PNG";  // (one game's: the others are still downloaded)
            return Downloaded::NotFound;
        }
        error = code != 0 ? "no answer" : http != 200 ? "the answer was " + std::to_string(http) : "not a PNG";
        return Downloaded::Failed;
    }
    std::filesystem::rename(part, to, fs_error);
    if (fs_error) {
        error = "it could not be kept: " + fs_error.message();
        return Downloaded::Failed;
    }
    return Downloaded::Got;
}

}  // namespace launcher
