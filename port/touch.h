// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of satrecomp: https://github.com/tmcleroy/satrecomp
//
// Controls on a touch screen (a phone): a stick at the left, the game's buttons at the right, and Start and the
// menu at the top; player 1's, beside a gamepad's and the keys. The buttons are the Saturn's six (X Y Z over A B
// C) and L and R, or the game's own (game.cfg's `touch_buttons`, as `combos` names buttons: "a Guard | b Punch |
// bc P+K", passed to the build as SATRECOMP_TOUCH), a button pressing all the Saturn buttons it names.
// The Touch controls feature (Controls page: Automatic, On, Off) says when they are there: Automatic as above, On
// always (a gamepad or a key does not hide them), Off never. A gamepad's button or stick, or a key, hides them in
// Automatic; Esc is a button of its own (the menu when it is shut, back a level when it is open), beside Menu.
// They go where the window has room beside the picture (a phone's screen is wider than it), over its edges where
// it has not. They are shown on Android until a gamepad or a key is used, and anywhere once the screen is touched.
// With no finger on the screen for five seconds they are no longer drawn (the picture whole again); a touch brings
// them back, and is a press of what is under it, as when they are drawn.
// In the menu the stick moves through it and the first two buttons choose and go back.
// The layout can be edited (Edit touch layout, on the Controls page of the menu when the controls are on): the game
// stands still; a finger drags a control, two fingers on one (or Size - and +) resize it, Opacity - and + fade the
// whole pad, Reset puts it back as laid out here, Done keeps it. The layout is saved in touch_layout.ini beside
// settings.ini: each control's middle as a fraction of the window and its size as a multiple of the default one, for
// each of the two ways a phone is held; with no file, or a bad one, the layout is as above.
// (Made from cps2recomp's port/touch.h, which these follow.)
#pragma once

#include <SDL3/SDL.h>

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace port {

class TouchControls {
public:
    TouchControls();
    // Where the layout is kept: touch_layout.ini beside this settings.ini ("": nowhere); read now
    void SetFolder(const std::string &settingsPath);
    // The layout editor (above): the game stands still while it is on. Done keeps the layout.
    bool Editing() const {
        return m_editing;
    }
    void EditStart();
    void EditDone();
    // For trying on a computer: with SATRECOMP_TOUCH_MOUSE set, the left mouse button is a finger (true: it was)
    bool MouseEvent(const SDL_Event &event, SDL_Window *window);
    // The window's size in its pixels, and where the picture is in it
    void Layout(int width, int height, const SDL_FRect &picture);
    // An event of the window's: a finger's is the controls' (true); a gamepad's or a key's hides them
    bool Event(const SDL_Event &event);
    // The Touch controls feature's value: 0 Automatic, 1 On, 2 Off (given every frame)
    void SetMode(int mode);
    // The layout editor is offered: the controls are not off, and are shown (or this is a phone)
    bool CanEdit() const {
        bool phone = false;
#ifdef __ANDROID__
        phone = true;
#endif
        return m_mode != 2 && (phone || m_shown || m_mouseTouch);
    }
    bool Shown() const {
        return m_shown;
    }
    // Player 1's controls held (the Saturn pad's bits, port.h's kPad*), read once a frame: a press lasts a few
    // frames however short the tap; and the menu's choose and back (recomp::kMenu* bits) as last read. With the
    // menu open, the stick held in one way goes on through its rows, as a held key does in a list.
    uint16_t Read(bool menuOpen);
    unsigned Menu() const;
    // The menu button was pressed since this was last asked
    bool TakeMenuPress();
    // The Esc button was pressed since this was last asked, and is held
    bool TakeEscPress();
    // Their picture, when it changed since this was last asked (and for nothing shown, an empty one): half the
    // window's size, its alpha premultiplied, to be stretched over the whole window
    bool TakePicture(std::vector<uint32_t> &pixels, int &width, int &height);

private:
    struct Control {
        float x, y, radius; // in the window's pixels
        uint16_t bits;      // what it presses (none for the menu button)
        std::string label;
        int colour = -1;    // (the face buttons': which of the three colours)
        bool menu = false;
        bool esc = false;
        bool big = false;   // (a game button: the larger, with the larger labels)
        std::string id;     // (in touch_layout.ini)
        float base = 0;     // the radius as laid out by default
    };
    struct Saved {
        float x, y, scale; // the middle as a fraction of the window, the radius as a multiple of the default
    };
    struct PanelButton {
        float x, y, w, h;
        std::string label;
        int what;
    };
    struct Button {
        uint16_t bits;
        std::string label;
    };
    int Hit(float x, float y) const;
    bool EditEvent(const SDL_Event &event);
    std::vector<PanelButton> Panel() const;
    void EditAct(int what);
    void Apply();
    void Save() const;
    void Remember(int control);
    void Resize(int control, float radius);
    int Way() const {
        return m_width >= m_height ? 0 : 1;
    }
    void Changed() {
        m_changed = true;
    }
    void Draw();

    bool m_shown = false, m_changed = true, m_menuPressed = false, m_escPressed = false;
    int m_mode = 0;      // (0 Automatic, 1 On, 2 Off)
    bool m_idle = false;    // (shown, but no finger for a while: not drawn)
    uint64_t m_touched = 0; // (when a finger was last on the screen, SDL_GetTicks)
    int m_width = 0, m_height = 0;
    SDL_FRect m_picture{};
    float m_stickX = 0, m_stickY = 0, m_stickRadius = 0; // the stick's middle and reach
    float m_knobX = 0, m_knobY = 0;                      // where its finger is
    std::vector<Control> m_controls;
    std::vector<Button> m_buttons;   // the game's (touch_buttons), or none: the Saturn's own
    struct Finger {
        int control; // the stick (-1) or a control
        int reads;   // frames it has been read in
    };
    std::map<SDL_FingerID, Finger> m_fingers;            // each finger down
    std::vector<std::pair<uint16_t, int>> m_lingering;   // a short tap's: its bits, and the frames still to give them
    uint16_t m_stick = 0, m_read = 0, m_stickBefore = 0;
    int m_stickHeld = 0; // the frames the stick has been held the same way
    float m_stickBase = 0;
    bool m_stickCustom = false;
    // The saved layout: for each way the phone is held (0 wide, 1 tall), by control id; and the whole pad's opacity
    std::map<std::string, Saved> m_saved[2];
    float m_opacity = 1.0f;
    std::string m_path;
    bool m_editing = false, m_mouseTouch = false;
    int m_selected = -2; // (editing: a control, -1 the stick, -2 none)
    struct Drag {
        SDL_FingerID finger = 0;
        float dx = 0, dy = 0; // (where the finger holds the control, from its middle)
    };
    std::map<SDL_FingerID, std::pair<float, float>> m_editFingers; // (editing: each finger's place)
    Drag m_drag;
    bool m_dragging = false;
    float m_pinchFrom = 0, m_pinchRadius = 0; // (two fingers: their distance at first, the control's radius then)
    std::vector<uint32_t> m_pixels;
    int m_pictureWidth = 0, m_pictureHeight = 0;
};

} // namespace port
