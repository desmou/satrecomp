// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
//
// The scenes a game saved (a frame, a clip of some seconds, or a whole stage taken apart into its layers: a folder of
// pictures with a scene.json or a stage.json), listed, and one opened in the scene viewer, a page for the browser that
// the port ships (cps2recomp's tools/diorama). For the launcher's Tools tab and a game's own menu.
//
// A page opened from the disk may read no other file, so the viewer can't be pointed at a folder. WritePage makes a copy
// of it with the scene's files inside, which is then opened by itself (and is all a sandboxed browser is given): each
// file an element before </body>,
//   <script type="application/x-scene-file" data-path="FOLDER/objects.png">BASE64</script>
// which the viewer opens as it opens a folder the player picks.
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

namespace recomp {
namespace scenes {

struct Saved {
    enum Kind { Scene, Clip, Stage };
    std::filesystem::path folder;
    std::filesystem::path picture; // (one to show it by; "": none)
    Kind kind = Scene;
    std::string stage;             // (a whole stage's name, or "")
    double seconds = 0;            // (a clip's length)
    std::time_t when = 0;
};

// The page WritePage makes, in the exports folder: one, written over by the next scene opened
constexpr const char *kPageFile = "scene-viewer.html";

namespace detail {
    inline std::string Utf8(const std::filesystem::path &path) {
        const auto text = path.generic_u8string();
        return std::string(text.begin(), text.end());
    }
    // A value of the json's first lines ("" if it is not there): what a scene is, before its long lists
    inline std::string Value(const std::string &json, const std::string &key) {
        size_t at = json.find("\"" + key + "\":");
        if (at == std::string::npos) {
            return "";
        }
        at = json.find_first_not_of(" \t\r\n", at + key.size() + 3);
        if (at == std::string::npos) {
            return "";
        }
        if (json[at] != '"') {
            return json.substr(at, json.find_first_of(",}\r\n", at) - at);
        }
        std::string value;
        for (at++; at < json.size() && json[at] != '"'; at++) {
            if (json[at] == '\\' && at + 1 < json.size()) {
                at++;
            }
            value += json[at];
        }
        return value;
    }
    inline bool ReadFile(const std::filesystem::path &path, std::string &data) {
        std::ifstream in(path, std::ios::binary);
        if (!in) {
            return false;
        }
        data.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        return !in.bad();
    }
    inline std::string Base64(const std::string &data) {
        static const char kLetters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string out;
        out.reserve((data.size() + 2) / 3 * 4);
        for (size_t at = 0; at < data.size(); at += 3) {
            const size_t left = data.size() - at;
            const uint32_t bits = (static_cast<uint32_t>(static_cast<unsigned char>(data[at])) << 16) |
                                  (left > 1 ? static_cast<uint32_t>(static_cast<unsigned char>(data[at + 1])) << 8 : 0) |
                                  (left > 2 ? static_cast<uint32_t>(static_cast<unsigned char>(data[at + 2])) : 0);
            out += kLetters[bits >> 18];
            out += kLetters[(bits >> 12) & 63];
            out += left > 1 ? kLetters[(bits >> 6) & 63] : '=';
            out += left > 2 ? kLetters[bits & 63] : '=';
        }
        return out;
    }
    inline std::string Attribute(const std::string &text) {
        std::string out;
        for (const char c : text) {
            out += c == '&' ? "&amp;" : c == '"' ? "&quot;" : c == '<' ? "&lt;" : c == '>' ? "&gt;" : std::string(1, c);
        }
        return out;
    }
    // What the viewer has no use for: the picture put together, the pictures for drawing programs, a clip's objects
    inline bool LeftOut(const std::filesystem::path &file) {
        const std::string top = Utf8(*file.begin());
        return file.extension() == ".svg" || top == "picture" || top == "picture.png" || top == "entry-map" || top == "entries";
    }
} // namespace detail

// Those in a game's exports folder (its scenes/ and stages/), the newest first. A clip cut off before its scene.json was
// written, or with no frame, is none.
inline std::vector<Saved> List(const std::filesystem::path &exports) {
    namespace fs = std::filesystem;
    std::vector<Saved> list;
    for (const char *under : {"scenes", "stages"}) {
        std::error_code error;
        for (fs::directory_iterator it(exports / under, error), end; !error && it != end; it.increment(error)) {
            for (const char *name : {"scene.json", "stage.json"}) {
                std::ifstream in(it->path() / name, std::ios::binary);
                if (!in) {
                    continue;
                }
                std::string head(4096, '\0');
                in.read(&head[0], static_cast<std::streamsize>(head.size()));
                head.resize(static_cast<size_t>(in.gcount()));
                Saved one;
                one.folder = it->path();
                const std::string kind = detail::Value(head, "kind");
                one.kind = kind == "clip" ? Saved::Clip : kind == "stage" ? Saved::Stage : Saved::Scene;
                if (one.kind == Saved::Stage) {
                    one.stage = detail::Value(head, "stage");
                }
                if (one.kind == Saved::Clip) {
                    const double frames = std::atof(detail::Value(head, "frames").c_str());
                    const double rate = std::atof(detail::Value(head, "fps").c_str());
                    if (frames < 1) {
                        continue;
                    }
                    one.seconds = frames / (rate > 0 ? rate : 60);
                }
                std::error_code ignored;
                for (const char *picture : {"picture.png", "picture/0001.png", "stage.png"}) {
                    if (fs::is_regular_file(one.folder / picture, ignored)) {
                        one.picture = one.folder / picture;
                        break;
                    }
                }
                // (C++17 has no other way from the file system's clock to the calendar's)
                const auto written = fs::last_write_time(one.folder / name, ignored);
                if (!ignored) {
                    one.when = std::time(nullptr) -
                               static_cast<std::time_t>(
                                   std::chrono::duration_cast<std::chrono::seconds>(fs::file_time_type::clock::now() - written).count());
                }
                list.push_back(std::move(one));
                break;
            }
        }
    }
    std::stable_sort(list.begin(), list.end(), [](const Saved &a, const Saved &b) { return a.when > b.when; });
    return list;
}

// A file shipped beside the program, or in the app's Resources (macOS); "" if it is in neither
inline std::filesystem::path Shipped(const std::filesystem::path &program, const char *file) {
    std::error_code error;
    for (const std::filesystem::path &place : {program / file, program / ".." / "Resources" / file}) {
        if (std::filesystem::is_regular_file(place, error)) {
            return place;
        }
    }
    return {};
}

// The viewer with the scene in it, written to `page` whole or not at all; false, and why, if it could not be. A clip is
// a hundred megabytes: half a second or so, for a thread.
inline bool WritePage(const std::filesystem::path &viewer, const std::filesystem::path &scene, const std::filesystem::path &page,
                      std::string &why) {
    namespace fs = std::filesystem;
    std::string html;
    if (!detail::ReadFile(viewer, html)) {
        why = "The scene viewer isn't beside the game.";
        return false;
    }
    const size_t end = html.rfind("</body>");
    if (end == std::string::npos) {
        why = "The scene viewer's page is cut short.";
        return false;
    }
    std::error_code error;
    std::vector<fs::path> files;
    for (fs::recursive_directory_iterator it(scene, error), last; !error && it != last; it.increment(error)) {
        std::error_code ignored;
        const fs::path inside = it->path().lexically_relative(scene);
        if (it->is_regular_file(ignored) && !detail::LeftOut(inside)) {
            files.push_back(inside);
        }
    }
    if (error || files.empty()) {
        why = "The scene can't be read.";
        return false;
    }
    std::sort(files.begin(), files.end());
    const fs::path part = page.parent_path() / (detail::Utf8(page.filename()) + ".part");
    const std::string name = detail::Utf8(scene.filename());
    bool good = true;
    {
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        out.write(html.data(), static_cast<std::streamsize>(end));
        for (const fs::path &file : files) {
            std::string data;
            if (!detail::ReadFile(scene / file, data)) {
                why = "The scene can't be read.";
                good = false;
                break;
            }
            out << "<script type=\"application/x-scene-file\" data-path=\"" << detail::Attribute(name + "/" + detail::Utf8(file)) << "\">"
                << detail::Base64(data) << "</script>\n";
        }
        out.write(html.data() + end, static_cast<std::streamsize>(html.size() - end));
        out.close();
        if (good && !out) {
            why = "The scene's page can't be written (is the disk full?).";
            good = false;
        }
    }
    if (good) {
        fs::rename(part, page, error);
        if (error) {
            why = "The scene's page can't be written.";
            good = false;
        }
    }
    if (!good) {
        fs::remove(part, error);
    }
    return good;
}

} // namespace scenes
} // namespace recomp
