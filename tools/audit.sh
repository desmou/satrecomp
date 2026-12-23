#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Tommy McLeroy. Part of satrecomp: https://github.com/tmcleroy/satrecomp
# Checks the repository's tracked files for things that must never be committed (CONTRIBUTING.md):
# game files, anything made from a game, an emulator's sources, personal paths and addresses,
# large files; and that every file marked as another project's is listed in the notices. Run it
# before pushing (make audit); CI runs it on every push and pull request. Exits non-zero on a finding.
set -eu
cd "$(git rev-parse --show-toplevel)"
LIST="$(mktemp)"
trap 'rm -f "$LIST"' EXIT
git ls-files > "$LIST"

fail=0
check() { if [ -n "$2" ]; then echo "AUDIT FAIL: $1"; echo "$2" | head -10; fail=1; else echo "ok: $1"; fi; }
# (this script names the things it looks for, so it is not searched itself; nor are port/decoders/' files, other
# projects' as they publish them, which the notices list)
grep_files() { grep -v -e '^tools/audit\.sh$' -e '^port/decoders/' "$LIST" | tr '\n' '\0' | xargs -0 grep -nIE "$@" 2>/dev/null || true; }

check "no game, disc, BIOS, save or archive file types" "$(grep -iE '\.(bin|cue|iso|chd|ccd|img|sub|mdf|mds|gdi|rom|bkr|sav|srm|state|zip|7z|rar|key)$' "$LIST" || true)"
check "nothing made from a game (block lists, generated code, memory dumps, input movies)" "$(grep -E '(^|/)(work|build)/|(^|/)blocks[^/]*\.txt|blocks_[0-9]+\.cpp$|decode\.bin$|(^|/)gen(-ref)?/|\.(dump|ram)$|(^|/)movies/' "$LIST" || true)"
# (and recomp-common's made-up games, its launcher catalog's tests)
check "no game but the stand-in" "$(grep -E '(^|/)games/' "$LIST" | grep -v -e '^example/games/example/game\.cfg$' -e '^recomp-common/launcher/catalog/tests/[a-z]*/games/[a-z_]*/game\.\(cfg\|toml\)$' || true)"
# (but recomp-common's country flags, compiled into the launcher: THIRD_PARTY_NOTICES.md)
check "no pictures, sound or video" "$(grep -iE '\.(png|jpe?g|gif|bmp|ppm|webp|mp4|mov|webm|wav|ogg|mp3|flac)$' "$LIST" | grep -vx 'recomp-common/launcher/flags\.png' || true)"
# (the published checksums of the libraries the builds download, the commits they are pinned to, and the hashes of
# the copied files, are not keys)
check "no key-like hex strings (32 digits or more)" "$(grep_files '(^|[^0-9a-fA-F.])[0-9a-fA-F]{32,}([^0-9a-fA-F]|$)' | grep -vE 'github\.com/[^/ ]+/[^/ ]+/archive/[0-9a-f]{40}\.tar\.gz|codeload\.github\.com/[^/ ]+/[^/ ]+/tar\.gz/[0-9a-f]{40}|YMIR_COMMIT|_COMMIT=[0-9a-f]{40}$|URL_HASH SHA256=[0-9a-f]{64}|/archive/[0-9a-f]{40}\.tar\.gz|SHA256=[0-9a-f]{64}|= [0-9a-f]{64} \]|^recomp-common/COMMIT:|^\.github/workflows/' || true)"
check "no home folder paths" "$(grep_files -e '/Users/[a-z]' -e '/home/[a-z]+/' -e 'C:\\\\Users\\\\[a-z]' || true)"
check "no private session links or private network addresses" "$(grep_files -e 'claude\.ai/code/session' -e '\b192\.168\.[0-9]+\.[0-9]+' -e '\b10\.[0-9]+\.[0-9]+\.[0-9]+\b' | grep -v '^recomp-common/lzma/Compiler\.h:' || true)"
# (the sound file decoders in port/decoders/ are kept as their projects publish them: dr_flac is a little over)
check "no file over 512 KB (port/decoders/: 1 MB)" "$( (grep -v '^port/decoders/' "$LIST" | tr '\n' '\0' | xargs -0 find 2>/dev/null -prune -type f -size +512k; \
    grep '^port/decoders/' "$LIST" | tr '\n' '\0' | xargs -0 find 2>/dev/null -prune -type f -size +1024k) || true)"
check "no words that point to where game files are found" "$(grep_files -i -e 'rom ?site' -e 'emuparadise' -e 'vimm' -e 'cdromance' -e 'romsfun' -e 'torrent' -e 'download (the|a|an) (rom|iso|bios|disc image)' || true)"
check "no console maker's SDK files or names" "$(grep_files -e '\bsl(Init|Print|PutPolygon|DispSprite)[A-Za-z]*\b' -e '\b(GFS|SPR|SCL|PER|CDC|CSH|STM)_[A-Z][A-Za-z0-9]+\(' -e 'sgl\.h' -e 'sega_(sys|gfs|spr|scl|per|bup|cdc)\.h' || true)"
# An emulator is a development reference here, never part of the tree: its sources are fetched by
# 'make setup', and the patch to it (which quotes its source) is kept outside this repository.
check "no submodules" "$(git ls-files -s | awk '$1 == "160000" {print $4}'; [ ! -f .gitmodules ] || echo .gitmodules)"
check "no patch files" "$(grep -iE '\.(patch|diff)$|(^|/)patches/' "$LIST" || true)"
check "no emulator's sources in the tree" "$(grep -iE '(^|/)(third_party|vendor|external|deps)/.+/.+|(^|/)(ymir|mednafen|yabause|kronos|mame|musashi|libretro)[^/]*/' "$LIST" || true)"
check "files of another project's are only the ones the notices list" "$(grep_files -l -i -e 'adapted from' -e 'ported from' -e 'SPDX-License-Identifier: (GPL-3.0-or-later|BSD|MIT|Zlib)' | grep -vE '^recomp-common/launcher/src/(ui\.cpp|ui\.h|embedded\.h)$|^port/librashader\.h$|^(THIRD_PARTY_NOTICES|CONTRIBUTING)\.md$' || true)"
# (port/decoders/' files have their licences at their ends, and are named in the notices)
check "port/decoders/ holds only what the notices list" "$(grep '^port/decoders/' "$LIST" | while read -r f; do grep -qF "\`$f\`" THIRD_PARTY_NOTICES.md || echo "$f"; done)"
# (recomp-common/lzma/ is the LZMA SDK as Igor Pavlov publishes it, public domain, no SPDX line; Compiler.h only
# mentions a Windows address-like version string)
check "every source file has a license line" "$(grep -E '\.(h|c|cpp|inc|frag|vert|py|sh|mk|cmake|cfg)$|CMakeLists\.txt$|(^|/)Makefile$' "$LIST" | grep -v -e '^port/decoders/' -e '^recomp-common/lzma/' | tr '\n' '\0' | xargs -0 grep -LE 'SPDX-License-Identifier: (GPL-3\.0-(only|or-later)|MIT|OFL-1\.1)' 2>/dev/null || true)"
[ "$fail" = 0 ] || { echo "audit failed"; exit 1; }
echo "audit passed ($(wc -l < "$LIST" | tr -d ' ') files)"
