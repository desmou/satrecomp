#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Tommy McLeroy. Part of satrecomp: https://github.com/tmcleroy/satrecomp
# The check of online play's rollback (port/online.h): a movie run straight, then again keeping the game every frame
# and going back EVERY:BACK frames each time (the frames run again unheard and, but the last, undrawn, as a match's
# rollback runs them). The game's memory and processors (Port::GameHash) must be the same at every frame.
# Then again with every feature online play gives both players from the host's settings on (the Game, Modes and
# Cheats pages; a choice at its last), the Japanese disc beside the game's given too where there is one, and the
# frames first run with made-up controls, as a wrong guess of the other player's runs them, before the rollback runs
# them with the real ones (--rollback-test 4:8:1): every 4th frame must be the same as run straight. (A feature that
# keeps anything outside the game's memory, which a rollback does not put back, fails it: Honey's clothes did.)
#   check_online.sh [FRAMES] [MOVIE] [EVERY:BACK]
# Environment: GAME, DISC, B (the build's folder; defaults as in build.mk).
set -e
GAME=${GAME:-fighting_vipers}
FRAMES=${1:-3000}
MOVIE=$2
BACK=${3:-5:4}
WORK=work/$GAME
PORT=${B:-build/$GAME}/$GAME
DISC=${DISC:-$(ls disc/*.cue disc/*.iso disc/*.chd 2>/dev/null | head -1)}
EXTRA=$(ls "$(dirname "$DISC")"/jp/*.cue "$(dirname "$DISC")"/jp/*.chd 2>/dev/null | head -1)
TAG=$(basename "${MOVIE:-boot}" .txt)
mkdir -p "$WORK/check"
SHARED=$WORK/check/online_features.ini
{
    echo "[features]"
    echo "preset = custom"
    "$PORT" --list-features 2>/dev/null | awk -F'\t' '($2 == "Game" || $2 == "Modes" || $2 == "Cheats") && $1 != "run_ahead" && int($3 / 32) % 2 == 0 {
        n = split($6, choice, "|"); print $1 " = " (n > 1 ? n - 1 : 1) }'
} > "$SHARED"
run() { # name, rollback, [settings]
    cp "$WORK/backup.bin" "$WORK/check/online_$1.bin" 2>/dev/null || rm -f "$WORK/check/online_$1.bin"
    set -- "$1" "$2" "$3" --disc "$DISC" --backup "$WORK/check/online_$1.bin" --headless --frames "$FRAMES" --rollback-test "$2" \
        --hash-log "$WORK/check/${TAG}_online_$1.txt"
    if [ -n "$MOVIE" ]; then set -- "$@" --movie "$MOVIE"; fi
    if [ -n "$3" ]; then
        cp "$3" "$WORK/check/online_$1.ini"
        set -- "$@" --settings "$WORK/check/online_$1.ini"
        # (no Japanese disc: the features that need it are left out by the game, as a player's would be)
        if [ -n "$EXTRA" ]; then set -- "$@" --extra-disc "$EXTRA"; fi
    fi
    name=$1
    shift 3
    "$PORT" "$@" > "$WORK/check/${TAG}_online_$name.log" 2>&1
}
run straight 0:0 &
run rollback "$BACK" &
run shared 0:0 "$SHARED" &
run guessed 4:8:1 "$SHARED" &
wait
for name in straight rollback shared guessed; do
    if [ ! -f "$WORK/check/${TAG}_online_$name.txt" ] || [ "$(wc -l < "$WORK/check/${TAG}_online_$name.txt")" -ne "$FRAMES" ]; then
        echo "FAILED: $TAG: the '$name' run stopped before $FRAMES frames (see $WORK/check/${TAG}_online_$name.log)"
        exit 1
    fi
done
if cmp -s "$WORK/check/${TAG}_online_straight.txt" "$WORK/check/${TAG}_online_rollback.txt"; then
    echo "OK: $TAG: going back $BACK gives the same game as running straight for $FRAMES frames"
else
    echo "MISMATCH: $TAG: rollback $BACK and a straight run differ, first at frame $(cmp "$WORK/check/${TAG}_online_straight.txt" "$WORK/check/${TAG}_online_rollback.txt" | awk '{print $NF}')"
    exit 1
fi
DIFFER=$(join "$WORK/check/${TAG}_online_shared.txt" "$WORK/check/${TAG}_online_guessed.txt" | awk '$1 % 4 == 0 && $2 != $3 { print $1; exit }')
if [ -z "$DIFFER" ]; then
    echo "OK: $TAG: with the host's shared features on ($(grep -c ' = ' "$SHARED") rows), wrong guesses put right by rollback give the same game"
else
    echo "MISMATCH: $TAG: with the host's shared features on ($SHARED), wrong guesses put right by rollback differ from a straight run, first at frame $DIFFER"
    exit 1
fi
