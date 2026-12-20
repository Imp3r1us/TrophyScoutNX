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

Some games keep no trace of their achievements in the save: on Switch the unlock goes to a platform
layer that records nothing. For Unity il2cpp games the app can make an **unlock hook** by itself:

1. From `global-metadata.dat` it finds the enum named after achievements (Cocoon:
   `Geometric.Achievements.AchievementType`, 18 values) and the methods with code on Switch that take it
   and unlock (`PlatformManager.TriggerAchievementUnlock`). Their addresses come from the image's method
   table in main (found by the image's name, relocations applied: RELA or RELR).
2. It writes an Atmosph�re exefs patch (IPS32) for that exact build of main: the method's first instruction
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
which TrophyNX ignores), one without a rule takes the hook's, and the others are added with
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
achievements are labels, no id enum), It Takes Two (AngelScript), DAVE THE DIVER (an event counter enum).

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

**GameMaker games (YYC)** need a hand-made **events file**. Their scripts and object events are compiled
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

**Sturdier hooks (0.16.7).** When the game has no connection left to open (0x10801), the routine notes it and
stops trying for the rest of the session: the bits are still set and TrophyNX reads them from memory. A hook that
calls the game's own resync of earned achievements says so in its checks, and the running-game check shows how many
resync calls started and returned: if the game crashes soon after loading, suspect the resync first and uninstall.
`hook.txt` now holds a masked signature of each hooked function, so a PC tool can find it again in the game's next
version (`hook_cli --retarget <old hook.txt> <new main.nso>`, `scout_batch --retarget`): one match, several, or none,
never a guess.

**Checking that it works, on the console.** Start the game, press HOME, open TrophyScout from the album
and press **-** on the game list. Through Atmosph�re's cheat service (`dmnt:cht`) it reads the running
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
