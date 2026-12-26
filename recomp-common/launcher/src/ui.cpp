// SPDX-License-Identifier: GPL-3.0-or-later
// From the launcher of wiiparty-recomp by arelkair (https://github.com/arelkair/wiiparty-recomp,
// launcher/src/ui.cpp), which is licensed GPL-3.0-or-later; as it was there but for the ring round what the
// arrow keys or a gamepad are on, and a few lines.
// Part of recomp-common (https://github.com/tmcleroy/recomp-common); see THIRD_PARTY_NOTICES.md.
#include "ui.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <unordered_map>

#include "embedded.h"
#include "i18n.h"

namespace ui {

namespace {

constexpr Palette kLight = {
    IM_COL32(255, 255, 255, 255), IM_COL32(245, 245, 247, 255), IM_COL32(245, 245, 247, 255), IM_COL32(29, 29, 31, 255),
    IM_COL32(110, 110, 115, 255), IM_COL32(174, 174, 178, 255), IM_COL32(229, 229, 234, 255), IM_COL32(237, 237, 240, 255),
    IM_COL32(227, 227, 232, 255), IM_COL32(214, 214, 220, 255), IM_COL32(29, 29, 31, 255),    IM_COL32(58, 58, 60, 255),
    IM_COL32(255, 255, 255, 255), IM_COL32(224, 40, 125, 255),  IM_COL32(224, 40, 125, 36),   IM_COL32(215, 0, 21, 255),
    IM_COL32(36, 138, 61, 255),   IM_COL32(0, 0, 0, 72),
};

constexpr Palette kDark = {
    IM_COL32(18, 18, 20, 255),    IM_COL32(26, 26, 29, 255),    IM_COL32(28, 28, 31, 255),    IM_COL32(245, 245, 247, 255),
    IM_COL32(161, 161, 166, 255), IM_COL32(99, 99, 102, 255),   IM_COL32(44, 44, 48, 255),    IM_COL32(38, 38, 42, 255),
    IM_COL32(48, 48, 53, 255),    IM_COL32(58, 58, 64, 255),    IM_COL32(245, 245, 247, 255), IM_COL32(255, 255, 255, 255),
    IM_COL32(18, 18, 20, 255),    IM_COL32(255, 79, 154, 255),  IM_COL32(255, 79, 154, 40),   IM_COL32(255, 69, 58, 255),
    IM_COL32(48, 209, 88, 255),   IM_COL32(0, 0, 0, 128),
};

// (the in-game menu's colours, recomp-common's menu.cpp window look: the Tabs layout)
constexpr Palette kMenu = {
    IM_COL32(11, 14, 19, 255),    IM_COL32(15, 19, 26, 255),    IM_COL32(20, 25, 34, 255),    IM_COL32(232, 236, 242, 255),
    IM_COL32(154, 165, 182, 255), IM_COL32(112, 122, 140, 255), IM_COL32(31, 37, 48, 255),    IM_COL32(26, 33, 48, 255),
    IM_COL32(34, 42, 58, 255),    IM_COL32(42, 52, 70, 255),    IM_COL32(124, 196, 255, 255), IM_COL32(159, 211, 255, 255),
    IM_COL32(8, 17, 28, 255),     IM_COL32(124, 196, 255, 255), IM_COL32(124, 196, 255, 40),  IM_COL32(240, 128, 116, 255),
    IM_COL32(126, 224, 168, 255), IM_COL32(0, 0, 0, 140),
};

bool g_dark = false;
bool g_menu = false;
float g_scale = 1.0f;
float g_delta = 0.0f;
bool g_animating = false;
bool g_focus_next = false;
int g_frames = 0;
ImFont* g_fonts[2] = {};
std::unordered_map<ImGuiID, float> g_values;

ImVec4 color(ImU32 value) {
    return ImGui::ColorConvertU32ToFloat4(value);
}

ImFont* font_for(Font font) {
    return g_fonts[font == Font::Semibold ? 1 : 0];
}

void add_font(int index, const char* name) {
    std::string_view data = blob(name);
    ImFontConfig config;
    config.FontDataOwnedByAtlas = false;
    config.OversampleH = 2;
    config.OversampleV = 2;
    ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    g_fonts[index] = atlas->AddFontFromMemoryTTF(const_cast<char*>(data.data()), static_cast<int>(data.size()), size::kBody, &config);
    data = blob("font_korean");
    if (!data.empty()) {
        config.MergeMode = true;
        atlas->AddFontFromMemoryTTF(const_cast<char*>(data.data()), static_cast<int>(data.size()), size::kBody, &config);
    }
}

// The ring round whatever the arrow keys or a gamepad are on (nothing while the mouse is in use); `rounding`
// is the shape's. Called straight after the widget's behavior() and its drawing.
void focus_ring(const ImRect& rect, ImGuiID id, float rounding, bool inside = false, ImU32 ink = 0) {
    ImGuiContext& g = *GImGui;
    if (g.NavId != id || !g.NavCursorVisible || (g.LastItemData.ItemFlags & ImGuiItemFlags_NoNav)) {
        return;
    }
    float thickness = std::max(2.0f, px(2.5f));
    float out = inside ? -thickness * 0.5f : px(3) + thickness * 0.5f;
    ImRect ring(rect.Min - ImVec2(out, out), rect.Max + ImVec2(out, out));
    ImDrawList* list = g.CurrentWindow->DrawList;
    ImVec2 edge(thickness, thickness);
    list->PushClipRect(ring.Min - edge, ring.Max + edge, true);
    list->AddRect(ring.Min, ring.Max, ink ? ink : palette().accent, std::max(0.0f, rounding + out), thickness);
    list->PopClipRect();
}

// `reachable`: false keeps the arrow keys and a gamepad off it. (A widget draws itself, then focus_ring.)
bool behavior(const ImRect& rect, ImGuiID id, bool enabled, bool& hovered, bool& held, bool reachable = true) {
    ImGui::ItemSize(rect);
    ImGui::PushItemFlag(ImGuiItemFlags_NoNav, !reachable);
    bool added = ImGui::ItemAdd(rect, id);
    ImGui::PopItemFlag();
    if (!added) {
        hovered = false;
        held = false;
        return false;
    }
    if (g_focus_next && reachable) {
        g_focus_next = false;
        focus_item();
    }
    bool pressed = ImGui::ButtonBehavior(rect, id, &hovered, &held, enabled ? 0 : ImGuiButtonFlags_None);
    if (!enabled) {
        hovered = false;
        held = false;
        pressed = false;
    }
    if (hovered && !ImGui::GetCurrentContext()->NavHighlightItemUnderNav) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    return pressed;
}

ImRect pressed_rect(const ImRect& rect, float press) {
    ImVec2 shrink((rect.Max.x - rect.Min.x) * 0.015f * press, (rect.Max.y - rect.Min.y) * 0.015f * press);
    return ImRect(rect.Min + shrink, rect.Max - shrink);
}

}

void set_dark(bool dark) {
    g_dark = dark;
}

bool dark() {
    return g_dark;
}

const Palette& palette() {
    return g_menu ? kMenu : g_dark ? kDark : kLight;
}

ImU32 notice_color() {
    return kDark.accent;
}

ImU32 notice_ink() {
    return kDark.background;
}

void set_menu_look(bool on) {
    g_menu = on;
}

float scale() {
    return g_scale;
}

float px(float value) {
    return std::round(value * g_scale);
}

void apply_style(float value) {
    g_scale = value;
    ImGuiStyle style;
    style.WindowPadding = ImVec2(0, 0);
    style.WindowBorderSize = 0.0f;
    style.ChildBorderSize = 0.0f;
    style.PopupBorderSize = 1.0f;
    style.PopupRounding = 12.0f;
    style.FramePadding = ImVec2(0, 0);
    style.ItemSpacing = ImVec2(0, 0);
    style.ItemInnerSpacing = ImVec2(0, 0);
    style.ScrollbarSize = 10.0f;
    style.ScrollbarRounding = 5.0f;
    style.ScrollbarPadding = 2.0f;
    style.GrabMinSize = 32.0f;
    style.WindowRounding = 0.0f;
    style.FrameRounding = 10.0f;
    style.ScaleAllSizes(value);
    style.FontScaleDpi = value;
    style.FontSizeBase = size::kBody;
    const Palette& p = palette();
    style.Colors[ImGuiCol_Text] = color(p.text);
    style.Colors[ImGuiCol_WindowBg] = color(p.background);
    style.Colors[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    style.Colors[ImGuiCol_PopupBg] = color(g_menu ? IM_COL32(22, 28, 38, 255) : g_dark ? IM_COL32(36, 36, 40, 255) : IM_COL32(255, 255, 255, 255));
    style.Colors[ImGuiCol_Border] = color(p.separator);
    style.Colors[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    style.Colors[ImGuiCol_ScrollbarGrab] = color(fade(p.tertiary, 0.55f));
    style.Colors[ImGuiCol_ScrollbarGrabHovered] = color(p.tertiary);
    style.Colors[ImGuiCol_ScrollbarGrabActive] = color(p.secondary);
    style.Colors[ImGuiCol_NavCursor] = color(p.accent);
    style.Colors[ImGuiCol_ModalWindowDimBg] = color(p.overlay);
    style.Colors[ImGuiCol_TextSelectedBg] = color(p.accent_soft);
    ImGui::GetStyle() = style;
}

void load_fonts() {
    ImGui::GetIO().Fonts->Clear();
    add_font(0, "font_regular");
    add_font(1, "font_semibold");
}

void begin_frame(float delta) {
    g_delta = std::min(delta, 0.1f);
    g_focus_next = false;
    g_animating = g_frames > 0;
    if (g_frames > 0) {
        g_frames--;
    }
}

bool animating() {
    return g_animating;
}

void request_frames(int count) {
    g_frames = std::max(g_frames, count);
}

float animate(ImGuiID id, float target, float rate) {
    auto [it, inserted] = g_values.try_emplace(id, target);
    if (inserted) {
        return target;
    }
    float& value = it->second;
    value += (target - value) * (1.0f - std::exp(-rate * g_delta));
    if (std::fabs(target - value) < 0.002f) {
        value = target;
    } else {
        g_animating = true;
    }
    return value;
}

void set_value(ImGuiID id, float value) {
    // (only a change is drawn: the update banner sets its hidden slide to 0 every frame, and drawing for that kept the
    // launcher at the screen's rate all the time, behind a game too)
    auto [it, inserted] = g_values.try_emplace(id, value);
    if (!inserted && it->second == value) {
        return;
    }
    it->second = value;
    g_animating = true;
}

float ease_out(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
}

ImU32 mix(ImU32 from, ImU32 to, float t) {
    ImVec4 a = color(from);
    ImVec4 b = color(to);
    return ImGui::ColorConvertFloat4ToU32(ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t));
}

ImU32 fade(ImU32 value, float alpha) {
    ImVec4 c = color(value);
    c.w *= alpha;
    return ImGui::ColorConvertFloat4ToU32(c);
}

void push_font(Font font, float value) {
    ImGui::PushFont(font_for(font), value);
}

void pop_font() {
    ImGui::PopFont();
}

// (every word drawn is looked up in the player's language: i18n.h)
using recomp::Tr;

void text(const char* value, Font font, float value_size, ImU32 text_color, float wrap) {
    value = Tr(value);
    push_font(font, value_size);
    ImGui::PushStyleColor(ImGuiCol_Text, text_color);
    if (wrap > 0.0f) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
        ImGui::TextUnformatted(value);
        ImGui::PopTextWrapPos();
    } else {
        ImGui::TextUnformatted(value);
    }
    ImGui::PopStyleColor();
    pop_font();
}

int pieces(const std::vector<Piece>& list, const char* between, float value_size, ImU32 color, ImU32 strong_color, float wrap) {
    const Palette& p = palette();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float line = std::round(value_size * scale() * 1.3f);
    float x = 0.0f, y = 0.0f, widest = 0.0f;
    int clicked = -1;
    ImGui::PushID("##pieces");
    for (size_t n = 0; n < list.size(); n++) {
        const Piece& piece = list[n];
        const bool has_sep = n + 1 < list.size() && between && *between;
        const Font font = piece.strong ? Font::Semibold : Font::Regular;
        push_font(font, value_size);
        const ImVec2 text_sz = ImGui::CalcTextSize(piece.text.c_str());
        const float sep_w = has_sep ? ImGui::CalcTextSize(between).x : 0.0f;
        const float width = text_sz.x + sep_w;
        if (x > 0.0f && wrap > 0.0f && x + width > wrap) {
            x = 0.0f;
            y += line;
        }
        const ImVec2 pos = origin + ImVec2(x, y);
        const ImU32 base_color = piece.strong ? strong_color : color;
        ImU32 draw_color = base_color;
        if (piece.clickable) {
            ImGui::SetCursorScreenPos(pos);
            ImGui::PushID(static_cast<int>(n));
            if (ImGui::InvisibleButton("##piece", ImVec2(std::max(1.0f, text_sz.x), line), ImGuiButtonFlags_EnableNav)) {
                clicked = static_cast<int>(n);
            }
            ImGui::PopID();
            const bool hovered = ImGui::IsItemHovered();
            const bool focused = ImGui::IsItemFocused() && focus_shown();
            if (focused) {
                draw->AddRect(pos - ImVec2(px(2), px(1)), pos + ImVec2(text_sz.x, line) + ImVec2(px(2), px(1)), p.accent, px(4), px(2));
            }
            if (hovered) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                draw_color = p.text;
            }
            if (hovered || focused) {
                const float uy = std::round(pos.y + text_sz.y - px(1));
                draw->AddLine(ImVec2(pos.x, uy), ImVec2(pos.x + text_sz.x, uy), draw_color, std::max(1.0f, px(1)));
            }
        }
        draw->AddText(pos, draw_color, piece.text.c_str());
        if (has_sep) {
            draw->AddText(pos + ImVec2(text_sz.x, 0.0f), base_color, between);
        }
        pop_font();
        x += width;
        widest = std::max(widest, x);
    }
    ImGui::PopID();
    ImGui::SetCursorScreenPos(origin);
    ImGui::Dummy(ImVec2(wrap > 0.0f ? std::min(widest, wrap) : widest, list.empty() ? 0.0f : y + line));
    return clicked;
}

