// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
//
// Big Picture: a collection's games full screen, for a TV or a cabinet, worked with a stick and buttons alone. One row
// of games; left and right choose a game, up and down (or the second button) its version, the first button, Start,
// Enter or a click plays it. Esc in a game started from here quits it back to here (RECOMP_ESC_QUITS: menu_sdl.h); Esc
// here goes to the launcher's pages. The mouse pointer is hidden.
//
// On a screen wider than tall: the game's picture at the right at its own shape, its title, name and versions at the
// left, the row along the bottom. Taller than wide (a cabinet's monitor on its side): the picture across the top, the
// rest under it.
//
// A game's picture: its last screen (picture.png, which the game leaves), else its newest screenshot, else its title.
// Its title: the title screen the game makes itself (Collection::title_picture).
//
// launcher.ini: [launcher] big_picture=1 opens the launcher in it; [big_picture] game=<id> is the game it was on; the
// version chosen is the Library's ([games] version.<id>).
#include "app.h"

#include <algorithm>
#include <cmath>

#include "i18n.h"
#include "ui.h"

using ui::Font;
using ui::px;
using recomp::Tr;

namespace {

constexpr Uint64 kRepeatFirst = 380;  // ms a direction is held before it repeats, then every kRepeatNext
constexpr Uint64 kRepeatNext = 110;

enum : unsigned { kLeft = 1, kRight = 2, kUp = 4, kDown = 8 };

ImTextureRef ref(SDL_Texture* texture) { return ImTextureRef(static_cast<ImTextureID>(reinterpret_cast<intptr_t>(texture))); }

// (a picture's size fitted into a box, its shape kept)
ImVec2 fit(float w, float h, ImVec2 box) {
    const float scale = std::min(box.x / std::max(1.0f, w), box.y / std::max(1.0f, h));
    return ImVec2(w * scale, h * scale);
}

// (a picture drawn to fill a box, its middle kept and its edges cut)
void fill(ImDrawList* list, SDL_Texture* texture, float w, float h, ImVec2 at, ImVec2 size, ImU32 tint, float rounding = 0) {
    const float box = size.x / size.y, own = w / std::max(1.0f, h);
    ImVec2 uv0(0, 0), uv1(1, 1);
    if (own > box) {
        const float keep = box / own;
        uv0.x = (1 - keep) / 2;
        uv1.x = 1 - uv0.x;
    } else {
        const float keep = own / box;
        uv0.y = (1 - keep) / 2;
        uv1.y = 1 - uv0.y;
    }
    list->AddImageRounded(ref(texture), at, at + size, uv0, uv1, tint, rounding);
}

// (points for a size in pixels: the fonts are drawn at points times ui::scale())
float pt(float pixels) { return pixels / std::max(0.25f, ui::scale()); }

void text_at(ImVec2 at, const std::string& value, Font font, float pixels, ImU32 color) {
    ImGui::SetCursorScreenPos(at);
    ui::push_font(font, pt(pixels));
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextUnformatted(value.c_str());
    ImGui::PopStyleColor();
    ui::pop_font();
}

ImVec2 text_extent(const std::string& value, Font font, float pixels, float wrap = 0) {
    ui::push_font(font, pt(pixels));
    const ImVec2 size = ImGui::CalcTextSize(value.c_str(), nullptr, false, wrap > 0 ? wrap : -1.0f);
    ui::pop_font();
    return size;
}

void wrapped_at(ImVec2 at, const std::string& value, Font font, float pixels, ImU32 color, float wrap) {
    ImGui::SetCursorScreenPos(at);
    ui::push_font(font, pt(pixels));
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
    ImGui::TextUnformatted(value.c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
    ui::pop_font();
}

}  // namespace

std::vector<App::BigPictureGame> App::big_picture_games() const {
    std::vector<BigPictureGame> games;
    for (size_t which : titled()) {
        const size_t base = mod_base(which) == std::string::npos ? which : mod_base(which);
        auto at = std::find_if(games.begin(), games.end(), [&](const BigPictureGame& one) { return one.base == base; });
        if (at == games.end()) {
            games.push_back({base, {}});
            at = games.end() - 1;
        }
        at->versions.push_back(which);
    }
    // (the game itself first among its versions, where it is there)
    for (BigPictureGame& one : games) {
        std::stable_partition(one.versions.begin(), one.versions.end(), [&](size_t which) { return which == one.base; });
    }
    return games;
}

// The game's own name among its versions': what it has past the words it shares with them ("Ver 1.5" of "... Ver 1.0"),
// else its name
std::string App::big_picture_base_label(const BigPictureGame& game) const {
    const std::string& own = slots_[game.base]->name;
    size_t cut = 0;
    for (size_t version : game.versions) {
        if (version == game.base) {
            continue;
        }
        const std::string& other = slots_[version]->name;
        for (size_t i = 0; i < own.size() && i < other.size() && own[i] == other[i]; i++) {
            if (own[i] == ' ') {
                cut = std::max(cut, i + 1);
            }
        }
    }
    return cut == 0 || cut >= own.size() ? own : own.substr(cut);
}

// The game's name over its versions: the words they all share ("Mushihimesama Futari" of "... Ver 1.5" and "... Ver
// 1.0", a last "Ver" left off), else its own
std::string App::big_picture_name(const BigPictureGame& game) const {
    const std::string& own = slots_[game.base]->name;
    if (game.versions.size() < 2) {
        return own;
    }
    size_t shared = own.size();
    for (size_t version : game.versions) {
        const std::string& other = slots_[version]->name;
        size_t cut = 0, i = 0;
        for (; i < own.size() && i < other.size() && own[i] == other[i]; i++) {
            if (own[i] == ' ') {
                cut = i;
            }
        }
        if (i == own.size() && (i == other.size() || other[i] == ' ')) {
            cut = i;  // (all of it, then more)
        }
        shared = std::min(shared, cut);
    }
    std::string name = own.substr(0, shared);
    for (const char* tail : {" Ver", " Version", " ver"}) {
        const std::string t = tail;
        if (name.size() > t.size() && name.compare(name.size() - t.size(), t.size(), t) == 0) {
            name.resize(name.size() - t.size());
        }
    }
    return name.empty() ? own : name;
}

void App::open_big_picture() {
    if (!collection_ || big_picture_.on) {
        return;
    }
    big_picture_.on = true;
    big_picture_.was_full_screen = !interactive_ || (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) != 0;
    if (interactive_ && !big_picture_.was_full_screen) {
        SDL_SetWindowFullscreen(window_, true);
    }
    big_picture_.held = 0;
    big_picture_.id = prefs_.get("big_picture", "game");
    ImGui::ClearActiveID();
}

void App::close_big_picture() {
    if (!big_picture_.on) {
        return;
    }
    big_picture_.on = false;
    stop_live_picture();
    big_picture_.clip.close();
    if (interactive_ && !big_picture_.was_full_screen) {
        SDL_SetWindowFullscreen(window_, false);
    }
    show_focus_ = interactive_ && SDL_HasGamepad();
    ImGui::SetMouseCursor(ImGuiMouseCursor_Arrow);
}

// (the game shown, by its place in `games`: the one last chosen, else the first)
size_t App::big_picture_place(const std::vector<BigPictureGame>& games) const {
    for (size_t i = 0; i < games.size(); i++) {
        if (slots_[games[i].base]->id == big_picture_.id) {
            return i;
        }
    }
    return 0;
}

// The version of a game that plays: the one chosen in the Library or here, else the first
size_t App::big_picture_version(const BigPictureGame& game) const {
    const std::string chosen = prefs_.get("games", "version." + slots_[game.base]->id);
    for (size_t which : game.versions) {
        if (slots_[which]->id == chosen) {
            return which;
        }
    }
    return game.versions.front();
}

void App::big_picture_move(int games_by, int versions_by) {
    big_picture_.chosen_at = SDL_GetTicks();
    const std::vector<BigPictureGame> games = big_picture_games();
    if (games.empty()) {
        return;
    }
    size_t at = big_picture_place(games);
    if (games_by != 0) {
        const long count = static_cast<long>(games.size());
        at = static_cast<size_t>(((static_cast<long>(at) + games_by) % count + count) % count);
        big_picture_.id = slots_[games[at].base]->id;
        prefs_.set("big_picture", "game", big_picture_.id);
        prefs_.save();
    }
    if (versions_by != 0 && games[at].versions.size() > 1) {
        const std::vector<size_t>& versions = games[at].versions;
        const size_t now = big_picture_version(games[at]);
        const long count = static_cast<long>(versions.size());
        const long place = static_cast<long>(std::find(versions.begin(), versions.end(), now) - versions.begin());
        const size_t next = versions[static_cast<size_t>(((place + versions_by) % count + count) % count)];
        prefs_.set("games", "version." + slots_[games[at].base]->id, slots_[next]->id);
        prefs_.save();
    }
}

void App::big_picture_play() {
    const std::vector<BigPictureGame> games = big_picture_games();
    if (games.empty()) {
        return;
    }
    const size_t which = big_picture_version(games[big_picture_place(games)]);
    if (can_play(which)) {
        stop_live_picture();  // (one copy of the game at a time: its settings and saves)
        play(which, {}, true);
    }
}

// The player's own keys and buttons for player 1's directions and first two buttons (the port's table names them up,
// down, left, right, b1, b2, start), besides the arrows, Enter and a gamepad's d-pad, A and B
int App::big_picture_action(SDL_Scancode key, int button) const {
    const recomp::BindTable& table = shared_table();
    for (int action = 0; action < table.count; action++) {
        const bool own = (key != SDL_SCANCODE_UNKNOWN && bindings_.key[0][action] == key) ||
                         (button >= 0 && bindings_.pad[0][action].button == button);
        if (!own) {
            continue;
        }
        const std::string name = table.actions[action].name;
        if (name == "left") return kBigLeft;
        if (name == "right") return kBigRight;
        if (name == "up") return kBigUp;
        if (name == "down") return kBigDown;
        if (name == "b1" || name == "start") return kBigPlay;
        if (name == "b2") return kBigVersion;
    }
    return -1;
}

bool App::big_picture_event(const SDL_Event& event) {
    if (!big_picture_.on) {
        return false;
    }
    int action = -1;
    if (event.type == SDL_EVENT_KEY_DOWN) {
        const SDL_Scancode key = event.key.scancode;
        if (key == SDL_SCANCODE_ESCAPE || key == SDL_SCANCODE_AC_BACK) {
            if (!event.key.repeat) {
                close_big_picture();
            }
            return true;
        }
        if ((key == SDL_SCANCODE_RETURN && (event.key.mod & SDL_KMOD_ALT)) || key == SDL_SCANCODE_F11) {
            return false;  // (full screen, as anywhere)
        }
        switch (key) {
            case SDL_SCANCODE_LEFT: action = kBigLeft; break;
            case SDL_SCANCODE_RIGHT: action = kBigRight; break;
            case SDL_SCANCODE_UP: action = kBigUp; break;
            case SDL_SCANCODE_DOWN: action = kBigDown; break;
            case SDL_SCANCODE_RETURN:
            case SDL_SCANCODE_KP_ENTER:
            case SDL_SCANCODE_SPACE: action = kBigPlay; break;
            default: action = big_picture_action(key, -1); break;
        }
        if (event.key.repeat && (action == kBigPlay || action == kBigVersion)) {
            return true;
        }
    } else if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        // (the directions are looked at as held, each frame: big_picture_frame)
        switch (event.gbutton.button) {
            case SDL_GAMEPAD_BUTTON_DPAD_LEFT:
            case SDL_GAMEPAD_BUTTON_DPAD_RIGHT:
            case SDL_GAMEPAD_BUTTON_DPAD_UP:
            case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return true;
            case SDL_GAMEPAD_BUTTON_BACK:
            case SDL_GAMEPAD_BUTTON_GUIDE: close_big_picture(); return true;
            case SDL_GAMEPAD_BUTTON_SOUTH:
            case SDL_GAMEPAD_BUTTON_START: action = kBigPlay; break;
            case SDL_GAMEPAD_BUTTON_EAST: action = kBigVersion; break;
            default: action = big_picture_action(SDL_SCANCODE_UNKNOWN, event.gbutton.button); break;
        }
        if (action == kBigLeft || action == kBigRight || action == kBigUp || action == kBigDown) {
            return true;  // (held: as the d-pad)
        }
    } else if (event.type == SDL_EVENT_MOUSE_WHEEL) {
        const float by = event.wheel.y != 0 ? -event.wheel.y : event.wheel.x;
        if (by != 0) {
            big_picture_move(by > 0 ? 1 : -1, 0);
        }
        return true;
    } else if (event.type == SDL_EVENT_KEY_UP || event.type == SDL_EVENT_TEXT_INPUT) {
        return true;
    } else {
        return false;
    }
    switch (action) {
        case kBigLeft: big_picture_move(-1, 0); break;
        case kBigRight: big_picture_move(1, 0); break;
        case kBigUp: big_picture_move(0, -1); break;
        case kBigDown: big_picture_move(0, 1); break;
        case kBigVersion: big_picture_move(0, 1); break;
        case kBigPlay: big_picture_play(); break;
        default: break;
    }
    return true;
}

