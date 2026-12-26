// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
//
// JSON, as much as the launcher reads of it: a release list (update.cpp) and the messages (messages.cpp)
#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace launcher {

struct Json {
    enum class Type { Null, Bool, Number, String, Array, Object } type = Type::Null;
    bool boolean = false;
    std::string text;  // a string's, or a number as written
    std::vector<Json> items;
    std::vector<std::pair<std::string, Json>> fields;

    const Json& operator[](const char* key) const {
        static const Json kNone;
        for (const auto& [name, value] : fields) {
            if (name == key) {
                return value;
            }
        }
        return kNone;
    }
};

class JsonReader {
public:
    explicit JsonReader(const std::string& text) : at_(text.data()), end_(text.data() + text.size()) {}
    bool read(Json& out) {
        out = value(0);
        space();
        return ok_ && at_ == end_;
    }

private:
    void space() {
        while (at_ < end_ && (*at_ == ' ' || *at_ == '\n' || *at_ == '\r' || *at_ == '\t')) {
            at_++;
        }
    }
    bool take(char c) {
        space();
        if (at_ < end_ && *at_ == c) {
            at_++;
            return true;
        }
        return false;
    }
    bool word(const char* w) {
        size_t n = std::strlen(w);
        if (static_cast<size_t>(end_ - at_) >= n && std::memcmp(at_, w, n) == 0) {
            at_ += n;
            return true;
        }
        return ok_ = false;
    }
    static void utf8(std::string& out, uint32_t c) {
        if (c < 0x80) {
            out += static_cast<char>(c);
        } else if (c < 0x800) {
            out += static_cast<char>(0xc0 | (c >> 6));
            out += static_cast<char>(0x80 | (c & 0x3f));
        } else if (c < 0x10000) {
            out += static_cast<char>(0xe0 | (c >> 12));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3f));
            out += static_cast<char>(0x80 | (c & 0x3f));
        } else {
            out += static_cast<char>(0xf0 | (c >> 18));
            out += static_cast<char>(0x80 | ((c >> 12) & 0x3f));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3f));
            out += static_cast<char>(0x80 | (c & 0x3f));
        }
    }
    uint32_t hex4() {
        if (end_ - at_ < 4) {
            ok_ = false;
            return 0;
        }
        uint32_t c = 0;
        for (int i = 0; i < 4; i++, at_++) {
            char h = *at_;
            c = c * 16 + (h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : h >= 'A' && h <= 'F' ? h - 'A' + 10 : (ok_ = false, 0));
        }
        return c;
    }
    std::string string() {
        std::string out;
        if (!take('"')) {
            ok_ = false;
            return out;
        }
        while (ok_ && at_ < end_ && *at_ != '"') {
            char c = *at_++;
            if (c != '\\') {
                out += c;
                continue;
            }
            if (at_ == end_) {
                break;
            }
            switch (char e = *at_++) {
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case 'u': {
                uint32_t code = hex4();
                if (code >= 0xd800 && code < 0xdc00 && end_ - at_ >= 2 && at_[0] == '\\' && at_[1] == 'u') {
                    at_ += 2;
                    code = 0x10000 + ((code - 0xd800) << 10) + (hex4() - 0xdc00);
                }
                utf8(out, code);
                break;
            }
            default: out += e; break;
            }
        }
        if (at_ == end_) {
            ok_ = false;
        } else {
            at_++;
        }
        return out;
    }
    Json value(int depth) {
        Json v;
        space();
        if (!ok_ || at_ == end_ || depth > 64) {
            ok_ = false;
            return v;
        }
        char c = *at_;
        if (c == '{') {
            at_++;
            v.type = Json::Type::Object;
            if (take('}')) {
                return v;
            }
            do {
                std::string name = string();
                if (!take(':')) {
                    ok_ = false;
                    return v;
                }
                v.fields.emplace_back(std::move(name), value(depth + 1));
            } while (ok_ && take(','));
            if (!take('}')) {
                ok_ = false;
            }
        } else if (c == '[') {
            at_++;
            v.type = Json::Type::Array;
            if (take(']')) {
                return v;
            }
            do {
                v.items.push_back(value(depth + 1));
            } while (ok_ && take(','));
            if (!take(']')) {
                ok_ = false;
            }
        } else if (c == '"') {
            v.type = Json::Type::String;
            v.text = string();
        } else if (c == 't' || c == 'f') {
            v.type = Json::Type::Bool;
            v.boolean = c == 't';
            word(v.boolean ? "true" : "false");
        } else if (c == 'n') {
            word("null");
        } else if (c == '-' || (c >= '0' && c <= '9')) {
            v.type = Json::Type::Number;
            while (at_ < end_ && std::strchr("+-0123456789.eE", *at_)) {
                v.text += *at_++;
            }
        } else {
            ok_ = false;
        }
        return v;
    }

    const char* at_;
    const char* end_;
    bool ok_ = true;
};

}  // namespace launcher