namespace {
// (the words as they are: already looked up)
ImVec2 shown_size(const char* value, Font font, float value_size, float wrap = 0.0f) {
    push_font(font, value_size);
    ImVec2 result = ImGui::CalcTextSize(value, nullptr, false, wrap > 0.0f ? wrap : -1.0f);
    pop_font();
    return result;
}
}  // namespace

ImVec2 text_size(const char* value, Font font, float value_size, float wrap) {
    return shown_size(Tr(value), font, value_size, wrap);
}

void focus_item() {
    ImGuiContext& g = *GImGui;
    ImGui::SetFocusID(g.LastItemData.ID, g.CurrentWindow);
    g.NavCursorVisible = true;
}

void focus_next_item() {
    g_focus_next = true;
}

void show_focus() {
    ImGui::GetCurrentContext()->NavCursorVisible = true;
}

bool focus_shown() {
    return ImGui::GetCurrentContext()->NavCursorVisible;
}

bool gamepad_in_use() {
    ImGuiContext& g = *GImGui;
    return g.NavCursorVisible && g.NavInputSource == ImGuiInputSource_Gamepad;
}

void gap(float value) {
    ImGui::Dummy(ImVec2(0, px(value)));
}

bool link(const char* id, const char* label, float value_size) {
    const Palette& p = palette();
    const ImVec2 size = text_size(label, Font::Regular, value_size);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const ImVec2 box = size + ImVec2(px(4), px(6));
    ImGui::PushID(id);
    const bool pressed = ImGui::InvisibleButton("##link", box, ImGuiButtonFlags_EnableNav);
    ImGui::PopID();
    const bool hovered = ImGui::IsItemHovered();
    const bool focused = ImGui::IsItemFocused() && focus_shown();
    ImDrawList* list = ImGui::GetWindowDrawList();
    if (focused) {
        list->AddRect(at - ImVec2(px(2), px(1)), at + box + ImVec2(px(2), px(1)), p.accent, px(5), px(2));
    }
    if (hovered) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    const ImU32 color = hovered ? p.text : p.accent;
    ImGui::SetCursorScreenPos(at + ImVec2(px(2), px(3)));
    text(label, Font::Regular, value_size, color);
    const float y = std::round(at.y + px(3) + size.y - px(1));
    list->AddLine(ImVec2(at.x + px(2), y), ImVec2(at.x + px(2) + size.x, y), color, std::max(1.0f, px(1)));
    ImGui::SetCursorScreenPos(ImVec2(at.x + box.x, at.y));
    return pressed;
}

