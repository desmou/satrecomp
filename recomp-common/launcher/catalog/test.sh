#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
#
# Tests check_manifest.py: the good example passes with --require; the bad one fails with each of its problems.
set -e
here=$(cd "$(dirname "$0")" && pwd)
python3 -c "import tomllib" 2> /dev/null || { echo "catalog test: skipped (needs Python 3.11 or later)"; exit 0; }
python3 "$here/check_manifest.py" --require --quiet "$here/tests/good"
out=$(python3 "$here/check_manifest.py" --require "$here/tests/bad" 2>&1) && { echo "catalog test: the bad example passed" >&2; exit 1; }
for want in "unknown key 'size'" "id 'wrong'" "released '97-3'" "'developer' is empty" "board 'cps9'" \
    "genre 'Fighting'" "names a word twice" "unknown key 'players.colour'" "one-player game" \
    "version_of 'nothing'" "game.cfg's name is 'Not Broken'" "nocatalog: has a game.cfg but no game.toml"; do
    case "$out" in *"$want"*) ;; *) echo "catalog test: no problem said '$want'" >&2; echo "$out" >&2; exit 1 ;; esac
done
python3 "$here/check_manifest.py" --quiet "$here/tests/bad" 2>/dev/null && exit 1
echo "catalog test: ok"
