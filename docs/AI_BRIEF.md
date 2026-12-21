# TrophyScout — brief for another AI

Written to hand this project to another assistant without the history. Everything below is the state at
version **0.16.7** (Dec 2026). "Tested in-game" means checked on a real console; everything else is checked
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
  the existing list since 0.15 (`source/json.cpp` keeps key order and number text). A matched achievement (same
  id or name) keeps its rule and gets the hook's beside it as `_hook_rule`, which TrophyNX 0.38.1+ reads (either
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

| Engine | How the target is found | Status |
|---|---|---|
| **Unity il2cpp** | From `global-metadata.dat`: an enum named after achievements, and methods taking it whose name unlocks (`Unlock/Award/Trigger/Grant/Earn...`, not getters, UI, other platforms' code). Else methods taking `System.String` named like achievements. Else (0.15.6) methods taking `System.Int32` with an id-like parameter (`trophyId`, `index`...) named like an unlock: numbered achievements 0..N (N = the PC list's count, else 64) — Overcooked! 2, THEATRHYTHM. The method's address comes from il2cpp's method-pointer table in main: one global table indexed by `methodIndex` (metadata v23–24.1), or per-image `CodeGenModule` tables indexed by token row (v24.2+). | Logic OK. **Every hook built before 0.14 was wrong** (see section 4). |
| **Unreal** | Reflection data in main: a `UENUM` named after achievements and `UFUNCTION` thunks whose callee takes it. | Dragon Quest I&II HD-2D: built, not tested in-game. |
| **Unreal C++ unlock queue (0.16.2)** | UENUMs of the plain form (UEnum::ECppForm::Regular, members without `Type::`) are read from UHT's `FEnumParams` {OuterFunc, DisplayNameFunc or null, NameUTF8, CppType, EnumeratorParams, int32 NumEnumerators} (`unrealReflection`, second pass). Sentinel words as a prefix/suffix (`FIRST_`, `ALL_`, `NUM_`) only drop a member at the lowest or highest value. When no UFUNCTION takes the enum, `ueRangeSites`: functions (between two `stp ..., [sp, #-N]!`) that use the enum's name as a UTF-16 literal (FindObject<UEnum>(TEXT("Achievements"))) and check a register against its last value (`cmp wV, #last; b.gt/b.hi` or `#last+1; b.ge/b.hs`, or the in-range-taken forms) get a hook on the in-range path, by number. `Target::mid`: the cave (`midCaveCode`) keeps x8-x17 and NZCV in a 0x60-byte stack frame around the usual by-number cave; the moved instruction must not be PC-relative; `verify` checks the frame. | GTA Trilogy DE 0100C3C012718000 build BB2DDA80: enum `Achievements` 135 (SA 0-47, VC 48-90, III 91-134), unlock queue processor main+0x9ADD70, hook main+0x9AE0D0 w19. tests/report_emu.py runs the mid cave (all registers and flags kept, svc zeroing x8-x17). Not tested in game. |
| **Unreal names (0.15.7)** | No achievement enum: the engine's `UAchievementWriteCallbackProxy::WriteAchievementProgress(ctx, pc, FName x2, float s0, int w3)` (the last `bl` of its exec thunk). The cave reads the FName from the name pool (UE 4.23+/5: entry = Blocks[idx>>16] + (idx&0xFFFF)*2, u16 header len = h>>6, bit 0 wide; `&Blocks[0]` voted from every inlined `lsr #13; and; add base; ldr [#K]`), lowercases it, appends `_<number-1>`, FNV-1a, looks it up in the PC ids' table (`ueNameHash`); skips progress < 100. Exec thunks are told from UHT's Z_Construct stubs by reading x1 (`readsX1`). | Built on PC for Poppy Playtime (pool 18/18 lookups agree) and Sifu (656/660); not yet run on console. |
| **Native string objects (0.15.11)** | MonoGame "BRUTE" C# ports (Slay the Spire, TowerFall): each id literal goes through a string helper once at startup and the object is kept in a global; makeNative step 2b follows loads of those globals to the next call and votes (kind 'o', hooked with the System.String cave: length at +16, UTF-16 at +20). Functions whose id calls all sit within 8 KB (a list built in one place) are left out. Slay the Spire → main+0xC8EC40 (x0). | PC only; needs the PC list ids. |
| **Achievement objects, emptied classes (0.15.17)** | make() step 1b: methods that unlock an achievement object (a param of an achievement-named type, or the object's own Unlock()) whose id is a string field, found from its getter (get_Id / get_ApiName / ... = `ldr x0, [x0, #off]; ret`); Target::id_field makes stringCaveCode load x16 from the field first (null check, length cap 256). Taken over an enum whose methods don't say unlock/award/grant. Step 2 takes the id from any string parameter (idLikeParam first), but only after parameters that are classes (TypeDef parent not ValueType/Enum), so the string is surely in x(k+1). Id getters are looked for on the type and its base classes (TypeDef::parent_type, read from the metadata), any `get_...Id` last; a flag handler `OnAcquired(bool)` on the object itself counts only when the bool is true (Target::require_true, `cbz wR`). `addReenable`: an achievement class whose parent's methods have real code but whose own overrides are a bare `ret` gets each one branched to the parent's method of the same name (>= 3, few with code; never a `ret` body the linker shares: one table slot, no b/bl to it); by-name hooks with no room after .text use the largest Unity debug method nothing calls (spareRoom -> codeRegions; its entry becomes a ret); the sink they end in is the hook. Hook code room is measured exactly; short plain words among found ids go last. | DAVE THE DIVER: TKoU AchievementManager.UnlockAchievement(AchievementData), Id at +0x20 (ids from the game's files on the console; no Steam list). Ultimate Chicken Horse: NoAchievementChecker -> AchievementChecker (13 methods), hook NoAchievementChecker.SetAchievement(save, achievement) x2. Nine Sols: AchievementData.OnAcquired(bool), id = GameFlagBase save ID (+0x18), code in CheatManager.LogPlayerFields; whether the save IDs equal the Steam names is unknown (they're not in main or the metadata). SIGNALIS now also hooks NintendoAchievementsWorker.Unlock. None tested in game yet. |
| **Other platforms, stores, maps (0.15.19)** | hook.cpp: `otherPlatform(type)` (steam/xbox/gdk/ps*/psn/gog/galaxy/epic/eos/origin/stadia/uwp/windows) split from unlockingName; make()'s `unlocks` keeps such a method when a b/bl reaches its code from a method whose class (address -> owner from metadata) is not another platform's nor sample/example/demo/test; rankOf -8 for other-platform owners. idField fallback pass 2: string fields `<store>[achievement|trophy|ach|api](id|name|key)`. tools/fetch_list.py: `search` (Exophase public search API), `import` (saved HTML: elements whose class says title / desc, ids from data-award-id...; or text). maps/<TID>.txt `<list id> = <game key>` applied by fetch_steam.py and fetch_list.py (`load_map`). | Corpus unchanged (SIGNALIS's Microsoft.Xbox.Gdk.UnlockAchievement is called only by UnlockAchievementSampleLogic: rejected). SUPERHOT list via its map: 11/11 by id. Exophase award pages are behind a bot check: import only. |
| **PS4 / PS5 in native ports (0.16.0)** | makeNative step 1: a dynsym unlock whose scope is another platform's (now also orbis/prospero/sony/scenp) is kept at rank 0 when a call site's owner (last dynsym function before it, `sym_at`) isn't another platform's / sample / test; nothing calling it is logged as "disabled on Switch". tests/native_test.sh `ps4` variant. | Corpus survey 2026-12-19: no PS4/PS5 trophy unlock code in any corpus Switch build (only controller/store names; DAVE's AchievementData.GetID(AchievementPlatform) is an id table). Uncalled other-platform unlocks seen: Cocoon WinPlatformHandler.TriggerAchievementUnlock, Overcooked 2 SteamUserStats.SetAchievement, UCH XboxAchievementChecker.SetAchievement. |
| **Sony NP Trophy ports, stripped (after 0.16.7)** | makeNative step 5 (`sonyTrophy`), when steps 1-4 found nothing. Seeds in .rodata: Sony API names (`sceNpTrophy*` / `sceNpTrophy2*`, whole word; `sonyApiRole`: Unlock* = unlock, Get/Is/Has/Check/Query = query, the rest setup: only unlocks can be hooked, the others only locate the module), source paths with a trophy component at a word start (`netTrophy.c`, `psn_trophy.cpp`; never atrophy / apostrophe / catastrophe, `trophyWordAt`), and supporting names (`UNLOCK Thread`, `netTrophyProc`: never enough alone). Refs: adrp + add up to 7 instructions apart, adr, adrp + ldr of a relocated pointer slot, `{name, function}` slots. Function starts: bl targets, pointers, adrp + add code pointers, after padding (strong), and a frame right after a ret (weak: only for owning string refs, shrink-wrapped prologues split functions). API stubs: a <= 32-instruction function naming one API (its log line), or the call right before a failure message that names it. Module = callers of the stubs, functions naming the source path, then the thread / task entries they make as code pointers. Candidates: (rank 4) the main thread's queue: a function the game calls (from outside the module) that stores an argument (followed through `mov` and stack spills) into a field of a pointer a call just returned, a field the module reads back (`ldr w, [x, #off]`); (rank 3) a named unlock stub with live callers and the id in w2 (callers write x2, or the body writes [x3]); (rank 2) an unnamed module call with w2 written and x3 = sp/x29 slot set to -1 (by the caller or the stub) to a <= 8-instruction stub returning 0 that only the module calls. Liveness: called, pointed to, or made as a code pointer by a live function (depth 4). Only the best is hooked; the rest are logged as `fallback (not hooked)`. Ids: constants before the calls and before branches straight to a call (`mov w0, #id; b <bl>`), and a range check at the caller's start (`sub wT, wR, #k; cmp wT, #n; b.hi / b.hs / b.ls / b.lo`). Slots = max(top id + 1, list count + 1), else 64; achievements `TROPHY_<id>`, enum `numbers (Sony trophy id)`; the log says when id 0 (the Platinum) is never passed. Names (`nameByNumber` in main.cpp, `reflist::forValues`): a list whose ids are numbered (Steam's `ACHIEVEMENT_000..049`) by number, TROPHY_n = number n; a list without ids (PSN / Vita / PS4, Platinum first) by position when it has as many entries as slots, or one fewer (no Platinum); the same helper names Unity / Unreal enum hooks by number. tests/native/sony_game.cpp (built stripped): queue + worker, direct named stub, and a negative (uncalled unlock stub, query stub called like an unlock, atrophy.c / UI text). | Persona 4 Golden 010062B01525C000 base build 66B2B6D5: seeds `sceNpTrophyInit`, `sceNpTrophyCreateContext`, `.../net/netTrophy.c`; module of 6 functions; hook main+0x29AE20 (queue, w0, node +0x10, read back by netTrophyProc), fallback main+0x32D820 (unnamed 4-instruction stub, w2, called by the UNLOCK thread 0x29AEC0); ids 1..49 (dispatcher main+0x2B7AD0: range check 1..46 and `mov w0, #47..49; b`), 50 slots; 11 of 1936 bytes after the MOD0 .bss end; direct report; patch check passes. Corpus: no other change. **Tested in-game:** "The Other Self" set TROPHY_34, Steam's ACHIEVEMENT_034 (Steam list 1113000: 50 entries, 000 = Golden Completed, the Platinum), so the names attach by number. |
| **Direct report (0.15.20)** | hook.cpp `reportCode(at, build, status)` (`kReportSize`, 64 words, at the start of the cave room): saves x0/x1, connects to the named port "tnx:hook" (svc 0x1F), writes a raw HIPC request in TLS (type 4, 6 data words, send-PID special header; data 'TNXH', 1, build id 0-7, main offset of the byte = x9 - main, mask w13), svc 0x21, closes (0x16); no port = skip. `appendReport`: each bit cave gets `tst old, mask` before its orr and `b.ne; add x9, #off; [mov w13]; stp x29,x30; bl report; ldp` after the strb (only 0 -> 1 reports). Unity's layout and placeHooks try with it first and keep the plain patch when it fits fewer hooks (Unity: or loses the resync for room); recordings never. Server: TrophyNX `sysmodule/source/hookport.cpp` (thread on svcReplyAndReceive, queue of 16) + `mem::hookMatch` (the `&` rule at main+offset with that mask for the build) in `LiveModule::hookTick`. | Every hooked corpus game gets it. 0.15.20-0.15.21 were wrong on the console: the kernel zeroes x8-x17 on return from every svc (Atmosphere SvcHandler64), so the message carried offset 0 / mask 0 (TrophyNX ignored it), CloseHandle got 0 and the game's x8 was lost. 0.16.0 keeps x8, mask, offset and session in a 48-byte stack frame; tests/report_emu.py zeroes x8-x17 after each svc like the kernel. |
| **Patch check, ranked candidates (0.16.1)** | `hook::verify` (hook.cpp) re-reads main and checks any finished patch independently of its finder: IPS parses, records inside the code segment and consistent, each hooked entry still has the moved instruction (same build) and becomes a `b` to its cave, the cave leads back, patched branches land in code, counter/bits in the slack after .bss. A failing patch is refused (ok = false). Called by main.cpp before the package is written, by the batch hook stage and by hook_cli (so corpus.sh catches it). `hook::codeFacts`: callers, tail calls, pointers, callers testing the result, empty body. `source/discovery.*`: one record per function a finder looked at (from targets + the "candidate / left out / kept" log lines), role (unlock, progress, query, reset, restore, ui, event proxy), code state (called, called_stub, pointer_only, uncalled, stripped, inaccessible), weighted evidence, confidence (a name alone stays "low"); `mapReference`: five outcomes per external achievement (confirmed_identifier, inferred_strong, ambiguous, no_evidence, likely_absent). `source/observe.*`: bounded labelled checkpoints (tso1 lines, 64 kept) and a comparison (background / correlated_once / correlated_no_control / inconsistent / reproducible_correlation; never causal). | Patch check: corpus, ~3000 patched functions in 16 games, all pass. Batch report: `hooks[].function_candidates`. Not yet wired: observations in the batch and on the console, mapping in the report. Not run on a console. |
| **Hook durability (0.16.7)** | `reportCode` status words are 4: attempts, connect result, send result, and a latch: a connect that returns 0x10801 (LimitReached) stores it in the 4th word, and the routine then returns at once (no svc) for the rest of the run; the bits are still set. The resync's state moved after the status words (before, both could start at the same 16-byte boundary: a failed connect's result read as "resync running" for good) and counts calls started at state + 8; "running" stays 1 when a call never returns (the sentinel). `hook.txt`: `report_latch 1`, `resync <state> <what>`, and per hook `sig <address> <masked bytes> <byte mask> <engine> <method>` (16 instructions, `signatureMask`: adr/adrp, b/bl, b.cond, cbz/tbz, literal loads, `:lo12:` users of an adrp register). `hook::retarget` / `retargetImage` search each signature over a new main's .text: same / moved / ambiguous / missing, never guessed (`hook_cli --retarget`, `scout_batch --retarget DIR` → `hooks[].retarget`). `verify` adds a `resync` warning check; the running-game check shows the latch and resync calls started vs. returned. tests/report_emu.py runs the latch, the string caves (UTF-16, id field, require_true, C string) and the resync trigger (cadence, guard, a crash inside). | Host and emulator tests; not run on a console. |
| **Port check (0.15.21)** | `tnxport.cpp`: svcConnectToNamedPort("tnx:hook") then close (0xE401 = no port). Shown in the Hook tab and the running-game check; `hook.txt` has `report 1/0` (`hook::hasReport`). TrophyNX side: `include/patchcheck.h` + module `stalePatchCheck` (patch files in TrophyScout_/GameUnlockNX_<TID>, none named for the running build = popup once per build, `stale_patches.txt`, game page line). | Host-tested (hook.txt round trip; TrophyNX patchcheck); not run on a console yet. |
| **Own names, platform objects (0.15.18)** | il2cpp.cpp reads string literals (`literal(i)`, {length, dataIndex}; v35+ also {dataIndex}), v23-v24 `metadataUsagePairs` (after rgctxEntries in 24.0/24.1: header 200) and field records (`field(i)`). hook.cpp: `metadataRegistration` finds Il2CppMetadataRegistration by fieldOffsetsCount == typeDefinitionsSizesCount == type count; `fieldOffset` reads fieldOffsets[t][k]; `binaryType` the Il2CppType byte (0x0E string, attrs 0x10 static). `idField` falls back to a non-static string field named id/key/apiName... `literalArgs` scans .text for b/bl to the targets and walks back (`valueBefore`: adrp, add, mov, GOT ldr, store-to-load forwarding through a field) to a literal slot: v24 via metadataUsages (sized by the pairs' max destination: the registration's count is the usage *list* count), v27+ by the slot's encoded value. `takeNames` (by-name and by-object paths): literals passed to the hooks and to achievement-class methods whose first param is an id/key string; used instead of the PC ids only when no PC id is a literal of the game and there are >= 4 from >= half the calls. Object candidates of System/Switch/Nintendo classes rank +4. | SUPERHOT (v24.1, 2018.3.5f1): SystemAchievement.Report / CompleteAchievement (Key +0x18) and Achievement.CompleteAchievement (key +0x10), 29 names with or without the Steam list. Corpus unchanged otherwise (SIGNALIS's 3 stray literals rejected). Not tested in game. |
| **Resync of past achievements (0.15.16)** | hook.cpp `addResync` (Unity hooks): a method named like a resync (`resyncName`: sync/restore/retry/resend... + achievement/trophy, not debug/reset) that nothing calls (no bl) and that reaches an unlock hook (its body or one call down). Its x0 use is checked (`readsX0`, conservative). It is called from the most-called instance method of its parameter's type (that method's x0 is the argument), or of its own type when it takes none, on that method's 16th, 256th, 4096th... run (u32 run counter + "running" flag after the bits); the resent unlocks go through the hooks. Result::resync names it. | Cocoon: StartupSequence.SyncAchievementUnlockState(saveSystem), dead on Switch, called from SaveSystem.get_GameProgressSave. An exception thrown inside it would unwind through the cave (no unwind info): uninstall if the game crashes at load. |
| **Recording when nothing unlocks (0.15.15)** | main.cpp `recordingInstead`: when the hook search (Unity/Unreal `make`, or `makeNative`) finds no unlock, the app makes the recording hook instead, so the Hook tab always offers something to install for games with names (Nine Sols, Toy Story 3, Ultimate Chicken Horse...). `makeEvents` also takes native symbol names (Scope::Name, as recording lists them) and C# port method names. | Seen on the console: 0.15.14 offered nothing for those games, so they couldn't be tested. |
| **Recording for every engine (0.15.14)** | `makeRecord` without GameMaker scores names from whatever the game has: Unity methods (metadata), Unreal exec thunks, C# port methods (`managedMethodNames`), then native symbols (dynsym, demangled). Shared name rules in hook.h: `eventScore` (strong words x3: achievement, boss, defeat, quest, challenge...; weak x1: unlock, finish, kill...; words must start a CamelCase word and short ones end it; questions behind BPF_/K2_ prefixes score 0), `libraryScope` (FMOD, Wwise, HarfBuzz, Blaze, Newtonsoft...). Room for more hooks: `codeRegions(..., names)` reuses Debug / Cheat / Test functions (`spareWord`, whole words) that nothing branches to, with at most one pointer for Unity methods (their table entry) and none for native code, never Unreal (Blueprints call by name), never virtual, engine-called (On*, Internal*, ctors) or value-returning names (`unsafeToEmpty`); the entry becomes a ret. The corpus table has a `record` column. | 12 of 15 corpus games record (Nine Sols 8 -> 312 functions); JoJo, LOTR, P5R have no names. Not tried in-game. |
| **All-games table (0.15.13)** | `tests/corpus.sh <corpus>` runs every game of a local corpus (own dumps, never in git: `<TID>/main_copy.nso`, `game.txt` name + engine, optional `global-metadata.dat`, `list.txt` from tools/fetch_steam.py) through the app's path for its engine and through makeNative, with and without its list, and compares with `tests/corpus_baseline.txt` (addresses only). A game that hooked and no longer does, or hooks elsewhere, fails; tests/run.sh runs it when /corpus is mounted. Every hook rule change is judged on the whole table, not on one game. Generic filters added with it: a candidate whose callers mostly test its result right away is a check (IsUnlocked), not an unlock; a function passed over a third non-list strings has keys of its own; C# runtime method names (`managedMethodNames`) name hooks and drop query names. | 15 games: 9 hook (with lists), see the baseline. |
| **Ids from main (0.15.12)** | makeNative step 4, when nothing else hooks: UTF-16 id-shaped literals (A-Z, 0-9, _) made into objects at startup and kept in globals, loaded into x0..x3 before a call. Callees named like an unlock in the BRUTE runtime's method table ({L"UnlockAchievement", invoke stub}; the stub's first bl is the method) win; else the callee with the most literals spread over 8 KB+. The literals become the list. TowerFall → main+0xB9AC90 (its port emptied UnlockAchievement to `ret`; 18 calls remain), no PC list needed. | PC only. |
| **Recording, Unity / Unreal (0.15.10)** | An events file whose first line is `record`: Unity methods (game assemblies, not engine/libraries) or Unreal exec thunks whose names sound like events (`eventScore`: complete, defeat, boss, collect, unlock…; not update/get/ui…), best first, one u8 run counter each. Limited by the bytes after .bss and by the code room after .text (Nine Sols: 8; Sifu 92, Poppy 147). | PC only. |
| **Native script commands (0.15.8)** | `makeNative` step 3: `{name, handler}` pairs in .data whose name is about achievements/trophies (not get/is/check/reset…); the handler's last `bl` before `ret`, id register from `mov wN, w0` just before; hooked by number. Also 0.15.8: GOT/PLT relocations (ABS64, GLOB_DAT, JUMP_SLOT to main's own symbols) count as pointers, so exported functions called through the PLT aren't "uncalled". | Persona 5 Royal: `TROPHY_REQUEST` → 0x88EC40 (w1) on PC. Toy Story 3: `Achievements::AwardAchievement` really has no caller (port removed it): events file needed. |
| **Events, any engine (0.15.7)** | An events line's function: GameMaker name, Unreal UFUNCTION (exec thunk), Unity `Class.Method[/N]` (with metadata), or `main+0x...`. For ports that dropped achievements. | Checked on PC: Sifu (Unreal names + offset), Nine Sols (Unity). |
| **Unity: dead stubs, old static methods, flag arrays (0.16.9)** | `deadStub`: a non-virtual candidate whose code is just `ret` and that nothing calls or jumps to is left out ("empty and never called": the compiler dropped the calls); virtual ones stay (called through the vtable). `staticArgRegister` / `firstAccess` / `regAccess`: old il2cpp (Unity 2018 and earlier, metadata v24) gives static methods an unused null first argument, so the argument is x(k+1) when the code reads it first and not x(k). Number ids, when no candidate is left: `setsFlagByParam`, a called method of a trophy / achievement class taking one Int32 whose body does sxtw(id) + add to an array + strb/str of 1 at +0x20 (array[id] = 1), any name. Slots: only the PC list's ids count (`make(..., list_ids)`; the ids found in the game's files made 80 of a 30 list), and a numbered list gives its top number + 1. 32-bit mains (AArch32, 8-byte dynamic entries) are named as such in `loadImage` instead of "no relocations". | Phoenix Wright: Ace Attorney Trilogy 0100CB000A142000 build 4CF85F82: before, TrophyManager.UnlockTrophy (0xA35900, `ret`, no caller) with 80 slots and w0: never ran. Now TrophyCtrl.set_tropthy(in_id) 0x986180, w1 (callers zero x0), 4 callers (two tail calls: message flags, scenario clear), 31 slots named SUMMARY_ACHIEVEMENTS_n (callers pass 13 / 14 for T&T ep. 4 / 5 and 26 at start = First Steps). No room for the direct report (0x90 bytes after .text). Corpus: no change. Not tested in game. |
| **PlayStation lists for hooks by key (0.16.12)** | A by-name hook (GameMaker VM/YYC string ids) also gets the TrueTrophies list when `gmvm::Script::order` covers all its ids: the code entry that pushes every id (any script or event, not by name), first push first; `numbers[k]` = the int or decimal string pushed just before order[k] (conv skipped; a later number replaces an earlier one, since an array's index comes first), kept only when all distinct. A numbered table wins over a plain order. `truetrophies::rekey`: TROPHY_<number> -> key when numbered, else by position (Platinum first when the page has one more); the page must have n or n+1 trophies. List ids are then the game's keys, so the by-name naming applies. | Undertale: order from gml_Script_trophy_init with numbers 1-29 (item_1=1 ... donate_15=29), page 30 trophies (Platinum 0). Checked on the real game.win and page from a PC; not run on the console yet. |
| **PlayStation lists from TrueTrophies (0.16.11)** | After a Sony trophy hook (enum_name "Sony") that no list names (fewer than half named after `nameByNumber`), main.cpp `psnListFor` calls `truetrophies::fetchList(title, tid, slots)`: the sitemap of game pages (`sitemapgameitems.xml`, ~4.7 MB, 31k pages; their search is disallowed in robots.txt, game pages aren't), kept as `cache/truetrophies_games.txt` for 30 days; `candidates`: slug words minus trailing platform (PS3/PS4/PS5/Vita) and region (European/Asian/Japanese...) words, letters-and-digits key equal to the Switch title (TM signs and "for Nintendo Switch" dropped), or the title + Remastered/HD/...Edition later; main region first. At most 4 pages read; the first whose count fits the hook (same, or one less: no Platinum) is written as lists/<TID>.txt (old one kept as .bak) with ids TROPHY_<n> = the page's `--t:n` (PSN order, Platinum 0), so `byNumber` names the hook. Page parsing: `<li style="--t:N">`, `<a class="title">` name, next `<p>` description ("Secret" in the p tag = hidden), entities decoded. Portable part in truetrophies.cpp (tests/truetrophies_test.cpp on synthetic pages), downloads in truetrophies_switch.cpp. | Checked on the real pages from a PC: P4G's Vita page parses to 50 trophies, TROPHY_034 = The Other Self (as the hook found in game); candidates found for P4G (8 versions), Undertale, Ni no Kuni (4), Phoenix Wright, UCH. Not run on the console yet. |
| **GameMaker bytecode, VM runner (0.16.10)** | No `gml_` table in main: the game's code is bytecode in game.win / data.win. `source/gmvm.*` (portable) reads GEN8 (bytecode 15-17 only), SCPT, CODE, FUNC, STRG: the unlock script by name (`gmvm::unlockScriptName`, the YYC rule: achievement word + verb, no query/save/UI word), its runner number = SCPT index, and its ids = the string pushed last (conv skipped) before each `call` of it (FUNC's call chain); the script with most ids wins. Run in the console's game-files scan (`Analysis::gm_script`), passed to `makeGameMaker`. Runner side (`gmVmRunner`): DoCall found from "DoCall :: Execution Engine type error" (adrp+add), then within ±0x1000 a `bl` to a Script_Data-shaped leaf (bounds check, `adrp; ldr [got]; ldr [x, #off]; ldr x0, [x, w, sxtw/uxtw #3]; ret`) followed by a tail `b T` with no call between: T is the script entry (x0 = CScript*, w1 = argc, x2 = RValue args on the VM stack). The cave (`gmStringCaveCode` with `GmVmCall`) loads scripts[index] through the GOT and goes on only when it equals x0, then the YYC string path (kind 1 -> RefString -> char*, FNV-1a, table). No PC list needed; names are the game's ids. Tests: tests/make_test_gamewin.py + gmvm_test, tests/native/gm_runner.cpp (fake runner, -fPIC) in native_test.sh, report_emu GameMaker VM cases. | Undertale 010080B00AD66000 build 24DB41FC (v131072): `trophy_unlock(trophy_id)` (script 243) sets `global.trophy_state[id] = 1` and calls `psn_unlock_trophy` only on PS4/Vita (os_type 12/14; the PSN built-ins are one stub on Switch); 31 call sites, 29 ids (item_1-4, ruins, mouse, tundra, spaghetti, water, rain, fire, fire_2, fire_3, core, donate_1-15; PSN numbers 1-29 in trophy_init's order). Script_Data 0x9511C, GOT 0xAC35E0 (+8), entry 0x1476D0, cave 0x2994F0 with direct report. Base and update game.win both give script 243. Corpus: added, no regression. Not tested in game. |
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
