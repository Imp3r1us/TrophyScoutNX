# Unlock hooks (Unity il2cpp, Unreal Engine, GameMaker and other engines)

How TrophyScout makes and checks an unlock hook, engine by engine, for users. Moved out of the [README](../README.md).
Developer details (how each finder picks its target, per-game status) are in [HOOK_FINDERS.md](HOOK_FINDERS.md);
step by step on the console: [INSTALL.md](INSTALL.md) sections 6-7.

Some games keep no trace of their achievements in the save: on Switch the unlock goes to a platform
layer that records nothing. For Unity il2cpp games the app can make an **unlock hook** by itself:

1. From `global-metadata.dat` it finds the enum named after achievements (Cocoon:
   `Geometric.Achievements.AchievementType`, 18 values) and the methods with code on Switch that take it
   and unlock (`PlatformManager.TriggerAchievementUnlock`). Their addresses come from the image's method
   table in main (found by the image's name, relocations applied: RELA or RELR).
2. It writes an Atmosphère exefs patch (IPS32) for that exact build of main: the method's first instruction
   branches to code placed in the free space after `.text`, which sets bit `<value>` of a bit array in the
   free memory after `.bss`, replays the instruction and returns. A u32 before the bits counts the calls.
3. It writes a TrophyNX list with one `memory` rule per enum value (`u8`, `cmp "&"`, the bit's mask).

**Updated Unity games: take the metadata from the game.** Before 0.15 the RomFS copy of `global-metadata.dat`
was the base game's when the update's RomFS can't be mounted (`2002-3001`, every game so far), but main is
the update's (0.15 reads the update's patch itself; the steps below stay as the fallback): their method numbers don't line up, and a hook made from the pair would patch other
functions. TrophyScout now checks the pair first (most property accessors must be one load or store and
`ret` at their own slot, far more than one or two slots off) and makes no hook when it fails. To get the
right file: start the game, press HOME, open TrophyScout from the album and press **-**: it copies
`global-metadata.dat` from the game's memory to `work/<id>/global-metadata.mem.dat` (once per build; a game
TrophyScout hasn't analyzed yet is searched for any metadata version). The check compares method counts
(one slot per method index, or per method of each image), which match exactly when the pair is right:
Ittle Dew's copy from memory gives 26648 and 26648, its RomFS copy 24572.
Then analyze the game again: the hook is made from that copy, used only while its marker
(`global-metadata.mem.build`) names main's exact build (a game update makes it stale: press - again).
This also concerns the hooks made earlier for COCOON, Hollow Knight, Blasphemous, BALL x PIT and DAVE THE
DIVER: they came from base-game metadata with the update's main, so they are wrong; make them again this way.

The **Hook** tab shows what was found. Press **Y twice** to install (or uninstall) it on the SD card:
`atmosphere/exefs_patches/TrophyScout_<id>/<build>.ips`, and the hook's achievements go into
`switch/TrophyNX/games/<id>.json`: added to the list already there, not replacing it. TrophyNX takes one rule
per achievement, so one the list already has keeps its own rule (the hook's is kept beside it as `_hook_rule`,
which TrophyNX 0.38.1+ also reads: either rule unlocks), one without a rule takes the hook's, and the others are added with
`"_source": "trophyscout-hook"`. A by-name hook that matched a PC list adds only that list's achievements,
once each: names that matched none keep their bit in the patch but stay out of TrophyNX's list, and a second
name for the same achievement goes beside the first one's rule as `_hook_alt_rules` (0.16.0). Uninstall
takes out exactly that; the list as it was before installing is
also copied to `.json.bak`. Restart the game afterwards. The same files
plus a README are always written to `switch/TrophyScout/hooks/<id>/`.

**By name.** Many PC ports unlock with the achievement's name instead (`GrantAchievement("AC01")`,
`AwardAchievement("PROTECTED")`). Then the hook hashes the name it receives (FNV-1a of the UTF-16 string),
looks it up in a table of the known names (the PC list's ids, then ids found in the game) and sets that
name's bit. A name not in the table sets nothing; the last hash seen is kept after the call counter, to
find a missing one. Without a PC list the names are only the ids found in the game, so add one.

Unity 2017-2018 games (metadata v23 / v24.0 / v24.1) keep every method in one table; it's found too.

**Unreal Engine games** have no metadata file, but main keeps Unreal's reflection data, which is enough:

- every `UENUM` with its values (UHT's `FEnumeratorParam` arrays: `"EAchievement::ACHIEVEMENT_DQ1_FIELD", 1`);
  enums made of condition kinds (members named `..._COUNT`) are left out, and so are the members after
  `COUNT` / `MAX` (markers);
- every `UFUNCTION`'s exec thunk (name / pointer pairs). For the ones whose name unlocks, the thunk is
  followed to the C++ function it calls with the enum byte in `w1`; UHT's parameter list must show a
  parameter of the achievement enum's type (`RequestUnlockAchievement(AchievementId: EAchievement)`);
- nothing else may call or point to that function (empty functions can be merged). On Switch it is often
  an empty stub (`ret`): the cave sets the bit and returns.

Steam lists whose ids are only numbered (`ACHIEVEMENT_00` .. `ACHIEVEMENT_47`) name the achievements by the
enum's order when the names don't match (DRAGON QUEST I & II HD-2D: 48 of 48, checked by hand).

Tested on the PC with the copied files (not yet in-game): COCOON (enum, 18), BALL x PIT (`AchMgr.Earn(AchType)`,
64), Hollow Knight (by name: `SwitchPlatform.PushAchievementUnlock` and two award methods, 63 names),
Blasphemous (by name: `GrantAchievement`, 45 names; its progress achievements go through another method),
DRAGON QUEST I & II HD-2D Remake (Unreal: `RequestUnlockAchievement(EAchievement)`, 48; the achievements counted
through `CountupAchievementValue` may not pass there: check the call counter after one).

Not hookable automatically (checked): native games (their unlock code is game-specific: War in the North
builds an id table at startup, 01001DC025BC4000's `Achievements` class is never called), OCTOPATH II (its
achievements are labels, no id enum), It Takes Two (AngelScript). DAVE THE DIVER, once on this list (an event counter enum), is hooked since 0.15.17
through its achievement objects (below), and native games have finders of their own since 0.15.8 ("Any other engine").

**Unreal games that unlock from their own C++ code (0.16.2)**: some games keep an achievement enum but no
Blueprint function takes it (GTA: The Trilogy - Definitive Edition: the game queues the value and a per-frame
function unlocks it). Enums whose members have no `Type::` prefix are read too (`FIRST_DAY_ON_THE_JOB`). The
hook then goes where the game turns the value into its name: a function that looks the enum up by name and checks
the value against the enum's last one (`cmp w19, #134; b.gt`). That spot is inside the function, so its hook code
keeps every register it could disturb (x8-x17 and the flags) and puts them back. GTA Trilogy: 135 achievements for
the one title (San Andreas 0-47, Vice City 48-90, GTA III 91-134), hooked at main+0x9AE0D0 (w19). Not tested in game.

**Unreal games without an achievement enum (0.15.7)**: the engine's own Blueprint node
`WriteAchievementProgress` is hooked when the game has it, and the achievement's name (an FName) is read
from the engine's name pool inside the hook (found in main: every inlined name lookup points to it), then
matched with the PC list's ids (lowercase; at 100% progress only). Poppy Playtime and Sifu get it; it needs
the PC list (`tools/fetch_steam.py`).

**Native games with script commands (0.15.8)**: when main registers its script functions by name
(`TROPHY_REQUEST` in Persona 5 Royal), the game's unlock is the function such a command ends with; it is
hooked by number (`ACHIEVEMENT_0`...). 

**GameMaker games (YYC) without an achievement script** (see the next paragraphs for those that keep one) need a
hand-made **events file**. Their scripts and object events are compiled
into main, but main keeps GameMaker's table of their names (`gml_Object_obj_cat_Other_24`,
`gml_Script_dialogue_mansion_fall`) with each one's code. Ports often drop the achievement calls themselves
(Katana ZERO: none of its 22 Steam ids is left, and `steam_set_achievement` is an empty stub that nothing
calls), but the events that earned them are still there. Put `switch/TrophyScout/events/<id>.txt` on the SD
card, one line per hook, and analyze the game again:

    # id | GML function | note
    ACH_COFFIN_HEAD | gml_Object_obj_coffinhead_Destroy_0 | Coffin Head destroyed
    probe_ACH_CAT | gml_Object_obj_cat_Other_24 | petting?

**Any game (0.15.7):** an events file works for every engine, for games whose port dropped its
achievements. A line's function can also be an **Unreal** function by name (its Blueprint thunk, e.g.
`Achievement_CheckDeathlessBoss`), a **Unity** method `Class.Method` or `Namespace.Class.Method`
(`/2` picks the overload with 2 parameters), or an **offset in main** `main+0x1A2B3C` for any binary game
(from a disassembler or a symbol map):

    ACH_BOSS | Achievement_CheckDeathlessBoss | Unreal
    ACH_JADE | AchievementSetting.CheckAllJade | Unity
    ACH_END  | main+0x272CC08 | any game

