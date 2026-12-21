# TrophyScout — working notes for Claude

Switch homebrew (C++17, libnx, devkitA64) that reads a game's code (`main`) and files, drafts a
[TrophyNX](https://github.com/Imp3r1us/TrophyNX) achievement list, and builds **unlock hooks** (IPS32 exefs patches
that make the game's own unlock function set a bit TrophyNX reads). Version: `APP_VERSION` in the Makefile.

## Read only what the task needs

| Need | Read |
|---|---|
| Project history, pipeline, constraints, results | `docs/AI_BRIEF.md` (18 KB) |
| One hook finder's internals and per-game status | `docs/HOOK_FINDERS.md`: **one `###` section** (grep its heading), never the whole file |
| How hooks work for users, events files, recording | `docs/HOOKS.md` |
| PC batch pipeline (`pc/`, `scout_batch`), report schema | `docs/BATCH.md` |
| Console install / buttons / SD layout / troubleshooting | `docs/INSTALL.md` |
| What still needs a real console | `docs/console-test-checklist.md` |

Prefer `grep -n` + a ranged read over whole files: `source/hook.cpp` alone is ~6,900 lines (~90k tokens).
For broad "where is X / how does Y work" questions, use the `code-locator` subagent (below) instead of reading.

## Commands

- Host tests (any Linux with g++, python3, zlib; ~2.5 min): `sh tests/run.sh` (`OUT=<dir>` keeps outputs).
  Without devkitA64 the libnx end-to-end test is skipped; `pip install unicorn` enables the hook-code emulator checks.
- Console build: `docker run --rm -m 6g -v "$PWD":/src -w /src devkitpro/devkita64 make -j3` → `TrophyScout.nro`.
  After bumping only `APP_VERSION`, `make clean` first.
- Hooks on a real dump: `tests/hook_cli.cpp` (`hook_cli <main_copy.nso> <metadata|-|record|gamemaker|native|events=FILE> <out> <TID> [name] [list.txt]`).
- Corpus regression (owner's local dumps only, never in git): `sh tests/corpus.sh <corpus>` vs `tests/corpus_baseline.txt`.
- CI: `.github/workflows/tests.yml` (build + tests on every non-main push / PR); `release.yml` releases from `main`.

## Source map

Console-only (libnx, not in the host tests): the `*_switch.cpp` files, `main.cpp`, `ui.cpp`, `livecheck.cpp`,
`game_selector.cpp`, `memscreen.cpp`, `tnxport.cpp`. Everything else builds with the host g++ and is covered by
`tests/run.sh` (`applog.cpp` is portable but untested).

| Area | Files |
|---|---|
| Flow, choice of finder, list naming (`nameByNumber`, `psnListFor`, `recordingInstead`) | `main.cpp` |
| NSO decompress / relocations | `nso.cpp` |
| NCA decrypt, BKTR update patch, compressed RomFS | `nca.cpp`, `keys.cpp`, `romfs.cpp` |
| Strings / ids / engine detection | `scanner.cpp`, `analyzer.cpp`, `engines.cpp` |
| Unity metadata (v23–v107) | `il2cpp.cpp` |
| GameMaker bytecode (game.win) | `gmvm.cpp` |
| External lists (Steam, TrueTrophies, `lists/<TID>.txt`) | `reflist.cpp`, `steam.cpp`, `truetrophies.cpp`, `maps_builtin.h` |
| TrophyNX JSON (keeps key order) | `json.cpp` |
| Live game check (− button), memory search (L) | `livecheck.cpp`, `memsearch.cpp`, `memscreen.cpp` |
| Finder evidence records / observations | `discovery.cpp`, `observe.cpp` |
| Updater | `update.cpp`, `update_switch.cpp`, `net_switch.cpp` |
| PC batch pipeline | `pc/` (stages in `pc/stages.cpp`) |

`source/hook.cpp`, by function (grep the name): image `loadImage`, `findModule`, `findGlobalTable` · Unreal
`unrealReflection`, `ueAchievementEnums`, `ueRangeSites` · cave code `appendReport`, `appendMoved`, `pcRelative`,
`planRam` · Unity `make`, `literalArgs`, `addReenable`, `addResync`, `setsFlagByParam`, `spareRoom` · patch room
`codeRegions`, `placeHooks` · events/recording `parseEvents`, `makeEvents`, `eventScore`, `makeRecord` · GameMaker
`makeGameMaker`, `gmVmRunner`, `makeGameMakerVM` · native `makeNative`, `sonyTrophy`, `demangleFirst` · Level-5
32-bit `makeLevel5`, `level5Function`, `verifyLevel5` (rules and A32 cave in `level5.cpp`) · TrophyNX list
`mergeList`, `unmergeList`, `writeFiles`, `install`, `uninstall` · `hook.txt` `infoText`, `parseInfo` · checks
`verify`, `verifyImage`, `codeFacts` · update signatures `signHooks`, `retarget`.

## Rules (from the owner; see AI_BRIEF §6)

- Keys: never print, log or commit key values (`prod.keys`, `title.keys`); names and counts only.
- Never commit game files or dumps: `switch-output/`, `lists/`, `*.nso` stay out of git.
- TrophyNX repo is read-only. Pushing here needs the owner's explicit yes.
- Hook changes are judged on the whole corpus table, not one game; `hook::verify` must pass on every patch.
- Cave code may only use x9–x15 at function entry (no stack); mid-function hooks keep x8–x17 and NZCV. The kernel
  zeroes x8–x17 after every `svc`.
- "Tested in-game" only when the owner confirmed it on a console; otherwise say "PC only".

## When adding a feature

1. Code + a host test in `tests/` (wire new files into `tests/run.sh`).
2. Bump `APP_VERSION` in the Makefile.
3. Docs: a `###` section in `docs/HOOK_FINDERS.md` (and the index line in `AI_BRIEF.md` §3) for a finder; a short
   user paragraph in `docs/HOOKS.md`; a line in `docs/console-test-checklist.md` for what needs the console.
   The `doc-keeper` subagent does this from a diff.

## Subagents (`.claude/agents/`)

Use them to keep big files and long logs out of the main context:

- `code-locator` — answers "where / how" questions about the code with `file:line` and a short summary.
- `test-runner` — runs `tests/run.sh` (or one part) and returns only pass/fail and the failing lines.
- `hook-reviewer` — reviews a diff touching hook/cave/patch code against the invariants above.
- `doc-keeper` — updates the docs listed above after a change, keeping them short and consistent.
