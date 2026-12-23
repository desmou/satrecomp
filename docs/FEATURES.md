# Features: the menu, save states, run-ahead, cheats, training aids, widescreen

Things the port adds to a game. The toolkit has the mechanisms; what they act on in a particular game is
that game's knowledge, in its own sources (`games/<id>/src`).

## The in-game menu

The controls are the other ports' (recomp-common's `menu_sdl.h`). Esc, F1, Tab (unless a player has it), a gamepad's
Guide button, its left stick's click, or Start and Back (Select) held together open a menu over the game, and close
it from any page. The game stands still while it is open. The arrows, the d-pad, the left stick and the game's own
directions choose (held, they go on: `MenuRepeat`); Enter, Space or A change a row or go into a page; Backspace or B
go back a page; Left/Right change a row with several values (the slot, the speed) and leave a page. The mouse: over
a row chooses it, a click confirms, the right button goes back, the wheel goes up and down (`sdl::MouseEvent`, given
where each way of showing the picture puts it: the GPU's swapchain, the SDL renderer's output, the shader's
window). Buttons held as it closes do not reach the game until let go. Nothing but the menu's "Quit game" row (and
closing the window) ends the game: Esc does not.

The menu is in tabs (recomp-common's `menu_layout.h`, `layout::Tabbed`, which lays the pages out as `layout::Standard`
does as well). A row at the top has Back, Save state, Load state, Slot (1-9), Reset game, Quit game and Resume; the
tabs are Game, Display, Sound, Online, Training, Modes, Stage, Cheats and Capture, the same in every port (a tab with
nothing in it is hidden). Game has Speed, Mute, the Saturn's own rows (Set reset point, Go to reset point), the game's
options, Pictures and Reset all options; the game's head pages (Alternative modes, with Training mode under it) are
under Modes and Training. LB/RB (or Q/E) change tab, X (or Delete) puts an option back as the Enhanced preset has it
(`config.defaultValue`), and an option changed from that is marked. It opens on the tab and the row it was closed on.

