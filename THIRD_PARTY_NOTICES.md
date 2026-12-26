# Third-party notices

satrecomp is licensed under the GNU General Public License v3.0 (see `LICENSE`). The licenses of
everything below are compatible with it.

## In this repository

### Ymir (GPL-3.0)

[Ymir](https://github.com/StrikerX3/Ymir), a Sega Saturn emulator by StrikerX3 and contributors,
is the reference this toolkit's machine was developed against, and is not part of it: no Ymir
source is compiled or linked into a game, and the emulator is not in this repository.

- **The machine's own models** (`machine/`, `video/`, `sound/`, `runtime/backup.*`) were written
  for this project, with Ymir's source open beside them and each checked against Ymir state for
  state. Register layouts, timing tables and instruction timings were read from it, and many names
  of registers and fields, and in places a line or an expression, are the same as Ymir's. Where the
  law would call any of that derived from Ymir, it is used under the GPL-3.0, and this is its notice.
- **The VDP1's counters** (`video/counters.h`: how the chip steps along lines, quad edges, textures
  and shading) are this project's code. The counting rules are the hardware's, and were learnt from
  Ymir's `vdp1_steppers.hpp`, a copy of which this file replaced; the two were compared on billions
  of cases and give the same results.
- **The development reference build** (`make setup`, `make ref` in a game's repository) fetches Ymir
  from its own repository and applies a patch that is kept outside this one. The files here that
  are compiled only into that build (`video/ymir_adapter.*`, `sound/generator.*`, `runtime/m68k_*`)
  are this project's, written against Ymir's interfaces.

### wiiparty-recomp (GPL-3.0-or-later) and recomp-common (GPL-3.0)

`recomp-common/` is a copy of [recomp-common](https://github.com/tmcleroy/recomp-common) (the
in-game menu, the settings rules and the launcher; this author's, GPL-3.0), made by
`tools/sync-common.sh` and never changed here. Its launcher descends from the launcher of
[wiiparty-recomp](https://github.com/arelkair/wiiparty-recomp) by arelkair (GPL-3.0-or-later):
`launcher/src/ui.cpp`, `ui.h` and `embedded.h` are that project's files nearly unchanged and are
marked GPL-3.0-or-later; `main.cpp`, parts of `app.cpp`, `game_process.cpp` and `embed_fonts.cmake`
follow it. recomp-common's own `THIRD_PARTY_NOTICES.md` has the table, file by file.

The 5x7 dot-matrix font of the menu (`recomp-common/text.h`) is the generic character set of LCD
and LED displays, typed in for recomp-common.

### Country flags (MIT)

`recomp-common/launcher/flags.png` (compiled into the launcher) holds every ISO country's flag from
[flag-icons](https://github.com/lipis/flag-icons) 7.2.3, Copyright (c) 2013 Panayiotis Lipiridis, MIT License;
`recomp-common/launcher/src/countries.h` has their names from it. The license is
`recomp-common/launcher/flags-LICENSE.txt`; a game that gives out built programs carries it with them.

### librashader's C header (MIT)

`port/librashader.h` is the C header of [librashader](https://github.com/SnowflakePowered/librashader)
0.12.1 (Copyright (c) chyyran and its contributors), unchanged, under its own MIT license (stated at its
top): the functions `port/shading.cpp` takes from the library.

### Sound file decoders (public domain, or MIT / MIT No Attribution)

A custom soundtrack (`port/soundtrack.h`) reads the player's music files with these single-file decoders, kept in
`port/decoders/` as their projects publish them (each with its licence at its end) and compiled unchanged by
`port/decoders.cpp`:

| File | Project | Licence |
| --- | --- | --- |
| `port/decoders/stb_vorbis.c` | [stb](https://github.com/nothings/stb) `stb_vorbis` 1.22 (commit 2c980bb), by Sean Barrett | Public domain, or MIT |
| `port/decoders/dr_flac.h` | [dr_libs](https://github.com/mackron/dr_libs) `dr_flac` 0.13.4 (commit dfe8377), by David Reid | Public domain, or MIT No Attribution |
| `port/decoders/dr_mp3.h` | dr_libs `dr_mp3` 0.7.4 (the same commit), by David Reid, after minimp3 by lieff | Public domain, or MIT No Attribution |
| `port/decoders/dr_wav.h` | dr_libs `dr_wav` 0.14.6 (the same commit), by David Reid | Public domain, or MIT No Attribution |

### Country flags (MIT)

`recomp-common/launcher/flags.png` (compiled into the launcher) holds every ISO country's flag from
[flag-icons](https://github.com/lipis/flag-icons) 7.2.3, Copyright (c) 2013 Panayiotis Lipiridis, MIT License;
`recomp-common/launcher/src/countries.h` has their names from it. A release carries the license as
`licenses/flag-icons-MIT.txt`.

## Downloaded at build time

None of these is stored in this repository.

| Component | License | Used for |
| --- | --- | --- |
| [SDL 3](https://libsdl.org) | zlib. Copyright (C) 1997-2026 Sam Lantinga | Window, input, audio, GPU (game and launcher); the system's where there is one |
| [Dear ImGui](https://github.com/ocornut/imgui) 1.92.9b | MIT. Copyright (c) 2014-2026 Omar Cornut | The launcher's interface, compiled into the launcher |
| [Inter](https://rsms.me/inter/) 4.1 | SIL Open Font License 1.1. Copyright (c) 2016 The Inter Project Authors | The launcher's font, compiled into the launcher |
| [librashader](https://github.com/SnowflakePowered/librashader) 0.12.1 | MPL-2.0 or GPL-3.0 (used here under GPL-3.0). Copyright (c) chyyran and its contributors | The Display page's shaders (`port/shading.h`): a library beside the game (`librashader.dylib`, `.so`, `.dll`), built from source by `tools/librashader.sh` with the Rust crates its `Cargo.lock` names; opened only when a shader is chosen |
| [slang-shaders](https://github.com/libretro/slang-shaders) (commit `2b0530b`) | Each file its own, stated at its top: crt-geom-mini (after cgwg's crt-geom), CRT Royale (TroggleMonkey), CRT Guest (guest(r), Dr. Venom) and zfast-crt, CRT Light (Greg Hogan) GPL-2.0-or-later; CRT Lottes (Timothy Lottes), scanline-fract (hunterk) and sharp-bilinear-scanlines (rsn8887) public domain; xBRZ (Hyllian, Zenju) and ScaleFX (Sp00kyFox) and the blur and gamma includes MIT; the stock pass (libretro), ossc (DariusG) and integer-scaling-scanlines with no notice, and crt-geom-mini's linearize pass none either | The presets the Display page's Shader names, with the files they use, in a `shaders` folder beside the game (`tools/shaders.py`) |
| [libchdr](https://github.com/rtissera/libchdr) (commit `47d7941`) | BSD-3-Clause. Copyright Romain Tisserand. With its bundled LZMA SDK decoder (public domain, Igor Pavlov), Zstandard decoder (BSD-3-Clause, Meta Platforms), miniz (MIT, Rich Geldreich and others; the launcher's only) and dr_flac (public domain, or MIT No Attribution, David Reid) | Reading `.chd` disc images (`port/disc_image.cpp`), compiled into the game and the launcher |
| [Switchres](https://github.com/antonioginer/switchres) 2.2.2 | GPL-2.0-or-later (used here under GPL-3.0). Copyright 2010-2021 Chris Kennedy, Antonio Giner, Alexandre Wodarczyk, Gil Delescluse | The Windows game's Arcade monitor modes made at the Saturn's exact rate (`recomp-common/arcade_screen.h`, downloaded by `recomp-common/switchres.cmake`): its common and Windows sources, as published, compiled into the program |
| [zlib](https://zlib.net) | zlib. Copyright (C) 1995-2024 Jean-loup Gailly and Mark Adler | Screenshots (PNG); the system's |

Each download is checked against its published SHA-256. A game that gives out built programs must
carry the license texts of SDL 3, Dear ImGui, Inter (the font is inside the launcher), flag-icons (the
country flags, above) and libchdr with them,
and the GPL-3.0 with the offer of source that goes with it.

## Tools used to build (not included in builds)

Python, CMake, Ninja, a C++ compiler; glslangValidator and SPIRV-Cross to regenerate
`video/shaders.inc` from the shaders in `video/shaders/` (which are this project's).

## What is not included

Nothing from any game or from the Saturn itself is in this repository: no game code, data,
graphics, sound or text, no BIOS, and no files from Sega's development kits. The toolkit provides
the BIOS's services with code of its own (`runtime/hle_bios.cpp`), written from watching what a
game asks of them; the comments there use the names by which the backup library's functions are
publicly known. Code translated from a game by the recompiler is made on the machine of someone
who has the game, and is never part of this repository or of a game's.

Code added later from another project must have a license compatible with the GPL-3.0 and be listed
here, with its notice kept in the file. `tools/audit.sh` fails if a file marked as another
project's is not one of those listed above, and on any patch file or emulator's source.

### Korean fonts

The launcher uses [Gowun Dodum](https://github.com/yangheeryu/Gowun-Dodum), copyright 2021 The Gowun Dodum Project Authors.
The in-game menu uses the Hangul syllables from [Galmuri7](https://github.com/quiple/galmuri), copyright 2019–2025 Lee Minseo.
Both fonts use the SIL Open Font License 1.1. See `recomp-common/launcher/GowunDodum-OFL.txt` and `recomp-common/Galmuri-OFL.txt`.
