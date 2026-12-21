# TrophyScout

> **Status: 0.x, testing.** Results and unlock hooks need checking on real games before they're trusted.
> Formerly "GameUnlockNX": its old SD folder `sdmc:/switch/GameUnlockNX/` is still searched for `prod.keys`,
> everything else now lives in `sdmc:/switch/TrophyScout/`.

A Switch homebrew research companion for [TrophyNX](https://github.com/Imp3r1us/TrophyNX). It reads a game's
`main` (its code), decompresses it and finds what helps write an achievement list:

| Tab | What |
|---|---|
| **Summary** | engine (Unity, Unreal, GameMaker, Godot, ...), build id, the TrophyNX reader to start from, what the SDK imports say (`nn::fs::MountSaveData`, AES from `nn::crypto`, LZ4...), notes on where to look next |
| **Achievements** | achievement ids left in the code (`ACH_BOSS_RUSH`, `NEW_ACHIEVEMENT_1_5`, `Trophy_Gold`...) and other achievement / trophy / unlock text |
| **Functions** | dynamic symbols about achievements, saves and crypto (demangled, with addresses) |
| **Saves/keys** | save file names / mount paths, and 16/24/32-character strings that could be AES keys or passwords |
| **Files** | the game's own files (romfs): per-engine results and the files named after achievements / stats / saves |
| **Kw** | the raw keyword search (`keywords.txt`, ASCII + UTF-16LE) |

## Use

Download `TrophyScout.nro` from the [Releases](https://github.com/Imp3r1us/TrophyScoutNX/releases) page. Step-by-step guide:
[docs/INSTALL.md](docs/INSTALL.md).

1. Copy `TrophyScout.nro` to `sdmc:/switch/`.
2. Put your console's `prod.keys` (Lockpick_RCM) in `sdmc:/switch/`. Games bought on the eShop also need
   `title.keys` there (their ticket is encrypted for your console). Keys are only read, never logged.
3. Open it. Installed games are listed; `main` is taken from the game's program NCA (its update first),
   decrypted with those keys. The system won't mount a game's code for homebrew (2002-6001), hence the keys.
   A dumped `main` also works: `sdmc:/switch/TrophyScout/games/<TITLEID>/main` (or `.../input/`).
   Every step is logged in `sdmc:/switch/TrophyScout/log.txt`.
4. **A** analyzes, **L / R** switch tabs, **Up / Down** scroll, **Left / Right** page, **B** goes back.
   **R** on the game list gets the game's Steam achievement list (needs internet; see below).
   **L** on the game list opens the memory search in the running game (see below).

Files (`sdmc:/switch/TrophyScout/`):

- `drafts/<TITLEID>.json` — a **draft** TrophyNX list: `reader` guess, `save_files` from the hints, one
  achievement per id found (`count` rule on that name, `"_draft": "maybe"`). Review it, then copy it to
  `sdmc:/switch/TrophyNX/games/`.
- `output/<id>_analysis.txt` — everything found; `output/<id>_results.{txt,json}` — keyword matches.
- `work/<id>/main_copy.nso` — the `main` as read, for Ghidra or TrophyNX's PC tools.

Key candidates are for your own saves: never put a real key in a TrophyNX commit, issue or PR.

After `main`, the game's own files (romfs) are searched, since most engines keep the game's names there. They
are mounted with the update when the system allows it, else decrypted with prod.keys: the update's RomFS
(a BKTR patch: relocation table and AES-CTR-EX subsections) applied over the base game's NCA, so the files
match the update's main; the base game's alone if that fails (without the update's changes). Compressed
RomFS sections (a bucket tree of LZ4, zero and stored blocks over the data level, as some recent games and
updates ship) are decompressed on the fly since 0.15.2; sparse sections are still not read. Per engine:

- **Unity il2cpp**: `global-metadata.dat`, every C# name (`AchievementManager`, `ACH_...`) and string literal,
  and the enums named after achievements (`TrophyId`, `AchievementType`...): the game's complete list with each
  one's number, which becomes the draft. A copy is saved as `work/<id>/global-metadata.dat` for PC tools.
- **Unity Mono**: `Assembly-CSharp*.dll`.
- **GameMaker**: the string table (STRG) of `data.win` / `game.win`.
- **Godot**: the `.pck` (first 256 MB).
- **Any engine**: files named after achievements / trophies / stats / saves are listed; text ones like
  `achievements.json` give their ids.
- **Unreal**: paks are listed only (Oodle, often AES-encrypted).

- **Unity assets**: `resources.assets`, `sharedassets*.assets`, `level*` (smallest first), where ScriptableObjects
  such as an "Achievements" asset keep their ids.

`main` is read for ASCII and UTF-16 strings (C# / MonoGame and Unreal keep theirs in UTF-16), and enum values
such as `EAchievementType::EPILOGUE_CLEAR` count as ids. Localized files (`localization/<lang>/achievements.json`)
are read in English only; `steam_api.dll` and other third-party libraries are skipped.

At most 768 MB of game files are read per game. Engine API names (`achievement_post_score`,
`psn_unlock_trophy`) and lock / mutex "unlock" messages are not counted as achievements.

## PC / PS4 achievement lists

The Switch code rarely holds the achievements' real names, but the same game on PC or PS4 has a public
list, and its Steam ids are often the very names in the Switch code. Give TrophyScout that list and it
matches each entry to what it found (enum values, ids), then uses the real names and descriptions in the
draft, the hook's TrophyNX list, the report and the Achievements tab. Entries it can't find are added to
the draft as "not found in the Switch code", so you see what's left to cover.

**Steam, on the console (0.16.0):** press **R** on the game list. TrophyScout searches Steam's store by the
game's name (trademark signs and "for Nintendo Switch" dropped) and takes the one exact title (or the only result).
Several are never guessed: a menu lists Steam's results, **A** takes the selected one, **X** opens the keyboard
to search another name (when the Switch title differs from Steam's), **B** cancels. Then it reads the
community achievements page and writes `lists/<TID>.txt`, the same file as `fetch_steam.py` (an older one is
kept as `.txt.bak`; the id map is applied too: `maps/<TID>.txt` on the SD card, else the one built into TrophyScout from the repo's `maps/` (0.16.3; `tools/make_maps.py` writes `source/maps_builtin.h`)). libcurl with the system's TLS; only the
game's name or app id is sent to Steam. Then press **A**.

**Steam, on a PC** (no API key needed; only the game's name or app id is sent to Steam):

    python tools/fetch_steam.py "COCOON" --tid 01002E700C366000

then copy `lists/01002E700C366000.txt` to `sdmc:/switch/TrophyScout/lists/` and analyse the game again.
`--key` (or `STEAM_API_KEY`) uses Steam's Web API instead of the community page.

**Reverse search (0.16.0).** Matching starts from what the analysis found (enum members, ids). The reverse search
starts from the list: every string the analysis reads (main's ASCII and UTF-16 strings, il2cpp names and literals,
GameMaker strings, the game's files) is searched for each entry's id, its name and its description (one pass, an
Aho-Corasick automaton over all of them). The **List** tab, the report's "Reverse search" section and the batch
report's `external_lists.reverse_search` say where each entry shows up, so an entry is located even when its id
doesn't look like an achievement (SUPERHOT: all 11, `bullet_to_bullet`, `AchievementJumpKill`; Slay the Spire,
TowerFall, Ultimate Chicken Horse: all of them, none matched before). Rules that keep it clean on the corpus:

- ids count inside longer strings with two words or more (`ACH_AC13` in `AddProgressToAC13`); one-word ids
  (`PROTECTED`) only as the whole string, never in `_IsUserProtected`; an id followed by a number is another
  (`ACH_BOSS` is not in `ACH_BOSS_2`); formats (`ACHIEVEMENT_%02d`) are skipped;
- names and descriptions count in prose, on words as written (not `TheCollector`), and only when they make up
  most of the string (not "The End?" in a .NET error message);
- the identifier beside a name in the game's files (a localisation table: `TROPHY_17_TITLE`, `STR_NOHIT_DESC`)
  is the game's **key** for it; without its `_NAME` / `_DESC` part it can match an enum member or id left unmatched
  (`"text"` matches). main's own strings are packed together whatever they belong to, so neighbours there don't count.

Entries matched to nothing but seen somewhere go into the draft with `"_seen_at"` and `"_game_key"`.

PS4 or anything else: write `sdmc:/switch/TrophyScout/lists/<TID>.txt` yourself, one achievement a line:

    # source: PS4 trophy list
    id | name | description | hidden     (Steam style: the id is optional, "hidden" too)
    name | description                  (no id)

A file without any `|` is read as name / description line pairs, as copied from a trophy page.

Matches are "id" (same id, ignoring case, separators and ACH_ / TROPHY_ prefixes), "name" (the found id
spells the name) or "guess" (same words, abbreviations allowed: `ACH_CLK_MOON_4` ~ `Moon_Cloak4`, with
equal numbers). Guesses are marked `(?)` on the console: check them. COCOON: all 17 Steam achievements
match its 18 Switch values (the 18th, `Moon_Bullet3`, isn't on Steam).

Fetched lists are for your own use: `lists/` is in `.gitignore`.

**Other stores (0.15.19).** When Steam's list doesn't fit, `tools/fetch_list.py search "GAME"` lists the game's
versions on every store Exophase knows (PS4 / PS5, Xbox, GOG, Epic, Origin, Stadia...) with their pages. Open one in
your browser, save it (Ctrl+S), then `tools/fetch_list.py import page.html --tid <TID> --source "PS4 trophy list"`
makes the list (Exophase, PSNProfiles, TrueTrophies-style pages, or a copied text list). The pages are read only
from what you save: those sites block scripts.

**Id maps (0.15.19).** Some games unlock by keys of their own. `maps/<TID>.txt` (committed: no store text, only
`<list id> = <game key>` lines) is applied by both tools when they write the list, so the list's ids become the
game's keys. SUPERHOT's is in `maps/01001A500E8B4000.txt`: with it all 11 Steam achievements match by id.

## Unlock hooks (Unity il2cpp, Unreal Engine, GameMaker and other engines)

Some games keep no trace of their achievements in the save: on Switch the unlock goes to a platform layer that records
nothing. TrophyScout then makes an **unlock hook**: an Atmosphère exefs patch (IPS32) for that exact build of `main`
that sends the game's own unlock function through a few instructions setting one bit per achievement in free memory,
plus a TrophyNX list with a `memory` rule per bit (merged into the list already there). With TrophyNX 0.37.0+ the
hook also reports each new unlock directly (`tnx:hook` port), so the popup shows at once.

- **Finders:** Unity il2cpp (enum, name, achievement object, flag array), Unreal (UENUM, C++ unlock queue, FName),
  GameMaker (YYC script, bytecode VM runner, events file), native code (exported symbols, script commands, string
  objects, stripped Sony NP Trophy ports). When nothing unlocks, a **recording hook** finds the events that matter.
- **Hook tab:** what was found and the checks behind the verdict; **Y twice** installs or uninstalls it.
  **−** on the game list (from the album over the running game) shows whether the patch runs and what it recorded.
- **Tested in-game:** Katana ZERO 1.0.5 (GameMaker, by name), Persona 4 Golden (Sony NP Trophy port). Everything
  else is checked on a PC only.

How each engine is handled, events files, recording, resync, limits: **[docs/HOOKS.md](docs/HOOKS.md)**.
Finder internals for developers: [docs/HOOK_FINDERS.md](docs/HOOK_FINDERS.md).

## Memory search (no hook, unreadable save)

For games with no unlock to hook and a save TrophyScout can't read (JoJo's Bizarre Adventure: All-Star Battle R
encrypts its whole `JOJOASB.S` with AES; Persona 5 Royal, Octopath Traveler), whose achievements are mostly
counters in RAM. Open TrophyScout from the album over the running game and press **L**:

- **search** a value you can see or an unknown one (a snapshot of the memory on the SD card), in main's data,
  the heap or both, as `u8`, `u16`, `u32`, `s32` (below zero), `f32` or `f64` (decimals: timers, health,
  percentages). Floats match within a **tolerance** (0 to 1, 0.01 by default) so on-screen rounding doesn't
  lose the real value;
- **refine** after each return to the game: equal to, not equal to, below, above, increased, increased by,
  decreased, decreased by, changed, unchanged, and **a flag flipped** (a value that was 0 and isn't any more,
  or exactly the bits you name changed; integers only). TrophyScout closes when you go back to the game: the
  search is kept in `sdmc:/switch/TrophyScout/memsearch/<TITLEID>/` (12-byte records, 16 for `f64`, streamed
  in 1 MB pieces: fits in applet mode);
- the **candidates** show as `main+offset` or `heap+offset` with their values then and now;
- **pointer paths** for a heap value: main's data and the heap are searched for pointers that lead to it, up
  to 4 levels and a chosen largest offset (`[[main+X]+Y]+Z`, TrophyNX's address syntax), shortest first; after
  a game restart, typing the value on screen keeps the paths that still read it;
- **A** on a candidate or a path, then the achievement, opens the rule page: the comparison (`>=`, `>`, `<=`,
  `<`, `==`, `!=`, or `&` for a flag's bits, written `"target": "0x4"`; floats take only `>=` `>` `<=` `<`
  since TrophyNX compares them exactly), when it counts (always, `"change": "becomes"`: only once it turns
  true during the session, or `"change": "increase"`: the target is how much it rose this session), the
  target (from the achievement's description to start with) and a `max` above which the value is ignored
  (suggested for 32-bit and float values read through a pointer or on the heap: at least 9999999, so a read
  during a loading screen can't unlock it). The TrophyNX `memory` rule (`builds` keyed by the first 16 hex
  digits of main's build id) is written for an achievement of the game's TrophyNX list or Steam list
  (**R**), into `switch/TrophyNX/games/<TITLEID>.json` like the hook
  install: other achievements and rules kept, the list as it was in `.json.bak`, a replaced rule kept as
  `_rule_before_memsearch` (`_hook_rule` for an unlock hook's), new achievements marked
  `"_source": "trophyscout-memsearch"`. The same rule for another build adds that build.

Limits: one value per rule (edit the list for `all`, several conditions at once); a snapshot of more than 4 GB
is refused (use main only); more than 16 million candidates stop the search (use a wider type or a value other
than 0 / 1); a search is tied to one game process. Not tested on hardware yet: the search, pointer and rule
code is host-tested (`tests/memsearch_test.cpp`).
Step by step: [docs/INSTALL.md](docs/INSTALL.md), 7b.

## Many games at once (PC batch)

`tools/batch.sh` builds and runs `scout_batch`, which analyzes every game of a folder (`switch-output/work/` as is)
and writes a feasibility report per game: engine and confidence, ids, enums, external lists with provenance, hook
candidates and their checks, save-snapshot fields, ranked next steps, a draft that never overwrites a reviewed one,
and a batch summary. It resumes interrupted batches and skips games whose inputs haven't changed. PC only: nothing it
reports is validated on a Switch until you record a test.

    docker run --rm -v "$(pwd -W)":/src -w /src devkitpro/devkita64 sh tools/batch.sh switch-output/work switch-output/batch \
        --lists switch-output/lists --events switch-output/events

Options, report format, statuses and limits: [docs/BATCH.md](docs/BATCH.md); a sample: `docs/batch-sample/`.

## Checking on a PC

Copy `sdmc:/switch/TrophyScout/work/` to `switch-output/work/`, then
`docker run --rm -v "$(pwd -W)":/src -w /src devkitpro/devkita64 sh tests/check_mains.sh` runs the same analyzer
on every `main_copy.nso` and writes the reports to `switch-output/pc-check/` (main only: the game's files need
the console).

## Build

```sh
docker run --rm -m 6g -v "$PWD":/src -w /src devkitpro/devkita64 make -j3
docker run --rm -v "$PWD":/src -w /src devkitpro/devkita64 sh tests/run.sh   # host tests
```

Releases: bump `APP_VERSION` in the Makefile and push to `main`; GitHub Actions builds and publishes it
(`.github/workflows/release.yml`, details in [docs/INSTALL.md](docs/INSTALL.md#10-for-developers-building-and-releasing)).