bool button(const char* label, Kind kind, float width, bool enabled, float height) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    ImGuiID id = window->GetID(label);
    // (what is before a "##" is shown, in the player's language; the whole is what the button is known by)
    const std::string words(label, ImGui::FindRenderedTextEnd(label));
    label = Tr(words.c_str());
    const char* end = label + std::strlen(label);
    float font_size = height >= 44.0f ? 16.0f : size::kBody;
    push_font(Font::Semibold, font_size);
    ImVec2 label_size = ImGui::CalcTextSize(label, end);
    ImVec2 box(std::max(px(width), label_size.x + px(40)), px(height));
    ImRect rect(window->DC.CursorPos, window->DC.CursorPos + box);
    bool hovered = false;
    bool held = false;
    bool pressed = behavior(rect, id, enabled, hovered, held, enabled);
    const Palette& p = palette();
    float hover = animate(id + 1, hovered ? 1.0f : 0.0f, 22.0f);
    float press = animate(id + 2, held ? 1.0f : 0.0f, 30.0f);
    ImU32 fill = 0;
    ImU32 ink = p.text;
    switch (kind) {
    case Kind::Primary:
        fill = mix(p.primary, p.primary_hover, hover);
        ink = p.primary_text;
        break;
    case Kind::Secondary:
        fill = mix(p.control, p.control_hover, hover);
        break;
    case Kind::Ghost:
        fill = fade(p.control, hover);
        break;
    case Kind::Notice:
        fill = mix(notice_ink(), IM_COL32(58, 58, 64, 255), hover);
        ink = IM_COL32(255, 255, 255, 255);
        break;
    case Kind::NoticeQuiet:
        fill = fade(notice_ink(), 0.16f * hover);
        ink = notice_ink();
        break;
    case Kind::Danger:  // (red, white words: the computer's Restart and Shut down)
        fill = mix(IM_COL32(196, 40, 32, 255), IM_COL32(222, 56, 44, 255), hover);
        ink = IM_COL32(255, 255, 255, 255);
        break;
    }
    const bool on_notice = kind == Kind::Notice || kind == Kind::NoticeQuiet;
    float alpha = enabled ? 1.0f : 0.4f;
    ImRect shown = pressed_rect(rect, press);
    window->DrawList->AddRectFilled(shown.Min, shown.Max, fade(fill, alpha), (shown.Max.y - shown.Min.y) * 0.5f);
    if (kind == Kind::NoticeQuiet) {
        window->DrawList->AddRect(shown.Min, shown.Max, fade(ink, alpha * 0.6f), (shown.Max.y - shown.Min.y) * 0.5f, px(1.5f));
    }
    ImVec2 at(std::round(rect.Min.x + (box.x - label_size.x) * 0.5f), std::round(rect.Min.y + (box.y - label_size.y) * 0.5f));
    window->DrawList->AddText(at, fade(ink, alpha), label, end);
    pop_font();
    focus_ring(rect, id, box.y * 0.5f, false, on_notice ? IM_COL32(255, 255, 255, 255) : 0);
    return pressed;
}

