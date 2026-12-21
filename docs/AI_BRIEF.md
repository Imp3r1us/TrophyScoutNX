# TrophyScout — brief for another AI

Written to hand this project to another assistant without the history. Everything below is the state at
version **0.16.14** (Dec 2026); the per-finder details are in [HOOK_FINDERS.md](HOOK_FINDERS.md). For the quick
orientation (commands, source map, rules) read [../CLAUDE.md](../CLAUDE.md) first. "Tested in-game" means checked on a real console; everything else is checked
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
   (+ `title.keys` for eShop titles; key values are never logged). Title keys are titlekek-encrypted in both the
   ticket and title.keys (Lockpick_RCM / hactool format); since 0.16.13 `nca::prepare` tries title.keys, the ticket,
   then title.keys as is, keeping the first that decrypts the ExeFS to PFS0 (before, a title.keys value was used
   undecrypted, so a complete title.keys broke every game). Saved to `work/<TID>/main_copy.nso`.
2. **Decompress** the NSO (LZ4 segments), apply relocations (RELA `R_AARCH64_RELATIVE`, or RELR).
3. **Scan main**: ASCII and UTF-16 strings, achievement-like ids (`ACH_X`, `Trophy_Gold`...), save-file
   hints, possible AES keys, dynamic symbols (achievement / save / crypto), engine detection.