Line `n` sets bit `n` each time its function runs. The ids are the PC list's (for the names). Lines whose id
starts with `probe_` are only for finding the right event: they show up in the **-** check but not in
TrophyNX's list (with only probes, installing leaves TrophyNX's own list alone). Play the moment, check
which bits are set, then rename the line that matched. When there's no room after `.text` (Katana ZERO has
32 bytes), the hook code goes into an outdated script that nothing calls (a name with the word `old`, like
`draw_sprite_recolored_old`, not a dialogue), whose entry becomes a bare `ret`.

**GameMaker games that keep their achievement script.** Katana ZERO 1.0.5 has
`trigger_steam_achievement("ACH_CAT")` (an empty stub on Switch) called from 19 places. Without an events
file, TrophyScout looks for such a script (`gml_Script_*achievement*` with a verb: trigger, unlock, award...,
not save / load / reset) and hooks it by name: the cave follows `args[0]` (a string RValue) to its text,
hashes it (FNV-1a over the bytes) and sets that name's bit, like the Unity by-name hooks. Without such a
script, it makes the recording hook below. **Tested in-game** (Katana ZERO 1.0.5): Prism key, Don't hang up!
and Feline Persuasion were recorded as they were earned, with the name the game passed.

**C# ports (MonoGame, 0.15.11-0.15.12):** games like Slay the Spire and TowerFall keep their achievement
ids as string objects. The hook follows them to the unlock function; when the PC list doesn't match, the ids
are read from the game itself (TowerFall: its 18 ids, even though the port emptied the unlock function).