bool toggle(const char* id_text, bool value) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    ImGuiID id = window->GetID(id_text);
    ImVec2 box(px(42), px(24));
    ImRect rect(window->DC.CursorPos, window->DC.CursorPos + box);
    bool hovered = false;
    bool held = false;
    bool pressed = behavior(rect, id, true, hovered, held);
    const Palette& p = palette();
    float on = animate(id + 1, value ? 1.0f : 0.0f, 18.0f);
    float hover = animate(id + 2, hovered ? 1.0f : 0.0f, 22.0f);
    ImU32 off_track = mix(p.control_active, p.tertiary, hover * 0.35f);
    window->DrawList->AddRectFilled(rect.Min, rect.Max, mix(off_track, p.primary, ease_out(on)), box.y * 0.5f);
    float radius = box.y * 0.5f - px(2);
    float travel = box.x - box.y;
    ImVec2 center(rect.Min.x + box.y * 0.5f + travel * ease_out(on), rect.Min.y + box.y * 0.5f);
    ImU32 knob_off = g_dark ? p.text : IM_COL32(255, 255, 255, 255);
    window->DrawList->AddCircleFilled(center + ImVec2(0, px(1)), radius, IM_COL32(0, 0, 0, 30), 32);
    window->DrawList->AddCircleFilled(center, radius, mix(knob_off, p.background, on), 32);
    focus_ring(rect, id, box.y * 0.5f);
    return pressed;
}

namespace {
ImGuiID g_arrows_item = 0;  // (the slider the ring was last on: Left and Right are its)
}

bool takes_arrows(ImGuiID id) {
    return id != 0 && id == g_arrows_item;
}

bool slider(const char* id_text, int& value, int lo, int hi, int step, float width, const char* label) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    const ImGuiID id = window->GetID(id_text);
    const ImVec2 box(px(width), px(24));
    const ImRect rect(window->DC.CursorPos, window->DC.CursorPos + box);
    bool hovered = false;
    bool held = false;
    behavior(rect, id, true, hovered, held);
    step = std::max(1, step);
    const int before = value;
    const float label_width = px(48);
    const float knob = px(9);
    const float left = rect.Min.x + knob;
    const float right = std::max(left + 1.0f, rect.Max.x - label_width - knob);
    ImGuiContext& g = *GImGui;
    if (held && g.ActiveIdSource == ImGuiInputSource_Mouse) {
        const float t = std::clamp((ImGui::GetIO().MousePos.x - left) / (right - left), 0.0f, 1.0f);
        value = lo + static_cast<int>(std::lround(t * static_cast<float>(hi - lo) / static_cast<float>(step))) * step;
    }
    if (g.NavId == id && g.NavCursorVisible) {
        g_arrows_item = id;
        static constexpr ImGuiKey kLess[] = {ImGuiKey_LeftArrow, ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadLStickLeft};
        static constexpr ImGuiKey kMore[] = {ImGuiKey_RightArrow, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickRight};
        for (ImGuiKey key : kLess) {
            ImGui::SetKeyOwner(key, id);
            if (ImGui::IsKeyPressed(key, ImGuiInputFlags_Repeat, id)) {
                value -= step;
            }
        }
        for (ImGuiKey key : kMore) {
            ImGui::SetKeyOwner(key, id);
            if (ImGui::IsKeyPressed(key, ImGuiInputFlags_Repeat, id)) {
                value += step;
            }
        }
    }
    value = std::clamp(value, lo, hi);
    const Palette& p = palette();
    const float hover = animate(id + 1, hovered || held ? 1.0f : 0.0f, 22.0f);
    const float t = hi > lo ? static_cast<float>(value - lo) / static_cast<float>(hi - lo) : 0.0f;
    const float y = rect.GetCenter().y;
    const float track = px(4);
    window->DrawList->AddRectFilled(ImVec2(left, y - track * 0.5f), ImVec2(right, y + track * 0.5f),
                                    mix(p.control_active, p.tertiary, hover * 0.35f), track * 0.5f);
    const ImVec2 center(left + (right - left) * t, y);
    window->DrawList->AddRectFilled(ImVec2(left, y - track * 0.5f), ImVec2(center.x, y + track * 0.5f), p.primary, track * 0.5f);
    window->DrawList->AddCircleFilled(center + ImVec2(0, px(1)), knob, IM_COL32(0, 0, 0, 30), 32);
    window->DrawList->AddCircleFilled(center, knob, g_dark ? p.text : IM_COL32(255, 255, 255, 255), 32);
    window->DrawList->AddCircle(center, knob, fade(p.primary, 0.5f + 0.5f * hover), 32, px(1.5f));
    char shown[32];
    if (label) {
        std::snprintf(shown, sizeof(shown), "%s", Tr(label));
    } else {
        std::snprintf(shown, sizeof(shown), "%d%%", value);
    }
    push_font(Font::Regular, size::kBody);
    const ImVec2 words = ImGui::CalcTextSize(shown);
    window->DrawList->AddText(ImVec2(rect.Max.x - words.x, std::round(y - words.y * 0.5f)), p.text, shown);
    pop_font();
    focus_ring(rect, id, box.y * 0.5f);
    return value != before;
}

float check_box_width(const char* label) {
    return px(18) + px(8) + text_size(label, Font::Regular, size::kBody).x;
}

bool check_box(const char* id_text, const char* label, bool value, ImU32 ink) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    const ImGuiID id = window->GetID(id_text);
    const ImRect rect(window->DC.CursorPos, window->DC.CursorPos + ImVec2(check_box_width(label), px(36)));
    bool hovered = false;
    bool held = false;
    const bool pressed = behavior(rect, id, true, hovered, held);
    const float hover = animate(id + 1, hovered ? 1.0f : 0.0f, 22.0f);
    const ImVec2 at(rect.Min.x, std::round(rect.GetCenter().y - px(9)));
    const ImVec2 end = at + ImVec2(px(18), px(18));
    window->DrawList->AddRectFilled(at, end, fade(ink, 0.16f * hover), px(4));
    window->DrawList->AddRect(at, end, ink, px(4), px(1.5f));
    if (value) {
        check_mark((at + end) * 0.5f, px(10), ink);
    }
    const ImVec2 words = text_size(label, Font::Regular, size::kBody);
    push_font(Font::Regular, size::kBody);
    window->DrawList->AddText(ImVec2(end.x + px(8), std::round(rect.GetCenter().y - words.y * 0.5f)), ink, Tr(label));
    pop_font();
    focus_ring(rect, id, px(6), false, IM_COL32(255, 255, 255, 255));
    return pressed;
}

