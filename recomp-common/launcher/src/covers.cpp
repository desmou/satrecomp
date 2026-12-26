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

std::vector<std::filesystem::path> game_covers(const std::filesystem::path& covers, const std::string& id, int choice, int count) {
    std::vector<std::filesystem::path> files;
    if (own_cover(covers, id)) {
        files.push_back(covers / (id + ".png"));
        return files;
    }
    std::error_code error;
    const int first = choice > 0 && choice < count ? choice : 0;
    for (int n = 0; n < count; n++) {
        const std::filesystem::path one = downloaded_cover(covers, id, (first + n) % count);
        if (std::filesystem::is_regular_file(one, error)) {
            files.push_back(one);
        }
    }
    return files;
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
            std::string ending = ".png";
            for (const char* one : {".png", ".jpg", ".jpeg"}) {
                const size_t length = std::strlen(one);
                if (file.size() > length && file.compare(file.size() - length, length, one) == 0) {
                    ending = one;
                    file.resize(file.size() - length);
                    break;
                }
            }
            return name.substr(0, slash + 1) + url_encoded(file) + ending;
        }
    }
    return place + (place.empty() || place.back() == '/' ? "" : "/") + url_encoded(name) + ".png";
}

Downloaded download_cover(const std::string& url, const std::filesystem::path& to, std::string& error, const JpegToPng& to_png) {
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
    // (a PNG, or a JPEG made one: what the tile and the games load must be a PNG)
    char magic[8] = {};
    std::ifstream(part, std::ios::binary).read(magic, sizeof magic);
    const bool png = std::memcmp(magic, "\x89PNG\r\n\x1a\n", 8) == 0;
    const bool jpeg = std::memcmp(magic, "\xFF\xD8\xFF", 3) == 0 && to_png;
    if (code != 0 || http != 200 || !(png || jpeg)) {
        std::filesystem::remove(part, fs_error);
        if (code == 0 && (http == 404 || http == 200)) {
            error = http == 404 ? "not there" : "not a PNG or JPEG";  // (one game's: the others are still downloaded)
            return Downloaded::NotFound;
        }
        error = code != 0 ? "no answer" : "the answer was " + std::to_string(http);
        return Downloaded::Failed;
    }
    if (jpeg) {
        std::filesystem::path made = to;
        made += ".made";
        const bool made_one = to_png(part, made, error);
        std::filesystem::remove(part, fs_error);
        if (!made_one) {
            std::filesystem::remove(made, fs_error);
            return Downloaded::NotFound;
        }
        part = made;
    }
    std::filesystem::rename(part, to, fs_error);
    if (fs_error) {
        error = "it could not be kept: " + fs_error.message();
        return Downloaded::Failed;
    }
    return Downloaded::Got;
}

}  // namespace launcher
