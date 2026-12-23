# Changelog

## Unreleased

- **The settings as the recomp launchers name and group them** (`port/settings_standard.cpp`; docs/FEATURES.md):
  the in-game menu's tabs are Gameplay, Controls, Display, Graphics, Audio, Interface and Accessibility, and every
  setting is in it, as on the launcher and in RecompLauncher, with the same names and choices: Window mode
  (Windowed, Fullscreen, Borderless; in place of Full screen as), Window size, Scaling mode (Fit, Whole pixels,
  Stretch), Frame rate (smooth motion's rates), Aspect ratio (with Square pixels), VSync, CRT output and CRT screen
  on Display; Scaling filter (Sharp, Smooth and the shaders) on Graphics; Rumble (Off, Low, Medium, High),
  Run-ahead, Controller and Touch controls on Controls; FPS counter on Interface. Window size and the CRT's say they
  are used when the game next starts. A settings.ini from before is read once into the new keys.
- **Smooth motion drawn by the game itself, further** (docs/VIDEO.md, Drawn by the game itself): `Game::betweenFloor`
  puts the floor (the rotation screen, drawn by the GPU line by line) part of the way in each in-between picture, for
  a game whose floor changes with the swap that shows a picture; `Game::betweenRunsLater` starts the runs a frame or
  more after the picture before was drawn, each run a frame's work less; `Game::betweenRunsAbout` is the game's own
  description of the feature. In time with the screen, a picture's runs are made after the frame's first picture has
  gone up (`Port::BetweenRunsNow`), so that their work and the frame's own fall in different refreshes.
  `SATRECOMP_SPEED_LOG=1` also says how long a picture's runs take. A game that sets none of these runs as before.
- **One pad, and the Twin Stick** (docs/FEATURES.md): `Game::secondPortEmpty` leaves port 2 empty while nobody plays
  player 2, as a Saturn with one pad; `Game::twinStick` reads a player's gamepad as Sega's Twin Stick (the two sticks
  the two levers, the triggers and shoulder buttons the levers' triggers and buttons), and player 1's keyboard as
  one too (W A S D with E and Q, I J K L with U and O).
- **Mesh as transparency** (the Display page, `mesh_transparency`; GPU renderer; off by default; docs/FEATURES.md): a
  polygon or sprite the VDP1 draws as mesh, on every other pixel, is drawn whole at half strength over what is behind
  it, as a television of the time blurred it. The GPU's VDP1 framebuffers gain a second channel for the mesh quads;
  off, it stays empty and every picture is as before. (The Metal text of `quad.frag` and `compose.frag` in
  `shaders.inc` comes from an older SPIRV-Cross, 2021.01, and has not been run on a Mac.)
- **A filter on the data the CD drive reads** (`SetDiscSectorFilter`, `runtime/lift.h`; docs/FEATURES.md): a game's
  sources may rewrite each data sector as the drive reads it, so a file of theirs, of the same size, is loaded in place
  of the disc's.
- **Widescreen for a game without a 3D floor** (docs/VIDEO.md): `Game::wideScene` says, frame by frame, that a screen
  of scroll screens and sprites alone is to be shown beyond the hardware's picture (the game's sources fill what the
  sides show); the margins are in proportion for a picture 320 across (54 dots a side at 16:9, not 59); and a polygon
  drawn across the whole of the hardware's picture goes across the wider one, as the erase does.
- **Vertical cell scroll** (`video/layers.cpp`, `video/regs.cpp`; docs/VIDEO.md): NBG0 and NBG1 with a vertical
  position per cell (8 dots) along the line, from the table in VRAM, on cell and bitmap screens. Which of the table's
  entries are a screen's comes from the reads of the table in the VRAM access cycle. Mega Man 8's movies, which keep
  their picture sheared in VRAM and straighten it with this and line scroll, were drawn in stripes without it.
- **Full screen as** (the launcher's Display page, recomp-common's `borderless.h`): Full screen, or a Borderless window as
  large as the screen (for NVIDIA RTX HDR, overlays and recorders). The launcher's Full screen, F11 and Alt+Enter go to
  whichever is chosen; not with CRT output, which takes the screen over.
- **Start up** (the launcher's Settings tab): open the launcher with the computer, open it full screen, and start a game
  full screen as soon as it opens; quitting the game comes back to the launcher. With Restart and shut down on, the
  game's menu has a System tab with Restart the computer and Shut down the computer, in red, each asking for a second
  press, and the launcher has the same buttons. While full screen the launcher has a close button (an × at the right
  of the top bar, and "Close the launcher" at the foot of the Sidebar layout).
- **Card size** (the Library's Filter & Sort): Small, as the game cards were, Medium or Large.
- **Arcade monitor** (recomp-common's `arcade_screen.h`, as cps2recomp has it; docs/FEATURES.md): two launcher
  settings, CRT output (Off, TV, Arcade monitor) and CRT screen (Auto, or the main to the fourth). On, the game goes
  full screen on the CRT in a mode of 240 lines at the Saturn's own rate (2560 x 240 at 59.826 Hz, or 59.763 Hz with
  320 dots a line): on Windows made by Switchres as the game starts, nothing to install; elsewhere one the system
  lists, or the desktop's. A picture of 224 lines sits in its middle and a high-resolution or interlaced one goes on
  the same lines, so the mode never changes with the picture, as a Saturn's signal doesn't; a game changing its dot
  clock has it made again (recomp-common `ArcadeScreen::SetBoard`). The frames are synced to the screen with a frame
  delay, and the menu is compact, on the Saturn's own pixels. The menu's Display > Arcade monitor has CRT picture,
  the picture's size and place on the CRT on a test grid (Windows). Switchres is linked into the Windows build
  (`recomp-common/switchres.cmake`). In a window the frames are now paced at the Saturn's rate as its picture is
  (`Port::ScreenMode`: 59.94 a second interlaced, not 59.83).
- **The in-game menu sharp through a shader**: with a Display page shader on (or smoothed from a fixed resolution), the
  game is drawn at the Saturn's own size for it, and the menu was drawn that small too and blown up, blurry. The
  picture under it is now enlarged to the size it is shown first, and the menu drawn on that at the window's pixels.
- **A game's own icon** (recomp-common's docs/ICONS.md): a game whose repository has `assets/icon` (`icon_png.h`,
  `icon.ico`, `icon.icns`, made by recomp-common's `tools/make_icons.sh`) gets it on its window and the launcher's,
  beside the name in the launcher's top bar, at the left of the in-game menu's command row, on the Windows programs
  (`ICON_DIR`, a resource) and in `make app`'s bundle. Without one, nothing changes.
- **The in-game menu in tabs and the launcher with Tabs** (recomp-common d9df005, as cps2recomp has them). Back, Save
  state, Load state, Slot, Reset game, Quit game and Resume stay in a row at the top; every option is under one of
  nine tabs, the same in every game: Game, Display, Sound, Online, Training, Modes, Stage, Cheats and Capture (the
  empty ones are hidden). LB/RB (or Q/E) change tab, X (or Delete) puts an option back as the Enhanced preset has
  it, and the mouse reaches everything. The launcher shows only what is set before the game starts (the window's
  size, besides its own switches); the rest is the in-game menu's. Its Tabs look has the games along the top and a
  Settings tab, and a game's tile shows the picture it left on quitting (`picture.png`). `--menu` takes q, e and x
  as well as u d l r a s b.
- Touch controls layout editor (`port/touch.h`): Edit touch layout on the Controls page of the menu (shown on a phone,
  or when the pad is) stops the game and lets a finger drag the stick and each button, two fingers or Size - and +
  resize one, Opacity - and + fade the whole pad, Reset puts it back, Done (or Esc, a phone's Back) keeps it. Saved
  per device in `touch_layout.ini` beside `settings.ini` (positions as fractions of the window, per way the phone is
  held); no file, or a bad one, is the layout as before. `SATRECOMP_TOUCH_MOUSE=1` makes the mouse a finger to try
  it on a computer (docs/FEATURES.md test aids: DOWN, DRAG, UP, TOUCHSHOT, EDITTOUCH).
- The Controllers page's Menu button names what applies on a phone (recomp-common android-controls-text-aac).
- Which controller is which player: the launcher's Controllers page gives each connected gamepad Automatic,
  Player 1, Player 2 or Not used (recomp-common aac17cc, settings.ini's `[controllers]`), and the game hands its
  gamepads to the players with `recomp::AssignPads`, again whenever one is connected or let go. A Steam Deck's own
  controls can be Not used, so two gamepads plugged into it play each other. Nothing chosen: as before, in the
  order they were connected. Start and Back together open the menu from a player's gamepad only.
- The launcher's link to where the players talk: game.cfg's `community_url`, `community_title`, `community_detail`
  and `community_button` (a Discord invite, say) give a card on the Game page under Play (recomp-common a3983c5,
  `Description::community_url`; its words in Spanish and Portuguese too). The recomp-common copy also brings Reset
  all options asking "Are you sure?" first, a smaller font for readouts, and Windows requests made with WinHTTP.
- The in-game menu as the other ports have it (recomp-common 989f983, `menu_layout.h` and `menu_sdl.h`): the
  standard first page (Display, Game; Alternative modes; the save states; the reset point's rows; Reset all
  options, Reset game, Quit game, Resume), Speed and Mute on the Game page, Cheats and Sound under it. Reset all
  options (`ResetFeatures`): every feature as the Enhanced preset has it, and full speed. The speeds are the other
  ports' (1/8 to 8x, faster than the Saturn too). Controls: a gamepad's Guide opens and closes the menu too, and Back
  alone no longer does (Start and Back together still do); held arrows repeat; the mouse works the menu. Hotkeys: P
  pauses (F4 still does), O steps a frame (F8 still does; O is the free camera's while that is on: `Game::lookOn`),
  F12 saves a screenshot. The shader choices are named "Scanlines: light" and so on.
- `.chd` disc images (MAME's compressed format: every track, the music's too, in one file), read with libchdr
  (`port/libchdr.cmake`, downloaded at its pinned commit and hash), by the game, the launcher's disc check, the
  custom soundtrack's other discs and the Android app. An `.iso` holds only the data track, so a game whose music is
  CD audio played none from one; a `.chd` keeps it in a single file.
- The launcher's Custom soundtrack row only for a game that has the feature: game.cfg's `custom_soundtrack = yes`
  (a game whose sources name its songs, `Game::songs`). Fighting Vipers, which has none, showed the row for nothing.
- A custom soundtrack (`port/soundtrack.h`, feature `custom_soundtrack`): the player's own music, or tracks of
  another disc image they have, played in place of the disc's audio tracks, through the sound chip's CD audio
  input. Files named after the game's songs (`Game::songs`, `songs.txt`, `--list-songs`) as Ogg Vorbis, FLAC,
  MP3 or WAV (single-file decoders in `port/decoders/`), `soundtrack.ini` for other names, loops, volumes and
  discs. `Game::songDiscs` maps another game's disc onto the songs it has: its disc image put in the folder is
  found by its product number or title and used as it is. `songs.txt` says what plays for each song. The
  launcher's Sound card has the folder, naming game.cfg's `soundtrack_discs`. The game's memory is the same with it as without. Save states are version 9 (the music's place).
- `SATRECOMP_LOG_MUSIC=1`: every track a game asks the CD library for, and from where, for naming its songs.
- The GPU renderer draws VDP1 double interlace (FBCR's DIE, on a double-density picture) at its height: the
  game's coordinates are in the picture's 448 lines, and every polygon is halved down into the framebuffer's
  224, as the hardware writes each field's lines at y / 2. Drawn unhalved, the picture came out twice as tall
  from its top (Fighters Megamix's winner close-up: the head at the bottom of the screen). The software
  renderer already did this.
- `shared::MusicCarriesOn()`: a game's option "Music carries on between rounds". With it on, the CD library's
  CdPlay asked for the tracks already playing lets them play on instead of starting them again (Sega AM2's
  fighting games ask for the stage's track at every round). Off by default, on in the Enhanced preset.
- Save unlocks (`Game::saveUnlocks`, for a game's "unlock everything" cheat): the native backup library gives
  the game its save file with fields of it raised (bits set, a count at least so much), and takes out what it
  added when the game writes the file, so that the file kept is the player's own and a count goes on from
  theirs. What was added is part of a save state.
- Sound effects in Sega AM2's fights: the shared replacement of the file system's Fread is taken out. It read
  at once, where the game waits in Fread with its interrupts running while the drive reads; Fighting Vipers
  and Fighters Megamix load their sound program and samples through it, and done at once, a fight's sound
  effects stopped after the first (a hiss in their place; the CD music went on). The game's own Fread reads
  through the CD drive, at its speed: loading before a fight takes about two seconds longer.
- `shared::WidenAm2PanelLimits`: in widescreen, the stages' panels (cages, fences, walls) of Sega AM2's engine
  reach the picture's edges (moved out of Fighting Vipers' sources, and with a wider margin: Fighters
  Megamix's fences are wider). The routines that list them are found from the address of each one's load of
  the limit.
- Fighters Megamix's opening movie plays, and skipping it works:
  - The CD drive goes on reading when sectors are taken out of a full buffer (it stopped for good before: a
    stream that read ahead until the buffer was full then waited for ever).
  - Each CPU's cache, as far as code a CPU keeps going round: when the other CPU overwrites the memory under
    a loop a CPU is spinning in, that CPU goes on running the loop (as its own cache would let it), the
    translated code and the interpreter alike (`SH2::recompFetchCode`). `--stats` counts it.
- `--dump-ram` also writes sound RAM (`PREFIXsound.bin`).
- A second game, Fighters Megamix, starts on the toolkit. What it needed:
  - `runtime/shared_lifts.h`: the replaced routines of Sega's libraries (the file system's Open, Start, Poll,
    Close and Fread (Fread since taken out); the CD library's CdPlay, CdSeek and GetCurStat; the peripheral library's SendCommand) and
    of Sega AM2's engine (LoadFile, ReadPads), moved out of Fighting Vipers' sources. They take every address
    they use from the routine's own code, so a game only registers each at its address
    (`shared::Register(shared::kGfsOpen, 0x06044D78)`). Fighting Vipers runs the same, state hash for hash.
    `Guest::PC()`. `SATRECOMP_PER_CHECK=1` (was `FV_PER_CHECK`).
  - The CD drive gives data sectors: read into its buffer while playing, counted (51), sized (52, 53),
    described (54), taken through the data port (61, 63; also at 0x25818000) and deleted (62, 63); it pauses
    with "play end" the moment the last sector asked for is in (as Ymir's does), and reports a subcode read
    with every periodic report, the drive stopped too. `SATRECOMP_CD_TRACE=1` on the own machine.
  - The SH-2's cache purge area (0x40000000-0x5FFFFFFF) takes writes without touching memory (they were
    written to work RAM: every sixteenth byte of a DMA buffer cleared).
  - The SCU offers the highest interrupt that is raised and not masked, also when a lower one was offered
    and not yet taken.
  - `fine_slices = lo-hi` in game.cfg: code during which the two CPUs always alternate in short slices.
- The Display page, for every game: **Scaling** (sharp, whole pixels, smooth), **Picture shape** (4:3, square
  pixels, fill), **Window size** (2x to 6x) and **Shader**: the picture through one of RetroArch's slang presets
  (CRT, CRT Lottes, CRT Royale, CRT Guest, CRT Light, four kinds of scanlines, xBRZ, ScaleFX, or your own) by
  librashader, at the Saturn's own resolution (`port/shading.h`, `tools/librashader.sh`, `tools/shaders.py`).
- A game's combined buttons (`combos` in game.cfg): several Saturn buttons at once, on the Controllers page.
- `Look()`: the right stick and I, J, K, L, U, O, for a game's free camera.
- The launcher shows the game's version (the game repository's `VERSION`) and, with `update_repo =
  owner/name` in `game.cfg`, updates itself from that repository's releases (recomp-common's updater:
  a release carries an `update-<system>.txt` manifest beside each download). Off unless a game names one.
- Fixed with recomp-common 0.5's menu: until the in-game menu was first opened, its speed was read from
  before the start of the port's list of speeds (the shared menu keeps -1 for "not chosen yet"), so
  run-ahead stayed off and the window's pacing and speed note were wrong. It is full speed now.
- recomp-common 0.5.0 and after (13de85a, and its PR #46: the Your files card says saves): portable mode (`portable.txt` beside the launcher keeps the
  player's folders in `user/` there; the game follows, as it is given its folders by the launcher), a
  launcher that fits a small window, Play at the top of the Game page, dark unless the system says light,
  a sidebar scrolled by a finger, a feature's choices that can be shortened for the in-game menu
  (`kFeatureMenuChoices`), and the in-game menu's Speed and Mute on a page of their own where a port says
  (`MenuPage::rows`). The online, collection and update parts are not used by the toolkit.
- Run-ahead (the port's `run_ahead` feature: off, 1 or 2 frames): the frames after each are run and
  shown, then the game is put back, so a press is seen a frame or two sooner and the game runs exactly
  as without it (state hashes the same frame for frame). `RunningAhead()` for a game's sources;
  `Game::noRunAhead`.
- Features with choices (`Feature::choices`, `FeatureValue`, `SetFeatureValue`; `--features NAME=N`).
- Training aids work only in a training session: a game marks them (`kFeatureTraining`,
  `TrainingAids`) and says when one is on (`Game::inTraining`); elsewhere they read as off, while the
  menu shows and `settings.ini` keeps the player's choice (`FeatureSetting`).
- Widescreen can be switched in the in-game menu (Display page; GPU renderer): the launcher's switch in
  `launcher.ini` follows it (`kFeatureFirstPage`), and the window takes the picture's shape.
- Fixed: the launcher took `.chd`, `.ccd` and `.mds` images, which the port cannot read (it reads a
  `.cue` with its `.bin` files, or an `.iso`); it now says so and asks for one of those.

## 0.2.0 (2026-10-13)

- recomp-common 0.4.0: the launcher works with a gamepad, or the arrow keys, alone, and has a
  "Muted" switch (the game is started with `--mute`).
- The in-game menu's buttons are the same whatever the game's are set to: the arrows, the d-pad and
  the left stick; Space, Enter and a gamepad's A choose; Backspace and B go back (leave a page,
  close the menu from the first). A "Sound" row switches the sound off and on; `--mute` starts with
  it off (the sound device is opened all the same, so that the row can switch it on).

## 0.1.0

The first public version: the toolkit as its first game, Fighting Vipers Recomp, uses it.

- The translator of SH-2 code to C++ (`tools/recomp.py`), with the block database and its recorder.
- The machine: two SH-2s with an interpreter for code that has no translation, the bus, the system
  control unit and system manager, video timing, the BIOS's services, saves in the console's format.
- The renderer (the VDP2's screens and the VDP1's commands; in software, and on SDL's GPU API at the
  window's resolution, with widescreen), the sound chip and its 68000.
- Routines of a game replaced by C++, readable rewrites and their checker; features and settings;
  save states; the in-game menu and the launcher the recomp ports share (recomp-common).
- A game's repository takes a copy with `tools/sync-toolkit.sh`, checked by `make check-toolkit`;
  `make SR=../satrecomp` builds a game against a clone.
- `make check` here, with no game: the audit, the stand-in game in `example/`, the sync script.