void chevron(ImVec2 center, float value, ImU32 ink, bool down) {
    float h = value * 0.5f;
    ImDrawList* list = ImGui::GetWindowDrawList();
    if (down) {
        list->AddLine(center + ImVec2(-h, -h * 0.5f), center + ImVec2(0, h * 0.5f), ink, px(1.6f));
        list->AddLine(center + ImVec2(0, h * 0.5f), center + ImVec2(h, -h * 0.5f), ink, px(1.6f));
    } else {
        list->AddLine(center + ImVec2(-h, h * 0.5f), center + ImVec2(0, -h * 0.5f), ink, px(1.6f));
        list->AddLine(center + ImVec2(0, -h * 0.5f), center + ImVec2(h, h * 0.5f), ink, px(1.6f));
    }
}

bool dropdown(const char* id_text, const std::vector<std::string>& labels, int& index, float width) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    ImGuiID id = window->GetID(id_text);
    ImVec2 box(px(width), px(36));
    ImRect rect(window->DC.CursorPos, window->DC.CursorPos + box);
    bool hovered = false;
    bool held = false;
    bool pressed = behavior(rect, id, true, hovered, held);
    const Palette& p = palette();
    ImGuiID popup = id + 7;
    bool open = ImGui::IsPopupOpen(popup, ImGuiPopupFlags_None);
    float hover = animate(id + 1, hovered || open ? 1.0f : 0.0f, 22.0f);
    window->DrawList->AddRectFilled(rect.Min, rect.Max, mix(p.control, p.control_hover, hover), px(10));
    push_font(Font::Regular, size::kBody);
    const char* current = Tr(index >= 0 && index < static_cast<int>(labels.size()) ? labels[static_cast<size_t>(index)].c_str() : "");
    float line = ImGui::GetFontSize();
    window->DrawList->AddText(ImVec2(rect.Min.x + px(14), std::round(rect.Min.y + (box.y - line) * 0.5f)), p.text, current);
    pop_font();
    chevron(ImVec2(rect.Max.x - px(18), rect.Min.y + box.y * 0.5f), px(8), p.secondary, true);
    focus_ring(rect, id, px(10));
    // A long list (the games of a collection, the countries) gets a field at its top that narrows it to the labels
    // with every word typed, as the Games page's search does; Enter takes the first one left. Typed in at once when
    // opened by mouse or keyboard; a gamepad starts on the list as before (no on-screen keyboard unasked).
    const bool searchable = labels.size() > kDropdownSearchFrom;
    static char typed[64] = "";
    static bool type_now = false;
    if (pressed) {
        ImGui::OpenPopupEx(popup);
        g_values[popup + 1] = 0.0f;
        typed[0] = '\0';
        type_now = searchable && !gamepad_in_use();
    }
    bool changed = false;
    const float item = px(34) + ImGui::GetStyle().ItemSpacing.y;
    const float field = searchable ? px(36) + ImGui::GetStyle().ItemSpacing.y + px(6) : 0.0f;
    const float most = searchable ? px(420) : px(320);
    // (under the box, or over it where the list would go past the window's foot and there is more room above)
    const float tall = std::min(most, static_cast<float>(labels.size()) * item + px(12) + field);
    const ImGuiViewport* view = ImGui::GetMainViewport();
    const float below = view->WorkPos.y + view->WorkSize.y - (rect.Max.y + px(6)), above = rect.Min.y - px(6) - view->WorkPos.y;
    const bool up = tall > below && above > below;
    const float room = std::min(most, std::max(up ? above : below, px(120)));
    // (a searchable one wider than its box where the box is narrow, as the long names of a collection's games are cut
    // off at 260; kept inside the window)
    const float across = searchable ? std::min(std::max(box.x, px(380)), view->WorkPos.x + view->WorkSize.x - rect.Min.x - px(6)) : box.x;
    const float popup_width = std::max(box.x, across);
    ImGui::SetNextWindowPos(ImVec2(rect.Min.x, up ? rect.Min.y - px(6) : rect.Max.y + px(6)), ImGuiCond_Always, ImVec2(0.0f, up ? 1.0f : 0.0f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(popup_width, 0), ImVec2(popup_width, room));
    float shown = ease_out(animate(popup + 1, 1.0f, 20.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(px(6), px(6)));
    if (ImGui::BeginPopupEx(popup, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove)) {
        const bool opening = ImGui::IsWindowAppearing();
        std::vector<size_t> left;  // (the labels shown, in the list's order)
        bool take_first = false;
        if (searchable) {
            const ImGuiID field_id = ImGui::GetID("##dropdown-search");
            take_first = ImGui::GetActiveID() == field_id && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
            if (type_now) {
                type_now = false;
                ImGui::SetKeyboardFocusHere();
            }
            search_box("##dropdown-search", typed, sizeof typed, "Search", (popup_width - px(12)) / scale());
            ImGui::Dummy(ImVec2(0, px(6)));
        }
        // (letters and digits only, lower case: "x-men" finds "X-Men", "xmen" too)
        const auto plain = [](const char* text) {
            std::string out;
            for (const unsigned char* c = reinterpret_cast<const unsigned char*>(text); *c; c++) {
                if (std::isalnum(*c) || *c >= 0x80) {
                    out += static_cast<char>(std::tolower(*c));
                }
            }
            return out;
        };
        // (and the words' first letters, numbers whole and II, III and IV as 2, 3 and 4: "sfa3" finds "Street
        // Fighter Alpha 3", "ssf2t" "Super Street Fighter II Turbo", "xmvsf" "X-Men vs. Street Fighter")
        const auto initials = [&](const char* text) {
            std::string out;
            std::string word;
            for (const char* c = text;; c++) {
                const unsigned char at = static_cast<unsigned char>(*c);
                if (at != 0 && (std::isalnum(at) || at >= 0x80)) {
                    word += static_cast<char>(std::tolower(at));
                    continue;
                }
                if (!word.empty()) {
                    out += word == "ii" ? "2" : word == "iii" ? "3" : word == "iv" ? "4" : std::isdigit(static_cast<unsigned char>(word[0])) ? word : word.substr(0, 1);
                    word.clear();
                }
                if (at == 0) {
                    break;
                }
            }
            return out;
        };
        std::vector<std::string> words;
        {
            std::string word;
            for (const char* c = typed;; c++) {
                if (*c == '\0' || *c == ' ') {
                    if (!plain(word.c_str()).empty()) {
                        words.push_back(plain(word.c_str()));
                    }
                    word.clear();
                    if (*c == '\0') {
                        break;
                    }
                } else {
                    word += *c;
                }
            }
        }
        for (size_t i = 0; i < labels.size(); i++) {
            const char* shown_label = Tr(labels[i].c_str());
            const std::string text = plain(shown_label) + " " + initials(shown_label) + " " + plain(labels[i].c_str()) + " " + initials(labels[i].c_str());
            if (std::all_of(words.begin(), words.end(), [&](const std::string& word) { return text.find(word) != std::string::npos; })) {
                left.push_back(i);
            }
        }
        if (take_first && !left.empty()) {
            index = static_cast<int>(left.front());
            changed = true;
            ImGui::CloseCurrentPopup();
        }
        // (the list scrolls under the field, which stays; its height kept as typing narrows it, so the popup holds still)
        if (searchable) {
            const float list_height = std::max(item, std::min(static_cast<float>(labels.size()) * item, room - px(12) - field));
            ImGui::BeginChild("##dropdown-list", ImVec2(popup_width - px(12), list_height), ImGuiChildFlags_NavFlattened);
        }
        for (size_t i : left) {
            ImGui::PushID(static_cast<int>(i));
            if (list_item(labels[i].c_str(), static_cast<int>(i) == index, popup_width - px(12) - (searchable ? ImGui::GetStyle().ScrollbarSize : 0.0f))) {
                index = static_cast<int>(i);
                changed = true;
                ImGui::CloseCurrentPopup();
            }
            if (static_cast<int>(i) == index) {
                ImGui::SetItemDefaultFocus();  // (the arrow keys and a gamepad start from the one chosen)
                if (opening && searchable) {
                    ImGui::SetScrollHereY(0.5f);
                }
            }
            ImGui::PopID();
        }
        if (left.empty()) {
            ImGui::Dummy(ImVec2(0, px(4)));
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + px(12));
            text("No match", Font::Regular, size::kBody, palette().secondary);
        }
        if (searchable) {
            ImGui::EndChild();
        }
        if (shown < 1.0f) {
            ImGuiWindow* popup_window = ImGui::GetCurrentWindow();
            popup_window->DrawList->AddRectFilled(popup_window->Pos, popup_window->Pos + popup_window->Size, fade(ImGui::GetColorU32(ImGuiCol_PopupBg), 1.0f - shown),
                                                  ImGui::GetStyle().PopupRounding);
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
    return changed;
}

bool search_box(const char* id_text, char* buffer, size_t size, const char* hint, float width) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    const Palette& p = palette();
    ImVec2 origin = window->DC.CursorPos;
    ImVec2 box(px(width), px(36));
    ImRect rect(origin, origin + box);
    ImGuiID id = window->GetID(id_text);
    bool active = ImGui::GetActiveID() == id;
    float hover = animate(id + 1, active || ImGui::IsMouseHoveringRect(rect.Min, rect.Max) ? 1.0f : 0.0f, 22.0f);
    window->DrawList->AddRectFilled(rect.Min, rect.Max, mix(p.control, p.control_hover, hover), px(10));
    // (a magnifying glass at the left, the field after it, and a cross that empties it at the right)
    ImVec2 glass(rect.Min.x + px(19), rect.Min.y + box.y * 0.5f - px(1));
    window->DrawList->AddCircle(glass, px(5), p.secondary, 0, px(1.6f));
    window->DrawList->AddLine(glass + ImVec2(px(3.6f), px(3.6f)), glass + ImVec2(px(7.5f), px(7.5f)), p.secondary, px(1.8f));
    push_font(Font::Regular, size::kBody);
    float line = ImGui::GetFontSize();
    ImGui::SetCursorScreenPos(ImVec2(rect.Min.x + px(34), std::round(rect.Min.y + (box.y - line) * 0.5f)));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_TextDisabled, p.tertiary);
    ImGui::PushStyleColor(ImGuiCol_Text, p.text);
    ImGui::PushStyleColor(ImGuiCol_NavCursor, IM_COL32(0, 0, 0, 0));  // (the ring is ours, round the whole box)
    // (a gamepad's B leaves the box with what was typed kept; Esc, from a keyboard, empties it first)
    if (active && ImGui::IsKeyPressed(ImGui::GetIO().ConfigNavSwapGamepadButtons ? ImGuiKey_GamepadFaceDown : ImGuiKey_GamepadFaceRight, false)) {
        ImGui::ClearActiveID();
    }
    ImGui::SetNextItemWidth(box.x - px(34 + 36));
    bool changed = ImGui::InputTextWithHint(id_text, Tr(hint), buffer, size, ImGuiInputTextFlags_EscapeClearsAll);
    if (g_focus_next) {
        g_focus_next = false;
        focus_item();
    }
    ImGui::PopStyleColor(4);
    pop_font();
    focus_ring(rect, id, px(10));
    if (buffer[0] != '\0') {
        ImRect clear(ImVec2(rect.Max.x - px(34), rect.Min.y), rect.Max);
        ImGuiID clear_id = id + 2;
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
        ImGui::ItemAdd(clear, clear_id);
        ImGui::PopItemFlag();
        bool hovered = false;
        bool held = false;
        if (ImGui::ButtonBehavior(clear, clear_id, &hovered, &held)) {
            buffer[0] = '\0';
            changed = true;
        }
        if (hovered) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
        cross_mark(clear.GetCenter(), px(10), hovered ? p.text : p.secondary);
    }
    ImGui::SetCursorScreenPos(origin);
    ImGui::ItemSize(rect);
    return changed;
}

