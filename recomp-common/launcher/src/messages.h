// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
//
// Messages: a word from the port's maintainer to the players, in a strip like a new version's (App::message_banner).
// One file says them for every port: messages.json, at LAUNCHER_MESSAGES_URL (launcher.cmake; tools/message.py writes
// it). It is read once each time the launcher opens, and nothing is said when it can't be.
//
//   {"messages": [{
//     "id": "2026-12-13-online",       its own name, never used again: what "Do not show again" is kept by
//     "title": "...", "text": "...",
//     "link": "https://...", "button": "Read more",      optional: a button that opens a page
//     "for": ["cps2recomp"],                             optional: the ports (their GitHub repository's name)
//     "platforms": ["windows-x64"],                      optional: Updater::platform()'s, and android
//     "below": "2.7.0",                                  optional: only versions older than this
//     "until": "2026-12-31",                             optional: the last day it is shown (UTC)
//     "es": {"title": "...", "text": "...", "button": "..."}, "pt-BR": {...}        optional: in the player's language
//   }]}
//
// A message that isn't well formed is left out, and a field that isn't known is passed over, so the file can grow.
// The variable RECOMP_MESSAGES names another file (a file:// URL, for tests).
#pragma once

#include <atomic>
#include <functional>
#include <map>
#include <string>
#include <thread>
#include <vector>

namespace launcher {

struct Message {
    struct Words {
        std::string title, text, button;
    };
    std::string id, link;
    Words words;
    std::map<std::string, Words> translated;  // (a language's code, i18n.h's; what it leaves empty is as in `words`)
    Words in(const std::string& language) const;
};

class Messages {
public:
    // `project`: the port's repository's name; `version`, `platform`: this launcher's. `wake` is called (from another
    // thread) when the file has been read.
    Messages(std::string url, std::string project, std::string version, std::string platform, std::function<void()> wake = {});
    ~Messages();
    void load();  // on a thread, once
    bool busy() const { return state_ == 1; }
    // The messages for this launcher, in the file's order (none until it is read)
    const std::vector<Message>& list() const;

    // (used inside, and by the tests) `today`: YYYY-MM-DD
    static std::vector<Message> parse(const std::string& text, const std::string& project, const std::string& version,
                                      const std::string& platform, const std::string& today);

private:
    std::string url_, project_, version_, platform_;
    std::function<void()> wake_;
    std::vector<Message> list_;   // (the thread's until state_ is 2)
    std::atomic<int> state_{0};   // 0 not asked for, 1 being read, 2 read (or it couldn't be)
    std::thread worker_;
};

}  // namespace launcher