// The gamepads' directions, held: one step, then more while held (the keyboard's come as its own repeats)
void App::big_picture_pads() {
    unsigned held = 0;
    const bool in_front = !interactive_ || (SDL_GetWindowFlags(window_) & SDL_WINDOW_INPUT_FOCUS);
    int count = 0;
    SDL_JoystickID* ids = in_front ? SDL_GetGamepads(&count) : nullptr;
    constexpr Sint16 kTilt = 16384;
    for (int i = 0; i < count; i++) {
        SDL_Gamepad* pad = SDL_GetGamepadFromID(ids[i]);
        if (!pad) {
            continue;
        }
        const Sint16 x = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX), y = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY);
        held |= SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_LEFT) || x < -kTilt ? kLeft : 0;
        held |= SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_RIGHT) || x > kTilt ? kRight : 0;
        held |= SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_UP) || y < -kTilt ? kUp : 0;
        held |= SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_DOWN) || y > kTilt ? kDown : 0;
        // (the player's own buttons for the directions, an arcade stick's that is a gamepad)
        const recomp::BindTable& table = shared_table();
        for (int action = 0; action < table.count; action++) {
            const int button = bindings_.pad[0][action].button;
            if (button < 0 || !SDL_GetGamepadButton(pad, static_cast<SDL_GamepadButton>(button))) {
                continue;
            }
            const std::string name = table.actions[action].name;
            held |= name == "left" ? kLeft : name == "right" ? kRight : name == "up" ? kUp : name == "down" ? kDown : 0;
        }
    }
    SDL_free(ids);
    const Uint64 now = SDL_GetTicks();
    const unsigned fresh = held & ~big_picture_.held;
    unsigned step = fresh;
    if (held && !fresh && now >= big_picture_.repeat_at) {
        step = held;
        big_picture_.repeat_at = now + kRepeatNext;
    } else if (fresh) {
        big_picture_.repeat_at = now + kRepeatFirst;
    }
    big_picture_.held = held;
    if (step & kLeft) big_picture_move(-1, 0);
    if (step & kRight) big_picture_move(1, 0);
    if (step & kUp) big_picture_move(0, -1);
    if (step & kDown) big_picture_move(0, 1);
}

