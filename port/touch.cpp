// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of satrecomp: https://github.com/tmcleroy/satrecomp
//
// The controls on a touch screen (touch.h).
#include "touch.h"

#include "bindings.h"
#include "port.h"
#include "../recomp-common/menu.h"
#include "../recomp-common/text.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

#ifndef SATRECOMP_TOUCH
#define SATRECOMP_TOUCH ""
#endif

namespace port {

namespace {

constexpr int kLeast = 4; // the frames a press lasts at least (a quick tap's down and up can come in one frame)
constexpr uint64_t kIdleMs = 5000; // no finger for this long: not drawn
constexpr SDL_TouchID kMouseTouch = 0xFFFFFFF0u; // (the mouse as a finger, SATRECOMP_TOUCH_MOUSE)
constexpr float kLeastScale = 0.4f, kMostScale = 3.0f; // (the sizes a control can be given, times the default)
constexpr float kLeastOpacity = 0.2f;
enum { kDone = 1, kReset, kSmaller, kLarger, kFainter, kStronger };

// A colour, its alpha premultiplied, as the layer takes it (red in the low byte)
uint32_t Premultiplied(int r, int g, int b, float alpha) {
    const auto by = [alpha](int c) { return static_cast<uint32_t>(std::lround(c * alpha)); };
    return by(r) | by(g) << 8 | by(b) << 16 | static_cast<uint32_t>(std::lround(255 * alpha)) << 24;
}

// One colour over another, both premultiplied
uint32_t Over(uint32_t top, uint32_t under) {
    const uint32_t keep = 255 - (top >> 24);
    uint32_t out = 0;
    for (int shift = 0; shift < 32; shift += 8) {
        const uint32_t c = ((top >> shift) & 0xFF) + ((under >> shift) & 0xFF) * keep / 255;
        out |= std::min<uint32_t>(c, 255) << shift;
    }
    return out;
}

struct Picture {
    std::vector<uint32_t> &pixels;
    int width, height;

