# Console test checklist (TrophyScout 0.16.14)

Everything below was built and checked on the PC (corpus table, emulator) but never run in a game. One pass on the
Switch turns each line into a yes or a no. Tick the box, and note the result beside it.

## Before starting

- [ ] TrophyScout **0.16.14** NRO on the SD (`sdmc:/switch/TrophyScout.nro`).
- [ ] TrophyNX **0.38.1 or later** with its live module (0.33.1 or later). Older versions don't read `_hook_rule` and
      let a hook-only list hide the game's own list.
- [ ] Atmosphère's cheat service on (the `-` check reads memory through it).
- [ ] Each game updated to the version that is in the corpus. After an update, analyze again and reinstall the hook
      (the build changes).

**Two logs to read after each test:**

| Log | What to look for |
|---|---|
| `sdmc:/switch/TrophyScout/log.txt` | the `-` check: patch applied, how often the hooks ran, last name, bits set |
| `sdmc:/switch/TrophyNX/live_log.txt` | `UNLOCKED <id> (<name>) ... [memory, TrophyScout hook]`, or `[hook, reported by the game]` for a direct report |

**The `-` check:** while the game runs, press HOME, open TrophyScout from the **album**, press `-` on the game list.

## 1. Save-based unlocks are kept next to a hook (TrophyNX 0.38.1)

SIGNALIS `0100307018934000`, which lost 7 save-based unlocks when its hook list hid the built-in one.

- [ ] Analyze and install the hook (Hook tab, Y twice). `games/0100307018934000.json` should have
      `"created_list": true` if the SD had no list before.
- [ ] Start the game, load the save, then quit.
- [ ] TrophyNX shows the **7** save-based unlocks again.
- [ ] `live_log.txt` lists the source as the built-in or downloaded list **+** `games/0100307018934000.json`.

## 2. Achievement objects (0.15.17)

The id is read from a field of the achievement object instead of a string argument.

- [ ] **DAVE THE DIVER** `010097F018538000`: earn any achievement. The `-` check shows the hook ran and a bit set;
      `live_log.txt` has an `UNLOCKED` line with a Steam-style name.
- [ ] **Nine Sols** `0100D810170D0000`: earn any achievement. Write down the **last name's hash** the `-` check
      shows, even if no bit is set. Expected: probably no bit, because the id read is the save id
      (id + type name), not the Steam name. A no here confirms that the hook needs `XboxAch_ID` (+0x138) or
      `PsAch_ID` (+0x140) instead.

## 3. Turning a disabled achievement class back on (0.15.17)

- [ ] **Ultimate Chicken Horse** `0100FCF002A58000`: earn any achievement. The `-` check shows
      `NoAchievementChecker.SetAchievement` ran (count > 0) and a bit set. No crash at start or in a level.

## 4. Second hook on SIGNALIS (0.15.17)

- [ ] **SIGNALIS**: earn one achievement the save doesn't show. `NintendoAchievementsWorker.Unlock` ran
      (count > 0). Earlier sessions never set a bit, so a 0 here is still worth noting.

## 5. Recording when a port dropped its unlock calls (0.15.14)

On a game that already hooks, so a result is easy to check. Graveyard Keeper 2 `0100005027A18000` is the safest.

- [ ] Write `sdmc:/switch/TrophyScout/events/0100005027A18000.txt` with `record` as its first line, analyze,
      install the hook.
- [ ] Follow INSTALL.md section 7 ("Finding the events"): `-` before, `-` while idle, do the action, `-` after.
- [ ] The last `-` lists the achievement's function among those that ran only during the action.
- [ ] Delete the events file and reinstall the normal hook afterwards.

## 6. Unreal (0.15.x and 0.16.2)

- [ ] **GTA Trilogy** `0100C3C012718000` (0.16.2: hooked in the middle of a function, the first such cave): earn
      one GTA III achievement. No crash, and `UNLOCKED` with the right name.