// A picture for Big Picture, loaded once and again when its file changes (looked at every few seconds); its blurred
// copy made with it where `blurred`
const App::BigPicturePicture* App::big_picture_picture(const std::filesystem::path& path, double aspect, bool blurred) {
    if (path.empty()) {
        return nullptr;
    }
    BigPicturePicture& picture = big_picture_.pictures[path];
    const Uint64 now = SDL_GetTicks();
    if (picture.looked != 0 && now - picture.looked < 3000 && (picture.blur || !blurred || !picture.texture)) {
        return picture.texture ? &picture : nullptr;
    }
    picture.looked = now ? now : 1;
    std::error_code error;
    const auto time = std::filesystem::last_write_time(path, error);
    if (error) {
        return nullptr;
    }
    if (picture.texture && time == picture.time && (picture.blur || !blurred)) {
        return &picture;
    }
    if (picture.texture) {
        SDL_DestroyTexture(picture.texture);
        picture.texture = nullptr;
    }
    if (picture.blur) {
        SDL_DestroyTexture(picture.blur);
        picture.blur = nullptr;
    }
    picture.time = time;
    const auto name = path.u8string();
    SDL_Surface* surface = SDL_LoadPNG(reinterpret_cast<const char*>(name.c_str()));
    if (!surface) {
        return nullptr;
    }
    SDL_Renderer* renderer = SDL_GetRenderer(window_);
    picture.texture = SDL_CreateTextureFromSurface(renderer, surface);
    picture.w = static_cast<float>(surface->w) * static_cast<float>(aspect);
    picture.h = static_cast<float>(surface->h);
    if (picture.texture) {
        SDL_SetTextureScaleMode(picture.texture, SDL_SCALEMODE_NEAREST);  // (the board's pixels, sharp)
    }
    if (blurred) {
        // (by halving it to a few pixels, then back up smoothly)
        SDL_Surface* small = SDL_ConvertSurface(surface, SDL_PIXELFORMAT_RGBA32);
        while (small && (small->w > 24 || small->h > 24)) {
            SDL_Surface* half = SDL_ScaleSurface(small, std::max(1, small->w / 2), std::max(1, small->h / 2), SDL_SCALEMODE_LINEAR);
            SDL_DestroySurface(small);
            small = half;
        }
        if (small) {
            if (SDL_Surface* smooth = SDL_ScaleSurface(small, 320, 320, SDL_SCALEMODE_LINEAR)) {
                SDL_DestroySurface(small);
                small = smooth;
            }
            picture.blur = SDL_CreateTextureFromSurface(renderer, small);
            SDL_DestroySurface(small);
            if (picture.blur) {
                SDL_SetTextureScaleMode(picture.blur, SDL_SCALEMODE_LINEAR);
            }
        }
    }
    SDL_DestroySurface(surface);
    return picture.texture ? &picture : nullptr;
}