    // A disc, its edge smoothed; `ring`: only that much of it inside the edge (0: filled)
    void Disc(float cx, float cy, float radius, float ring, int r, int g, int b, float alpha) {
        const int x0 = std::max(0, static_cast<int>(cx - radius - 1)), x1 = std::min(width, static_cast<int>(cx + radius + 2));
        const int y0 = std::max(0, static_cast<int>(cy - radius - 1)), y1 = std::min(height, static_cast<int>(cy + radius + 2));
        for (int y = y0; y < y1; y++) {
            for (int x = x0; x < x1; x++) {
                const float d = std::hypot(x + 0.5f - cx, y + 0.5f - cy);
                float cover = std::clamp(radius - d + 0.5f, 0.0f, 1.0f);
                if (ring > 0) {
                    cover *= std::clamp(d - (radius - ring) + 0.5f, 0.0f, 1.0f);
                }
                if (cover > 0) {
                    uint32_t &at = pixels[static_cast<size_t>(y) * width + x];
                    at = Over(Premultiplied(r, g, b, alpha * cover), at);
                }
            }
        }
    }
    // A filled rectangle
    void Rect(float x0, float y0, float x1, float y1, int r, int g, int b, float alpha) {
        const uint32_t colour = Premultiplied(r, g, b, alpha);
        for (int y = std::max(0, static_cast<int>(y0)); y < std::min(height, static_cast<int>(y1)); y++) {
            for (int x = std::max(0, static_cast<int>(x0)); x < std::min(width, static_cast<int>(x1)); x++) {
                uint32_t &at = pixels[static_cast<size_t>(y) * width + x];
                at = Over(colour, at);
            }
        }
    }
    // Text in the toolkit's small font, its middle at (cx, cy)
    void Text(float cx, float cy, float dot, const std::string &text, float alpha) {
        using namespace recomp::text;
        const float w = TextWidth(text.c_str(), dot) - dot, h = 7 * dot;
        float x = cx - w / 2;
        const float y = cy - h / 2;
        const uint32_t colour = Premultiplied(255, 255, 255, alpha);
        for (unsigned char ch : text) {
            const uint8_t *glyph = kFont[(ch < 32 || ch > 126 ? '?' : ch) - 32];
            for (int col = 0; col < 5; col++) {
                for (int row = 0; row < 8; row++) {
                    if (glyph[col] & (1 << row)) {
                        for (int py = static_cast<int>(y + row * dot); py < static_cast<int>(y + (row + 1) * dot); py++) {
                            for (int px = static_cast<int>(x + col * dot); px < static_cast<int>(x + (col + 1) * dot); px++) {
                                if (px >= 0 && py >= 0 && px < width && py < height) {
                                    uint32_t &at = pixels[static_cast<size_t>(py) * width + px];
                                    at = Over(colour, at);
                                }
                            }
                        }
                    }
                }
            }
            x += kCharWidth * dot;
        }
    }
};

} // namespace

TouchControls::TouchControls() {
#ifdef __ANDROID__
    m_shown = !SDL_HasGamepad(); // (a phone's own controls, unless a gamepad is there from the start)
    m_touched = SDL_GetTicks();
#endif
    // The game's buttons, if it names them (game.cfg's touch_buttons), at most nine
    for (const ComboAction &button : ParseCombos(SATRECOMP_TOUCH)) {
        std::string label = button.title;
        std::transform(label.begin(), label.end(), label.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        if (m_buttons.size() < 9) {
            m_buttons.push_back({button.bits, label.substr(0, 6)});
        }
    }
}

void TouchControls::Layout(int width, int height, const SDL_FRect &picture) {
    if (width == m_width && height == m_height && picture.x == m_picture.x && picture.w == m_picture.w) {
        return;
    }
    m_width = width;
    m_height = height;
    m_picture = picture;
    const float w = static_cast<float>(width), h = static_cast<float>(height);
    // Each side: the room beside the picture, or a fifth of the window if there is less (then over the picture)
    const float side = std::max(picture.x, w * 0.2f);
    m_stickRadius = std::min(side * 0.4f, h * 0.2f);
    m_stickX = side * 0.5f;
    m_stickY = h * 0.66f;
    m_stickBase = m_stickRadius;
    m_controls.clear();
    const float button = std::min(side * 0.14f, h * 0.085f);
    const float across = w - side * 0.5f, gap = button * 2.35f;
    // (the Saturn's own: X Y Z over A B C, as on its pad)
    static const Button kSaturn[] = {{kPadX, "X"}, {kPadY, "Y"}, {kPadZ, "Z"}, {kPadA, "A"}, {kPadB, "B"}, {kPadC, "C"}};
    const std::vector<Button> buttons = m_buttons.empty() ? std::vector<Button>(std::begin(kSaturn), std::end(kSaturn)) : m_buttons;
    const int count = static_cast<int>(buttons.size());
    for (int i = 0; i < count; i++) {
        float x, y;
        int colour = i % 3;
        if (count > 3) {
            // (rows of three; the game's own: its first three below, the rest above them)
            const int row = m_buttons.empty() ? i / 3 : 1 - i / 3, column = i % 3;
            x = across + (column - 1) * gap;
            y = h * 0.56f + row * gap - (column == 0 ? button * 0.35f : column == 2 ? -button * 0.35f : 0);
            colour = m_buttons.empty() ? column : i < 3 ? column : -1;
        } else {
            x = across + (i - (count - 1) * 0.5f) * gap;
            y = h * 0.66f;
        }
        Control c{x, y, button, buttons[static_cast<size_t>(i)].bits, buttons[static_cast<size_t>(i)].label};
        c.colour = colour;
        c.big = true;
        c.id = "b" + std::to_string(i);
        m_controls.push_back(c);
    }
    const float small = std::min(side * 0.12f, h * 0.06f), top = small * 1.6f;
    Control menu{side * 0.25f, top, small, 0, "MENU"};
    menu.menu = true;
    menu.id = "menu";
    m_controls.push_back(menu);
    Control esc{side * 0.25f + small * 2.6f, top, small, 0, "ESC"};
    esc.esc = true;
    esc.id = "esc";
    m_controls.push_back(esc);
    if (m_buttons.empty()) {
        // (the shoulder buttons, at the top of their sides)
        Control l{side * 0.75f, top, small, kPadL, "L"}, r{w - side * 0.75f, top, small, kPadR, "R"};
        l.id = "l";
        r.id = "r";
        m_controls.push_back(l);
        m_controls.push_back(r);
    }
    Control start{w - side * 0.25f, top, small, kPadStart, "START"};
    start.id = "start";
    m_controls.push_back(start);
    for (Control &c : m_controls) {
        c.base = c.radius;
    }
    Apply();
    Changed();
}

// The saved layout (m_saved) over the one just laid out
void TouchControls::Apply() {
    const float w = static_cast<float>(m_width), h = static_cast<float>(m_height);
    const auto &saved = m_saved[Way()];
    m_stickCustom = false;
    if (auto it = saved.find("stick"); it != saved.end()) {
        m_stickX = it->second.x * w;
        m_stickY = it->second.y * h;
        m_stickRadius = m_stickBase * it->second.scale;
        m_stickCustom = true;
    }
    m_knobX = m_stickX;
    m_knobY = m_stickY;
    for (Control &c : m_controls) {
        if (auto it = saved.find(c.id); it != saved.end()) {
            c.x = it->second.x * w;
            c.y = it->second.y * h;
            c.radius = c.base * it->second.scale;
        }
    }
}

void TouchControls::Remember(int control) {
    const float w = static_cast<float>(m_width), h = static_cast<float>(m_height);
    if (control < 0) {
        m_saved[Way()]["stick"] = {m_stickX / w, m_stickY / h, m_stickRadius / m_stickBase};
        m_stickCustom = true;
    } else {
        const Control &c = m_controls[static_cast<size_t>(control)];
        m_saved[Way()][c.id] = {c.x / w, c.y / h, c.radius / c.base};
    }
}

void TouchControls::Resize(int control, float radius) {
    const float base = control < 0 ? m_stickBase : m_controls[static_cast<size_t>(control)].base;
    radius = std::clamp(radius, base * kLeastScale, base * kMostScale);
    const float w = static_cast<float>(m_width), h = static_cast<float>(m_height);
    float &x = control < 0 ? m_stickX : m_controls[static_cast<size_t>(control)].x;
    float &y = control < 0 ? m_stickY : m_controls[static_cast<size_t>(control)].y;
    (control < 0 ? m_stickRadius : m_controls[static_cast<size_t>(control)].radius) = radius;
    x = std::clamp(x, std::min(radius, w / 2), std::max(w - radius, w / 2));
    y = std::clamp(y, std::min(radius, h / 2), std::max(h - radius, h / 2));
    if (control < 0) {
        m_knobX = m_stickX;
        m_knobY = m_stickY;
    }
    Remember(control);
    Changed();
}

void TouchControls::SetFolder(const std::string &settingsPath) {
    m_mouseTouch = getenv("SATRECOMP_TOUCH_MOUSE") != nullptr;
    if (m_mouseTouch) {
        m_shown = true;
        m_touched = SDL_GetTicks();
    }
    if (settingsPath.empty()) {
        return;
    }
    m_path = (std::filesystem::path(settingsPath).parent_path() / "touch_layout.ini").string();
    // (a missing or bad file: the layout as laid out; a bad line is left out, the rest kept)
    std::ifstream in(m_path);
    std::string line;
    int way = 0;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') {
            continue;
        }
        if (line == "[landscape]" || line == "[portrait]") {
            way = line == "[portrait]" ? 1 : 0;
            continue;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        const std::string key = line.substr(0, eq);
        const char *value = line.c_str() + eq + 1;
        if (key == "opacity") {
            char *end = nullptr;
            const float v = strtof(value, &end);
            if (end != value && std::isfinite(v)) {
                m_opacity = std::clamp(v, kLeastOpacity, 1.0f);
            }
            continue;
        }
        float x = 0, y = 0, scale = 0;
        if (sscanf(value, "%f,%f,%f", &x, &y, &scale) == 3 && std::isfinite(x) && std::isfinite(y) && std::isfinite(scale) && x >= 0 && x <= 1 &&
            y >= 0 && y <= 1 && scale >= kLeastScale && scale <= kMostScale) {
            m_saved[way][key] = {x, y, scale};
        }
    }
}

void TouchControls::Save() const {
    if (m_path.empty()) {
        return;
    }
    std::error_code error;
    if (m_saved[0].empty() && m_saved[1].empty() && m_opacity >= 1.0f) {
        std::filesystem::remove(m_path, error); // (nothing changed from the default: no file)
        return;
    }
    std::ofstream out(m_path, std::ios::trunc);
    out << "# The touch controls' layout (Edit touch layout, on the Controls page of the menu). Each control: the middle as a\n"
           "# fraction of the window (x,y) and the size as a multiple of the default one. Delete the file for the default.\n";
    char text[96];
    snprintf(text, sizeof text, "opacity=%.2f\n", static_cast<double>(m_opacity));
    out << text;
    for (int way = 0; way < 2; way++) {
        if (m_saved[way].empty()) {
            continue;
        }
        out << (way ? "[portrait]\n" : "[landscape]\n");
        for (const auto &[id, at] : m_saved[way]) {
            snprintf(text, sizeof text, "%s=%.4f,%.4f,%.3f\n", id.c_str(), static_cast<double>(at.x), static_cast<double>(at.y), static_cast<double>(at.scale));
            out << text;
        }
    }
}

void TouchControls::EditStart() {
    m_editing = true;
    m_shown = true;
    m_idle = false;
    m_fingers.clear();
    m_lingering.clear();
    m_stick = 0;
    m_editFingers.clear();
    m_dragging = false;
    m_selected = -2;
    m_pinchFrom = 0;
    Changed();
}

void TouchControls::EditDone() {
    if (!m_editing) {
        return;
    }
    m_editing = false;
    m_touched = SDL_GetTicks();
    Save();
    Changed();
}

// The buttons of the editor, in the window's pixels, in the middle of the window
std::vector<TouchControls::PanelButton> TouchControls::Panel() const {
    const float h = static_cast<float>(m_height);
    const float dot = std::max(1.0f, std::round(h * 0.5f / 260.0f)) * 2; // (in window pixels: the half-size picture's dot, doubled)
    const float bw = 9 * recomp::text::kCharWidth * dot + 8 * dot, bh = 7 * dot + 10 * dot, gap = 3 * dot;
    const float left = m_width / 2.0f - (3 * bw + 2 * gap) / 2, top = m_height * 0.5f - gap / 2 - bh;
    static const std::pair<const char *, int> kButtons[6] = {{"SIZE -", kSmaller}, {"SIZE +", kLarger},     {"DONE", kDone},
                                                             {"OPACITY -", kFainter}, {"OPACITY +", kStronger}, {"RESET", kReset}};
    std::vector<PanelButton> out;
    for (int i = 0; i < 6; i++) {
        out.push_back({left + (i % 3) * (bw + gap), top + (i / 3) * (bh + gap), bw, bh, kButtons[i].first, kButtons[i].second});
    }
    return out;
}

void TouchControls::EditAct(int what) {
    const auto radius = [&]() { return m_selected < 0 ? m_stickRadius : m_controls[static_cast<size_t>(m_selected)].radius; };
    switch (what) {
    case kDone: EditDone(); break;
    case kReset:
        m_saved[0].clear();
        m_saved[1].clear();
        m_opacity = 1.0f;
        m_selected = -2;
        m_width = 0; // (laid out again, by the next Layout)
        break;
    case kSmaller:
    case kLarger:
        if (m_selected != -2) {
            Resize(m_selected, radius() * (what == kLarger ? 1.12f : 1 / 1.12f));
        }
        break;
    case kFainter:
    case kStronger: m_opacity = std::clamp(m_opacity + (what == kStronger ? 0.1f : -0.1f), kLeastOpacity, 1.0f); break;
    default: break;
    }
    Changed();
}

// The mouse as a finger
bool TouchControls::MouseEvent(const SDL_Event &event, SDL_Window *window) {
    if (!m_mouseTouch || !window) {
        return false;
    }
    SDL_Event finger{};
    float mx, my;
    if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN || event.type == SDL_EVENT_MOUSE_BUTTON_UP) {
        if (event.button.button != SDL_BUTTON_LEFT) {
            return false;
        }
        finger.type = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? SDL_EVENT_FINGER_DOWN : SDL_EVENT_FINGER_UP;
        mx = event.button.x;
        my = event.button.y;
    } else if (event.type == SDL_EVENT_MOUSE_MOTION && (event.motion.state & SDL_BUTTON_LMASK)) {
        finger.type = SDL_EVENT_FINGER_MOTION;
        mx = event.motion.x;
        my = event.motion.y;
    } else {
        return false;
    }
    int ww = 0, wh = 0;
    SDL_GetWindowSize(window, &ww, &wh);
    if (ww <= 0 || wh <= 0) {
        return false;
    }
    finger.tfinger.touchID = kMouseTouch;
    finger.tfinger.fingerID = 1;
    finger.tfinger.x = mx / static_cast<float>(ww);
    finger.tfinger.y = my / static_cast<float>(wh);
    return Event(finger);
}

