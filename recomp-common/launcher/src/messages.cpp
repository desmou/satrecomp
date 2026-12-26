// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
#include "messages.h"

#include "json.h"
#include "run_program.h"
#include "update.h"

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <set>

namespace launcher {
namespace {

// An id is a key in launcher.ini
bool good_id(const std::string& id) {
    return !id.empty() && id.size() <= 64 &&
           id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.") == std::string::npos;
}

// Whether a list names `one` (a list that isn't there names everything)
bool names(const Json& list, const std::string& one) {
    if (list.type == Json::Type::Null) {
        return true;
    }
    return std::any_of(list.items.begin(), list.items.end(), [&](const Json& item) { return item.text == one; });
}

Message::Words words_of(const Json& json) {
    return {json["title"].text, json["text"].text, json["button"].text};
}

// (the strip is over the page: a text that would cover it is a mistake in the file)
bool short_enough(const Message::Words& words) {
    return words.title.size() <= 200 && words.text.size() <= 1000 && words.button.size() <= 40;
}

std::string today_utc() {
    const std::time_t now = std::time(nullptr);
    std::tm day{};
#ifdef _WIN32
    gmtime_s(&day, &now);
#else
    gmtime_r(&now, &day);
#endif
    char text[16];
    return std::strftime(text, sizeof text, "%Y-%m-%d", &day) ? text : "";
}

}  // namespace

Message::Words Message::in(const std::string& language) const {
    Words out = words;
    if (auto found = translated.find(language); found != translated.end()) {
        const Words& theirs = found->second;
        out.title = theirs.title.empty() ? out.title : theirs.title;
        out.text = theirs.text.empty() ? out.text : theirs.text;
        out.button = theirs.button.empty() ? out.button : theirs.button;
    }
    return out;
}

Messages::Messages(std::string url, std::string project, std::string version, std::string platform, std::function<void()> wake)
    : url_(std::move(url)), project_(std::move(project)), version_(std::move(version)), platform_(std::move(platform)), wake_(std::move(wake)) {
    if (const char* other = std::getenv("RECOMP_MESSAGES")) {
        url_ = other;
    }
}

Messages::~Messages() {
    if (worker_.joinable()) {
        worker_.join();
    }
}

const std::vector<Message>& Messages::list() const {
    static const std::vector<Message> kNone;
    return state_ == 2 ? list_ : kNone;
}

void Messages::load() {
    int none = 0;
    if (!state_.compare_exchange_strong(none, 1)) {
        return;
    }
    worker_ = std::thread([this] {
        std::string text;
        // (short limits: the launcher closing waits for this)
        if (run_program(curl_program(), {"-fsSL", "--connect-timeout", "5", "--max-time", "10", "-A", "recomp-launcher", url_}, &text) == 0) {
            list_ = parse(text, project_, version_, platform_, today_utc());
        }
        state_ = 2;
        if (wake_) {
            wake_();
        }
    });
}

std::vector<Message> Messages::parse(const std::string& text, const std::string& project, const std::string& version, const std::string& platform,
                                     const std::string& today) {
    std::vector<Message> out;
    Json json;
    if (!JsonReader(text).read(json)) {
        return out;
    }
    std::set<std::string> seen;
    for (const Json& one : json["messages"].items) {
        Message message;
        message.id = one["id"].text;
        message.link = one["link"].text;
        message.words = words_of(one);
        if (!good_id(message.id) || message.words.title.empty() || !short_enough(message.words) || !seen.insert(message.id).second) {
            continue;
        }
        const std::string& below = one["below"].text;
        const std::string& until = one["until"].text;
        if (!names(one["for"], project) || !names(one["platforms"], platform) || (!below.empty() && Updater::compare_versions(version, below) >= 0) ||
            (!until.empty() && today > until)) {
            continue;
        }
        if (message.link.rfind("https://", 0) != 0) {
            message.link.clear();  // (a web page, and nothing else a link could open)
        }
        for (const auto& [key, value] : one.fields) {
            if (value.type == Json::Type::Object && short_enough(words_of(value))) {
                message.translated[key] = words_of(value);
            }
        }
        out.push_back(std::move(message));
    }
    return out;
}

}  // namespace launcher