**Recording outside GameMaker (0.15.10, every engine since 0.15.14):** an events file whose first line is
`record` also works for Unity, Unreal, C# ports and native games that ship their function names. It records the game's methods / Blueprint functions whose names sound like events
(boss, defeat, complete, collect, unlock...), as many as main has room for.

**Recording (to find the events).** Guessing events from their names doesn't work well (Katana ZERO's cat
"user events" run whenever a cat is on screen). A GameMaker game with no events file, or one whose first
line is `record`, gets a **recording hook** instead: about 2000 functions that don't run every frame (user /
other events, Destroy, CleanUp, alarms, keys, collisions, scripts, Create; not Step / Draw) each count their
runs in a byte after `.bss`. It unlocks nothing and leaves TrophyNX's list alone. Each **-** check saves a
snapshot (`hooks/<id>/record.snap`) and lists the functions that ran since the last check but not in the
interval before it, fewest runs first:

1. install the recording hook, restart the game and go just before the moment;
2. **-** (snapshot), back to the game, do nothing for a few seconds, **-** (what always runs);
3. do the action, **-**: the events that ran only during the action are listed (and written to the log).

Then put the event that matches in the events file (`ACH_CAT | gml_...`) and analyze again for the real hook.

**Achievements earned before the hook (0.15.16).** A hook sees unlocks from the moment it runs. On PC, many
games resend every earned achievement when the save loads (that is why Goldberg shows old ones); some Switch
ports keep that method but never call it (Cocoon: `StartupSequence.SyncAchievementUnlockState`). For Unity
games the hook then calls it itself, from a method that runs once the save is there (its 16th, 256th, 4096th...
run), and what it resends goes through the hooks like a new unlock. The Hook tab shows it on a `Resync` line.
When the game has no such method, or no hook at the time the achievement was earned, old achievements stay
locked: earn them again, or use a save-based list.