int TouchControls::Hit(float x, float y) const {
    // (the nearest whose disc, a little larger than drawn, is under the finger)
    int found = -1;
    float best = 0;
    for (size_t i = 0; i < m_controls.size(); i++) {
        const Control &c = m_controls[i];
        const float d = std::hypot(x - c.x, y - c.y) / (c.radius * 1.3f);
        if (d < 1 && (found < 0 || d < best)) {
            found = static_cast<int>(i);
            best = d;
        }
    }
    return found;
}

void TouchControls::SetMode(int mode) {
    if (mode == m_mode) {
        return;
    }
    m_mode = mode;
    m_fingers.clear();
    m_lingering.clear();
    m_stick = 0;
    m_idle = false;
    m_touched = SDL_GetTicks();
    // (On: there at once; Off: gone; Automatic: as a phone has them, unless a gamepad is there)
    bool phone = false;
#ifdef __ANDROID__
    phone = !SDL_HasGamepad();
#endif
    m_shown = mode == 1 || (mode == 0 && phone);
    Changed();
}

bool TouchControls::Event(const SDL_Event &event) {
    if (m_mode == 2) {
        return false; // (off: a finger is the mouse's, as it is with no controls)
    }
    switch (event.type) {
    case SDL_EVENT_FINGER_DOWN:
    case SDL_EVENT_FINGER_MOTION:
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED:
        // (a screen's fingers; not a laptop's trackpad, whose touches are the mouse's)
        if (event.tfinger.touchID != kMouseTouch && SDL_GetTouchDeviceType(event.tfinger.touchID) != SDL_TOUCH_DEVICE_DIRECT) {
            return false;
        }
        if (m_editing) {
            return EditEvent(event);
        }
        break;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        // (a stick well away from its middle: a gamepad is being played with; a resting stick drifts a little)
        if (std::abs(event.gaxis.value) < 16000) {
            return false;
        }
        [[fallthrough]];
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_KEY_DOWN:
        // (a gamepad or the keys are being played with; not the system's Back, which a phone has too; On keeps them)
        if (m_mode == 0 && m_shown && !m_editing && !(event.type == SDL_EVENT_KEY_DOWN && event.key.scancode == SDL_SCANCODE_AC_BACK)) {
            m_shown = false;
            m_fingers.clear();
            m_lingering.clear();
            m_stick = 0;
            Changed();
        }
        return false;
    default: return false;
    }
    m_touched = SDL_GetTicks();
    if (!m_shown || m_idle) {
        m_shown = true;
        m_idle = false;
        Changed();
    }
    const float x = event.tfinger.x * m_width, y = event.tfinger.y * m_height;
    const SDL_FingerID finger = event.tfinger.fingerID;
    if (event.type == SDL_EVENT_FINGER_UP || event.type == SDL_EVENT_FINGER_CANCELED) {
        if (auto it = m_fingers.find(finger); it != m_fingers.end()) {
            if (it->second.control < 0) {
                if (it->second.reads < kLeast && m_stick) {
                    m_lingering.push_back({m_stick, kLeast - it->second.reads});
                }
                m_stick = 0;
                m_knobX = m_stickX;
                m_knobY = m_stickY;
            } else if (it->second.reads < kLeast) {
                m_lingering.push_back({m_controls[static_cast<size_t>(it->second.control)].bits, kLeast - it->second.reads});
            }
            m_fingers.erase(it);
            Changed();
        }
        return true;
    }
    auto it = m_fingers.find(finger);
    if (event.type == SDL_EVENT_FINGER_DOWN) {
        // The stick takes a finger anywhere in the left part away from the buttons at the top
        const int hit = Hit(x, y);
        const bool stick = hit < 0 && (m_stickCustom ? std::hypot(x - m_stickX, y - m_stickY) < m_stickRadius * 1.6f
                                                      : x < std::max(m_picture.x, m_width * 0.2f) * 1.15f);
        if (hit < 0 && !stick) {
            return true;
        }
        if (hit >= 0 && m_controls[static_cast<size_t>(hit)].menu) {
            m_menuPressed = true;
        }
        if (hit >= 0 && m_controls[static_cast<size_t>(hit)].esc) {
            m_escPressed = true;
        }
        it = m_fingers.emplace(finger, Finger{stick ? -1 : hit, 0}).first;
    } else if (it == m_fingers.end()) {
        return true;
    }
    if (it->second.control < 0) {
        // Eight ways: each a quarter of the way round from its neighbours, none within a fifth of the reach
        const float dx = x - m_stickX, dy = y - m_stickY, d = std::hypot(dx, dy);
        const float reach = std::min(d, m_stickRadius);
        m_knobX = d > 0 ? m_stickX + dx / d * reach : m_stickX;
        m_knobY = d > 0 ? m_stickY + dy / d * reach : m_stickY;
        uint16_t now = 0;
        if (d > m_stickRadius * 0.2f) {
            const float angle = std::atan2(-dy, dx) * 180.0f / 3.14159265f; // (0 right, 90 up)
            const int way = static_cast<int>(std::floor((angle + 360.0f + 22.5f) / 45.0f)) % 8;
            static const uint16_t kWays[8] = {kPadRight, kPadUp | kPadRight, kPadUp, kPadUp | kPadLeft,
                                              kPadLeft,  kPadDown | kPadLeft, kPadDown, kPadDown | kPadRight};
            now = kWays[way];
        }
        m_stick = now;
        Changed();
    } else if (event.type == SDL_EVENT_FINGER_MOTION) {
        // (a finger slid from one button onto another presses that one instead, as on a pad)
        const int hit = Hit(x, y);
        // (not onto or off the menu's: that is pressed once, where the finger goes down)
        const auto own = [&](int control) { return m_controls[static_cast<size_t>(control)].menu || m_controls[static_cast<size_t>(control)].esc; };
        if (hit >= 0 && hit != it->second.control && !own(hit) && !own(it->second.control)) {
            it->second = {hit, 0};
        }
    }
    Changed();
    return true;
}

