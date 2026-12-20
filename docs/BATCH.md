# Batch pipeline (PC): many games at once

`scout_batch` runs TrophyScout's analysis over a folder of games on a PC and writes, per game, an **achievement
feasibility report**: what was found, how it is known, what was generated, what was tested, and what to do next.
It reuses the console app's portable code (`source/analyzer`, `engines`, `il2cpp`, `hook`, `reflist`, `json`) through
a small registry in `pc/`; the Switch build (`make`) doesn't include `pc/` and is unchanged.

It is a PC tool: nothing it reports is a Switch validation. A hook or rule is a **candidate** until someone tests it
and writes it down (see *Validation records*).

## Run it

Windows (PowerShell, Docker Desktop with the `devkitpro/devkita64` image the project already builds with), from the
project root:

```powershell
docker run --rm -v "${PWD}:/src" -w /src devkitpro/devkita64 sh tools/batch.sh switch-output/work switch-output/batch --lists switch-output/lists --events switch-output/events
```

Git Bash: the same with `-v "$(pwd -W)":/src` and `MSYS_NO_PATHCONV=1` in front. Any Linux / WSL with g++ (C++17):
`sh tools/batch.sh <input> <out> [options]`. `tools/batch.sh` builds `pc/scout_batch` the first time (and after a
source changes) into `/tmp/tscout/scout_batch` (`SCOUT_BATCH_BIN` overrides), then runs it.

```
scout_batch <input dir> <out dir> [options]
  --lists DIR            reference lists (lists/<TID>.txt and any list whose header names the game)
  --events DIR           GameMaker events files (<TID>.txt)
  --saves DIR            save snapshots (<id>/<snapshot>/)
  --validation DIR       validation records (<id>.txt)
  --retarget DIR         hook.txt of an earlier build (<TID>/hook.txt or <TID>.txt): where its hooks are in this main
  --game TEXT            only games whose id, title or folder contains TEXT (case ignored; repeatable)
  --max N                at most N games (after --game)
  --force                re-analyze even when inputs and tool are unchanged
  --resume               continue the interrupted batch (see Resume)
  --dry-run              show what would run and what would be written; write nothing
  --format json|text|both  human-readable outputs; report.json is always written (resume and the summary read it)
  --no-hooks             skip the hook stage (the slowest on big mains)
  --overwrite-reviewed   allow replacing a draft edited by hand or marked "_reviewed"
  --verbose              print each stage's result
  --stages               list the stages and their contracts
```

