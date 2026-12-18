// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of satrecomp: https://github.com/tmcleroy/satrecomp
// What a game's own sources (games/<id>/src) tell the port besides the routines they replace (lift.h):
// optional features the player can switch (cheats and the like), what to do after every frame, how its
// screens should be treated in widescreen, and its own state for save states.
#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <functional>
#include <string>
#include <vector>

#include "../recomp-common/settings.h"

namespace satrecomp {

class Archive; // (state.h)

// An optional feature. The launcher lists them (--list-features) and writes the player's choices to
// settings.ini, section [features]; the in-game menu shows each on the page of its category.
struct Feature {
    const char *name;        // as in settings.ini and --features
    const char *category;    // heading in the launcher
    const char *title;
    const char *description;
    unsigned flags = 0;      // kFeatureEnhanced, kFeatureExclusive, ...
    // For a choice of several things rather than on or off: their names, the first meaning off
    std::vector<const char *> choices = {};
};
enum : unsigned {
    kFeatureEnhanced = 2,  // on in the launcher's "Enhanced" preset
    kFeatureExclusive = 4, // only one of its category at a time
    // Its switch is on the launcher's first page (the Display card), not on the Features page: the launcher
    // says at every start whether it is on, by an argument of its own. The in-game menu still has it, and
    // changing it there changes the launcher's switch too (launcher.ini), or the launcher would turn it back.
    kFeatureFirstPage = 16,
    // A training aid (the readouts, the dummy...): it works only while a training session is on
    // (Game::inTraining); elsewhere it reads as off (FeatureOn, FeatureValue), though the menu and
    // settings.ini keep it
    kFeatureTraining = 32,
};

// Widescreen: part of a scroll screen that belongs at the picture's sides (video/renderer.h, WideSplit)
struct WideSplit {
    uint32_t layer, rowFrom, rowTo, leftEnd, rightStart;
};

// A field of a save file that a cheat shows the game raised, to unlock what the game unlocks by it, while the
// file kept stays the player's own (Game::saveUnlocks). Values in the file are big-endian, of 1, 2 or 4 bytes.
struct SaveField {
    uint32_t offset;
    uint8_t size;
    enum Kind : uint8_t {
        kBits,    // these bits set
        kAtLeast, // a count, at least this
    } kind;
    uint32_t value;
    const char *needs = nullptr; // another feature that must be on too for this field (nullptr: none)
};
struct SaveUnlocks {
    const char *feature = nullptr; // the cheat's feature (FeatureOn)
    const char *file = nullptr;    // the save file's name, as the game gives it to the backup library
    std::vector<SaveField> fields;
};

// A page of the in-game menu with more to it than a category's name: one under another page (reached from that
// page's, not from the first), or one at the head of the first page (parent ""), as the other ports' "Alternative
// modes" with "Training mode" under it and "Dummy" under that. A category's features are on the page of its name.
struct Page {
    const char *name;
    const char *parent = "";       // the page it is under ("": the first page, among the rows at its head)
    const char *description = "";  // what its row says ("": the menu's own words)
};

// A piece of the game's music: one of its disc's audio tracks, by the name a custom soundtrack's file for it goes by
// (port/soundtrack.h: "vf2_akira.flac") and what it is
struct Song {
    int track;
    const char *name;
    const char *title;
};

// Another disc whose audio tracks hold some of the game's music (as recorded for another game, often longer): when
// its disc image is in a custom soundtrack's folder (or soundtrack.ini names it: disc = ...), its tracks play for
// those songs, unless the folder has music of its own for them
struct SongDisc {
    // Which disc: by the product number its header gives ("MK-81041"; a disc whose number starts so), or, where
    // every release has the same tracks, by the title there ("VIRTUA FIGHTER 2") with product nullptr
    const char *product;
    const char *title;
    const char *name;                        // as the player knows it ("Fighting Vipers (USA)")
    const char *what;                        // what music it gives (songs.txt; nullptr: nothing said)
    std::vector<std::pair<int, int>> tracks; // this game's track, and that disc's with the same music
};

// Pictures a game can write out for the player (the menu's Export pictures: port/pictures.h), handed over one at a
// time. `picture`: in the Saturn's colour (16-bit words, big-endian, red in the low five bits), `width` by `height`
// dots, `stride` dots from one row to the next; written as a PNG (exactly). `file`: a file that is a picture already (a
// JPEG on the disc, say), written as it is. `name`: the file's name without its extension.
struct PictureOut {
    std::function<void(const std::string &name, const uint8_t *pixels, int width, int height, int stride)> picture;
    std::function<void(const std::string &name, const std::vector<uint8_t> &bytes, const std::string &extension)> file;
};

struct Game {
    std::vector<Feature> features;
    // The sources name what the VDP1 draws (MotionName, below): the port offers Smooth motion
    bool smoothMotion = false;
    // The sources ask for the gamepad to shake (Rumble, below): the port offers Rumble, with this for its
    // description (when it shakes, for the player). nullptr: not offered.
    const char *rumble = nullptr;
    // The game knows the 3D Control Pad's analog mode (peripheral ID 0x16: the buttons, the stick and the two
    // triggers): the port offers Analog stick, with this for its description (what the game does with the stick, for
    // the player), and while the left stick is in use gives the game a 3D Control Pad in that mode with the gamepad's
    // stick and triggers, and the digital pad otherwise (Port::stick, Machine::readAnalog). nullptr: not offered.
    const char *analogPad = nullptr;
    // Port 2 has nothing in it while nobody plays player 2 (no gamepad is theirs and no keys are chosen for them),
    // as on a Saturn with one pad: for a game that asks both players something when two pads are connected (its
    // first screen, which controller each has) and waits for both. The input movie has it (port.h, kPadAbsent).
    // Not set: both ports always have a pad.
    bool secondPortEmpty = false;
    // Whether a player's gamepad is to be the Saturn Twin Stick now (the game's own controller choice, say): the
    // left stick and the d-pad are then the left lever (the directions), the right stick the right lever (up Y,
    // down B, left X, right Z), the left trigger and shoulder button the left lever's trigger and button (L, R),
    // the right trigger and shoulder button the right lever's (A, C), and Start Start, as the Twin Stick reports
    // them (Sega's STN-50, the Twin Stick user's manual). Player 1's keyboard then matches it (W A S D, E and Q;
    // I J K L, U and O; port/frontend_sdl.cpp, kTwinKeys). Asked as the controllers are read, on the host's side
    // (not the game's: a flag the game's frame hook keeps, not memory read now). Not given: never.
    bool (*twinStick)(int player) = nullptr;
    // The disc's music, for a custom soundtrack (port/soundtrack.h); none: its files go by the tracks' numbers alone
    std::vector<Song> songs;
    std::vector<SongDisc> songDiscs;
    std::vector<Page> pages;
    // The game's pictures for Export pictures (the menu has that row only with this)
    void (*exportPictures)(PictureOut &out) = nullptr;
    // With saveUnlocks.feature on, the backup library (hle_bios.cpp) gives the game its save file with these
    // fields raised, and takes out again what it added when the game writes the file: the game sees all it
    // unlocks by them, and the file keeps what the player has done (a count goes on from the player's own). It
    // takes effect when the game next reads the file (at its start, or a reset).
    SaveUnlocks saveUnlocks;
    std::vector<WideSplit> wideSplits;
    // Whether wideSplits apply to the frame about to run (the screen they were made for is up; a layer's same rows
    // on another screen hold something else). Not given: always.
    bool (*wideSplitsOn)() = nullptr;
    // Whether the frame about to run is a screen laid out for 4:3 alone, shown in widescreen with black at the
    // sides even where the game draws its 3D floor (a scene framed by its own borders, with whatever the scroll
    // screens hold beyond them). Not given: never.
    bool (*pillarbox)() = nullptr;
    // Whether the frame about to run is a screen with no 3D floor that the game's sources draw wider than the
    // hardware's picture when the picture is wider (PictureAspect): it is then shown beyond the hardware's edges
    // in widescreen as a scene with the floor is, where otherwise it would have black at the sides. For a game
    // of scroll screens and sprites alone, whose sources fill what the sides show. Not given: never.
    bool (*wideScene)() = nullptr;
    // How many dots (of a picture 320 or 352 across) at each side of such a frame show black all the same: a
    // scene the game's sources fill less far than the picture is wide. Not given: none.
    int (*wideBlank)() = nullptr;
    // For a game that draws its 3D view with the VDP1 inside a user clipping rectangle a few dots in from the
    // hardware picture's sides (a frame round the view): at most how many dots in. In widescreen such a rectangle
    // is widened as the picture is, keeping its distance from the sides; the VDP1's other work stays inside the
    // hardware's picture, as on the Saturn (the windows, the gauges, and what the game leaves beyond the picture's
    // edges for a 4:3 screen to hide), but for what goes across the whole of it; and a frame whose picture has the
    // view is shown wide, as one with the 3D floor is; and a VDP2 window with a side so close to the picture's is
    // widened as the view is. 0: none of this (clipping at the picture's edges alone is widened).
    int wideViewClip = 0;
    // The game's sources' widescreen is not finished: the menu says so ("Widescreen (experimental)", and its
    // description that parts of the game may be drawn wrongly).
    bool wideExperimental = false;
    // What the menu's Widescreen row says, for the player, where the toolkit's own words (more at the sides) are not
    // what the game shows. nullptr: those words.
    const char *wideHelp = nullptr;
    // Zoom (the Display page's, offered with this): for a game that shows its films and scenes inside a frame of black
    // of its own, the part of the hardware's picture that holds all the frame just run shows, in dots of its 4:3 part
    // at low resolution (`zoomAcross` columns, its own lines); false: the whole picture (a screen that draws beyond
    // that part). The port then shows that part as large as fits in the picture's place, at the picture's shape, and
    // cuts off the rest: a 4:3 picture as wide as the part, a 16:9 one about as tall. A picture of another width (a
    // CD player's) is shown whole. Presentation alone: the game runs the same either way.
    bool (*zoomView)(int &x, int &y, int &w, int &h) = nullptr;
    int zoomAcross = 352;
    void (*frame)() = nullptr;                                     // after every frame the game ran
    void (*state)(Archive &ar) = nullptr;                          // the game sources' own state, for save states
    // A training session is on (the game's own idea of one): the training aids (kFeatureTraining) work only
    // then. Not given: they work everywhere.
    bool (*inTraining)() = nullptr;
    // Not to run ahead now (the port's run-ahead): a moment whose workings a save state does not wholly
    // hold, so that frames run and taken back would change it. Not given: run-ahead whenever it is on.
    bool (*noRunAhead)() = nullptr;
    // The game's free camera is on now and takes the look keys (Look): O is then its key, not the frame step's.
    // Not given: never.
    bool (*lookOn)() = nullptr;
    // Smooth motion drawn by the game itself (the port's "smooth_motion" for such a game: 60 to 240 pictures a
    // second; docs/VIDEO.md, In-between pictures). For a game whose picture is its 3D seen by a camera and that
    // makes a picture every other frame or so: a picture between two of the game's is the game's own drawing
    // done again with the camera part of the way. After every frame in which the VDP1 drew a new picture (while
    // the feature is on; FrameNumber() still that frame's), the port asks this whether to make pictures between
    // it and the one before (false: none, as where the camera has not moved or has jumped: a cut). Then for each
    // it runs the frames that made it again, from a copy of the machine as
    // the one before was drawn, as far as the drawing, with BetweenFraction() saying how far (an in-between run,
    // put back after). The game's sources put the camera that far from where the picture before had it when the
    // game makes its view (FrameNumber says which of the frames that count is being run again: the camera the
    // game made in it is the one to go to), and what the VDP1 draws then is that picture. The game goes on as
    // if none of this had happened. Not given: the port offers none of this.
    bool (*betweenRuns)() = nullptr;
    // A game of several discs (game.cfg's `discs`; DiscInDrive): the disc the game asks the player for now, by its
    // number, or 0 when it asks for none. After every frame (not one run ahead) the port changes to it by itself
    // when the player gave that disc (ChangeDisc), so that a player who gave every disc never changes one; when the
    // player did not, it says which disc is needed. Not given: the disc is changed only when the player says (the
    // menu's Change disc).
    int (*wantedDisc)() = nullptr;
    // ... and for a game whose sources put every thing it draws part of the way, not the camera alone: what the
    // Smooth motion feature says it does (nullptr: the camera's words above).
    const char *betweenRunsAbout = nullptr;
    // ... and the frames run again start this many frames after the one the picture before was drawn in (0: that
    // frame), to take less time: for a game that does nothing toward a picture's drawing in those frames that a copy
    // of the machine taken after them does not hold, and whose sources then find the picture's things without seeing
    // it begin (the second CPU may start it in a frame not run again).
    uint32_t betweenRunsLater = 0;
    // ... and for a game whose floor, the VDP2's rotation screen, changes with the swap that shows a picture (made
    // in the same frames as the picture): each picture in between shows the floor that much of the way from the one
    // shown with the picture before (video/gpu.h, SetBetweenFloor). Not given: the floor as the frame has it.
    bool betweenFloor = false;
};
// Filled in by RegisterGame (lift.h)
Game &TheGame();

// The features as the launcher and the settings rules know them (recomp-common/settings.h): --list-features
// prints recomp::FeatureListText of this
std::vector<recomp::FeatureInfo> FeatureList();

// The player's choices: from settings.ini ([features]: preset = pure | enhanced | custom, then name = 0 | 1),
// then `list` (comma-separated names, each on; "-name": off). Call after RegisterGame.
void LoadFeatures(const std::string &settingsPath, const std::string &list);
bool FeatureOn(const char *name);
// Changes one and writes settings.ini as the launcher would (preset = custom, every feature's state)
void SetFeature(const char *name, bool on);
// For a feature with choices: which is chosen (0: the first, which is off), and choosing. (FeatureOn: not 0.)
int FeatureValue(const char *name);
void SetFeatureValue(const char *name, int value);
// What the player has chosen for a feature, whether it works now or not (the menu shows this; FeatureValue
// gives 0 for a training aid outside a training session)
int FeatureSetting(const char *name);
// Every feature back as the launcher's default preset (Enhanced) has it, and settings.ini so (the menu's Reset all
// options)
void ResetFeatures();
// The game's sources mark features of theirs as training aids (kFeatureTraining), by name
void TrainingAids(std::initializer_list<const char *> names);
// Rumble (the port's "rumble" feature, offered when Game::rumble says the sources ask for it; on unless the player
// turns it off: its choice 0 is On): a player's gamepad
// shakes, `low` its large (slow) motor and `high` its small (quick) one, each 0 to 1, for `ms` milliseconds. Asked
// for while a frame runs; the window gives it to that player's gamepad when the frame is over (the strongest
// of what was asked in the frames it ran, at once, and longer than the last ask still going only if longer).
// Nothing happens with the feature off, in frames run ahead (RunningAhead), or for a player with no gamepad.
void Rumble(int player, float low, float high, int ms);
struct RumbleAsk {
    float low = 0, high = 0;
    int ms = 0;
};
// The window: what was asked for a player since it last took it (false: nothing)
bool TakeRumble(int player, RumbleAsk &ask);
// How many times a save state has been loaded (the game's sources that watch the game's memory from one frame to
// the next start again when it changes: the frames before are not the ones before any more)
uint64_t StateLoads();
void CountStateLoad();
// Smooth motion (the port's "smooth_motion" feature: pictures in between the game's own, video/renderer.h
// SetBetween): the game's sources say what of the VDP1's work is the same thing from one frame to the next, by
// writing a name into the last two words (four bytes, at 0x1C) of the local coordinates command it is drawn
// from, where the hardware reads nothing. MotionName(id) is that long for a thing of that number (24 bits:
// an object's address will do). Written only while the feature is on, it leaves the game's memory as it is
// without.
constexpr uint32_t MotionName(uint32_t id) {
    return 0x7E000000u | (id & 0x00FFFFFFu);
}
// (Game::smoothMotion says the sources do so: without it the port does not offer the feature, for a background
// moved in between with sprites that are not shakes one against the other.)
// Run-ahead (the port's "run_ahead" feature) is running frames that will be taken back: the game's sources
// skip what must happen once (writing a file, keeping what is not part of their save state)
bool RunningAhead();
// In an in-between run (Game::betweenRuns): how far the picture drawn is from the picture before to the game's
// new one (more than 0, less than 1). -1 otherwise. An in-between run is also running ahead (RunningAhead).
double BetweenFraction();
void SetBetweenFraction(double t);
// The frame being run, counting from the start (the port's count; a frame run again, in run-ahead or an
// in-between run, has its own number again)
uint64_t FrameNumber();
void SetFrameNumber(uint64_t frame);
void SetRunningAhead(bool on);
// A game of several discs: the port is given each disc the player has (--disc, more than once), and knows each by
// the number its header gives it (the device field, "CD-n/m": n; 1 for a disc whose header says nothing).
// The number of the disc in the drive; 0 while the tray is open or the disc put in has not been read yet
int DiscInDrive();
// The numbers of the discs the player gave
std::vector<int> DiscsGiven();
// Changes the disc as the player would (the drive's tray opens, that disc goes in, and the tray closes a second
// later). False when the player gave no disc of that number, or it is in the drive already.
bool ChangeDisc(int number);
struct DiscHooks {
    std::function<int()> inDrive;
    std::function<std::vector<int>()> given;
    std::function<bool(int number)> change;
};
void SetDiscHooks(DiscHooks hooks); // (the port's)

// Where a game's sources may write a file of their own for the player (a table to read outside the game):
// `name` in the folder settings.ini is in. Empty when the game was started without one.
std::string DataFilePath(const std::string &name);

// The readout: lines of text the game's sources want shown over the picture while it plays (a training
// display and the like). The port draws each as a small panel.
struct HudLine {
    float x, y;       // where, as parts of the picture's width and height (0-1)
    int align;        // -1: the text starts at x; 0: is centred on it; 1: ends at it
    std::string text;
    bool operator==(const HudLine &) const = default;
};
void SetHud(std::vector<HudLine> lines);
// A diagram beside the lines: circles on a dark panel (a view of the game's collision shapes, say). The
// panel is placed like a line; its size is in parts of the picture's height; the circles are in units of
// the diagram's own, unitsWide by unitsHigh, from the bottom left.
struct HudCircle {
    float x, y, radius;
    uint8_t r, g, b;
    bool filled;
    bool operator==(const HudCircle &) const = default;
};
struct HudDiagram {
    float x = 0, y = 0;
    int align = 0;
    float width = 0, height = 0; // (0: no diagram)
    float unitsWide = 1, unitsHigh = 1;
    std::vector<HudCircle> circles;
    bool operator==(const HudDiagram &) const = default;
};
void SetHudDiagram(HudDiagram diagram);
const HudDiagram &TheHudDiagram();
// Circles drawn straight over the picture (shapes of the game's laid over what they belong to): x and y as
// parts of the picture's width and height, the radius as a part of its height
void SetHudCircles(std::vector<HudCircle> circles);
const std::vector<HudCircle> &HudCircles();
const std::vector<HudLine> &Hud();
uint64_t HudSerial(); // (goes up when the lines change)

// The shape of the picture shown (its width for its height: 4:3, or wider in widescreen), for what is laid
// over the game's own picture
float PictureAspect();
void SetPictureAspect(float aspect);

// The player's look controls as they are this frame, for a game's free camera (the window fills them in: a
// gamepad's right stick, and the keys I, J, K, L to turn, U and O to come nearer and go farther, unless the
// player gave those keys to the game): x to the right and y down, each -1 to 1; zoom +1 nearer, -1 farther.
// Nothing reads the pads for them, so the game gets the same input whatever they are.
struct LookInput {
    float x = 0, y = 0, zoom = 0;
};
LookInput &Look();

// Work RAM as the game's sources see it: a pointer to the byte at a Saturn address (high work RAM
// 0x06000000, low 0x00200000), null elsewhere. Values there are big-endian.
uint8_t *Ram(uint32_t address);
inline uint16_t Ram16(uint32_t address) {
    const uint8_t *p = Ram(address);
    return p ? static_cast<uint16_t>((p[0] << 8) | p[1]) : 0;
}
inline uint32_t Ram32(uint32_t address) {
    const uint8_t *p = Ram(address);
    return p ? (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) | (static_cast<uint32_t>(p[2]) << 8) | p[3] : 0;
}
inline void SetRam16(uint32_t address, uint16_t value) {
    if (uint8_t *p = Ram(address)) {
        p[0] = static_cast<uint8_t>(value >> 8);
        p[1] = static_cast<uint8_t>(value);
    }
}
inline void SetRam32(uint32_t address, uint32_t value) {
    if (uint8_t *p = Ram(address)) {
        p[0] = static_cast<uint8_t>(value >> 24);
        p[1] = static_cast<uint8_t>(value >> 16);
        p[2] = static_cast<uint8_t>(value >> 8);
        p[3] = static_cast<uint8_t>(value);
    }
}

} // namespace satrecomp