// A finger while editing: on a button of the editor, that; on a control, drag it (two fingers on it: pinch it larger or smaller)
bool TouchControls::EditEvent(const SDL_Event &event) {
    const float x = event.tfinger.x * m_width, y = event.tfinger.y * m_height;
    const SDL_FingerID finger = event.tfinger.fingerID;
    Changed();
    if (event.type == SDL_EVENT_FINGER_UP || event.type == SDL_EVENT_FINGER_CANCELED) {
        m_editFingers.erase(finger);
        if (m_dragging && m_drag.finger == finger) {
            m_dragging = false;
            Remember(m_selected);
        }
        m_pinchFrom = 0;
        return true;
    }
    if (event.type == SDL_EVENT_FINGER_DOWN) {
        for (const PanelButton &b : Panel()) {
            if (x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h) {
                EditAct(b.what);
                return true;
            }
        }
        // (the stick and the controls: the nearest whose disc, a little larger than drawn, is under the finger)
        int found = -2;
        float best = 0;
        const float d = std::hypot(x - m_stickX, y - m_stickY) / (m_stickRadius * 1.1f);
        if (d < 1) {
            found = -1;
            best = d;
        }
        const int control = Hit(x, y);
        if (control >= 0) {
            const Control &c = m_controls[static_cast<size_t>(control)];
            if (found == -2 || std::hypot(x - c.x, y - c.y) / (c.radius * 1.3f) < best) {
                found = control;
            }
        }
        m_editFingers[finger] = {x, y};
        if (found != -2 && m_editFingers.size() == 2 && m_selected == found) {
            // (a second finger on the control being dragged: pinching it)
            m_dragging = false;
            const auto &first = m_editFingers.begin()->second, &second = std::next(m_editFingers.begin())->second;
            m_pinchFrom = std::max(1.0f, std::hypot(first.first - second.first, first.second - second.second));
            m_pinchRadius = found < 0 ? m_stickRadius : m_controls[static_cast<size_t>(found)].radius;
        } else if (found != -2) {
            m_selected = found;
            m_dragging = true;
            m_drag.finger = finger;
            m_drag.dx = x - (found < 0 ? m_stickX : m_controls[static_cast<size_t>(found)].x);
            m_drag.dy = y - (found < 0 ? m_stickY : m_controls[static_cast<size_t>(found)].y);
            m_pinchFrom = 0;
        }
        return true;
    }
    // Motion
    if (auto it = m_editFingers.find(finger); it != m_editFingers.end()) {
        it->second = {x, y};
    } else {
        return true;
    }
    if (m_pinchFrom > 0 && m_editFingers.size() >= 2 && m_selected != -2) {
        const auto &first = m_editFingers.begin()->second, &second = std::next(m_editFingers.begin())->second;
        Resize(m_selected, m_pinchRadius * std::hypot(first.first - second.first, first.second - second.second) / m_pinchFrom);
    } else if (m_dragging && m_drag.finger == finger) {
        const float r = m_selected < 0 ? m_stickRadius : m_controls[static_cast<size_t>(m_selected)].radius;
        const float w = static_cast<float>(m_width), h = static_cast<float>(m_height);
        const float nx = std::clamp(x - m_drag.dx, std::min(r, w / 2), std::max(w - r, w / 2));
        const float ny = std::clamp(y - m_drag.dy, std::min(r, h / 2), std::max(h - r, h / 2));
        if (m_selected < 0) {
            m_stickX = m_knobX = nx;
            m_stickY = m_knobY = ny;
        } else {
            m_controls[static_cast<size_t>(m_selected)].x = nx;
            m_controls[static_cast<size_t>(m_selected)].y = ny;
        }
        Remember(m_selected);
    }
    return true;
}

