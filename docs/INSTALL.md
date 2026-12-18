# TrophyScout: install and use

A step-by-step guide, from an empty SD card to a working achievement list for
[TrophyNX](https://github.com/Imp3r1us/TrophyNX). The [README](../README.md) explains how each part works in
detail; this page is the "what do I press" version.

> TrophyScout is a **0.x testing build**. Its findings and hooks are drafts: check them on the real game
> before you trust them.

## 1. What you need

| | Why |
|---|---|
| A Switch running **Atmosphère** custom firmware | homebrew, exefs patches (hooks) and the cheat service (hook check) |
| The **Homebrew Menu** (hbmenu) | to open TrophyScout; comes with Atmosphère setups |
| Your console's **`prod.keys`** | the system won't let homebrew read a game's code, so TrophyScout decrypts it itself. Dump them with Lockpick_RCM |
| **`title.keys`** (eShop games) | an eShop game's key is in its ticket, encrypted for your console. Lockpick_RCM dumps these too |
| **TrophyNX** (optional) | it shows the achievements; TrophyScout writes lists for it |
| A PC (optional) | for Steam lists (`tools/fetch_steam.py`, Python 3) and the PC checks |

Your keys are only read, never logged or uploaded. Never share them, and never put a key in an issue or a pull request.

## 2. Download

Open the [Releases page](https://github.com/Imp3r1us/TrophyScoutNX/releases). Every version has a release with
two files:

- `TrophyScout.nro`: the app.
- `TrophyScout-<version>-sd.zip`: the same app inside a `switch/` folder, ready to extract on the SD card.

Take the release marked **Latest** unless you need an older one (a hook made by one version can be checked with
a later one).

## 3. Install

1. Put the SD card in your PC (or use MTP / FTP from hbmenu).
2. Copy `TrophyScout.nro` to `sdmc:/switch/`, or extract the zip to the root of the SD card (same result).
3. Copy `prod.keys` (and `title.keys`) to `sdmc:/switch/`. TrophyScout looks in `sdmc:/switch/TrophyScout/`,
   then `sdmc:/switch/`, then the root of the card.
4. Put the card back and open the Homebrew Menu. **TrophyScout** is in the list.

On the first start TrophyScout creates `sdmc:/switch/TrophyScout/` with its folders.

**Updating** is the same: replace `sdmc:/switch/TrophyScout.nro`. The `TrophyScout/` folder (drafts, hooks,
lists) stays. If you used the old name *GameUnlockNX*, its `.nro` can go; its folder is still searched for keys.

**Memory.** Homebrew opened from the album (applet mode) gets much less memory than homebrew opened by holding
**R** while starting a game (title override). If an analysis of a big game fails from the album, use the
title override. The hook check (step 7) is the one thing that must run from the album, with the game running.

## 4. Analyze a game

1. The game list shows your installed games (and any dumped `main` you put in
   `sdmc:/switch/TrophyScout/games/<TITLEID>/main`).
2. **Up / Down** picks a game, **A** analyzes it. This reads the game's code, then its own files; it can take a
   minute on large games.
3. Results come in tabs:

| Button | Does |
|---|---|
| **A** | analyze the selected game |
| **Up / Down** | move / scroll |
| **Left / Right** | page up / page down in a tab |
| **L / R** (or ZL / ZR) | previous / next tab |
| **B** | back to the game list |
| **Y** (game list) | rescan the installed games |
| **Y twice** (Hook tab) | install or uninstall the hook |
| **X** | reload `keywords.txt` |
| **-** (game list) | check the running game's hook (step 7) |
| **+** | quit |

The tabs: **Summary** (engine, build, which TrophyNX reader to start from, notes), **Achievements** (ids found),
**Functions**, **Saves/keys**, **Files** (the game's own files), **Kw** (keyword matches) and, when one could
be made, **Hook**.

## 5. Turn the result into a TrophyNX list

TrophyScout writes a draft for every game it analyzes:

```
sdmc:/switch/TrophyScout/drafts/<TITLEID>.json
```

It has a reader guess, the save files it found and one achievement per id, marked `"_draft": "maybe"`. Open it
on the PC, fix the names and rules, then copy it to `sdmc:/switch/TrophyNX/games/<TITLEID>.json`.

The full report is in `sdmc:/switch/TrophyScout/output/<id>_analysis.txt`.

### Better names: a PC / PS4 list

The Switch code rarely holds the achievements' real names, but the PC version often uses the same ids. On a
PC, from a copy of this repository:

```sh
python tools/fetch_steam.py "COCOON" --tid 01002E700C366000
```

Copy the `lists/<TITLEID>.txt` it writes to `sdmc:/switch/TrophyScout/lists/` and analyze the game again: the
draft, the hook and the Achievements tab now use the real names, and list entries not found in the Switch
code are flagged. Matches marked `(?)` are guesses: check them.

For a PS4 list (or any other), write `lists/<TITLEID>.txt` yourself, one achievement a line:

```
# source: PS4 trophy list
id | name | description | hidden
name | description
```

## 6. Unlock hooks (games whose save shows nothing)

Some games record no achievement in their save. For many of them (Unity, Unreal, GameMaker, C# ports, games with
named functions) TrophyScout can make a **hook**: a small Atmosphère patch that notes each unlock in the game's
memory, plus TrophyNX rules that read it.

1. Analyze the game and open the **Hook** tab. It says what was found and the checks behind it. No hook means
   the tab tells you why.
2. Press **Y**, then **Y** again to confirm. This writes
   `sdmc:/atmosphere/exefs_patches/TrophyScout_<id>/<build>.ips` and adds the hook's achievements to
   `sdmc:/switch/TrophyNX/games/<id>.json`. The achievements already in that list keep their own rules, and the
   old list is saved as `.json.bak`.
3. **Restart the game** (close it completely) so the patch is applied.
4. To remove it, open the Hook tab again and press **Y** twice. That deletes the patch and removes exactly
   what the hook added to TrophyNX's list.

Important:

- **A game update changes the build.** Analyze the game again after updating it, and install the new hook.
- Only unlocks after the hook is installed are seen, except in Unity games whose hook can resend the old
  ones (`Resync` line in the Hook tab). Otherwise earn them again or use a save-based list.
- **Updated Unity games:** if the Hook tab refuses the metadata (method counts that don't match), start the
  game, press HOME, open TrophyScout from the **album** and press **-**. That copies the right metadata from the
  game's memory. Then analyze the game again from the Homebrew Menu.

## 7. Check that a hook works

1. Start the game and earn (or replay) something.
2. Press **HOME** (the game keeps running) and open TrophyScout from the **album**.
3. On the game list press **-**.

It reads the running game's memory through Atmosphère's cheat service and shows whether the patch is applied,
how many times the hooked functions ran, the last name passed (name-based hooks) and the achievements recorded.
The result is also written to `log.txt`.

### Finding the events (GameMaker and recording hooks)

When a port dropped its achievement calls, write an **events file** `sdmc:/switch/TrophyScout/events/<TITLEID>.txt`
whose first line is `record`, analyze, install the hook, then:

1. go just before the moment that earns the achievement and press **-** (snapshot),
2. back in the game, wait a few seconds, press **-** (this shows what always runs),
3. do the action and press **-**: the functions that ran only during it are listed.

Put the matching one in the events file (`ACH_CAT | gml_Object_obj_cat_Other_24`) instead of `record`, analyze
again and install the real hook. The README has the line formats for each engine.

## 8. Where everything is

```
sdmc:/switch/TrophyScout.nro              the app
sdmc:/switch/prod.keys, title.keys        your keys (never share)
sdmc:/switch/TrophyScout/
    log.txt                               every step, check this first when something fails
    drafts/<TITLEID>.json                 draft TrophyNX lists
    output/<id>_analysis.txt              full reports
    work/<id>/                            main_copy.nso, global-metadata.dat... for PC tools
    hooks/<id>/                           hook files, README, hook.txt (needed by the - check)
    lists/<TITLEID>.txt                   PC / PS4 lists you add
    events/<TITLEID>.txt                  events files you add
    keywords.txt                          extra search words (X reloads)
sdmc:/atmosphere/exefs_patches/TrophyScout_<id>/   installed hooks
sdmc:/switch/TrophyNX/games/<id>.json     TrophyNX's lists
```

## 9. Troubleshooting

| You see | Do |
|---|---|
| No game listed, or "keys" errors | `prod.keys` missing or old: dump again with Lockpick_RCM after a system update |
| An eShop game fails to decrypt | add `title.keys` next to `prod.keys` |
| `2002-6001` in the log | normal: the system refuses to mount game code for homebrew, TrophyScout falls back to the keys |
| An analysis fails on a big game from the album | open the Homebrew Menu by holding R while starting a game (more memory) |
| The hook does nothing | restart the game completely; check with **-**; after a game update, make the hook again |
| `-` says no `hook.txt` | analyze the game (0.9.2 or later) so the hook files are written |
| Anything else | read `sdmc:/switch/TrophyScout/log.txt` and include the relevant lines (no keys!) in an issue |

## 10. For developers: building and releasing

Build locally with Docker:

```sh
docker run --rm -m 6g -v "$PWD":/src -w /src devkitpro/devkita64 make -j3
docker run --rm -v "$PWD":/src -w /src devkitpro/devkita64 sh tests/run.sh   # host tests
```

Releases are built by GitHub Actions ([`.github/workflows/release.yml`](../.github/workflows/release.yml)):

- **New version:** change `APP_VERSION` in the `Makefile` and push to `main`. The workflow builds that commit
  in the devkitPro container and publishes release `v<version>` with `TrophyScout.nro` and the SD zip. Pushes
  that don't change the version build nothing.
- **By hand:** *Actions > Release builds > Run workflow*. Default: the current version if it has no release.
  *all versions*: every version in history without a release (each built from the last commit that has it).
  *rebuild*: also replace the files of releases that exist.