The menu itself (its look, its rules, the pages made from the features) is the one the recomp ports share:
`recomp-common/menu.{h,cpp}` and `recomp-common/text.h` are a copy of the `recomp-common` repository's `src/`, made by
`tools/sync-common.sh` (which records the commit and the files' hashes in `recomp-common/COMMIT`) and never
changed here. `make check-common` fails if the copy is not what was recorded; `make check` and
`make check-rewrites` run it first. To change the menu, change recomp-common, run its tests, commit there,
then run `tools/sync-common.sh` here and commit the copy. `port/menu.{h,cpp}` is what is this toolkit's
about it: the first page's rows, the Saturn pad's buttons turned into the menu's six, the speeds, and the
games' features handed over.

Test hook: `--menu FRAME:KEYS[:shot.png]` opens it at that frame and presses (u d l r a s; b: Back; q and e: the tab before and after; x: an option's default), headless. A run that
chooses "Quit game" this way ends there.

**Pages.** A game may give the menu pages beyond its categories (`Game::pages`: a name, the page it is under, a
line saying what it is): those with no parent head the first page, in a group of their own, and the others are
reached from their parent's page, before its features. A category's features are on the page of its name. As in
the other ports: "Alternative modes" with "Training mode" under it and "Dummy" under that (Fighting Vipers).

**Reset all options.** Every feature back as the launcher's Enhanced preset has it (`ResetFeatures` in
`runtime/game.h`; settings.ini says `preset = enhanced` again, and launcher.ini's switches of the first page's
features follow), and the speed back to full; the note says "Every option is back as it first was."

**Reset game.** The menu's last group has Reset game above Quit and Resume: the port keeps a state taken before
the game's first frame and goes back to it, so the game starts again as when it was switched on. The save memory
is not part of a state, so the player's saves are as they were.

## Save states

The whole game as it is between two frames, to a file and back (`runtime/state.h`: every part describes its
state once, for writing and reading): the machine (memory, CPUs, interrupts and timers, video timing, the
CD drive's interface), the video registers, the sound chip and its CPU, the music player, the native BIOS,
and the game sources' own state (`Game::state` in `runtime/game.h`).

Keys: F5 saves to the slot, F9 loads it, F6/F7 the slot before and the next; or the menu. States are kept
beside the save memory (`state<N>.bin`). A state is read only by the build that wrote it.

After a load the dispatcher forgets where the CPUs were, and the GPU renderer starts its copy of the VDP1's
framebuffers empty (the sprites are back with the next frame drawn).

Check: `--state-save FRAME:path`, `--state-load FRAME:path` (several, with commas). A state saved in a
fight and loaded into a run that had gone on to something else gives the same state hashes as the original
run from there on (2,000 frames checked; the picture of the first frame after the load differs).

## Run-ahead

The port's own feature `run_ahead` (the menu's Game page and the launcher's Features page): Off, 1 frame or
2 frames. After each frame the next one or two are run on the controls as they are, and the picture of the
last is the one shown (with its readout); then everything is put back as it was after the frame, and the
frame's own sound is the one heard. The game runs exactly as without it; what a press does is seen a frame
or two sooner, which takes away as much of the input lag. It costs a frame's work again for each frame run
ahead.

What is put back (`Port::RunAhead`, `port/main.cpp`): what a save state holds; the renderer whole (a state
leaves out what goes from one frame to the next there: the frame being put together, the layers' pictures),
by keeping a copy of it; the GPU's copies of the VDP1's two framebuffers (`Gpu::KeepSprites`,
`PutSpritesBack`), which a state load would empty; and what the dispatcher keeps about where the CPUs are
(`KeepDispatcher`, `PutDispatcherBack` in `runtime/recomp.h`), which a state load forgets. While frames are
run ahead `RunningAhead()` is set: no sound goes out, and a game's sources leave alone what is not part of
their save state (a file they write, a recording kept across states). Not done while the game is stopped
and gone on a frame at a time, nor slowed, nor when the game says not (`Game::noRunAhead`). The save memory
is not part of states: a game that saves in a frame run ahead writes what it would have a frame or two
later anyway.

Checked (Fighting Vipers, `movies/own_auto_7`, 6,000 frames): the state hashes (memory, CPUs, picture,
sound) frame by frame are the same with it off, on 1 and on 2, in software and on the GPU in widescreen;
the picture shown after frame N with run-ahead on is, byte for byte, that of frame N+1 (or N+2) with it
off. Speed on an Apple silicon Mac, no window, picture not read back, 1920 x 1080 widescreen: 250 frames a
second off, 100 with 1 frame, 74 with 2. (On the Steam Deck, which does 71 to 95 off, it would not keep up.)

## For practice: the reset point, pausing, speed

- **The reset point** is a state kept in memory (not a slot's file) to go back to at a press: F2 sets it, F3
  goes back to it; on a gamepad the right stick's click does both (the first click sets it); or the menu.
  Check: `--reset-test SET:GO`; with nothing pressed, the 98 frames after going back gave the same state
  hashes as those after it was set.
- **P** (or F4) stops the game and lets it go on; **O** (or F8) goes on one frame (and stops it if it was
  running). P and O are the game's when a player has given them to it; while a game's free camera is on
  (`Game::lookOn`) O is its key (farther) and F8 alone steps.
- **Speed**: the other ports' speeds, 1/8 to 8x (`layout::Speeds`; the - and = keys, or the Game page). The
  frontend runs the game's frames as `Menu::Rate` says, frames in ticks of the Saturn's field rate: slowed, one
  every so many; faster, several before the picture is shown. There is no sound off full speed.
- **F12** saves the picture as shown (but the menu) to `screenshots/` beside settings.ini, named after the game and
  the time.

A note at the top of the picture says what was done, or that the game is stopped or slowed.

### Trying the window's own parts with nothing shown

Pausing, the frame step, the speed, the keys and the GPU's readout only exist in the window's loop
(`port/frontend_sdl.cpp`). Three aids run that loop as it is, with a real window and a real GPU device, and
nothing on the screen:

- `SATRECOMP_WINDOW_HIDDEN=1`: the window is made but not shown, and the program stays in the background
  (run with `--mute`).
- `SATRECOMP_WINDOW_KEYS=PASS:KEY,...`: on that pass of the loop the key goes down as if from the keyboard
  (`F1` to `F12`, `ESC`, `MINUS`, `EQUALS`, `P`, `O`: it is put into SDL's queue and taken by the same code as a
  real press); `MOUSE=XxY`, `CLICK=XxY`, `RIGHT=XxY` move the mouse there (the window's points) and press its left
  or right button; `SHOT=path` saves the picture as last shown (the menu's, while it is open); `QUIT` ends the run.
- `SATRECOMP_WINDOW_LOG=1`: a line whenever the game stops or goes on, the menu opens, or the speed, the
  slot or the note changes, and every 60 frames, each with the time.
- `SATRECOMP_CRT_LOOK=1`: the window drawn as on a CRT's mode (the picture filling it, the menu compact and on
  the Saturn's own pixels: Arcade monitor, below), with no CRT, for `SHOT`.

What was tried this way (2026-10-12), with the GPU renderer and a movie playing:

- Speed: 60 frames take 1003 ms at 100%, 2005 ms at 50% and 3978 ms at 25%; `-` and `=` step through
  them and the note says so. (This found that the keys did nothing until the menu had been opened once:
  the shared menu only learnt its speeds when opened. `port/menu.cpp` now tells it sooner.)
- F4 stops the game (the frame count stands for as long as it is stopped) and lets it go on; F8 goes on
  exactly one frame a press, and stops a running game.
- F2 and F3 (the notes `RESET POINT SET`, `RESET`), F6 and F7 (the slot goes 1, 2, 3, 2), F5 (the slot's
  file is written beside the save memory) and F9 (read back with no complaint).
- Esc opens the menu, also over a stopped game, and closes it; the game is as it was.
- The readout as the GPU blends it, in a widescreen window, in a fight with the training readouts on
  (and the note alone in a 4:3 one): the lines, the circles over the fighters and the hit view are where the screenshots with
  no window have them. (This found that a note did not appear over a stopped game when a readout was
  already on the picture: the GPU blended the readout once for each picture drawn, and a stopped game
  draws none. `video/gpu.cpp` now keeps the picture from before the readout while one shows, and puts the
  changed readout onto that.) The same with the software renderer's window.

What these cannot tell, and still wants a person at the keyboard: that the operating system's key presses
arrive as these do (and what holding a key down does); a gamepad's buttons (Back, Start with Back, the
sticks' clicks); the picture as the display shows it, as against what the GPU was given (the menu over the
GPU's picture is not in these shots); full screen (F11); sound, and its silence in slow motion; and how
any of it feels to play.

## Features and cheats

A game's sources declare optional features (`runtime/game.h`: name, category, title, description; a flag
for those of a category of which only one may be on; and for a choice of several things, their names, the
first meaning off: `FeatureValue` gives which). `--list-features` prints them for the launcher's Features
page, which writes the player's choices to `settings.ini`; the game reads that (`--settings PATH`) and
`--features A,B` (`-A`: off; `A=2`: a choice's third). The menu switches them too and writes the file as the
launcher would.

**Training aids.** A game marks the features that are training aids (`kFeatureTraining`, or `TrainingAids`)
and says when a training session is on (`Game::inTraining`). Outside one an aid reads as off (`FeatureOn`,
`FeatureValue`), so a readout or a dummy left on does nothing in the game's other modes; the menu still
shows, and `settings.ini` still keeps, what the player chose (`FeatureSetting`).

**Save unlocks.** `Game::saveUnlocks` names a cheat, the game's save file and fields of it: with the cheat on,
the backup library gives the game the file with those fields raised (bits set, or a count at least a value)
and takes out again what it added when the game writes it, so the file kept stays the player's own. A field
may name a second feature it needs on too (`SaveField::needs`): Fighting Vipers raises Pepsiman's bit only
while he is in.

**A second disc.** A game may read files from a second disc of the same game that the player has too
(`--extra-disc PATH`): the game's file loading (`ReadDiscFile`) takes a file from the first disc, and from
the second only when the first has none of that name. `game.cfg`'s `extra_disc_product` (the product number
in its header) and `extra_disc_name` let the launcher find it beside the player's disc (in the same folder, or
a folder in it), say so under the disc, and start the game with it. Only read, like the first. Fighting
Vipers takes Pepsiman from its Japanese release this way.

**A game on several discs.** The player gives each disc they have with `--disc PATH`, once for each, the first in
the drive at power on (`--other-disc PATH` gives one too, after those; a disc that cannot be read, or one given
twice, is left out with a word on stderr). Each is known by its header's `CD-n/m` and named as `game.cfg`'s
`discs` names them (`discs = Disc 0, Disc 1, Disc 2, Disc 3`; or a number, `discs = 2`: Disc 1 and Disc 2). The
drive holds one at a time, and the game's files, sectors and CD tracks are read from the one in it. Changing a
disc is done as on a Saturn: the drive's tray opens (the drive says so, and that the disc changed), the other disc
goes in, and a second later the tray closes and the drive reads it. A game that goes to the BIOS's CD player then
(`SYS_EXECDMP`, 0x0600026C, as many do, and as a game does on a soft reset) is left there until the drive has a disc
in, which is then started as at power on. A game asks for a disc in one of two ways, by its sources:
`Game::wantedDisc` (the disc it asks for now, by number: after each frame the port changes to it when the player
gave it, and says which disc is needed when not), for a game that waits for the tray while it runs, as Enemy Zero
does; or `AskForDisc(n)` (`runtime/lift.h`), for a game whose "insert disc 2" screen is answered by putting the
disc in and starting the console again from it at the end of the frame, as Deep Fear's is. `DiscInDrive()`,
`DiscsGiven()` and `ChangeDisc()` (`runtime/game.h`) are for a game's sources too. The menu's Game tab has a
**Change disc** page, a row for each disc given that is not in the drive; Reset game starts the disc in the drive;
a save state holds which disc was in by its number, so it loads whatever order the discs are given in (and is
refused when the game was not given that disc). The launcher looks for the game's other discs beside the one the
player chose (in its folder, a folder in it, or one beside it: the same product number, another `CD-n/m`) and
starts the game with them all. Deep Fear's two discs and Enemy Zero's four work this way.

**Data of the game's own sources in place of the disc's.** A game that reads through the CD drive (satrecomp's
own machine) can give the drive other bytes for a file than the disc has, of the same size, by
`SetDiscSectorFilter` (`runtime/lift.h`): it is handed every data sector the drive reads, by frame address, and may
rewrite it. The game then loads that data by its own file loading, timing and all. Mega Man 8 puts its scenes'
voices from the player's Japanese disc into its sound banks this way.

**A custom soundtrack.** The port's feature `custom_soundtrack` (the menu's Sound page; on in the Enhanced
preset), for a game whose sources name its music (`Game::songs`: each audio track's name, as `vf2_akira`): the
player's own music plays in place of the disc's tracks (`port/soundtrack.h`). It comes from a folder (the
launcher's game page chooses it, `--soundtrack DIR`; none: `soundtrack` beside `settings.ini`), one file a song,
named after the song or its track's number, as Ogg Vorbis, FLAC, MP3 or WAV; the game writes the names into the
folder as `songs.txt` (`--list-songs` prints them). `soundtrack.ini` there can name a file for a song, its loop,
its volume, or a track of another disc image the player has (`disc = ...`, `track = N`). A game may list other
discs with some of its music (`Game::songDiscs`: a disc's product number, or its title where every release has
the same tracks, and which of its tracks are which of the game's): such a disc image put in the folder (its .chd or .cue,
or a folder with it) is found and used with nothing more. `songs.txt`, written at every start, says how, which
discs were found, and what plays for each song; game.cfg's `soundtrack_discs` names the discs on the launcher's
row, which shows only for a game whose game.cfg says `custom_soundtrack = yes` (one with `Game::songs`). Fighters Megamix takes the Vipers' and Virtua Fighter 2's stage music, full length, from their discs this
way.

The music goes where the disc's would, into the sound chip's CD audio input (`runtime/music.h`, `Replacement`),
so the game's volume, fades and effects apply to it. The game sees its own track play as before (its length,
where it is), and its memory stays the same as without it, so save states, run-ahead and the checks are not
touched; only the sound differs. A song repeats when the game repeats its track and is played once when the
game plays it once, and a song longer than the track plays on to its end unless the game asks for other music
first. A file is read on a thread of its own from the moment its song is asked for (the samples of the last
three songs kept in memory), changed to the CD's rate on the way.
**Export pictures.** A game that sets `Game::exportPictures` hands the toolkit its pictures (in the Saturn's 16-bit
colour, or files that are pictures already), and the menu gets a Pictures page under Game (on the first page for a
game with no Game page) with two commands: Export pictures writes them as PNG files, exactly as the Saturn
shows them (`port/png_write.h`; files that are pictures already are written as they are), to `pictures/` in the
player's folder (where settings.ini is: the launcher's YOUR FILES), saying in its description where and, when done, how many; Show pictures
folder opens that folder in the file manager. `--export-pictures FRAME[:FOLDER]` does the same in a test. A game
reaches both discs' files for them through `DiscFileNames`, `ReadDiscFile` and `ReadExtraDiscFile` (the second
disc's own copy of a file both have).

**Widescreen in the menu.** The port's feature `widescreen` (the menu's Display page; GPU renderer only)
switches the wide picture while playing, from the next frame. Its switch is the launcher's own (on its
first page, so it is left out of `--list-features`: `kFeatureFirstPage`), which says at every start
whether it is on (`--widescreen`); changing it in the menu writes `launcher.ini`'s switch too, or the
launcher would turn it back at the next start. A window (not full screen or maximized) takes the picture's
shape when it changes, and opens in it.

Fighting Vipers (`games/fighting_vipers/src/cheats.cpp`): No damage (player 1's gauge does not go down),
the same for player 2, One-hit knockouts (player 2's first hit taken empties the gauge), Infinite time (the
round's clock stands still). Each is a few lines in the game's rule it changes, in the routines rewritten
as readable code (`games/fighting_vipers/src/fight.cpp`, [READABLE.md](READABLE.md)).

Fighting Vipers' other features hang on the same rewritten routines. All of them but Quick rounds and
Armour are training aids: they work in the game's own TRAINING MODE (its main menu; the game's mode 5) and
nowhere else.

- **Quick rounds** (`round.cpp`, `QuickWait`): the waits of a round are counts the game takes down; they are
  cut to 40 frames before a round (192 before the first and 96 before the others, as the game has it), 20
  before "Fight!" (42), 45 after the round (96) and 60 while the winner is shown (up to 320). From the
  round's set-up to the fight: 67 frames in place of 238.
- **Damage readout** (`training.cpp`): by each gauge, what the last hit took off it, and for a combo the
  number of hits and what they took together. `TakeDamage` reports each hit. A combo is hits between
  which the fighter hit could not act: its state never lost the busy bit (the same bit the frame data
  goes by). Punches 24 frames apart against a standing dummy are single hits (it could have guarded the
  second); the two that still land on the dummy that guards after a hit count as two.
- **Input display** (`training.cpp`): down each side, each fighter's last ten inputs, the newest at the top,
  each with the frames it was held, in number pad notation for a fighter facing right (6 forward, 4 back,
  2 down, 8 up, 5 nothing), then G, P, K for guard, punch, kick. The rewritten input step reports each
  frame's input as it goes into the game's history. The game's own play is shown the same way.
- **Gauges refill** (`training.cpp`): a gauge is whole again 90 frames of the fight after its fighter was
  last hit. (The training mode's fight takes nothing off a gauge: what a hit is worth is reported to the
  readouts all the same, as the game's own DAMAGE display has it.)

- **Frame data** (`training.cpp`): after a move hits or is guarded, by the gauge of whoever did it: the frame
  of the move it hit on, and how many frames sooner (+) or later (-) than the other its fighter can act
  again (`HITS ON 9  HIT +0`, `HITS ON 13  GUARD -1`). A fighter can act again when the "busy" bit of its
  state goes (`fv.h`, `fighter::kBusy`); that this is the frame was tried with a dummy pressing punch out of
  being hit. Knockdowns and the like (a second or more apart) are not shown. The frame hit on can be one
  out: being hit and guarding do not start on the same frame after contact. A throw is shown the same way
  once both can act again: `GRAB 1  DMG ON 75  +112` (the grab came on the frame after the buttons were
  read, the damage on the 75th frame of the throw, and the thrower can act 112 frames before the other),
  or `GRAB 1  ESCAPED  +7` when the thrown fighter struggled free.
- **Move data** (`training.cpp`): by the gauge of whoever attacked, the last attack: `MOVE 25F HIGH` (the
  move's number in the game, and its level: HIGH misses a crouching fighter, MID hits a crouching guard,
  LOW hits a standing guard, MID+ as MID but a crouching guard takes all of it, GROUND hits a fighter lying
  down), `START 9 ACT 1 REC 14` (the frame it first hits on, the frames it can hit for, the frames after
  those until its fighter can act), `DMG 9  ARMOUR 12` (off the other's gauge, onto its armour's damage),
  and `HIT +0  GUARD -2` once each has been seen (`HIT DOWN`: it knocks down). The frames are counted from
  the fighter's state as the move is done, the level and the rest read from the move's own data; a throw
  has `THROW 015` and `FREE AFTER 59`. Every attack done is kept in a table by character and move for as
  long as the game runs, and written half a second after it changes to `moves-<character>.csv` in the folder of
  `settings.ini` (grace, bahn; the other characters by number until their numbers are known): move, kind,
  level, power, the data's own frames (hits from, hits until, free from, length), start, active, recovery,
  damage, armour damage, on hit, on guard, knocks down, times seen. The damage is the most seen and the
  advantages the last seen, and both depend on the other's armour (Grace's punch: 9 and +0 on Bahn's
  armour, 18 and +5 with it off), so a table to set against a published one wants one armour setting
  throughout. Seen with Grace against Bahn, armour on: punch
  9 / 1 / 14, 0 on hit and -2 on guard; kick 12 / 4 / 26, +2 and -1; down and kick, low, 19 / 1 / 35, 0 on
  hit and -10 guarded crouching.
- **Throw range** (`training.cpp`): on the ground before each fighter, dots along the reach of its throw (an
  arc 30 degrees to each side of the way it faces, at the distance the game asks: 1.7 m, 1.6 m from a
  crouching fighter, 1.4 m from behind), lit while the game itself has the throw as possible; in the hit
  view, the same along the ground. And a line each: `THROW 1.07/1.70 OK` (how far apart, the reach, and
  the verdict: OK; FAR; TURNED, one of the two does not face as a throw wants; NO, the other cannot be
  thrown as it is: attacking, hit, down or in the air; WAIT, a hit or a guard was within the last 14
  frames). The verdict is the game's own (the bits its code tests when guard and punch are pressed), the
  rest says why. While a fighter is being thrown its line is `STRUGGLE 12 OF 19`: the presses the game has
  counted, and how many break the throw.
- **Dummy struggles in throws** (`training.cpp`): thrown, the opponent presses the buttons every other frame.
  That is the game's way out of a throw (19 presses in the 52 frames of being thrown by guard and punch):
  the dummy breaks free unhurt, so a throw is only kept by what the player does after it.
- **Hit overlay** (`training.cpp`): the same balls as the hit view below, laid over the fighters: projected
  with the game's own view matrix (taken where the fighters are about to be drawn) and its perspective.
  The balls are the hit task's, worked out before the fighters move, so in fast motion they are a frame
  behind the picture.
- **Hit view** (`training.cpp`): a panel with what the game tests for hits, seen from the side of the line
  between the fighters: each body as the game has it, 22 balls. Outlined: parts that can be hit (grey:
  not now); red: the parts the fighter's move attacks with (the game doubles their size); yellow: parts an
  attack is touching. The balls, their sizes and the hit task's tables are the game's own (`fv.h`, `hit`).
  It shows depth-independent overlap that the overlay cannot.
- **Armour readout** (`training.cpp`): by each gauge, what is left of the upper and the lower armour (its
  strength less the damage it has taken), or OFF.
- **Armour** (`training.cpp`; one of them at a time): the armour stays on (it takes no damage, and armour
  that is off is put back); or the opponent has none; or nobody has. Armour is changed the way the game
  does it when armour is knocked off: the flags in the fighter's record, the fighter's model by the game's
  own routine, the weight and the armoured parts of the body worked out anew. The game's display follows
  by itself when armour goes; when it is put back the display is drawn anew by the game's set-up routine
  (after which "PRESS START BUTTON" is missing until the game next draws it).
- **Dummy** (`training.cpp`; one of them at a time): the opponent stands, crouches, guards (standing, low,
  standing or low by chance, chosen anew as each attack begins; or for a second after each hit it takes, to
  see what is a true combo; or guards and counters as soon as it can after guarding or being hit, to see
  what is safe) or jumps instead of fighting; or **record**: your pad plays the opponent while your own fighter stands, and up to ten
  seconds of it are kept (switching it on starts anew; the readout shows `REC` and the time; the recording
  is not part of states, so the reset point leaves it alone); or **replay**:
  the opponent does what was recorded, over and over. The dummy is the opponent of whoever plays (player 2
  when both do). Its input is put in where a player's input for the frame is taken (`fightinput.cpp`,
  `PlayerInput`, one of the rewritten routines), over what the pad or the game's own play gave. The
  recording holds left and right as
  towards and away from the other fighter. Checked: a player walking in and punching takes gauge off the
  standing dummy with every punch and none off the guarding one.

- **Dummy counter** (`training.cpp`; one of them at a time): what the dummy that guards and counters answers
  with: a punch if none is on; a kick; a low kick (down and kick); a throw (guard and punch: within the 14
  frames after a hit or a guard the game allows no throw, and the same buttons are an attack); or the
  recording, played once from its start on the first frame the dummy can act. Seen against Grace's punch:
  Bahn's punch, kick, low kick and guard-and-punch attack each come out on the first frame he can act.
- **Dummy wake-up** (`training.cpp`; one of them at a time, with any dummy or with the game's own play): what
  the opponent does on the first frame it can act after being down: guards, punches, kicks, kicks low,
  presses guard and punch, or does the recording from its start. It goes with the recovery chosen below (a
  dummy that rolls back and then punches). Seen after a throw: each comes out the frame after the fighter
  is up; with "lands on its feet" that frame is still in the air, and the kick is a jumping one.
- **Dummy recovery** (`training.cpp`; one of them at a time, with any dummy or with the game's own play): what
  the opponent does when it is knocked down. With none on it lies there as long as the game lets it (86
  frames, then 36 to get up). **Lands on its feet**: the buttons pressed from the hit, while still in the
  air. **Gets up fast**: the buttons pressed once it is down (up after 16 frames, by a quick way of its
  own). **Rolls back / forward / aside**: the direction held (up after 46, rolling). **Gets up kicking**,
  **kicking low**: kick, or down and kick, pressed again and again. Each was tried on a fighter the game
  knocks down, and the move it gets up with and the frames are as when the same buttons come from a pad.
  **At random**: one of these or nothing, by chance as it goes down.
- **At random**, the dummy's other choices: **wake-up** at random (one of those above, or nothing, by chance
  as it gets up; seen after 20 knockdowns: low kicks, kicks, throws and punches where "kicks" kicked every
  time); **Dummy struggles in throws** is Off, Always or At random (in a throw in two, by chance as the
  throw begins); and **Dummy answers now and then**: its counter and its wake-up only one time in two, by
  chance (seen: 21 counters of 21 attacks without it, 17 of 27 with it).
- **Move log** (`training.cpp`): every attack done, a line of `frame_data.csv` beside the settings, once
  what came of it is known (or a second after it was over, or when another attack takes its place): the
  player, the character, what was pressed for it (the input as a button was last pressed, in number pad
  notation), the move, its kind and level, start, active and recovery as the readout counts them, the
  result (hit, guard, knockdown, throw, escaped; nothing: it met nothing), the advantage, and the damage
  to the gauge and to the armour. Grace's punch on a guarding Grace: `1,grace,P,25F,attack,HIGH,9,1,14,guard,-2,0,18`.

There is no stun readout: the game keeps no stun or dizzy value (games/fighting_vipers/PROGRESS.md says
what was looked at).

## The readout

`SATRECOMP_HUD_LOG=1` prints the readout's lines whenever they change, so that a test with no window can
read them.

Text over the picture while the game plays (`runtime/game.h`: `SetHud` with lines placed by parts of the
picture's width and height), a diagram of circles on a panel (`SetHudDiagram`), and circles straight over
the picture (`SetHudCircles`). The port draws it all with alpha (`port/hud.*`): onto the picture itself with the software
renderer; with the GPU renderer as one picture of at most 720 lines that the GPU blends over its output
(`Gpu::SetHudLayer`), which screenshots show as the window does.

## Widescreen

The launcher's switch (`--widescreen`), or the menu's Display page while playing (above). See docs/VIDEO.md. What of a game's 2D display belongs at the picture's edges is the game's knowledge too
(`Game::wideSplits`; Fighting Vipers: `games/fighting_vipers/src/widescreen.cpp`, the gauges and names move
out to the edges, the timer and messages stay in the middle). A game says frame by frame whether its splits
apply (`Game::wideSplitsOn`): the same rows of the same layer hold other screens too (Fighting Vipers' character
select, its training display), which the splits would cut apart. A screen with a 3D floor that is laid out for
4:3 alone (a scene in a frame of the game's own, with what the scroll screens hold beyond it) keeps to the
hardware's picture, black at the sides, when the game says so frame by frame (`Game::pillarbox`; Fighting Vipers'
staff roll). The other way round, a screen with no 3D floor is shown wide when the game says so frame by frame
(`Game::wideScene`): for a game whose sources fill what the sides then show.

A game that cannot be shown wider at all says so in its `game.cfg`, `widescreen = no`: one whose scenes are
pictures drawn beforehand, no wider than the hardware's picture, so that the sides would have nothing of the
scene. The port then offers no widescreen row, `--widescreen` gives a 4:3 picture (and says so), and the launcher
shows no widescreen switch. A game can offer the switch all the same and keep every frame at 4:3 with black at the
sides (`Game::pillarbox`; Deep Fear, whose rooms are pictures 336 dots across for a picture of 320); its own words
for the menu's row then say what the player will see (`Game::wideHelp`, in place of the toolkit's "more at the
sides").

## The settings, as the recomp launchers name and group them

Every setting is in three places with the same name, choices and default, all three reading and writing the same
key of `settings.ini`: the in-game menu, the game's launcher and RecompLauncher (the shared launcher's
`docs/SETTINGS.md`). `port/main.cpp` registers the port's features as ever; `port/settings_standard.cpp` then puts each
on its tab, Gameplay, Controls, Display, Graphics, Audio, Interface or Accessibility (its category), with the
standard's names and choices, and the menu shows those tabs in that order (`port/menu.cpp`). A `settings.ini` from
before is read once into today's keys as the game starts (`MoveOldSettings`): `display_scaling`, `display_shape`,
`display_shader` and `display_borderless` are emptied.

- **Window mode** (`window_mode`; Display): Windowed, Fullscreen, or Borderless, a window with no edges as large as
  the screen (recomp-common's `borderless.h`), for overlays, recorders and RTX HDR. F11 and Alt+Enter switch between
  a window and the full screen it was last, and keep it. `--fullscreen` opens it full screen for one run.
- **Window size** (`window_size`; Display): 3x 240 lines, or 2x to 6x (`--scale` still wins). Shown 2x to 6x; kept
  numbered as before (3x is 0). Used when the game next starts.
- **Scaling mode** (`scaling_mode`; Display): Fit, as large as fits; Whole pixels, as tall as a whole number of the
  Saturn's lines fits (a field's, for an interlaced picture), with a border round it; Stretch, the whole window.
  `FitPicture` and `Gpu::SetFit` in `video/gpu.h`; the software renderer fits its picture the same way.
- **Aspect ratio** (`widescreen`; Display): Original (4:3), Widescreen (16:9), or Square pixels (352 x 224 is 11:7).
- **VSync** (`display_vsync`; GPU renderer; Display): Off, each picture shown at once (it can tear);
  On, the newest picture at the screen's next refresh (mailbox), where the display offers that. The port paces the
  frames either way, so the game's speed does not change. Synced to the screen on a CRT and with smooth motion's own
  rate whatever this says. Changed in the menu, from the next picture.
- **Scaling filter** (`scaling_filter`; Graphics): Sharp; Smooth, with high resolution off the Saturn's picture drawn
  at its own size times the fixed resolution and softened up (not with Whole pixels); or one of the shaders below
  (`display_shader`'s presets, in its order, after these two).
- **Rumble** (`rumble`; Controls): Off, Low, Medium or High (0 is High, the old On; 1 Off, 2 Low, 3 Medium).
- **Run-ahead**, **Controller** and **Touch controls** are on Controls, **FPS counter** on Interface, **Custom
  soundtrack** on Audio, **Mesh as transparency** on Graphics.
- The shaders (`scaling_filter` from 2):
  the picture through one of RetroArch's slang presets, by
  [librashader](https://github.com/SnowflakePowered/librashader) (`port/shading.h`, the same code as cps2recomp's).
  librashader is a library beside the game (`librashader.dylib` in a macOS app's Frameworks, `.so` and `.dll`
  beside the program), opened only when a shader is chosen; the presets are in `shaders/` beside the program (in a
  macOS app, Resources). `tools/librashader.sh` builds both into the game repository's `build/deps` (Rust; the
  release scripts call it); `SATRECOMP_SHADERS=folder` points at other presets and `--shader FILE` takes one
  preset whatever the page says. A shaded window is an OpenGL window: the GPU draws the picture without a window
  at the Saturn's own size (`Gpu::SetNative`), reads it back with the readout over it, and librashader draws it to
  the window; the menu goes over it unshaded. Switching a shader on or off in the menu makes the window again.
  Without a shader nothing is read back and nothing changes.
- **Frame rate** (`smooth_motion`; Display; GPU renderer, no shader; only for a game whose sources set
  `Game::smoothMotion`): for a screen of 120 Hz or more, one to three pictures in between each two of the game's
  frames, with what has moved put part of the way back, and what moves at a steady speed shown between dots so
  that every picture is an even step (docs/VIDEO.md, In-between pictures). The game runs as ever; the pictures
  of a frame go up before the frame's own, so the frame is seen half its time later.
  Where the screen's rate is the game's times the pictures of a frame, within a hundredth (120 Hz for one in
  between), the screen sets the pace: the game runs as much faster or slower as the rates differ (0.4% at
  120 Hz) and the sound with it. On Windows each picture goes up at the refresh the compositor tells of
  (`DwmFlush`), so none waits behind another; where there is no such call, or its refreshes are not that
  screen's, the pictures wait in the GPU's queue, which holds about four, each as many refreshes late. On a
  screen of another rate the pictures go up by the clock, evenly apart, and tear or not as that screen has it.
  A readout or the menu on the picture, a pause and a speed other than full leave the in-between pictures out.
  A game whose sources set `Game::betweenRuns` instead (a 3D game that makes a picture every other frame) gets
  pictures in between drawn by the game itself with the camera part of the way (or each thing it draws: the
  game's sources say, and `Game::betweenRunsAbout` describes it): Off, 60 or 120 a second (docs/VIDEO.md, Drawn
  by the game itself). Its newest picture is seen a frame later, each picture in between costs
  about two frames' work again (the frames that made the picture, run again), and it is not offered with
  run-ahead at the same time: run-ahead on, it is off. In time with the screen, a picture's runs are made
  after the frame's first picture has gone up, so that their work and the frame's own fall in different
  refreshes (`Port::BetweenRunsNow`).
  On a machine whose frames do not go a whole number of times into 60 or 120 (a PAL game, game.cfg's
  `video = pal`: 50 frames a second), the pictures go up at the rate's own ticks instead
  (`Port::SmoothTicksPerFrame`, `SmoothTicks`): at 60, 1 or 2 in a frame, at 120, 2 or 3. Each is drawn by the
  game at its tick's moment, as far from the picture before to the new one as the tick is into the frames the
  new picture is on display for (from the swap that shows it, `Gpu::DrawnSwapDelay`), so the moments go evenly
  with the ticks whatever the two rates are; the frames' own pictures are not shown while those are. Its newest
  picture is seen as many frames later as made it (two for a game of 25 pictures a second), and each tick costs
  a run of those frames. On a screen of the rate chosen (within a hundredth) it keeps time with the screen as
  above: the game at the screen's rate over the one chosen, 100% at 60.00 Hz and 99.9% at 59.94 Hz.
  For tests: `SATRECOMP_PRESENT_LOG=1` says every 600 pictures how far apart they went up;
  `SATRECOMP_SPEED_LOG=1` says every 10 seconds how fast the game runs, and every 300 pictures how long a
  picture's in-between runs took;
  `SATRECOMP_PRESENT_BURST=1` puts twelve up running, once, and says how long each took (those that took no
  time found the queue empty); `SATRECOMP_NO_REFRESH_WAIT=1` uses the queue on Windows too;
  `SATRECOMP_SCREEN_RATE=N` takes the screen's rate as given.
- **Mesh as transparency** (`mesh_transparency`; GPU renderer; off by default): a polygon or sprite drawn as mesh
  (the VDP1 draws it on every other pixel, a checkerboard that a television of the time blurred: shadows, glass,
  effects) drawn whole at half strength over what is behind it. The VDP1's framebuffers as the GPU draws them have
  a second channel for it: a mesh quad goes into that alone, the framebuffer's own value left under it, and a quad
  drawn after it over the same pixel clears it; the picture is put together once with each and the two mixed half
  and half (`video/gpu.h`, `SetMeshBlend`). The game's own framebuffer, as the software renderer and the game see
  it, is not changed. Off, the second channel stays empty and the picture is as before.

`SATRECOMP_WINDOW_KEYS` takes `FEATURE=name=value` too (as the menu would set it), and `SHOT=` of a shaded window
is what the preset drew. With `SATRECOMP_TOUCH_MOUSE=1` the left mouse button is a finger (the touch controls are
on), and `DOWN=XxY`, `DRAG=XxY` and `UP=XxY` move it (the window's points), `EDITTOUCH` starts the layout editor
(as the menu's Edit touch layout) and `TOUCHSHOT=path` writes the touch controls' picture alone over grey.

## Arcade monitor

A CRT of 15 kHz, as cps2recomp has it (recomp-common's `arcade_screen.h`, `arcade_sdl.h` and `crt_picture.h`;
`port/frontend_sdl.cpp`). Two settings on the Display tab, used when the game next starts (the menu
says so), so a mode the monitor can't take is never switched to while playing. Not on Android.

- **CRT output** (`crt_output`): Off, TV or Arcade monitor (Switchres's `generic_15` or `arcade_15` ranges). On: the
  window opens on the CRT and goes full screen there, even with full screen off. On Windows Switchres makes a super
  resolution, 2560 x 240, at the Saturn's own rate as the game starts and switches the CRT to it (the desktop's mode
  comes back at the end); elsewhere, or where it can't, a mode the system lists (2560 or more x 240, else 320 x 240,
  within 5 Hz), else the desktop as it is, the picture fitted as the Display page says.
- **CRT screen** (`crt_display`): Auto (the screen whose desktop has 576 lines or fewer, else the main one), or the
  main, second, third or fourth.
- **CRT picture** (the last row of the menu's Display tab; only on a mode Switchres made): a test grid in place of the
  game, its size and place on the CRT changed with the d-pad, the shoulders (or the arrows, Q and E), X / Delete puts
  it back, A / Enter keeps it, B / Esc goes back. Kept for every recomp port on the computer (recomp's `crt.ini`).

The mode is always 240 lines, whatever the picture's, as a Saturn's signal is: its frame is 263 lines at 15.7 kHz in
every mode, and a picture of 224 lines is that many of them in the middle (`video/gpu.h`'s `kShapeCrt`: the mode's
columns all the picture's, its lines one for one). A high-resolution or interlaced picture (640 or 704 columns, 448 or
480 lines) goes on the same lines, a field's worth: the CRT's mode never changes with the picture's, which on a real CRT
would be a second of a dark screen each time. Its rate is a frame of 263 lines at the dot clock's line rate
(`Machine::LineRate`: 59.826 Hz with 352 dots a line, 59.763 with 320); a game that changes its dot clock has the mode
made again (`ArcadeScreen::SetBoard`; the new rate kept half a second first, as the display's registers can take a
frame to follow the clock, and never in the game's first five seconds, which begin at the reset's 320 dots: the first
mode is made at the 352 dots' rate, which both games take at once). Fighters Megamix's opening movie is in 320 dots, so
its mode is made again as the movie starts and as it ends. On the CRT's mode the frames are synced to the screen (VSync on; one frame a
refresh, with the frame delay where the system says when it refreshes: the log's "sync to the screen" line), so an
interlaced picture, whose fields come at 59.94 Hz, runs 0.2% slower there. The menu is compact and drawn on the
Saturn's own pixels (320 or 352 across), which the mode stretches as it does the game's. Turn Widescreen off with it.
Elsewhere the frames are paced at the Saturn's rate as the picture is now (`Port::ScreenMode`: 59.83, or 59.94 a
second interlaced).

The log says what it chose: `crt: output ...` as the window opens, then recomp-common's `full screen: ...` lines (the
mode found or made, or why none was).

## Combined buttons

A game's `game.cfg` can name buttons pressed together (`combos = bc Punch + kick | abc Guard + punch + kick`: the
Saturn buttons run together, then a title). They are actions of their own on the launcher's Controllers page and
in `settings.ini` (`port/bindings.h`, `ParseCombos`), with no key or button until the player gives them one; held,
they press each of their buttons. The launcher and the game read them from the same `game.cfg`.

## One pad, and the Twin Stick

**Port 2 empty.** A game that sets `Game::secondPortEmpty` has nothing in port 2 while nobody plays player 2 (no
gamepad is theirs and no keys are chosen for them), as a Saturn with one pad: for a game that asks each connected
player something on its first screen and waits for both (Virtual On asks which controller each has). The input
movie keeps it in player 2's word (`port.h`, `kPadAbsent`, never a button), so a recording replays it; a movie
without it has both ports connected, as before.

**The Twin Stick.** Sega's Twin Stick (STN-50) reports itself as a pad: the left lever is the d-pad, the right
lever Y, B, X and Z (up, down, left, right), the levers' triggers L and A and their buttons R and C. A game that
knows when a player has one (`Game::twinStick(player)`: Virtual On's own controller choice) gets it from a
gamepad's two sticks: the left stick and the d-pad the left lever, the right stick the right lever, the triggers
the levers' triggers and the shoulder buttons their buttons. Player 1's keyboard matches it: the left lever on
W, A, S, D with its trigger E and button Q, the right lever on I, J, K, L with its trigger U and button O, Return
Start. Meanwhile the player's own buttons and keys are not looked at (the Twin Stick has no others), and those
keys count as the game's (O and P are not the frame step's and the pause's). Player 2's keys stay as chosen.

## The look controls (a game's free camera)

The window fills in `Look()` (`runtime/game.h`) every frame: a gamepad's right stick, and the keys I, J, K, L,
U and O unless a player gave one to the game. Nothing else reads them, so a game's free camera can use them while
the game gets its input as always (Fighting Vipers: `games/fighting_vipers/src/camera.cpp`).


## The 3D Control Pad

A game whose sources set `Game::analogPad` (`runtime/game.h`: the feature's description, what the game does with
the stick) knows the 3D Control Pad's analog mode, and the port offers Controller (the Controls page): Automatic
(the first choice, so a settings.ini without it has it), Saturn pad, or 3D Control Pad. Automatic: while a
player's left stick is pushed (and for 0.6 s after it is let go) the game is given a 3D
Control Pad in analog mode in that port (the SMPC's peripheral ID 0x16, six bytes: the buttons, then the stick's x
and y, 0x80 in the middle, and the right and left triggers, 0 to 0xFF), and the digital pad otherwise; pressing the
d-pad, or a key for a direction, gives it the digital pad at once. So the pad's mode switch is worked for the
player, as a game in analog mode leaves the d-pad aside. A stick that is pushed is never exactly in the middle on
either axis, as a real pad's is not (Deep Fear takes an axis at 0x80 for a stick at rest). A trigger is as far as
it is pressed, or all the way while the pad's L or R is held. Saturn pad: the stick is the d-pad, as it always
was. 3D Control Pad: the game is given the 3D Control Pad in analog mode always, the keys alone too; with the stick
at rest the d-pad and the keys for the directions push it all the way, as the game leaves the d-pad's own bits
aside (`Port::stick`, `Machine::readAnalog`, `frontend_sdl.cpp`, `ReadStick`).

An input recording made while it is in use has two more columns on every line, each player's stick (`-` for the
digital pad, or x, y, r and l in two hex digits each), and plays back the same whatever the choice;
recordings without them are of the digital pad throughout. A game without `Game::analogPad` is given the digital
pad always.