**Achievement objects and emptied classes (0.15.17).** Some games unlock an achievement object rather than an
enum or a name (DAVE THE DIVER: `AchievementManager.UnlockAchievement(AchievementData)`): the hook reads the
object's id string from its field (found from its `get_Id` getter). Some ports swap their achievement class for an
empty one (Ultimate Chicken Horse: `NoAchievementChecker`, every check a bare `ret`): the patch sends each empty
method back to the real one of the class it replaces (`AchievementChecker`), and hooks the call they all end in
(`SetAchievement(save, "name")`). The Hook tab shows it on a `Re-enable` line. When there is no room after the code for
the hook, it goes into a debug function nothing calls, as recording does.

**The game's own names and its platform objects (0.15.18).** SUPERHOT unlocks by names of its own
(`bullet_to_bullet`, `hall_of_fame`), not Steam's ids (`ACH_BULLET_SHOT`), and its `ReportPlatformAchievement(key)`
is inlined everywhere: no call reaches it. Every unlock ends in the Switch platform object it looks up by key
(`SystemAchievementManager.get_Item(key)` -> `SystemAchievement.Report()` / `CompleteAchievement()`), which keeps
the key in a plain field with no getter (`Key`, offset from il2cpp's `fieldOffsets`). TrophyScout now:

- takes an object's id from a string field named like one (`Id`, `Key`, `ApiName`...) when no getter loads it;
- hooks the console's own layer first (classes named `System...`, `Switch...`, `Nintendo...`);
- reads the C# literals the code passes as names (il2cpp's string literal slots: v24 usage pairs, v27+ encoded slots,
  following a `this.key` store to its reload), to the hooked methods and to the achievement lookups taking a key.
  When none of the PC list's ids is anywhere in the game's literals, those names are the list (at least 4, from half
  the calls or more), and the PC entries are matched to them by words. SUPERHOT: 29 names, 8 of Steam's 11 named
  (`bullet_to_bullet`, `katana_to_bullet` and `rifle_kill_3` are Steam's three others, by hand: `maps/`). Not tested in game yet.

**Other platforms' code, Goldberg-like (0.15.19).** Ports keep their other backends (`SteamAchievements`,
`PS4TrophyManager`, `Microsoft.Xbox.Gdk`...). They were always left out as dead code; now such an unlock is kept when
the game's own code calls it (a call from a class that isn't another platform's, an SDK sample or a test), ranked
after the Switch's own candidates. An achievement object's id may also be another platform's field (`SteamId`,
`XboxAch_ID`, `GogAchievementName`) when it has no plain `Id` / `Key`. No corpus game needs either yet (SIGNALIS's
GDK unlock is called only by the SDK's sample script, and stays out).

**PS4 / PS5 trophy code in native ports (0.16.0).** The same rule now covers native games' exported symbols
(`PS4Trophies::UnlockTrophy`, `TrophyManagerOrbis::Unlock`...; Sony SDK words `orbis`, `prospero`, `sony`, `sceNp`
count as another platform): kept, after every other candidate, when a function that isn't another platform's calls
it. One that nothing calls was disabled for the Switch: the Hook tab's log says so, since a hook there would never
run. A survey of the 19 corpus games found no PS4/PS5 unlock code left in any Switch build: Unity compiles it out
(`#if UNITY_PS4`), and native ports don't link Sony's trophy library.

**Direct report to TrophyNX (0.15.20).** The hook still sets its bit, and now, the first time a bit goes from 0 to 1,
it also tells TrophyNX's live module directly: it connects to the module's `tnx:hook` port and sends the game's
build, the bit's place and its mask (one message, closed at once). The module (sys-trophynx 0.32.0 or later) unlocks
the matching achievement of the hook's list and shows the popup right away, even when the memory rules aren't
reading the game (cheat service off, safe mode). With an older TrophyNX, or the module off, nothing is sent and the
memory rule reads the bit as before. A shared 192-byte routine goes at the start of the hook's code room; when the
longer code doesn't fit, the patch is the plain one (every corpus game fits).

**Is TrophyNX listening? (0.15.21)** The Hook tab and the running-game check (`-` on the game list) now say whether
TrophyNX's live module is listening on `tnx:hook` (TrophyNX 0.37.0 or later): unlocks then show at once. If it isn't,
they say so and that the bits still work, through the memory rules, with Atmosphere's cheats on. `hook.txt` records
whether the patch carries the direct report. TrophyNX 0.37.0+ also warns, once per game version, when the game was
updated and its TrophyScout patch is for the old version: analyze the game again to make a new one.

**Direct report fixed (0.16.0).** Patches made by 0.15.20 and 0.15.21 connected to `tnx:hook` but sent an empty
report (offset and mask 0), which TrophyNX ignores: the console's kernel clears registers x8-x17 on return from every
system call, and the routine kept the bit's place there. The routine now keeps them (and the game's x8) on the stack.
Unlocks still came through the memory rules; make the hook again to get instant reports. TrophyNX's log says
`that report comes from a TrophyScout 0.15.20-0.15.21 patch` when it receives one.

