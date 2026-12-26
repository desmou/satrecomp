# Catalog entries

A game's catalog entry, `games/<id>/game.toml`, says what a player browsing many games wants to know and filter by:
what it is called, when it came out, who made it, the board it ran on, its genre, how many play, how its screen stood
and its controls. Nothing reads it yet: it is for the launcher's catalog and filters to come. A game's `game.cfg`
still says how to run it (its ROM set, its files, its board's settings).

Schema 1. Words in **fixed lists** come from [`vocab.toml`](vocab.toml): a key there, never the label. Add a word there
before a game uses it, and never rename a key once used, since players' saved filters and collections will name them.

```toml
schema = 1
id = "ddonpach"                       # the folder's name; never changes once released
title = "DoDonPachi"                  # as the player reads it; the same as game.cfg's name
titles = ["Dodonpachi"]               # optional: other names (other regions), searched too
series = ["DonPachi"]                 # optional; contains game.cfg's series if it has one
released = "1997-02"                  # optional (left out when not known): YYYY, YYYY-MM or YYYY-MM-DD; as game.cfg's
developer = ["Cave"]                  # who made it (one or more)
publisher = ["Atlus"]                 # optional: who sold it, where not the developer
board = "cave68k"                     # fixed list [board]
genre = "shmup"                       # fixed list [genre]: one
subgenre = ["vertical", "bullet-hell"] # optional, fixed list [subgenre]
players = { max = 2, simultaneous = true, coop = true, versus = false }  # max 1-8; the rest optional
orientation = "vertical"              # fixed list [orientation]: how the monitor stood
controls = { stick = "8-way", buttons = 3 }  # optional; stick: 8-way, 4-way, 2-way, none; buttons 0-10
status = "beta"                       # fixed list [status]
features = ["online", "side-art"]     # optional, fixed list [feature]: what the port adds
version_of = "ddonpachij"             # optional: as game.cfg's version_of (or mod_of, not both)
```

Each version of a game that has its own folder (and `version_of` in its game.cfg) has its own entry.

## Checking

```sh
python3 recomp-common/launcher/catalog/check_manifest.py --require .
```

checks every `games/*/game.toml` against `vocab.toml` and its `game.cfg` (the name, release date, series and
`version_of`/`mod_of` must agree, until they are said only here), and with `--require` that every game with a game.cfg
has one. Python 3.11 or later. `test.sh` here tests the checker (`make test` runs it).