bool text_field(const char* id_text, char* buffer, size_t size, const char* hint, float width) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    const Palette& p = palette();
    ImVec2 origin = window->DC.CursorPos;
    ImVec2 box(px(width), px(36));
    ImRect rect(origin, origin + box);
    ImGuiID id = window->GetID(id_text);
    bool active = ImGui::GetActiveID() == id;
    float hover = animate(id + 1, active || ImGui::IsMouseHoveringRect(rect.Min, rect.Max) ? 1.0f : 0.0f, 22.0f);
    window->DrawList->AddRectFilled(rect.Min, rect.Max, mix(p.control, p.control_hover, hover), px(10));
    push_font(Font::Regular, size::kBody);
    float line = ImGui::GetFontSize();
    ImGui::SetCursorScreenPos(ImVec2(rect.Min.x + px(12), std::round(rect.Min.y + (box.y - line) * 0.5f)));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_TextDisabled, p.tertiary);
    ImGui::PushStyleColor(ImGuiCol_Text, p.text);
    ImGui::PushStyleColor(ImGuiCol_NavCursor, IM_COL32(0, 0, 0, 0));  // (the ring is ours, round the whole box)
    if (active && ImGui::IsKeyPressed(ImGui::GetIO().ConfigNavSwapGamepadButtons ? ImGuiKey_GamepadFaceDown : ImGuiKey_GamepadFaceRight, false)) {
        ImGui::ClearActiveID();
    }
    ImGui::SetNextItemWidth(box.x - px(24));
    bool changed = ImGui::InputTextWithHint(id_text, Tr(hint), buffer, size);
    if (g_focus_next) {
        g_focus_next = false;
        focus_item();
    }
    ImGui::PopStyleColor(4);
    pop_font();
    focus_ring(rect, id, px(10));
    ImGui::SetCursorScreenPos(origin);
    ImGui::ItemSize(rect);
    return changed;
}