**Real names for more PlayStation ports (0.16.18).** Undertale and Persona 5 Royal showed "Donate 1" or
"Achievement 0" in TrophyNX: their hooks didn't get the PlayStation list's names. Make their hooks again (with
the Switch online) to get the trophy names from TrueTrophies.

**Direct report off (0.16.17).** The report could freeze the game: the game waits for TrophyNX to answer, and
TrophyNX never did. Undertale froze on its first unlock. Hooks now only set their bits, and TrophyNX picks them up from
memory as before. Make an existing hook again to get the safer patch.

**Sturdier hooks (0.16.7).** When the game has no connection left to open (0x10801), the routine notes it and
stops trying for the rest of the session: the bits are still set and TrophyNX reads them from memory. A hook that
calls the game's own resync of earned achievements says so in its checks, and the running-game check shows how many
resync calls started and returned: if the game crashes soon after loading, suspect the resync first and uninstall.
`hook.txt` now holds a masked signature of each hooked function, so a PC tool can find it again in the game's next
version (`hook_cli --retarget <old hook.txt> <new main.nso>`, `scout_batch --retarget`): one match, several, or none,
never a guess.

**Checking that it works, on the console.** Start the game, press HOME, open TrophyScout from the album
and press **-** on the game list. Through Atmosphère's cheat service (`dmnt:cht`) it reads the running
game's memory and shows whether the patch is applied (each hooked method's first instruction), how many
times the hooked methods ran, the last name passed (by-name hooks) and which achievements were recorded.
It needs the `hook.txt` the analysis writes in `switch/TrophyScout/hooks/<id>/` (0.9.2 and later).

**With a save-based list:** since 0.15 installing adds to TrophyNX's list instead of replacing it, so its save
rules (which count past progress) stay, and the hook fills in the achievements the save can't show.

**Checks.** The Hook tab, the log and the end of the analysis report list the checks behind the verdict:
metadata method counts (`24572 vs 26648`: refused), candidates left out for a PC-relative first instruction
(refused, never guessed) or for having no callers, bytes free after `.bss` against bytes needed, matched PC ids.
When the free memory after `.bss` is tight the layout shrinks before giving up: the counter moves to a 4-byte
boundary, then (by name) the last name's hash is left out.

**Any other engine.** When none of the above applies (or an Unreal game has no achievement enum), TrophyScout
looks for an unlock function that doesn't depend on the engine:

1. **Exported C++ symbols** (many ports keep them): a function whose name says achievement or trophy and
   unlocks (`Achievements::Unlock(int)`, `UnlockTrophy(const char*)`), with a number, an enum or a string as
   its first parameter. The register is the one the callers fill just before the call. Setters
   (`SetTrophy(int)` on a race results screen) and UI classes are left out.
2. **The PC list's ids as strings in main** (C or UTF-16): the one function they are all passed to. A string
   helper called with much else (Katana ZERO's string constructor, Slay the Spire's Java strings) is left out.

Functions that nothing calls on Switch are left out: a dead hook never fires. Numbers set that bit
(`ACHIEVEMENT_<n>` in the list: earn one in-game and check which bit), names set that name's bit.
`tests/native_test.sh` builds a tiny libnx program with both kinds and checks they are found.

Limits: only unlocks after the patch is installed are seen; a game update changes the build, so make the
hook again; functions that start with a PC-relative instruction are skipped (except `adrp`, which the cave
rewrites, and a bare `ret`). The enum names are only a draft: rename them in the list.

On a PC: `sh tests/hook_games.sh` makes the hooks for every `switch-output/work/<id>/` that has a
`main_copy.nso` (Unity games also need `global-metadata.dat` there).
