#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
#
# Checks a project's catalog entries: every games/<id>/game.toml against the fixed words in vocab.toml beside this
# script, and against its game.cfg where both say the same thing (README.md here).
#
#   check_manifest.py [--require] [--quiet] PROJECT_ROOT
#
# --require: every games/<id>/ with a game.cfg must have a game.toml too. Exit 1 on any problem, listing each.
# Needs Python 3.11 or later (tomllib).
import re
import sys
import tomllib
from pathlib import Path

HERE = Path(__file__).resolve().parent
KEYS = {
    "schema": int, "id": str, "title": str, "titles": list, "series": list, "released": str, "developer": list,
    "publisher": list, "board": str, "genre": str, "subgenre": list, "players": dict, "orientation": str,
    "controls": dict, "status": str, "features": list, "version_of": str, "mod_of": str,
}
REQUIRED = ["schema", "id", "title", "developer", "board", "genre", "players", "orientation", "status"]
PLAYERS = {"max": int, "simultaneous": bool, "coop": bool, "versus": bool}
CONTROLS = {"stick": str, "buttons": int}
STICKS = {"8-way", "4-way", "2-way", "none"}
RELEASED = re.compile(r"^(19[7-9]\d|20[0-4]\d)(-(0[1-9]|1[0-2])(-(0[1-9]|[12]\d|3[01]))?)?$")


def read_cfg(path):
    """game.cfg: `key = value` lines, `#` comments; the first value of a key."""
    values = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        key, value = line.split("=", 1)
        values.setdefault(key.strip(), value.strip())
    return values


def check_game(folder, vocab, ids, problems):
    toml_path = folder / "game.toml"
    where = f"{folder.name}/game.toml"
    try:
        game = tomllib.loads(toml_path.read_text(encoding="utf-8"))
    except tomllib.TOMLDecodeError as error:
        problems.append(f"{where}: not TOML: {error}")
        return
    bad = lambda message: problems.append(f"{where}: {message}")

    for key, value in game.items():
        if key not in KEYS:
            bad(f"unknown key '{key}'")
        elif not isinstance(value, KEYS[key]) or (KEYS[key] is int and isinstance(value, bool)):
            bad(f"'{key}' should be {KEYS[key].__name__}")
    for key in REQUIRED:
        if key not in game:
            bad(f"missing '{key}'")
    if game.get("schema") not in (None, vocab["schema"]):
        bad(f"schema {game.get('schema')}: this checker knows {vocab['schema']}")
    if "id" in game and game["id"] != folder.name:
        bad(f"id '{game['id']}' is not its folder's name '{folder.name}'")
    if "released" in game and isinstance(game["released"], str) and not RELEASED.match(game["released"]):
        bad(f"released '{game['released']}' is not YYYY, YYYY-MM or YYYY-MM-DD")

    def words(key, table, many):
        if key not in game:
            return
        values = game[key] if many else [game[key]]
        if many and not values:
            bad(f"'{key}' is empty (leave it out instead)")
        for value in values:
            if not isinstance(value, str) or value not in vocab[table]:
                bad(f"{key} '{value}' is not in vocab.toml [{table}]")
        if many and len(set(values)) != len(values):
            bad(f"'{key}' names a word twice")

    words("board", "board", False)
    words("genre", "genre", False)
    words("subgenre", "subgenre", True)
    words("orientation", "orientation", False)
    words("status", "status", False)
    words("features", "feature", True)
    for key in ("titles", "series", "developer", "publisher"):
        for value in game.get(key, []) if isinstance(game.get(key), list) else []:
            if not isinstance(value, str) or not value.strip():
                bad(f"'{key}' has an empty or non-text entry")
    if isinstance(game.get("developer"), list) and not game["developer"]:
        bad("'developer' is empty")

    for name, table, shape in (("players", game.get("players"), PLAYERS), ("controls", game.get("controls"), CONTROLS)):
        if not isinstance(table, dict):
            continue
        for key, value in table.items():
            if key not in shape:
                bad(f"unknown key '{name}.{key}'")
            elif not isinstance(value, shape[key]) or (shape[key] is int and isinstance(value, bool)):
                bad(f"'{name}.{key}' should be {shape[key].__name__}")
    players = game.get("players")
    if isinstance(players, dict):
        if not isinstance(players.get("max"), int) or not 1 <= players["max"] <= 8:
            bad("'players.max' should be 1 to 8")
        if players.get("max") == 1 and (players.get("coop") or players.get("versus") or players.get("simultaneous")):
            bad("a one-player game can't be co-op, versus or simultaneous")
    controls = game.get("controls")
    if isinstance(controls, dict):
        if "stick" in controls and controls["stick"] not in STICKS:
            bad(f"'controls.stick' '{controls['stick']}' is not one of {sorted(STICKS)}")
        if "buttons" in controls and isinstance(controls["buttons"], int) and not 0 <= controls["buttons"] <= 10:
            bad("'controls.buttons' should be 0 to 10")

    if "version_of" in game and "mod_of" in game:
        bad("set version_of or mod_of, not both")
    for key in ("version_of", "mod_of"):
        target = game.get(key)
        if isinstance(target, str) and (target == folder.name or target not in ids):
            bad(f"{key} '{target}' is not another game's id")

    # What game.cfg says too must agree, until it is said only here.
    cfg_path = folder / "game.cfg"
    if cfg_path.exists():
        cfg = read_cfg(cfg_path)
        same = (("name", "title"), ("released", "released"), ("version_of", "version_of"), ("mod_of", "mod_of"))
        for cfg_key, key in same:
            if cfg_key in cfg and cfg[cfg_key] and cfg[cfg_key] != game.get(key):
                bad(f"game.cfg's {cfg_key} is '{cfg[cfg_key]}', game.toml's {key} is '{game.get(key)}'")
        if cfg.get("series") and cfg["series"] not in game.get("series", []):
            bad(f"game.cfg's series '{cfg['series']}' is not in game.toml's series")


def main(argv):
    require = "--require" in argv
    quiet = "--quiet" in argv
    roots = [a for a in argv if not a.startswith("--")]
    if len(roots) != 1:
        print(__doc__ or "usage: check_manifest.py [--require] [--quiet] PROJECT_ROOT", file=sys.stderr)
        return 2
    games = Path(roots[0]) / "games"
    vocab = tomllib.loads((HERE / "vocab.toml").read_text(encoding="utf-8"))
    folders = sorted(p for p in games.iterdir() if p.is_dir()) if games.is_dir() else []
    ids = {p.name for p in folders if (p / "game.toml").exists() or (p / "game.cfg").exists()}
    problems = []
    checked = 0
    for folder in folders:
        if (folder / "game.toml").exists():
            check_game(folder, vocab, ids, problems)
            checked += 1
        elif require and (folder / "game.cfg").exists():
            problems.append(f"{folder.name}: has a game.cfg but no game.toml")
    for problem in problems:
        print(f"check_manifest: {problem}", file=sys.stderr)
    if not quiet:
        print(f"check_manifest: {checked} game.toml checked, {len(problems)} problem(s)")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
