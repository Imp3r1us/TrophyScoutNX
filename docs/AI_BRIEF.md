# TrophyScout — brief for another AI

Written to hand this project to another assistant without the history. Everything below is the state at
version **0.15.0** (Dec 2026). "Tested in-game" means checked on a real console; everything else is checked
on a PC only.

## 1. What it is, and the goal

- **TrophyNX** (separate repo, by the same owner): a Switch homebrew (Atmosphère sysmodule + overlay) that
  shows **achievements for Switch games**, which have none natively. Each game has a JSON list in
  `sdmc:/switch/TrophyNX/games/<TITLEID>.json`. A list has a `reader` (how to read the game's save:
  `gamemaker`, `es3`, `json`, `gvas`, `nrbf`, `binary_le`...) and per-achievement rules (on save values,
  or `memory` rules that read the running game's RAM through Atmosphère's cheat service `dmnt:cht`).
- **TrophyScout** (this repo, public: `Imp3r1us/TrophyScoutNX`, C++17, libnx, devkitA64; formerly
  "GameUnlockNX"): a **research companion** that runs on the Switch and helps write those lists, and, for
  games whose save holds no trace of achievements, builds an **unlock hook**.
- **Goal now:** hook as many games as possible automatically, without per-game manual reverse engineering.

## 2. Pipeline on the console

1. **Read `main`** (the game's code, an NSO) from the game's program NCA, the update first. The system refuses
   to mount a game's code for homebrew (2002-6001), so the NCA is decrypted with the user's own `prod.keys`
   (+ `title.keys` for eShop titles; key values are never logged). Saved to `work/<TID>/main_copy.nso`.
2. **Decompress** the NSO (LZ4 segments), apply relocations (RELA `R_AARCH64_RELATIVE`, or RELR).
3. **Scan main**: ASCII and UTF-16 strings, achievement-like ids (`ACH_X`, `Trophy_Gold`...), save-file
   hints, possible AES keys, dynamic symbols (achievement / save / crypto), engine detection.
4. **Read the game's files (RomFS)** per engine: Unity il2cpp `global-metadata.dat` (names, enums named after
   achievements), Unity Mono assemblies, GameMaker `data.win` strings, Godot `.pck`, Unity assets, and files
   named after achievements/saves. Mounting the RomFS *with its update* always fails (`2002-3001`), so since
   0.15 it decrypts the update's **BKTR patch** (relocation bucket tree + AES-CTR-EX subsections) over the
   base game's NCA itself; the base game alone is the fallback. Tested on synthetic NCAs only so far.
5. **Import a PC/PS4 list** if present: `sdmc:/switch/TrophyScout/lists/<TID>.txt` (`id | name | desc | hidden`),
   made on a PC by `tools/fetch_steam.py <appid|name> --tid <TID>` from Steam's community page. Used to name
   things and as the id set for by-name hooks.
6. **Write a draft TrophyNX list** (`drafts/<TID>.json`) and an analysis report.
7. **Try to build an unlock hook** (section 3). Hook tab: **Y twice** installs/uninstalls it.
8. **Check the running game** (the **−** button, TrophyScout opened from the album while the game is
   suspended): reads the hook's counter and bits through `dmnt:cht` and lists what was recorded.

Tabs: Summary, Achievements, Functions, Saves/keys, Files, Kw, Hook. Log: `sdmc:/switch/TrophyScout/log.txt`.
Two run modes: **applet** (from the album, little memory) and **full app** (hold R on a game).

## 3. The unlock hook (the core idea)

On Switch, a port usually still calls its own "unlock achievement" function, but the platform layer behind it
does nothing (or is an empty stub). The hook makes that function record the unlock in RAM where TrophyNX can
read it:

- An **Atmosphère exefs patch** (IPS32) for one exact build of main:
  `atmosphere/exefs_patches/TrophyScout_<TID>/<BUILDID>.ips`. A game update changes the build: the hook must be
  remade.
- The target function's **first instruction becomes a branch** to a **code cave**. The cave sets a bit,
  replays the moved instruction and branches back. It uses only x9–x15, which are scratch registers at
  function entry, so it needs no stack.
- **Where the cave goes:** in the free space after `.text`. If there's none, it goes into dead code (GameMaker:
  unused "old" scripts, whose entry becomes `ret`).
- **The moved instruction:** an `adrp` is rewritten for its new address, and a bare `ret` is replayed. Other
  PC-relative first instructions are refused.
- **Memory:** the slack after `.bss`, up to the page end. It's only 0–4095 bytes, which is a real limit. It
  holds a `u32` call counter, a last-name hash when hooking by name, then one bit per achievement (packed).
  When tight: counter on a 4-byte boundary, then no hash, then fewer ids.
