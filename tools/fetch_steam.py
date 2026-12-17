#!/usr/bin/env python3
"""Fetch a game's Steam achievement list as a TrophyScout reference list.

    python tools/fetch_steam.py "COCOON" --tid 01002E700C366000
    python tools/fetch_steam.py 1497440 --tid 01002E700C366000

Writes lists/<TID>.txt (or lists/steam_<appid>.txt without --tid). Copy it to
sdmc:/switch/TrophyScout/lists/<TID>.txt and analyse the game again: TrophyScout matches the
Steam ids / names to what it finds in the Switch code and names the drafts and hook lists.

Needs no API key: the ids, names and descriptions come from the public achievements page of
the game on the Steam community site. With --key (or STEAM_API_KEY), Steam's Web API schema is
used instead. Only the game's name or app id is sent to Steam.

The list is for your own use: don't commit it (lists/ is in .gitignore).
"""
import argparse
import json
import os
import re
import sys
import urllib.parse
import urllib.request

UA = {"User-Agent": "TrophyScout-list-fetcher/0.6"}


def get(url):
    req = urllib.request.Request(url, headers=UA)
    with urllib.request.urlopen(req, timeout=30) as r:
        return r.read().decode("utf-8", "replace")


def find_app(term):
    if term.isdigit():
        return int(term), None
    q = urllib.parse.urlencode({"term": term, "cc": "us", "l": "english"})
    items = json.loads(get("https://store.steampowered.com/api/storesearch/?" + q)).get("items", [])
    if not items:
        sys.exit(f"No Steam game found for {term!r}: pass its app id instead.")
    exact = [i for i in items if i["name"].lower() == term.lower()]
    pick = (exact or items)[0]
    if len(items) > 1:
        print("Steam results:", ", ".join(f"{i['id']} {i['name']}" for i in items[:6]))
    print(f"Using {pick['id']} {pick['name']} (pass the app id to choose another)")
    return int(pick["id"]), pick["name"]


def from_api(appid, key):
    q = urllib.parse.urlencode({"key": key, "appid": appid, "l": "english"})
    d = json.loads(get("https://api.steampowered.com/ISteamUserStats/GetSchemaForGame/v2/?" + q))
    out = []
    for a in d.get("game", {}).get("availableGameStats", {}).get("achievements", []):
        out.append((a.get("name", ""), a.get("displayName", ""), a.get("description", ""), bool(a.get("hidden"))))
    return out


def from_community(appid):
    page = get(f"https://steamcommunity.com/stats/{appid}/achievements/?l=english")
    text = page.replace('\\"', '"').replace("\\\\", "\\")
    out, seen = [], set()
    for m in re.finditer(r'\{"internal_key":\d+,"api_name":.*?"groupid":\d+\}', text):
        try:
            a = json.loads(m.group(0))
        except ValueError:
            continue
        if a["api_name"] in seen or a.get("archived"):
            continue
        seen.add(a["api_name"])
        out.append((a["api_name"], a.get("name", ""), a.get("description", ""), bool(a.get("hidden"))))
    if out:
        return out
    # Older page layout: names and descriptions only.
    for name, desc in re.findall(r"<h3>(.*?)</h3>\s*<h5>(.*?)</h5>", page, re.S):
        out.append(("", re.sub(r"<[^>]+>", "", name).strip(), re.sub(r"<[^>]+>", "", desc).strip(), False))
    return out


def clean(s):
    return " ".join(s.replace("|", "/").split())


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("game", help="Steam app id or game name")
    ap.add_argument("--tid", help="Switch title id (16 hex digits): names the file <TID>.txt")
    ap.add_argument("--key", default=os.environ.get("STEAM_API_KEY"), help="Steam Web API key (optional)")
    ap.add_argument("--out", default="lists", help="output folder (default: lists)")
    args = ap.parse_args()

    if args.tid and not re.fullmatch(r"[0-9A-Fa-f]{16}", args.tid):
        sys.exit("--tid must be 16 hex digits")
    appid, name = find_app(args.game)
    achs = from_api(appid, args.key) if args.key else from_community(appid)
    if not achs:
        sys.exit(f"No achievements found for Steam app {appid}.")

    os.makedirs(args.out, exist_ok=True)
    path = os.path.join(args.out, (args.tid.upper() if args.tid else f"steam_{appid}") + ".txt")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("# TrophyScout reference list: id | name | description | hidden\n")
        f.write(f"# source: Steam {appid}{' ' + name if name else ''}\n")
        for api, disp, desc, hidden in achs:
            f.write(f"{clean(api)} | {clean(disp)} | {clean(desc)}{' | hidden' if hidden else ''}\n")
    print(f"{len(achs)} achievements -> {path}")
    if args.tid:
        print(f"Copy it to sdmc:/switch/TrophyScout/lists/{args.tid.upper()}.txt")


if __name__ == "__main__":
    main()