uint16_t TouchControls::Read(bool menuOpen) {
    if (m_editing) {
        m_read = 0;
        return 0; // (the game stands still; a finger here is the editor's)
    }
    m_stickHeld = m_stick && m_stick == m_stickBefore ? m_stickHeld + 1 : 0;
    m_stickBefore = m_stick;
    // (held past a moment in the menu, let go for a frame in every four: another press of it, on to the next row)
    uint16_t bits = menuOpen && m_stickHeld > 18 && m_stickHeld % 4 == 0 ? 0 : m_stick;
    for (auto &[finger, held] : m_fingers) {
        if (held.control >= 0) {
            bits |= m_controls[static_cast<size_t>(held.control)].bits;
        }
        held.reads++;
    }
    for (auto &[lingering, left] : m_lingering) {
        bits |= lingering;
        left--;
    }
    m_lingering.erase(std::remove_if(m_lingering.begin(), m_lingering.end(), [](const auto &l) { return l.second <= 0; }), m_lingering.end());
    m_read = m_shown ? bits : 0;
    return m_read;
}

unsigned TouchControls::Menu() const {
    // (the first button chooses, the second goes back: on the pad's own layout A and B)
    uint16_t choose = kPadA, back = kPadB;
    if (!m_buttons.empty()) {
        choose = m_buttons[0].bits;
        back = m_buttons.size() > 1 ? m_buttons[1].bits : 0;
    }
    unsigned menu = 0;
    menu |=(m_read & choose) == choose && choose ? recomp::kMenuConfirm : 0;
    menu |= back && (m_read & back) == back && (m_read & choose) != choose ? recomp::kMenuBack : 0;
    // (Esc, held: back a level; the frontend opens the menu with it when it is shut)
    for (const auto &[finger, held] : m_fingers) {
        if (held.control >= 0 && m_controls[static_cast<size_t>(held.control)].esc) {
            menu |= recomp::kMenuBack;
        }
    }
    return menu;
}