bool nav_item(const char* label, bool active, float width, bool reachable, float indent, int fold) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    ImGuiID id = window->GetID(label);
    ImVec2 box(px(width), px(36));
    ImRect rect(window->DC.CursorPos, window->DC.CursorPos + box);
    bool hovered = false;
    bool held = false;
    bool pressed = behavior(rect, id, true, hovered, held, reachable);
    const Palette& p = palette();
    float hover = animate(id + 1, hovered && !active ? 1.0f : 0.0f, 22.0f);
    float on = animate(id + 2, active ? 1.0f : 0.0f, 18.0f);
    window->DrawList->AddRectFilled(rect.Min, rect.Max, fade(p.control, hover * 0.6f), px(10));
    Font font = on > 0.5f ? Font::Semibold : Font::Regular;
    float chevron = fold >= 0 ? px(22) : 0.0f;
    std::string shown = fit_end(label, font, size::kBody, box.x - px(16) - px(indent) - chevron);  // (a long name in a narrow sidebar)
    push_font(font, size::kBody);
    float line = ImGui::GetFontSize();
    window->DrawList->AddText(ImVec2(rect.Min.x + px(14) + px(indent), std::round(rect.Min.y + (box.y - line) * 0.5f)), mix(p.secondary, p.text, on),
                              shown.c_str());
    pop_font();
    if (fold >= 0) {
        // (a "›" turning a quarter round as the rows under it open)
        float turn = animate(id + 3, static_cast<float>(fold), 18.0f) * 1.5707963f;
        ImVec2 center(rect.Max.x - px(18), rect.Min.y + box.y * 0.5f);
        float s = px(3.5f);
        ImVec2 points[3] = {ImVec2(-s * 0.5f, -s), ImVec2(s * 0.5f, 0.0f), ImVec2(-s * 0.5f, s)};
        for (ImVec2& point : points) {
            point = center + ImVec2(point.x * std::cos(turn) - point.y * std::sin(turn), point.x * std::sin(turn) + point.y * std::cos(turn));
        }
        for (int i = 0; i < 2; i++) {
            window->DrawList->AddLine(points[i], points[i + 1], mix(p.tertiary, p.secondary, on), std::max(1.0f, px(1.5f)));
        }
    }
    focus_ring(rect, id, px(10), true);
    return pressed;
}

bool list_item(const char* label, bool active, float width) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    ImGuiID id = window->GetID(label);
    ImVec2 box(px(width), px(34));
    ImRect rect(window->DC.CursorPos, window->DC.CursorPos + box);
    bool hovered = false;
    bool held = false;
    bool pressed = behavior(rect, id, true, hovered, held);
    const Palette& p = palette();
    float hover = animate(id + 1, hovered ? 1.0f : 0.0f, 22.0f);
    float on = animate(id + 2, active ? 1.0f : 0.0f, 18.0f);
    window->DrawList->AddRectFilled(rect.Min, rect.Max, mix(fade(p.control, hover * 0.7f), p.control_hover, on), px(8));
    push_font(active ? Font::Semibold : Font::Regular, size::kBody);
    float line = ImGui::GetFontSize();
    window->DrawList->AddText(ImVec2(rect.Min.x + px(12), std::round(rect.Min.y + (box.y - line) * 0.5f)), p.text, Tr(label));
    pop_font();
    focus_ring(rect, id, px(8), true);
    return pressed;
}

bool key_chip(const char* id_text, const char* label, bool capturing, float width, ImRect& rect) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    ImGuiID id = window->GetID(id_text);
    ImVec2 box(px(width), px(34));
    rect = ImRect(window->DC.CursorPos, window->DC.CursorPos + box);
    bool hovered = false;
    bool held = false;
    bool pressed = behavior(rect, id, !capturing, hovered, held);
    const Palette& p = palette();
    float hover = animate(id + 1, hovered ? 1.0f : 0.0f, 22.0f);
    float focus = animate(id + 2, capturing ? 1.0f : 0.0f, 20.0f);
    window->DrawList->AddRectFilled(rect.Min, rect.Max, mix(mix(p.control, p.control_hover, hover), p.accent_soft, focus), px(10));
    if (focus > 0.01f) {
        window->DrawList->AddRect(rect.Min, rect.Max, fade(p.accent, focus), px(10), px(1.5f));
    }
    push_font(Font::Regular, size::kDetail + 0.5f);
    float line = ImGui::GetFontSize();
    ImVec2 at(rect.Min.x + px(12), std::round(rect.Min.y + (box.y - line) * 0.5f));
    ImVec4 clip(rect.Min.x, rect.Min.y, rect.Max.x - px(8), rect.Max.y);
    window->DrawList->AddText(nullptr, 0.0f, at, capturing ? p.accent : p.text, Tr(label), nullptr, 0.0f, &clip);
    pop_font();
    focus_ring(rect, id, px(10));
    return pressed;
}