- **The TrophyNX list:** one `memory` rule per achievement (`u8`, `cmp "&"`, the bit's mask), **merged** into
  the existing list since 0.15 (`source/json.cpp` keeps key order and number text). TrophyNX takes one rule per
  achievement: a matched one (same id or name) keeps its rule and gets the hook's as an inert `_hook_rule`; one
  without a rule takes it (`_hook_filled`); the rest are appended with `"_source": "trophyscout-hook"`.
  Uninstall removes exactly those. `.json.bak` is a safety copy.
- **Two kinds of hook:**
  - *By number:* the function takes an enum or integer in register wN. Bit N is set when N < limit.
  - *By name:* the function takes a string. The cave hashes it with FNV-1a (UTF-16 units for C#
    `System.String`, bytes for C strings) and looks it up in a table of the known ids' hashes appended after
    the code. A match sets that id's bit; the last hash is kept for debugging.

### Hook finders, by engine

| Engine | How the target is found | Status |
|---|---|---|
| **Unity il2cpp** | From `global-metadata.dat`: an enum named after achievements, and methods taking it whose name unlocks (`Unlock/Award/Trigger/Grant/Earn...`, not getters, UI, other platforms' code). Else methods taking `System.String` named like achievements. The method's address comes from il2cpp's method-pointer table in main: one global table indexed by `methodIndex` (metadata v23–24.1), or per-image `CodeGenModule` tables indexed by token row (v24.2+). | Logic OK. **Every hook built before 0.14 was wrong** (see section 4). |
| **Unreal** | Reflection data in main: a `UENUM` named after achievements and `UFUNCTION` thunks whose callee takes it. | Dragon Quest I&II HD-2D: built, not tested in-game. |
| **GameMaker (YYC)** | The `gml_` function table in main. Best: the game's own achievement script by name (`gml_Script_trigger_steam_achievement("ACH_CAT")`; args[0] is an RValue → RefString → `char*`). Else an "events file" of hand-chosen events, or a "recording" hook that counts runs of ~thousands of events and diffs between two checks. | **Tested in-game: Katana ZERO 1.0.5**, 3 of 3 achievements recorded by name. |
| **Any engine (C++)** | (1) Exported symbols (`dynsym`; Itanium mangling parsed for the first parameter: integer, enum, `const char*`, `const char16_t*`) whose name says achievement + unlock verb. The register is the one callers fill before the call. (2) Else the PC list's ids found as strings in main, and the single function they're passed to (adrp+add or a `.data` pointer, then a `bl`). Functions with no callers, setters, UI classes and string helpers (called with much else) are refused. | Tested only on a small libnx test program (`tests/native_test.sh`). No real game hooked by it yet. |

Achievement words accept misspellings (`achiev`, `achiv`, `acheiv`, `troph`, excluding "apostrophe" and
"catastrophe").

## 4. The big lesson: base-game metadata versus the update's main

Main comes from the **update**, but `global-metadata.dat` came from the **base game** (the RomFS mount with
the update fails). Their method numbering differs, so every Unity hook made for an updated game patched
**unrelated functions**:

| Game | Methods in the metadata | Methods in main |
|---|---|---|
| Ittle Dew | 24572 | 26648 |
| Hollow Knight | 34667 | 35951 |
| Blasphemous | 67053 | 76241 |
| BALL x PIT (Assembly-CSharp-firstpass) | 221 | 301 |
| DAVE THE DIVER (Assembly-CSharp) | 88206 | 138910 |
| COCOON | Assembly-Base shows a smaller gap (269 vs 272) | |

Fixes in 0.14.x:

- **Match check before hooking:** method counts must be equal (global table: max `methodIndex` + 1 = table
  count; per image: methods in the image = module count). If no table can be counted, a fallback checks that
  property accessors are mostly `ldr/str x0-relative; ret` at their own slot. If the check fails, no hook is
  made.
- **Metadata from the update itself (0.15):** the BKTR reader gives the update's `global-metadata.dat`.
- **Metadata from memory (fallback):** the − check scans the running game's readable, non-code memory through `dmnt:cht`
  (query 65104, read 65102) for the il2cpp header (`0xFAB11BAF`, version, (offset, size) pairs). It writes the
  copy to `work/<TID>/global-metadata.mem.dat`, plus a `.mem.build` marker. The analysis uses that copy only
  when the marker equals main's full build id.
  - Ittle Dew's copy matched exactly (26648 = 26648), and the hook built on the PC targets
    `GlobalProfile.UnlockAchivement`, which has 16 callers and uses its parameter.
  - The copy on the console worked once; the version with the folder fix (0.14.2) isn't tested yet.
- **Checks:** every verdict comes with structured checks (Hook tab, log, analysis report): metadata counts,
  candidates refused for a PC-relative first instruction or 0 callers, bytes free vs needed, matched PC ids.

## 5. Results so far (honest)

- **Works in-game:** Katana ZERO (GameMaker, by name).
- **Built, not yet tested in-game:** Ittle Dew, through the memory copy. Every other Unity game needs its hook
  remade the same way: COCOON, Hollow Knight, Blasphemous, BALL x PIT, DAVE THE DIVER.
- **No hook possible yet:**

| Game | Engine | Why |
|---|---|---|
| Octopath I and II, It Takes Two | Unreal | No achievement enum and no achievement code at all in the Switch build. |
| Persona 5 Royal, Kingdom Hearts, JoJo ASBR | Custom | No achievement code or ids in main. |
| Slay the Spire | Java-based port | Ids are Java strings created at startup, then stored. |
| A Genie-engine racing game (01001DC025BC4000) | Custom | `Achievements::AwardAchievement` exists but nothing calls it on Switch. |
| Bonds of Black Blood | Custom | Ids only go to a printf-style function. |
| Kirby | Nintendo | No achievements. |

Nintendo-published ports often strip achievement code entirely. A hook can't create calls that don't exist.
For those games the only way left is save-based rules, or rules on game state found by hand.

## 6. Constraints the next AI must respect

- **Keys:** only the user's own dumped `prod.keys` / `title.keys`, never downloaded ones. Never print, log or
  commit key values (names and counts only). Delete any local copies after use.
- **No redistribution:** patches are only for the user's own games, no game files are shared, and
  `switch-output/` stays out of git.
- **TrophyNX repo:** read only. Never push to its main branch, and never reset or clean the owner's checkout.
- **Git (TrophyScout):** commits as `Imp3r1us <358838818+Imp3r1us@users.noreply.github.com>`. Each push needs
  the owner's explicit yes. The owner's email is private.
- **Testing:** in-game confirmation by the owner is the only real proof. PC checks are disassembly
  (devkitA64 `objdump`), `tests/hook_cli.cpp` on dumped mains, and the host tests.

## 7. Build, test, files

- Build (Docker image `devkitpro/devkita64`):
  `docker run --rm -v "$PWD":/src -w /src devkitpro/devkita64 sh -c 'make clean; make -j8'` produces
  `TrophyScout.nro`. Bumping only `APP_VERSION` in the Makefile needs `make clean`.
- Tests: `sh tests/run.sh` (host tests plus the libnx end-to-end check of the any-engine finder).
- PC batch pipeline: `pc/` (not in the NRO), `tools/batch.sh <input> <out> [options]`. Runs the analyzers and hook
  finders above over a folder of games through a stage registry (`pc/stages.cpp`), writes a feasibility report per game
  (statuses per achievement candidate, evidence basis, missing prerequisites, ranked next steps), drafts that never
  overwrite reviewed ones, save-snapshot diffs and a summary; resumes and caches by input fingerprint.
  `docs/BATCH.md` documents it.
- PC hook tool: `tests/hook_cli.cpp`, run as `hook_cli <main_copy.nso> <global-metadata.dat | - | record | gamemaker | native | events=FILE> <out_dir> <TID> [name] [list.txt]`.
  `tests/hook_games.sh` builds hooks for every `switch-output/work/<TID>/`.
- Key sources:

| File | What |
|---|---|
| `source/hook.cpp` | All hook finders, caves, IPS writing, TrophyNX list. |
| `source/il2cpp.cpp` | Metadata parser, v23–v31 layouts. |
| `source/livecheck.cpp` | The − check: dmnt, counters, recording diff, metadata dump. |
| `source/exefs_switch.cpp` | Reading main and the RomFS on console. |
| `source/nca.cpp`, `source/keys.cpp` | Decryption, including the update's BKTR patch RomFS. |
| `source/analyzer.cpp`, `source/engines.cpp`, `source/scanner.cpp` | Analysis. |
| `source/main.cpp` | The flow and choice of hook finder. |
| `source/ui.cpp` | Tabs. |

- SD layout: `sdmc:/switch/TrophyScout/` holds `work/<TID>/`, `hooks/<TID>/`, `lists/`, `events/`, `drafts/`,
  `output/` and `log.txt`.
- Moving files with the PC: DBI's MTP mode. Windows' Shell `CopyHere` skips overwrites, so copy under new
  names; deleting over MTP hangs on a dialog, so use `MoveHere` to the PC instead.

## 8. Most useful next steps (by expected gain)

1. **Confirm BKTR on a real console** (Ittle Dew: the log should say "update applied over the base game" and
   the metadata check "method counts match" without pressing −).
2. **TrophyNX: two rules per achievement** (an `any` of save + memory), so `_hook_rule` becomes live. Needs a
   TrophyNX change; its repo is read-only from here.
3. **More RAM for bits.** The page slack after `.bss` can be under 150 bytes. Options: clear bits with
   `dmnt` write (65103), or find another writable area.
4. **Fewer per-game checks:** make the − check report everything needed (patched, calls, last name, metadata
   status) so one log read settles a game.