bool TouchControls::TakeEscPress() {
    const bool pressed = m_escPressed;
    m_escPressed = false;
    return pressed;
}

bool TouchControls::TakeMenuPress() {
    const bool pressed = m_menuPressed;
    m_menuPressed = false;
    return pressed;
}

bool TouchControls::TakePicture(std::vector<uint32_t> &pixels, int &width, int &height) {
    if (m_shown && !m_idle && !m_editing && m_fingers.empty() && SDL_GetTicks() - m_touched > kIdleMs) {
        m_idle = true;
        Changed();
    }
    if (!m_changed) {
        return false;
    }
    m_changed = false;
    if (!m_shown || m_idle || m_width <= 0 || m_height <= 0) {
        pixels.clear();
        return true;
    }
    Draw();
    pixels = m_pixels;
    width = m_pictureWidth;
    height = m_pictureHeight;
    return true;
}

void TouchControls::Draw() {
    // At half the window's size (stretched to it, smoothly)
    const float by = 0.5f;
    m_pictureWidth = std::max(1, m_width / 2);
    m_pictureHeight = std::max(1, m_height / 2);
    m_pixels.assign(static_cast<size_t>(m_pictureWidth) * m_pictureHeight, 0);
    Picture p{m_pixels, m_pictureWidth, m_pictureHeight};
    const float dot = std::max(1.0f, std::round(m_height * by / 260.0f));
    const float o = m_opacity; // (the whole pad's; 1 draws as it always did)
    // The stick: its reach, and the knob where the finger holds it
    p.Disc(m_stickX * by, m_stickY * by, m_stickRadius * by, 0, 255, 255, 255, 0.10f * o);
    p.Disc(m_stickX * by, m_stickY * by, m_stickRadius * by, 2 * dot, 255, 255, 255, 0.35f * o);
    p.Disc(m_knobX * by, m_knobY * by, m_stickRadius * 0.42f * by, 0, 255, 255, 255, (m_stick ? 0.55f : 0.35f) * o);
    std::vector<bool> down(m_controls.size(), false);
    for (const auto &[finger, held] : m_fingers) {
        if (held.control >= 0) {
            down[static_cast<size_t>(held.control)] = true;
        }
    }
    // The face buttons in three colours (as the Saturn's pad has them, a column each), the rest grey
    static const int kColours[3][3] = {{70, 140, 255}, {80, 200, 110}, {240, 70, 70}};
    // (every label in one size: the size the longest of the big buttons' fits in, and the small ones' theirs)
    const auto fits = [&](const Control &c, float radius) {
        return c.label.size() > 3 ? std::max(1.0f, std::floor(radius * by * 1.6f / (c.label.size() * recomp::text::kCharWidth))) : dot;
    };
    float bigSize = dot, smallSize = dot;
    for (const Control &c : m_controls) {
        float &size = c.big ? bigSize : smallSize;
        size = std::min(size, fits(c, c.base));
    }
    for (size_t i = 0; i < m_controls.size(); i++) {
        const Control &c = m_controls[i];
        const int *colour = c.colour >= 0 ? kColours[c.colour] : nullptr;
        const int r = colour ? colour[0] : 200, g = colour ? colour[1] : 200, b = colour ? colour[2] : 200;
        p.Disc(c.x * by, c.y * by, c.radius * by, 0, r, g, b, (down[i] ? 0.65f : 0.25f) * o);
        p.Disc(c.x * by, c.y * by, c.radius * by, 1.5f * dot, r, g, b, 0.7f * o);
        float size = c.big ? bigSize : smallSize;
        if (c.radius != c.base) {
            size = std::min(std::max(1.0f, std::round(size * c.radius / c.base)), fits(c, c.radius));
        }
        p.Text(c.x * by, c.y * by, size, c.label, 0.85f * o);
    }
    if (m_editing) {
        // The control being moved, ringed; the editor's buttons over a dim middle
        if (m_selected != -2) {
            const float x = m_selected < 0 ? m_stickX : m_controls[static_cast<size_t>(m_selected)].x;
            const float y = m_selected < 0 ? m_stickY : m_controls[static_cast<size_t>(m_selected)].y;
            const float r = m_selected < 0 ? m_stickRadius : m_controls[static_cast<size_t>(m_selected)].radius;
            p.Disc(x * by, y * by, (r + 6 * dot) * by, 2 * dot, 255, 220, 60, 0.95f);
        }
        const std::vector<PanelButton> panel = Panel();
        const float tdot = dot; // (a half-size picture's dot)
        p.Rect((panel[0].x - 10 * dot) * by, (panel[0].y - 26 * dot) * by, (panel[2].x + panel[2].w + 10 * dot) * by,
               (panel[5].y + panel[5].h + 24 * dot) * by, 0, 0, 0, 0.55f);
        p.Text((panel[0].x + (panel[2].x + panel[2].w - panel[0].x) / 2) * by, (panel[0].y - 14 * dot) * by, tdot,
               "DRAG: MOVE   PINCH: SIZE", 0.95f);
        for (const PanelButton &b : panel) {
            const bool done = b.what == kDone;
            p.Rect(b.x * by, b.y * by, (b.x + b.w) * by, (b.y + b.h) * by, done ? 40 : 60, done ? 150 : 60, done ? 60 : 70, 0.9f);
            p.Text((b.x + b.w / 2) * by, (b.y + b.h / 2) * by, tdot, b.label, 1.0f);
        }
        char percent[32];
        snprintf(percent, sizeof percent, "OPACITY %d%%", static_cast<int>(std::lround(m_opacity * 100)));
        p.Text((panel[0].x + (panel[2].x + panel[2].w - panel[0].x) / 2) * by, (panel[5].y + panel[5].h + 13 * dot) * by, tdot, percent, 0.95f);
    }
}

} // namespace port