4. **Read the game's files (RomFS)** per engine: Unity il2cpp `global-metadata.dat` (names, enums named after
   achievements), Unity Mono assemblies, GameMaker `data.win` strings, Godot `.pck`, Unity assets, and files
   named after achievements/saves. Mounting the RomFS *with its update* always fails (`2002-3001`), so since
   0.15 it decrypts the update's **BKTR patch** (relocation bucket tree + AES-CTR-EX subsections) over the
   base game's NCA itself; the base game alone is the fallback. Since 0.15.2 a **compressed** RomFS section
   (fs header 0x178: bucket tree of LZ4 / zero / stored blocks, *above* the IVFC data level, as in
   Atmosphère's `CreateStorageByRawStorage`) is decompressed; under BKTR only the update's compression
   applies (the relocations point at the base's raw data). Sparse sections are still refused. First seen on
   Graveyard Keeper 2 (0100005027A18000). Tested on synthetic NCAs only so far.
   Game names: [21.0.0+] a NACP can keep its titles Deflate-compressed (TitlesDataFormat 0x3215 = 1, u16
   DataSize then the data, 18+ languages). `source/nacp_title.cpp` inflates them (zlib, else raw Deflate);
   before 0.15.3 those games showed only their title id. A failure logs each call's result and the format.
5. **Import a PC/PS4 list** if present: `sdmc:/switch/TrophyScout/lists/<TID>.txt` (`id | name | desc | hidden`),
   made on a PC by `tools/fetch_steam.py <appid|name> --tid <TID>` from Steam's community page. Used to name
   things and as the id set for by-name hooks.
6. **Write a draft TrophyNX list** (`drafts/<TID>.json`) and an analysis report.
7. **Try to build an unlock hook** (section 3). Hook tab: **Y twice** installs/uninstalls it.
8. **Check the running game** (the **−** button, TrophyScout opened from the album while the game is
   suspended): reads the hook's counter and bits through `dmnt:cht` and lists what was recorded.

Tabs: Summary, Achievements, Functions, Saves/keys, Files, Kw, Hook. Log: `sdmc:/switch/TrophyScout/log.txt`.
Updater (0.16.8, **ZL** on the game list, as TrophyNX's): `source/update.h/.cpp` (portable, tests/update_test.cpp) +
`update_switch.cpp`. GitHub's latest release of Imp3r1us/TrophyScoutNX; the .nro's SHA-256 from the release's
`version.json` (release.yml writes it, TrophyNX's format) or GitHub's asset `digest`; no checksum = refused. Newer
version = offered; same version, other bytes = offered as "a different build"; older = not offered. Download to
`<running nro>.new`, checked, then old -> `.old`, new -> the running name (argv[0], else sdmc:/switch/TrophyScout.nro),
checked again; any failure puts the old one back. No RomFS, so the running file can be replaced. HTTPS is shared
with the Steam fetch in `net.h` / `net_switch.cpp`.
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
  PC-relative first instructions are rebuilt in the cave (0.15.6): adrp, adr, ldr literal (w/x/ldrsw), b, bl, and
  cbz/cbnz/tbz/tbnz/b.cond as "if taken skip the way back, b target"; only literal SIMD loads are still refused.
- **Memory:** the slack after `.bss`, up to the page end. It's only 0–4095 bytes, which is a real limit. It
  holds a `u32` call counter, a last-name hash when hooking by name, then one bit per achievement (packed).
  When tight: counter on a 4-byte boundary, then no hash, then fewer ids.
- **The TrophyNX list:** one `memory` rule per achievement (`u8`, `cmp "&"`, the bit's mask), **merged** into
  the existing list since 0.15 (`source/json.cpp` keeps key order and number text). A matched achievement (same id, name, or its `"steam"` name = the hook's id, since 0.16.14;
  before only id or name) keeps its rule and gets the hook's beside it as `_hook_rule`, which TrophyNX 0.38.1+ reads (either
  rule unlocks); one without a rule takes it (`_hook_filled`); the rest are appended with
  `"_source": "trophyscout-hook"`. A list the hook created alone (`"created_list": true`) is laid by TrophyNX
  0.38.1+ over the game's built-in or downloaded list (matched by id, name or `"steam"`) instead of hiding it.
  By name with a PC list (0.16.0): only list-matched names are added, once per achievement (the first name, the
  PC id, gives the rule; later synonyms go in an inert `_hook_alt_rules`); unmatched names keep their bit only
  (`MergeStats::left_out` / `alt`). Heavenly Bodies went from 158 entries to 25, Graveyard Keeper 2 from 78 to 21.
  Uninstall removes exactly those. `.json.bak` is a safety copy.
- **Two kinds of hook:**
  - *By number:* the function takes an enum or integer in register wN. Bit N is set when N < limit.
  - *By name:* the function takes a string. The cave hashes it with FNV-1a (UTF-16 units for C#
    `System.String`, bytes for C strings) and looks it up in a table of the known ids' hashes appended after
    the code. A match sets that id's bit; the last hash is kept for debugging.

### Hook finders, by engine

The full table (how each target is found, and its status per game) is in [HOOK_FINDERS.md](HOOK_FINDERS.md), one
section per finder; read only the one you need. Overview:

| Engine | Finders (version) |
|---|---|
| Unity il2cpp | [Unity il2cpp](HOOK_FINDERS.md#unity-il2cpp); [Unity: dead stubs, old static methods, flag arrays (0.16.9)](HOOK_FINDERS.md#unity-dead-stubs-old-static-methods-flag-arrays-0169); [Achievement objects, emptied classes (0.15.17)](HOOK_FINDERS.md#achievement-objects-emptied-classes-01517); [Own names, platform objects (0.15.18)](HOOK_FINDERS.md#own-names-platform-objects-01518); [Resync of past achievements (0.15.16)](HOOK_FINDERS.md#resync-of-past-achievements-01516) |
| Unreal | [Unreal](HOOK_FINDERS.md#unreal); [Unreal C++ unlock queue (0.16.2)](HOOK_FINDERS.md#unreal-c-unlock-queue-0162); [Unreal names (0.15.7)](HOOK_FINDERS.md#unreal-names-0157) |
| GameMaker | [GameMaker (YYC)](HOOK_FINDERS.md#gamemaker-yyc); [GameMaker bytecode, VM runner (0.16.10)](HOOK_FINDERS.md#gamemaker-bytecode-vm-runner-01610); [PlayStation lists for hooks by key (0.16.12)](HOOK_FINDERS.md#playstation-lists-for-hooks-by-key-01612) |
| Native code (any engine, C++, C# ports, Sony ports) | [Any engine (C++)](HOOK_FINDERS.md#any-engine-c); [Native script commands (0.15.8)](HOOK_FINDERS.md#native-script-commands-0158); [Native string objects (0.15.11)](HOOK_FINDERS.md#native-string-objects-01511); [Ids from main (0.15.12)](HOOK_FINDERS.md#ids-from-main-01512); [PS4 / PS5 in native ports (0.16.0)](HOOK_FINDERS.md#ps4--ps5-in-native-ports-0160); [Sony NP Trophy ports, stripped (after 0.16.7)](HOOK_FINDERS.md#sony-np-trophy-ports-stripped-after-0167); [PlayStation lists from TrueTrophies (0.16.11)](HOOK_FINDERS.md#playstation-lists-from-truetrophies-01611); [Level-5 32-bit trophy conditions (0.16.15)](HOOK_FINDERS.md#level-5-32-bit-trophy-conditions-01615) |
| Events files and recording (ports that dropped their unlock calls) | [Events, any engine (0.15.7)](HOOK_FINDERS.md#events-any-engine-0157); [Recording, Unity / Unreal (0.15.10)](HOOK_FINDERS.md#recording-unity--unreal-01510); [Recording for every engine (0.15.14)](HOOK_FINDERS.md#recording-for-every-engine-01514); [Recording when nothing unlocks (0.15.15)](HOOK_FINDERS.md#recording-when-nothing-unlocks-01515) |
| The patch itself: report, checks, durability (every engine) | [Direct report (0.15.20)](HOOK_FINDERS.md#direct-report-01520); [Port check (0.15.21)](HOOK_FINDERS.md#port-check-01521); [Hook durability (0.16.7)](HOOK_FINDERS.md#hook-durability-0167); [Patch check, ranked candidates (0.16.1)](HOOK_FINDERS.md#patch-check-ranked-candidates-0161); [Other platforms, stores, maps (0.15.19)](HOOK_FINDERS.md#other-platforms-stores-maps-01519); [All-games table (0.15.13)](HOOK_FINDERS.md#all-games-table-01513) |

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
- **Tested in-game:** Persona 4 Golden (stripped Vita port, Sony NP Trophy step; Steam list for names).
- **Not hookable (0.16.10):** Ni no Kuni: Wrath of the White Witch 0100E5600D446000 (32-bit ARM main; scripts call
  `RequestCheckTrophy()` with no id after chests, alchemy, casino, quests, battles, saves; the PS3 conditions file
  `data/rc/system/trophy_config.cfg.bin` is named in main but absent from data.vfs: no hook can tell which trophy).
  Ittle Dew, through the memory copy. Every other Unity game needs its hook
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
| `source/level5.cpp` | Level-5 trophy rules (parser, built-in rules per title) and the A32 cave for 32-bit mains; `tools/level5_trophy_rules.py` makes rules from a PS trophy_config.cfg.bin. |
| `source/il2cpp.cpp` | Metadata parser: v23–v31 layouts, and Unity 6 v35–v107 (header {offset, size, count} from v38, 1/2/4-byte indexes sized by the target table's count; layout per Cpp2IL). v39 checked on Graveyard Keeper 2: hook built on PC (3 methods, 38 ids). v108 refused (code tables moved into the metadata). |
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
2. **Run docs/console-test-checklist.md on the console**: everything since 0.15.17 is checked on the PC only.
   (TrophyNX two rules per achievement is done: 0.38.1 reads `_hook_rule`.)
3. **More RAM for bits.** The page slack after `.bss` can be under 150 bytes. Options: clear bits with
   `dmnt` write (65103), or find another writable area.
4. **Fewer per-game checks:** make the − check report everything needed (patched, calls, last name, metadata
   status) so one log read settles a game.