float keycap(const char* key) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    const Palette& p = palette();
    push_font(Font::Semibold, size::kSmall);
    ImVec2 label = ImGui::CalcTextSize(key);
    ImVec2 box(std::max(label.x + px(14), px(30)), px(24));
    ImRect rect(window->DC.CursorPos, window->DC.CursorPos + box);
    ImGui::ItemSize(rect);
    window->DrawList->AddRectFilled(rect.Min, rect.Max, p.control, px(6));
    window->DrawList->AddLine(ImVec2(rect.Min.x + px(3), rect.Max.y - px(0.5f)), ImVec2(rect.Max.x - px(3), rect.Max.y - px(0.5f)), p.separator, px(1.5f));
    window->DrawList->AddText(ImVec2(std::round(rect.Min.x + (box.x - label.x) * 0.5f), std::round(rect.Min.y + (box.y - label.y) * 0.5f)), p.text, key);
    pop_font();
    return box.x;
}

std::string fit_start(const std::string& original, Font font, float value_size, float width) {
    const std::string value = Tr(original);
    if (shown_size(value.c_str(), font, value_size).x <= width) {
        return value;
    }
    size_t cut = 0;
    std::string shown;
    while (cut < value.size()) {
        cut++;
        while (cut < value.size() && (static_cast<unsigned char>(value[cut]) & 0xC0) == 0x80) {
            cut++;
        }
        shown = "…" + value.substr(cut);
        if (shown_size(shown.c_str(), font, value_size).x <= width) {
            break;
        }
    }
    return shown;
}

std::string fit_end(const std::string& original, Font font, float value_size, float width) {
    const std::string value = Tr(original);
    if (shown_size(value.c_str(), font, value_size).x <= width) {
        return value;
    }
    size_t keep = value.size();
    std::string shown;
    while (keep > 0) {
        keep--;
        while (keep > 0 && (static_cast<unsigned char>(value[keep]) & 0xC0) == 0x80) {
            keep--;
        }
        shown = value.substr(0, keep);
        while (!shown.empty() && shown.back() == ' ') {
            shown.pop_back();
        }
        shown += "…";
        if (shown_size(shown.c_str(), font, value_size).x <= width) {
            break;
        }
    }
    return shown;
}

void separator(float width) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    ImVec2 at = window->DC.CursorPos;
    window->DrawList->AddRectFilled(at, at + ImVec2(px(width), std::max(1.0f, std::floor(scale()))), palette().separator);
    ImGui::Dummy(ImVec2(px(width), std::max(1.0f, std::floor(scale()))));
}

void progress_bar(ImGuiID id, float fraction, float width, float height) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    ImVec2 box(px(width), px(height));
    ImRect rect(window->DC.CursorPos, window->DC.CursorPos + box);
    ImGui::ItemSize(rect);
    const Palette& p = palette();
    float shown = animate(id, std::clamp(fraction, 0.0f, 1.0f), 6.0f);
    window->DrawList->AddRectFilled(rect.Min, rect.Max, p.control, box.y * 0.5f);
    if (shown > 0.001f) {
        float filled = std::max(box.y, box.x * shown);
        window->DrawList->AddRectFilled(rect.Min, ImVec2(rect.Min.x + filled, rect.Max.y), p.accent, box.y * 0.5f);
    }
}

void spinner(ImVec2 center, float radius, ImU32 ink) {
    ImDrawList* list = ImGui::GetWindowDrawList();
    float t = static_cast<float>(ImGui::GetTime());
    float start = t * 5.5f;
    list->PathArcTo(center, radius, start, start + 4.2f, 24);
    list->PathStroke(ink, px(1.8f));
    g_animating = true;
}

void check_mark(ImVec2 center, float value, ImU32 ink) {
    ImDrawList* list = ImGui::GetWindowDrawList();
    float h = value * 0.5f;
    ImVec2 points[] = {center + ImVec2(-h, 0.0f), center + ImVec2(-h * 0.3f, h * 0.65f), center + ImVec2(h, -h * 0.6f)};
    list->AddPolyline(points, 3, ink, px(1.8f));
}

void cross_mark(ImVec2 center, float value, ImU32 ink) {
    ImDrawList* list = ImGui::GetWindowDrawList();
    float h = value * 0.45f;
    list->AddLine(center + ImVec2(-h, -h), center + ImVec2(h, h), ink, px(1.8f));
    list->AddLine(center + ImVec2(-h, h), center + ImVec2(h, -h), ink, px(1.8f));
}

void die(ImVec2 origin, float value) {
    ImDrawList* list = ImGui::GetWindowDrawList();
    float radius = value * 0.215f;
    ImVec2 end = origin + ImVec2(value, value);
    int first = list->VtxBuffer.Size;
    list->AddRectFilled(origin, end, IM_COL32(255, 255, 255, 255), radius);
    ImGui::ShadeVertsLinearColorGradientKeepAlpha(list, first, list->VtxBuffer.Size, origin, ImVec2(origin.x, end.y), IM_COL32(255, 111, 180, 255),
                                                  IM_COL32(212, 20, 111, 255));
    ImVec2 center = origin + ImVec2(value * 0.5f, value * 0.5f);
    float angle = 14.0f * 3.14159265f / 180.0f;
    float cosine = std::cos(angle);
    float sine = std::sin(angle);
    auto place = [&](float x, float y) { return ImVec2(center.x + x * cosine - y * sine, center.y + x * sine + y * cosine); };
    float half = value * 0.285f;
    float corner = half * 0.48f;
    auto face = [&](ImVec2 offset, ImU32 fill) {
        const float corners[4][3] = {{half - corner, half - corner, 0.0f}, {-(half - corner), half - corner, 0.5f}, {-(half - corner), -(half - corner), 1.0f}, {half - corner, -(half - corner), 1.5f}};
        for (const auto& c : corners) {
            for (int step = 0; step <= 6; step++) {
                float a = (c[2] + step / 12.0f) * 3.14159265f;
                list->PathLineTo(place(c[0] + std::cos(a) * corner, c[1] + std::sin(a) * corner) + offset);
            }
        }
        list->PathFillConvex(fill);
    };
    face(ImVec2(0, value * 0.035f), IM_COL32(106, 0, 53, 70));
    face(ImVec2(0, 0), IM_COL32(250, 249, 252, 255));
    float pip = value * 0.063f;
    float spacing = half * 0.52f;
    for (int i = -1; i <= 1; i++) {
        list->AddCircleFilled(place(spacing * i, spacing * i), pip, IM_COL32(27, 27, 38, 255), 24);
    }
}

}