- [ ] **Sifu** `01007B5017A12000` / **Poppy Playtime** `0100C3801C786000` (engine's WriteAchievementProgress):
      earn one achievement. `UNLOCKED` with the right name. Sifu only: load a save that already has achievements
      and check whether they come back at load (`m_OnSaveLoadedAchievements`, untested).

## 6b. Trophy names (0.16.18)

Make Undertale's and Persona 5 Royal's hooks again online: TrophyNX should show the PlayStation names ("The Ruins"...), and a P5R unlock should light the trophy whose name matches what was earned.

## 7. Direct report (0.15.20–0.16.16; off from 0.16.17)

0.16.17: check that Undertale 010080B00AD66000, with a hook made again, no longer freezes on an unlock and that the unlock shows through memory.

SUPERHOT gets 0x10801 (no session left) and still unlocks through memory. Check one game that has room.

- [ ] **Graveyard Keeper 2**: earn an achievement. `live_log.txt` has `[hook, reported by the game]`, and the `-`
      check's report status shows a connect without error.
- [ ] If it shows 0x10801 too, the next step is to connect at game start instead of at the first unlock.
- [ ] **SUPERHOT** (hook made again with 0.16.7): earn two achievements. The `-` check shows 1 attempt, `Latched`,
      and both achievements recorded (no connect per unlock after the first 0x10801).
- [ ] **Cocoon** (resync): load a save, then press `-`. The `Resync` line shows calls started = returned, with no
      warning.

## 8. Newer finders and lists (0.16.8–0.16.12)

- [ ] **Updater** (0.16.8): ZL on the game list offers the latest release, downloads it and restarts into it; a
      failed download leaves the old `.nro` in place.
- [ ] **Phoenix Wright: Ace Attorney Trilogy** `0100CB000A142000` build 4CF85F82 (0.16.9): hook on
      `TrophyCtrl.set_tropthy` (main+0x986180, w1). Start a new game: `First Steps` (id 26) should be recorded.
- [ ] **Undertale** `010080B00AD66000` build 24DB41FC (0.16.10, 0.16.12): GameMaker VM hook on script 243
      `trophy_unlock`. Earn the first one (`ruins`): recorded by name, and named from the TrueTrophies list.
- [ ] **TrueTrophies list on the console** (0.16.11): after analyzing Persona 4 Golden with no list on the SD,
      `lists/010062B01525C000.txt` is fetched (50 trophies) and `TROPHY_34` is named "The Other Self".

## 9. Keys and SUPERHOT (0.16.13, from a user's log)

- [ ] **Complete title.keys** (Lockpick_RCM on current firmware): Garfield - Escape From Monday, FEZ, Heavenly Bodies
      read `main` again. The log says `title key from title.keys, titlekek_XX` (0.16.12 failed every game here).
- [ ] **SUPERHOT** hook made by 0.16.13: start the Subway level. Before, the `-` check showed `Last name passed:
      0xA3C91014 (not in the list)`: that is `subway`, now in the table through the built-in id map. It should be
      recorded.

## 10. Hook into a Steam-made list (0.16.14)

- [ ] A game whose list on the SD (`switch/TrophyNX/games/<TID>.json`) was made from Steam (entries carry `"steam"`):
      install its hook (Y twice). Each achievement appears once in TrophyNX, with `_hook_rule` beside its own rule,
      not a second copy named after the internal id.

## Results

| # | Game | Result | Notes |
|---|---|---|---|
| 1 | SIGNALIS (lists) | | |
| 2 | DAVE THE DIVER | | |
| 2 | Nine Sols | | hash: |
| 3 | Ultimate Chicken Horse | | |
| 4 | SIGNALIS (2nd hook) | | |
| 5 | Graveyard Keeper 2 (recording) | | |
| 6 | GTA Trilogy | | |
| 6 | Sifu / Poppy Playtime | | |
| 7 | Graveyard Keeper 2 (direct report) | | status: |
| 8 | Updater | | |
| 8 | Phoenix Wright Trilogy | | |
| 8 | Undertale | | |
| 8 | TrueTrophies list (P4G) | | |
| 9 | Complete title.keys | | |
| 9 | SUPERHOT subway | | |
| 10 | Steam-made list, no duplicates | | |