// A game's title screen, as the game made it (Collection::title_picture), with its pixels' shape (side-art.txt)
const App::BigPicturePicture* App::big_picture_title(size_t which) {
    if (!collection_ || !collection_->title_picture) {
        return nullptr;
    }
    const Slot& one = *slots_[which];
    std::error_code error;
    for (const std::filesystem::path& in : {one.folder / "saves", one.folder}) {
        const std::filesystem::path path = in / collection_->title_picture;
        if (std::filesystem::is_regular_file(path, error)) {
            return big_picture_picture(path, title_aspect(path), false);
        }
    }
    const size_t base = mod_base(which);
    return base != std::string::npos ? big_picture_title(base) : nullptr;
}

// A game's picture: its last screen, else its newest screenshot, else its title (looked for every few seconds)
const App::BigPicturePicture* App::big_picture_screen(size_t which) {
    const Slot& one = *slots_[which];
    const Uint64 now = SDL_GetTicks();
    auto found = big_picture_.screens.find(which);
    if (found == big_picture_.screens.end() || now - found->second.second > 3000) {
        std::filesystem::path best;
        std::filesystem::file_time_type best_time{};
        std::error_code error;
        for (const std::filesystem::path& in : {one.folder / "saves", one.folder}) {
            if (std::filesystem::is_regular_file(in / "picture.png", error)) {
                best = in / "picture.png";
                break;
            }
        }
        if (best.empty()) {
            for (const std::filesystem::path& in : {one.folder / "saves" / "screenshots", one.folder / "screenshots"}) {
                for (std::filesystem::directory_iterator it(in, error), end; !error && it != end; it.increment(error)) {
                    const auto time = it->last_write_time(error);
                    if (!error && it->path().extension() == ".png" && (best.empty() || time > best_time)) {
                        best = it->path();
                        best_time = time;
                    }
                }
                error.clear();
            }
        }
        big_picture_.screens[which] = {best, now ? now : 1};
        found = big_picture_.screens.find(which);
    }
    if (const BigPicturePicture* picture = big_picture_picture(found->second.first, 1.0, true)) {
        return picture;
    }
    return big_picture_title(which);
}