Exit code: 0 when the batch ran (each game's outcome is in the summary, failures included), 2 for bad arguments or
an input folder that doesn't exist.

## Input

The input is one game folder or a folder of them. `switch-output/work/` (what you copy from the console's
`sdmc:/switch/TrophyScout/work/`) works as is. A game folder may hold:

| File | Used for |
|---|---|
| `main_copy.nso`, `main`, `main.nso` or `exefs/main` | the executable (first found). Must be an NSO: NRO, ELF, NCA and unknown formats are reported as unsupported with the reason |
| `global-metadata.dat` | Unity il2cpp metadata |
| `global-metadata.mem.dat` + `global-metadata.mem.build` | the copy taken from the game's memory (`-` check); used only when the marker is main's exact build id, as on the console |
| `romfs/` | the extracted RomFS (engine files, `data.win`, assets) |
| `control.nacp` | title, display version, save owner id |
| `info.txt` | `title:`, `version:`, `title_id:`, `steam_appid:` lines (yours; most reliable) |
| `list.txt`, `lists/*.txt` | reference lists for this game only |
| `events.txt` | GameMaker events file (also `--events DIR/<TID>.txt`) |
| `saves/<snapshot>/` | save snapshots (also `--saves DIR/<id>/`) |
| `validation.txt` | validation records (also `--validation DIR/<id>.txt`) |

**Identification**, most reliable first: `info.txt`, `control.nacp`, the folder name when it is a title id, main's
build id. Every signal used is listed in `game.identified_by`; a folder named after one title id whose `info.txt`
says another is reported as a `conflict`. The report key (`id`) is the title id, else `BUILD-<first 16 hex digits>`,
else the folder name. Two folders with the same id are both kept (the second as `id~folder`) with a warning.

## Output

```
<out>/state.json                 batch progress and per-game fingerprints (see Resume)
<out>/summary.json, summary.txt  the batch's outcome by category
<out>/games/<id>/report.json     the feasibility report (format below)
<out>/games/<id>/report.txt      the same, to read
<out>/games/<id>/hook/           hook package when a hook candidate was made (same tree as the SD card root)
<out>/games/<id>/cache/lists/    copies of every list considered + provenance.json
<out>/drafts/<id>.json           TrophyNX draft list
<out>/drafts/<id>.provenance.json  each draft entry -> the evidence it came from
<out>/reviewed/<id>.json         yours: checked (schema), never written
```

`docs/batch-sample/` holds the outputs of a run on the synthetic test games (`tests/make_batch_fixture.py`):
`report.txt` / `report.json` (a game with lists, saves and validation records), `report_corrupted_nso.txt`,
`summary.txt` / `summary.json`, `draft.provenance.json`. Its validation records are synthetic and say so.

## Stages

Run in this order for every game; `scout_batch --stages` prints the same table. A stage whose prerequisite is absent
is **skipped** with the reason (`missing: ...` when it's something you can supply, also listed in
`missing_prerequisites`; `n/a: ...` when it doesn't apply). A stage that fails is recorded with its error and the next
stages still run. A game never stops the batch.

| Stage | Prerequisite | Reads -> writes | Wraps |
|---|---|---|---|
| `main` | main is an NSO | engines, achievement ids / texts, symbols, save hints | `nso::parseAndDecompressNso`, `analyzer::analyze` |
| `romfs` | `romfs/` | engine files, ids, enums, metadata copy | `engines::scanGameFiles` |
| `unity_il2cpp` | Unity il2cpp marker or a metadata file | metadata summary, achievement enums | `il2cpp::Metadata`, `engines::il2cppEnums` |
| `unreal_reflection` | Unreal marker | achievement UENUMs | `hook::unrealAchievementEnums` |
| `reference_lists` | none (no list is a normal result) | accepted / ambiguous / rejected lists, merged definitions | `reflist`, `pc/providers` |
| `gamemaker_events` | GameMaker marker | events file lines or a recording request | `hook::parseEvents` |
| `hook` | main analyzed, not `--no-hooks` | hook candidate, its checks and targets, package | `hook::make`, `makeGameMaker`, `makeEvents`, `makeRecord`, `makeNative` |
| `save_snapshots` | snapshots | changing fields, categories, correlations | `pc/saves` |
| `candidates` | none | engine confidence, resources, findings, achievement candidates | |
| `draft` | main analyzed | `drafts/<id>.json`, provenance, schema checks | `analyzer::writeTrophyDraft` |
| `validation` | `validation.txt` | `tested_on_pc` / `validated_on_switch` | |
| `recommend` | none | ranked next steps | |

The hook finder is chosen exactly as `source/main.cpp` chooses it: GameMaker with a `record` events file ->
recording hook; GameMaker with an events file -> event hooks; GameMaker without one -> the game's achievement script by
name, else recording; Unity with metadata, or Unreal -> `hook::make`; anything else -> the any-engine finder. Its
pre-flight checks (metadata method counts, PC-relative first instructions, callers, free memory) are copied into the
report unchanged.

### Engines: what each analyzer needs and gives

| Engine | Needs | Gives | Not covered (reported) |
|---|---|---|---|
| Unity il2cpp | main + `global-metadata.dat` of the **same build** | enums named after achievements with values, unlock methods, hook | metadata of another build: the method-count check refuses the hook, and the report asks for the memory copy |
| Unity Mono | `romfs/` | strings of `Assembly-CSharp*.dll` | no hook finder |
| Unreal Engine | main (reflection data) | achievement UENUMs, `UFUNCTION` thunks, hook | paks are only listed (Oodle / AES) |
| GameMaker (YYC) | main (+ `romfs/` for `data.win` strings) | achievement script by name, events, recording hook | none of these without the `gml_` table |
| Godot, Ren'Py, RPG Maker | `romfs/` | engine marker, strings | no hook finder |
| any (native C++) | main with exported symbols, or a PC list | unlock function by symbol or by the ids passed as strings | stripped mains with no list: nothing; reported as `stripped` |

Engine **confidence** is a count of independent sources, not a score: `high` when main and the game's files (or a
metadata file that loaded) both show the engine, `medium` with one source, `none` without a marker. Several engines
detected at once are listed with a warning.

## Report format (`trophyscout.feasibility`, schema_version 1)

`pc/report.cpp` (`toJson`, `validate`) is the reference; every report is checked against it before it is written, and
a problem found there is added to the report's `errors`.

| Member | Content |
|---|---|
| `schema`, `schema_version`, `pipeline_version` | format name and versions |
| `game` | `id`, `title_id`, `title`, `version`, `build_id`, `folder`, `identified_by[]` (signal, value, source), `inputs` (every input path found), `eligible`, `why_not` |
| `engine` | `names[]`, `evidence[]` (engine, evidence string, from main / game files), `confidence`, `reader_guess`, `reader_reason` |
| `resources` | `executables[]` (path, format, build id, segments, bss), `metadata[]` (path, source, version, types, methods, images), `symbols` (total, imported, exported functions, stripped), `game_files`, `game_files_notes`, `features`, `engine_notes`, `finding_counts` |
| `findings[]` | `kind` (enum, symbol, achievement_text, save_hint), `text`, `ref` (offset / address / file), `basis` |
| `external_lists` | `sources[]` (provider, path, source, url, retrieved, tid, title, appid, entries, signals, id_overlap, status, why), `accepted`, `definitions[]` (merged: id, name, desc, hidden, normalized, sources), `matched_in_game`, `note`, `reverse_search` (strings_read, entries_seen, `entries[]`: id, name, matched, how, game_key, seen, `sightings[]` of kind / where / offset / text / beside) |
| `achievements[]` | candidates: `id`, `name`, `desc` (original text), `statuses[]`, `evidence[]` (basis, what, ref), `sources[]` |
| `hooks[]` | `finder`, `ok`, `why`, `basis` (always heuristic), `enum`, `by_name`, `record`, `build`, `achievements`, `checks[]`, `targets[]` (method, address, register, first instruction), `targets_total`, `log[]`, `package` |
| `save_analysis` | `snapshots[]`, `files[]` (path, format, limitation, snapshots, fields_total, `fields[]`), `warnings`, `promising_fields`, `summary` |
| `stages[]` | `name`, `version`, `state` (completed, skipped, failed), `reason` |
| `errors[]`, `warnings[]`, `missing_prerequisites[]` | as named |
| `recommendations[]` | `rank`, `tier`, `action`, `reason`, `evidence[]`, `missing[]` (at least one of the two) |
| `validation` | `status` (not_validated, some_tested_on_pc, some_validated_on_switch), `tests[]` (your records, verbatim), `pipeline_checks[]` (what this run checked: draft schema, hook list schema, reviewed list schema) |
| `outputs` | `draft`, `draft_provenance`, `draft_kept`, `hook_package`, `reviewed` |

Save field: `location` (offset `0x01A4` or key path `stats.kills`), `type` (u8, u32, u64, f32, bool, number, string,
block), `endianness`, `values[]` (one per snapshot holding the file), `changed`, `transitions`, `consistent` (changed
in every transition), `category`, `noise`, `event_specific`, `changed_in[]`, `context` (hex around it), `correlation`,
`basis`.

### Evidence basis

`observed` (read directly: a string at an offset, an enum member, a byte that changed), `heuristic` (inferred: a name
match, a hook target, a field's category), `generated` (produced by this tool), `validated` (a validation record),
`manual` (your input: an events file line).

### Candidate statuses and transitions

A candidate holds a **set** of statuses; there is no single success flag.

| Status | Set when | Requires |
|---|---|---|
| `external_definition_found` | an accepted external list defines it | |
| `internal_identifier_found` | an enum member, an id string in the game, or a list entry matched to one | |
| `candidate_condition_found` | an events file line names the event that earns it | |
| `candidate_hook_found` | the hook would record it | evidence not `validated` |
| `candidate_save_field_found` | a save field correlates with it (key name, or snapshot note) | |
| `generated` | a draft rule or the hook's memory rule exists for it (placeholder rules don't count) | one of the five above, `generated` evidence |
| `tested_on_pc` | a passing `pc` validation record | `generated`, `validated` evidence |
| `validated_on_switch` | a passing `switch` validation record | `generated`, `validated` evidence |
| `manual_review_required` | anything short of `validated_on_switch` | |
| `unsupported` | the game's executable can't be analyzed | |

`validate()` refuses a report with an unknown status, a `tested_on_pc` / `validated_on_switch` without a matching
passing record, or one without `generated`.

### Hook checks and function candidates (hook stage v3)

- Before a hook package is written, `hook::verify` checks the patch against the exact main: IPS format, records inside main's
  code segment, the moved instruction still at each hooked entry (same build), entry branch to its own cave, a way back from the
  cave, patched branches landing in code, counter and bits in the free bytes after `.bss`. A patch that fails is refused: the
  hook entry has `ok: false` and the check `patch structure` says why. A generated or verified patch is still not a working
  achievement: only a validation record says that. A hook that calls the game's resync gets a `resync` check (ok, a
  warning): if the game crashes or freezes soon after loading, that call is the first suspect.