// The game's video (Tools' Videos for Big Picture), opened when it is shown, its frame for now; nullptr: it has none
SDL_Texture* App::big_picture_clip(size_t which, int& w, int& h) {
    const Uint64 now = SDL_GetTicks();
    auto found = big_picture_.clip_files.find(which);
    if (found == big_picture_.clip_files.end() || now - found->second.second > 3000) {
        std::error_code error;
        const bool has = std::filesystem::is_regular_file(slots_[which]->folder / launcher::clips::kFile, error);
        big_picture_.clip_files[which] = {has, now ? now : 1};
        found = big_picture_.clip_files.find(which);
        if (!has && big_picture_.clip.path().parent_path() == slots_[which]->folder) {
            big_picture_.clip.close();  // (taken away)
        }
    }
    if (!found->second.first || clips_.running) {
        return nullptr;  // (none, or being made: the file may be the new one any moment)
    }
    const std::filesystem::path path = slots_[which]->folder / launcher::clips::kFile;
    if (big_picture_.clip.path() != path) {
        if (!big_picture_.clip.open(path)) {
            big_picture_.clip_files[which] = {false, now ? now : 1};
            return nullptr;
        }
        big_picture_.clip_started = now;
    }
    return big_picture_.clip.frame(SDL_GetRenderer(window_), now - big_picture_.clip_started, w, h);
}

void App::stop_live_picture() {
    big_picture_.preview.stop();
    big_picture_.preview_for = static_cast<size_t>(-1);
}

// The game's program started unseen for it once it has been shown half a second (not while the player moves through the
// row), and none while a game is being played or the launcher is not in front; its newest frame made the live texture
void App::big_picture_live(size_t which) {
    constexpr Uint64 kSettle = 500;
    const bool in_front = !interactive_ || (SDL_GetWindowFlags(window_) & SDL_WINDOW_INPUT_FOCUS);
    const bool wanted = collection_->preview_argument && in_front && !any_running() &&
                        prefs_.get("big_picture", "live") != "0" && !big_picture_.preview_failed.count(which) &&
                        slots_[which]->has_program();
    if (big_picture_.preview_for != which || !wanted) {
        if (big_picture_.preview_for != static_cast<size_t>(-1)) {
            stop_live_picture();
        }
        if (wanted && SDL_GetTicks() - big_picture_.chosen_at >= kSettle) {
            big_picture_.preview_for = which;
            big_picture_.live_serial = 0;
            // (a game never played has no folder yet, and a program can't be started in one that isn't there: the
            // launcher's own then, since a preview saves nothing)
            std::error_code error;
            const std::filesystem::path& own = slots_[which]->folder;
            const std::filesystem::path& start_in = std::filesystem::is_directory(own, error) ? own : folder_;
            if (!big_picture_.preview.start(slots_[which]->program(), preview_arguments(which), start_in)) {
                big_picture_.preview_failed.insert(which);
                big_picture_.preview_for = static_cast<size_t>(-1);
            }
        }
        return;
    }
    if (big_picture_.preview.ended()) {
        if (!big_picture_.preview.any()) {
            big_picture_.preview_failed.insert(which);  // (a program that has no live picture, or could not start one)
        }
        stop_live_picture();
        return;
    }
    int w = 0, h = 0;
    if (big_picture_.preview.frame(big_picture_.live_serial, big_picture_.live_pixels, w, h)) {
        if (!big_picture_.live || w != big_picture_.live_w || h != big_picture_.live_h) {
            if (big_picture_.live) {
                SDL_DestroyTexture(big_picture_.live);
            }
            big_picture_.live = SDL_CreateTexture(SDL_GetRenderer(window_), SDL_PIXELFORMAT_XBGR8888, SDL_TEXTUREACCESS_STREAMING, w, h);
            if (big_picture_.live) {
                SDL_SetTextureScaleMode(big_picture_.live, SDL_SCALEMODE_NEAREST);
            }
            big_picture_.live_w = w;
            big_picture_.live_h = h;
        }
        if (big_picture_.live) {
            SDL_UpdateTexture(big_picture_.live, nullptr, big_picture_.live_pixels.data(), w * 4);
        }
    }
}

void App::big_picture_frame() {
    big_picture_pads();
    const ui::Palette& p = ui::palette();
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->Pos);
    ImGui::SetNextWindowSize(viewport->Size);
    ImGui::Begin("##big-picture", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoNav);
    ImGui::SetMouseCursor(ImGuiMouseCursor_None);  // (the pointer hidden: the backend hides it)
    ImDrawList* list = ImGui::GetWindowDrawList();
    const ImVec2 origin = viewport->Pos;
    const float W = viewport->Size.x, H = viewport->Size.y;
    const bool tall = H > W;
    const float unit = tall ? W : H;  // (sizes go by the screen's short side)
    constexpr ImU32 kGround = IM_COL32(7, 9, 18, 255);
    constexpr ImU32 kInk = IM_COL32(238, 241, 251, 255);
    constexpr ImU32 kSoft = IM_COL32(185, 192, 220, 255);
    const ImU32 accent = p.accent;
    list->AddRectFilled(origin, origin + viewport->Size, kGround);

    const std::vector<BigPictureGame> games = big_picture_games();
    if (games.empty()) {
        const std::string none = Tr("No games are set up yet. Press Esc to choose their files in the launcher.");
        const ImVec2 size = text_extent(none, Font::Semibold, unit * 0.03f, W * 0.8f);
        wrapped_at(origin + ImVec2((W - size.x) / 2, (H - size.y) / 2), none, Font::Semibold, unit * 0.03f, kInk, W * 0.8f);
        ImGui::End();
        return;
    }
    const size_t place = big_picture_place(games);
    const BigPictureGame& game = games[place];
    const size_t which = big_picture_version(game);
    const Slot& one = *slots_[which];
    const BigPicturePicture* still = big_picture_screen(which);
    const BigPicturePicture* title = big_picture_title(which);
    // (the game's video if it has one, else the live picture once the game's program has sent a frame: in place of the
    // still one)
    BigPicturePicture live;
    const BigPicturePicture* screen = still;
    int clip_w = 0, clip_h = 0;
    if (SDL_Texture* clip = big_picture_clip(which, clip_w, clip_h)) {
        stop_live_picture();
        live.texture = clip;
        live.blur = still ? still->blur : nullptr;
        live.w = static_cast<float>(clip_w);
        live.h = static_cast<float>(clip_h);
        screen = &live;
        ui::request_frames(2);
    } else if (big_picture_live(which); big_picture_.preview_for == which && big_picture_.preview.any() && big_picture_.live) {
        live.texture = big_picture_.live;
        live.blur = still ? still->blur : nullptr;
        live.w = static_cast<float>(big_picture_.live_w);
        live.h = static_cast<float>(big_picture_.live_h);
        screen = &live;
        ui::request_frames(2);  // (drawn as the frames come)
    }
    if (title == still && screen == still) {
        title = nullptr;  // (no picture of play yet: its title is the picture, and not shown twice)
    }
    const bool playing = one.game.running();

    // The picture: behind everything, blurred and dark; then itself at its own shape
    ImVec2 screen_at, screen_size;
    if (screen) {
        if (screen->blur) {
            fill(list, screen->blur, screen->w, screen->h, origin, viewport->Size, IM_COL32(110, 110, 120, 255));
        }
        if (tall) {
            screen_size = fit(screen->w, screen->h, ImVec2(W, H * 0.72f));
            screen_at = origin + ImVec2((W - screen_size.x) / 2, 0);
        } else {
            screen_size = fit(screen->w, screen->h, ImVec2(W * 0.56f, H));
            screen_at = origin + ImVec2(W - screen_size.x - W * 0.03f, (H - screen_size.y) / 2);
        }
    }
    if (!tall) {
        // (the left darker, where the words are)
        list->AddRectFilledMultiColor(origin, origin + ImVec2(W * 0.6f, H), IM_COL32(7, 9, 18, 245), IM_COL32(7, 9, 18, 120),
                                      IM_COL32(7, 9, 18, 120), IM_COL32(7, 9, 18, 245));
    }
    if (screen) {
        list->AddRectFilled(screen_at - ImVec2(0, 0), screen_at + screen_size, IM_COL32(0, 0, 0, 255));
        list->AddImage(ref(screen->texture), screen_at, screen_at + screen_size);
        ImGui::SetCursorScreenPos(screen_at);
        if (ImGui::InvisibleButton("##bp-screen", screen_size)) {
            big_picture_play();
        }
    }
    // (the bottom darker, under the row)
    const float shade = tall ? H * 0.36f : H * 0.3f;
    list->AddRectFilledMultiColor(origin + ImVec2(0, H - shade), origin + ImVec2(W, H), IM_COL32(7, 9, 18, 0), IM_COL32(7, 9, 18, 0),
                                  IM_COL32(7, 9, 18, 250), IM_COL32(7, 9, 18, 250));
    if (tall && screen) {
        list->AddRectFilledMultiColor(origin + ImVec2(0, screen_at.y - origin.y + screen_size.y - H * 0.18f),
                                      origin + ImVec2(W, screen_at.y - origin.y + screen_size.y), IM_COL32(7, 9, 18, 0),
                                      IM_COL32(7, 9, 18, 0), kGround, kGround);
    }

    // The words: the collection's name, the title, the game's name, what it is, its versions
    const float margin = unit * (tall ? 0.06f : 0.09f);
    const std::string about = [&] {
        std::string line;
        const auto add = [&](const std::string& part) {
            if (!part.empty()) {
                line += (line.empty() ? "" : "  ·  ") + part;
            }
        };
        add(one.released.substr(0, 4));
        add(one.hardware);
        add(one.orientation.empty() ? std::string() : std::string(Tr(one.orientation.c_str())));
        return line;
    }();
    const std::string name = big_picture_name(game);
    std::vector<std::string> versions;
    for (size_t version : game.versions) {
        versions.push_back(version == game.base ? big_picture_base_label(game) : short_name(version));
    }
    const size_t chosen = static_cast<size_t>(std::find(game.versions.begin(), game.versions.end(), which) - game.versions.begin());
    if (!tall) {
        const float column = W * 0.4f - margin;
        float y = origin.y + H * 0.07f;
        text_at(ImVec2(origin.x + margin, y), LAUNCHER_GAME_NAME, Font::Semibold, unit * 0.02f, accent);
        y += unit * 0.045f;
        if (title) {
            const ImVec2 size = fit(title->w, title->h, ImVec2(column * 0.6f, H * 0.3f));
            const ImVec2 at(origin.x + margin, y);
            list->AddImageRounded(ref(title->texture), at, at + size, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, unit * 0.008f);
            y += size.y + unit * 0.03f;
        }
        const float name_px = unit * 0.055f;
        wrapped_at(ImVec2(origin.x + margin, y), name, Font::Semibold, name_px, kInk, column);
        y += text_extent(name, Font::Semibold, name_px, column).y + unit * 0.008f;
        if (!about.empty()) {
            text_at(ImVec2(origin.x + margin, y), about, Font::Regular, unit * 0.022f, kSoft);
            y += unit * 0.045f;
        }
        if (versions.size() > 1) {
            y += unit * 0.01f;
            text_at(ImVec2(origin.x + margin, y), Tr("VERSION"), Font::Semibold, unit * 0.017f, kSoft);
            y += unit * 0.032f;
            const float row_h = unit * 0.052f, row_w = std::min(column, unit * 0.55f);
            const float limit = origin.y + H - shade * 0.95f;  // (above the row of games)
            // (as many rows as there is room for, the chosen one among them)
            const size_t room = std::max<size_t>(1, static_cast<size_t>((limit - y) / (row_h + unit * 0.008f)));
            const size_t first = chosen >= room ? chosen - room + 1 : 0;
            for (size_t i = first; i < versions.size() && i < first + room; i++) {
                const ImVec2 at(origin.x + margin, y);
                const bool on = i == chosen;
                list->AddRectFilled(at, at + ImVec2(row_w, row_h), on ? accent : IM_COL32(255, 255, 255, 22), unit * 0.008f);
                const std::string label = ui::fit_end(versions[i], Font::Semibold, pt(unit * 0.024f), row_w - unit * 0.04f);
                text_at(at + ImVec2(unit * 0.02f, (row_h - unit * 0.03f) / 2), label, on ? Font::Semibold : Font::Regular, unit * 0.024f,
                        on ? p.primary_text : kInk);
                y += row_h + unit * 0.008f;
            }
        }
    } else {
        if (title) {
            const ImVec2 size = fit(title->w, title->h, ImVec2(W * 0.24f, H * 0.18f));
            const ImVec2 at = origin + ImVec2(margin * 0.75f, margin * 0.6f);
            list->AddImageRounded(ref(title->texture), at, at + size, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, unit * 0.01f);
        }
        float y = origin.y + H * 0.66f;
        const float name_px = unit * 0.07f;
        wrapped_at(ImVec2(origin.x + margin, y), name, Font::Semibold, name_px, kInk, W - 2 * margin);
        y += text_extent(name, Font::Semibold, name_px, W - 2 * margin).y + unit * 0.01f;
        if (!about.empty()) {
            text_at(ImVec2(origin.x + margin, y), about, Font::Regular, unit * 0.028f, kSoft);
            y += unit * 0.05f;
        }
        if (versions.size() > 1) {
            // (pills in a line, as many as fit, the chosen one among them)
            float x = origin.x + margin;
            const float pill_px = unit * 0.024f, pill_h = unit * 0.055f;
            size_t first = 0;
            for (;;) {
                float need = 0;
                for (size_t i = first; i <= chosen; i++) {
                    need += text_extent(versions[i], Font::Semibold, pill_px).x + unit * 0.05f;
                }
                if (need <= W - 2 * margin || first == chosen) {
                    break;
                }
                first++;
            }
            for (size_t i = first; i < versions.size(); i++) {
                const float w = text_extent(versions[i], Font::Semibold, pill_px).x + unit * 0.04f;
                if (x + w > origin.x + W - margin) {
                    break;
                }
                const bool on = i == chosen;
                list->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + pill_h), on ? accent : IM_COL32(255, 255, 255, 26), pill_h / 2);
                text_at(ImVec2(x + unit * 0.02f, y + (pill_h - text_extent("Ag", Font::Semibold, pill_px).y) / 2), versions[i], on ? Font::Semibold : Font::Regular, pill_px,
                        on ? p.primary_text : kInk);
                x += w + unit * 0.012f;
            }
        }
    }
    if (playing) {
        const std::string now = Tr("Playing");
        const float size = unit * 0.02f;
        const ImVec2 extent = text_extent(now, Font::Semibold, size) + ImVec2(unit * 0.03f, unit * 0.016f);
        const ImVec2 at = screen ? screen_at + ImVec2(unit * 0.025f, unit * 0.025f) : origin + ImVec2(W - margin - extent.x, margin);
        list->AddRectFilled(at, at + extent, IM_COL32(7, 9, 18, 200), unit * 0.008f);
        text_at(at + ImVec2(unit * 0.015f, unit * 0.008f), now, Font::Semibold, size, kInk);
    }

    // The row of games: each one's title (or its name), the one chosen larger and ringed; it scrolls to keep that one in view
    {
        const float hint_h = unit * 0.06f;
        const float small_h = tall ? H * 0.1f : H * 0.12f, big_h = small_h * 1.3f;
        const float small_w = small_h * 0.75f, big_w = big_h * 0.75f, gap = unit * 0.016f;
        const float bottom = origin.y + H - hint_h - unit * 0.035f;
        const float left = origin.x + margin;
        // (wide: the row stays left of the picture; tall: across the screen)
        const float right = !tall && screen ? screen_at.x - unit * 0.03f : origin.x + W - margin;
        const size_t before = std::min<size_t>(place, static_cast<size_t>(std::max(0.0f, ((right - left) * 0.35f) / (small_w + gap))));
        float x = left;
        for (size_t i = place - before; i < games.size() && x < right; i++) {
            const bool on = i == place;
            const float w = on ? big_w : small_w, h = on ? big_h : small_h;
            if (x + w > right) {
                break;
            }
            const ImVec2 at(x, bottom - h);
            const size_t shown = big_picture_version(games[i]);
            const BigPicturePicture* tile = big_picture_title(shown);
            const ImU32 tint = on ? IM_COL32_WHITE : IM_COL32(255, 255, 255, 140);
            if (tile && tile->w > tile->h) {
                // (a title wider than the tile, a Yoko game's: whole, on black)
                list->AddRectFilled(at, at + ImVec2(w, h), IM_COL32(0, 0, 0, on ? 255 : 170), unit * 0.006f);
                const ImVec2 size = fit(tile->w, tile->h, ImVec2(w, h));
                const ImVec2 in = at + ImVec2(0, (h - size.y) / 2);
                list->AddImage(ref(tile->texture), in, in + size, ImVec2(0, 0), ImVec2(1, 1), tint);
            } else if (tile) {
                fill(list, tile->texture, tile->w, tile->h, at, ImVec2(w, h), tint, unit * 0.006f);
            } else {
                list->AddRectFilled(at, at + ImVec2(w, h), IM_COL32(40, 46, 70, on ? 255 : 170), unit * 0.006f);
                wrapped_at(at + ImVec2(unit * 0.01f, unit * 0.01f), slots_[games[i].base]->name, Font::Semibold, unit * 0.016f,
                           on ? kInk : kSoft, w - unit * 0.02f);
            }
            if (on) {
                const float ring = unit * 0.005f;
                list->AddRect(at - ImVec2(ring * 1.6f, ring * 1.6f), at + ImVec2(w, h) + ImVec2(ring * 1.6f, ring * 1.6f), accent, unit * 0.01f, ring);
            }
            ImGui::SetCursorScreenPos(at);
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::InvisibleButton("##bp-game", ImVec2(w, h))) {
                if (on) {
                    big_picture_play();
                } else {
                    big_picture_move(static_cast<int>(i) - static_cast<int>(place), 0);
                }
            }
            ImGui::PopID();
            x += w + gap;
        }
        // The buttons: what each does, along the bottom
        const float size = unit * (tall ? 0.024f : 0.02f);
        float hx = left;
        const float hy = origin.y + H - hint_h + (hint_h - size * 1.3f) / 2 - unit * 0.012f;
        // (`arrows`: 1 left and right, 2 up and down, drawn; else `keys`' words)
        const auto hint = [&](const char* keys, const char* what, bool lit, int arrows = 0) {
            const std::string k = keys;
            const float line = text_extent("Ag", Font::Semibold, size).y;
            if (arrows) {
                const float s = line * 0.32f;
                const ImVec2 a(hx + s, hy + line / 2), b(hx + s * 3.6f, hy + line / 2);
                if (arrows == 1) {
                    list->AddTriangleFilled(a + ImVec2(-s, 0), a + ImVec2(s, -s), a + ImVec2(s, s), kInk);
                    list->AddTriangleFilled(b + ImVec2(s, 0), b + ImVec2(-s, -s), b + ImVec2(-s, s), kInk);
                } else {
                    list->AddTriangleFilled(a + ImVec2(0, -s), a + ImVec2(s, s), a + ImVec2(-s, s), kInk);
                    list->AddTriangleFilled(b + ImVec2(0, s), b + ImVec2(s, -s), b + ImVec2(-s, -s), kInk);
                }
                hx += s * 4.6f + unit * 0.014f;
            } else {
                const ImVec2 ks = text_extent(k, Font::Semibold, size);
                if (lit) {
                    list->AddRectFilled(ImVec2(hx - unit * 0.01f, hy - unit * 0.002f), ImVec2(hx + ks.x + unit * 0.01f, hy + ks.y + unit * 0.002f),
                                        accent, ks.y);
                }
                text_at(ImVec2(hx, hy), k, Font::Semibold, size, lit ? p.primary_text : kInk);
                hx += ks.x + unit * 0.014f;
            }
            const std::string w = Tr(what);
            text_at(ImVec2(hx, hy), w, Font::Regular, size, kSoft);
            hx += text_extent(w, Font::Regular, size).x + unit * 0.04f;
        };
        hint("", "Game", false, 1);
        if (versions.size() > 1) {
            hint("", "Version", false, 2);
        }
        hint("A", "Play", true);
        hint("Esc", "Launcher", false);
    }
    ImGui::End();
}