- `hook.txt` (v3): a `sig` line per hook: the 16 instructions at its entry with PC-relative offsets (adr/adrp, b/bl, b.cond,
  cbz/tbz, literal loads, and `:lo12:` immediates on an adrp's register) masked out, a byte mask, the engine and the method.
- `hooks[].retarget` (with `--retarget DIR`): each signature of the earlier build's `hook.txt` searched over this main's
  `.text`: `same` / `moved` (one match, `found[0]`), `ambiguous` (several, listed, not guessed) or `missing`; the last two
  are also warnings. `hook_cli --retarget <old hook.txt> <new main.nso>` prints the same and exits 1 on either.
- `hooks[].function_candidates`: every function the finder looked at, ranked: `role`, `state` (how main reaches it), `code`
  (direct / tail calls, pointers, callers testing the result, empty body), `evidence` (weighted lines; the score is their sum),
  `confidence` (high / medium / low / none, static evidence only; a name alone is at most low), `risks`, `next_action`.

## External achievement lists

Providers (`pc/providers.h`, `ListProvider`) only *find* list files and say why each may be the game's. Two exist:
`game-folder` (the game's `list.txt` / `lists/`) and `lists-dir` (`--lists`). A new source is a new class with
`find()`; nothing else changes. Fetching from the network stays in `tools/`.

Signals: **strong**: in the game's folder, file named after the title id, `# tid:` header is the title id, `# appid:`
header is the game's `steam_appid`. **Weak**: `# title:` (or the source line) is the game's title. Decision:

- strong -> accepted; a `tid` header naming another title -> rejected;
- weak only -> accepted only when the game's own ids corroborate it (at least min(3, entries) entries found in the
  game by id), else rejected ("title alone is not enough");
- weak lists of **different** games (appid / source) that all pass -> every one `ambiguous`, none used, and a
  recommendation to pick one.

Accepted lists are merged: entries with the same normalized id, or the same normalized name, become one definition
keeping every source and each source's original text (`definitions[].sources`, provenance file). A Steam id matching
a string in main is recorded as such (`internal_identifier_found` with how it matched); it is not proof the Switch
build uses that id for that achievement.

`tools/fetch_steam.py` (Steam's public community page, or the Web API with your key; nothing behind a login) now
writes `# url:` (never the key), `# retrieved:` (UTC), `# appid:`, `# title:` and `# tid:`, caches responses in
`<out>/.cache/` (`--refresh` fetches again, `--cache DIR` moves it), and **stops with exit 3** listing the candidates
when a name search gives several games and no single exact title.

## Save snapshots

Export your own saves (for example with a save manager on your console) and put each state in its own folder:

```
saves/01_start/...          the save folder's files
saves/02_boss/snapshot.txt  event: earned ACH_BOSS_RUSH
saves/03_idle/snapshot.txt  event: idle
```

Snapshots are compared in name order, files by relative path. JSON and `key=value` text are compared by key; other
files by aligned 32-bit words (a single changing byte is a `u8`; big-endian when only that reading gives small
numbers; `f32` when it reads as fractions; two words as a `u64` timestamp; 8+ changed words as a `block`).

Categories: `boolean_flag` (0/1), `bitfield` (bits only ever set), `counter` (never decreases, small), and noise:
`timestamp_like` (Unix seconds / ms 2015-2039), `playtime_like` (rises at every transition: floats, or steps of 30+),
`checksum_like` (changes every time, no order, large span). `event_specific`: changed only across transitions with an
event note, and never across an idle one (needs at least one idle transition). Correlation: a key that reads like a
definition's id or name (`reflist::similarity` >= 64), or an event-specific field at a snapshot whose note names a
known achievement; the text says how many fields changed only there. A field is *promising* when it is a flag,
bitfield or counter, not noise, and event-specific or correlated. No field becomes a rule.

gzip, zlib, zstd, LZ4 frames and zip are detected and reported with what to provide (the decompressed file); files
with entropy >= 7.2 bits/byte are reported as *looks encrypted or compressed* and are **not** read as raw values.
GVAS and NRBF are compared as raw words with a note that property-level parsing is TrophyNX's reader. Nothing is
decrypted.

## Recommendations

Ranked by tier, then in the order below; each has a reason and evidence or a missing prerequisite. There is no
numeric confidence score.

1. **Validate a candidate**: install the hook package and check it in-game; run the recording hook; confirm promising
   save fields with another snapshot pair.
2. **Supply a missing prerequisite** for an analyzer that applies: main as an NSO, main copied again, Unity metadata,
   the memory copy for this build when the method-count check failed, a decompressed save.
3. **Investigate concrete evidence**: exported achievement functions, the achievement enum's methods, achievement
   strings and their references, GameMaker events.
4. **Gather more data**: a PC list (or pick between ambiguous ones), save snapshots, an idle pair, the RomFS.
5. **Manual reverse engineering**: no id, enum, hook or save field was found.

## Drafts, reviewed lists and provenance

The draft is `analyzer::writeTrophyDraft`'s list, unchanged: `count` rules on the ids found, `_draft` markers, and
placeholder rules (`"path": "?"`) for list entries not found in the game. It is checked (`checkTrophyList`): JSON,
`title_id`, `name`, `achievements[]` with unique non-empty ids and names; `count` rules need `path` and `target`,
`memory` rules `builds`, `value_type`, `cmp`, `target`. Rule types this repo doesn't generate are warnings, not
errors: **TrophyNX's own schema and runtime are in the TrophyNX repository, not here**, so only the shape these
generators write is checked. The hook package's list (`hook::writeFiles`) gets the same check.

`drafts/<id>.json` is never replaced silently: if it is marked `"_reviewed"` or differs from what the last run wrote
(`state.json` keeps its hash), the new draft is written as `<id>.json.new`, the report says so (`outputs.draft_kept`)
and the summary counts it. `--overwrite-reviewed` is the explicit permission to replace it. `--dry-run` shows which
drafts would be kept or replaced. `<out>/reviewed/<id>.json` is checked and never written.

`drafts/<id>.provenance.json` links each draft entry (`id`, `rule_path`, `placeholder`) to its candidate's evidence.

## Validation records

`validation.txt`, one test per line, written by whoever ran it:

```
# kind | achievement | result | date | procedure
switch | ACH_BOSS_RUSH | pass | 2026-12-17 | hook installed, boss rush beaten, - check showed bit 3 and TrophyNX unlocked it
pc     | ACH_CAT       | fail | 2026-12-17 | hook_cli + objdump: the target is a getter
```

A passing record adds `tested_on_pc` or `validated_on_switch` only to a candidate that has a generated rule or hook;
others are kept in `validation.tests` with a warning. The pipeline itself never writes these.

## Resume and caching

Each game's **fingerprint** hashes: the tool version (pipeline version, app version, every stage's version), the
content of main, the metadata files (and the memory copy's marker), `control.nacp`, `info.txt`, the events file,
`validation.txt`, its lists, every file in `--lists`, the save snapshots' content, and the RomFS's file names, sizes
and modification times. A game whose fingerprint and report are unchanged is skipped (`--force` re-runs it). Changing
a stage's version in `pc/stages.cpp` re-runs every game.

`state.json` records the batch's planned games, those done, and the game and stage in progress, written before each
stage. If the process dies (crash, kill, power), `--resume` continues the same plan, skips the games done, and runs
the game it stopped in **without the stage it stopped in** (recorded as failed: "the previous run stopped in this
stage"), so one crashing analyzer can't block the batch. `--force` runs that stage again.

## Summary

`summary.txt` / `summary.json` count, without merging them into one rate: games discovered, analyzed this run,
unchanged, complete (no failed stage), partial (a failed stage), unsupported (with each reason), with an accepted
external list, with a hook candidate, with promising save fields, needing manual investigation, drafts generated /
schema-valid / kept as reviewed, and games with Switch validation records or PC tests only. Per game: engine and
confidence, categories, failed stages, hook finder, draft, validation status and the first next step.

## Tests

`sh tests/run.sh` (in the Docker image) runs, after the existing host tests:

- `tests/batch_test.cpp`: status transitions, report validation (broken reports refused), discovery and identity
  (NSO, ELF, NCA, missing main, NACP, build id), filters, fingerprints, providers (accepted, rejected, ambiguous,
  none, dedupe, cache), save format detection and diffs, list checks (duplicates, malformed rules), stage registry
  and dispatch by engine;
- `tests/batch_e2e.py`: the real `scout_batch` on `tests/make_batch_fixture.py`'s games: partial failure, unsupported
  inputs, lists, saves, validation records, unchanged re-run, a hand-edited draft kept, a changed input, an
  interrupted batch resumed, dry run writing nothing, `--max`;
- `tests/fetch_steam_test.py`: the fetcher offline (ambiguity, provenance header, cache).

No game files, keys or console are needed.

## Known limitations

- PC only: Switch behaviour is never inferred; the console's `-` check and your records are the only validation.
- The RomFS must be extracted already (the batch doesn't decrypt NCAs; the console app does). A RomFS taken from the
  base game can be older than an updated main: the metadata check catches it for Unity, not for other engines.
- Save analysis compares aligned words: insertions shift offsets (only the common prefix is compared when sizes
  differ), fields smaller than a byte are reported as their byte, and categories are heuristics.
- The draft's `count` rules are the existing generator's guesses; the TrophyNX schema check covers only the shape this
  repo writes.
- Engine confidence counts sources; it doesn't weigh them.
- Hook stage time grows with main's size (seconds to a minute for big Unreal mains); `--no-hooks` skips it.
