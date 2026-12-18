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

Provenance: the list's header records the source url (never an API key), the retrieval time (UTC), the app id,
the title and --tid, which scout_batch (docs/BATCH.md) uses to match lists to games. Responses are cached in
<out>/.cache/ and reused unless --refresh. A name search that returns several games and no single exact title
stops with the candidates (exit 3) instead of picking one: pass the app id.

Id maps: when maps/<TID>.txt exists (committed, no store text: "<list id> = <game key>" lines), the list's ids are
replaced by the game's own keys, for games whose Switch code unlocks by names of its own (SUPERHOT:
ACH_BULLET_SHOT = bullet_to_bullet). The header then says which map was applied.

The list is for your own use: don't commit it (lists/ is in .gitignore).
"""
import argparse
import datetime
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


def norm(s):
    return " ".join(re.sub(r"[^0-9a-z]+", " ", s.lower()).split())


def find_app(term):
    if term.isdigit():
        return int(term), None
    q = urllib.parse.urlencode({"term": term, "cc": "us", "l": "english"})
    items = json.loads(get("https://store.steampowered.com/api/storesearch/?" + q)).get("items", [])
    if not items:
        sys.exit(f"No Steam game found for {term!r}: pass its app id instead.")
    exact = [i for i in items if norm(i["name"]) == norm(term)]
    if len(exact) == 1 or len(items) == 1:
        pick = (exact or items)[0]
        print(f"Using {pick['id']} {pick['name']}" + ("" if exact else " (the only search result)"))
        return int(pick["id"]), pick["name"]
    # Several candidates and no single exact title: ambiguous, never guessed.
    print(f"Ambiguous: {len(items)} Steam results for {term!r} and {len(exact)} exact title match(es):", file=sys.stderr)
    for i in items[:10]:
        print(f"  {i['id']}  {i['name']}", file=sys.stderr)
    print("Pass the right app id instead of the name.", file=sys.stderr)
    sys.exit(3)


def cached(cache, name, refresh, fetch):
    """fetch() -> (url, achievements, title). Cached as JSON with the retrieval time."""
    path = os.path.join(cache, name + ".json")
    if not refresh and os.path.exists(path):
        with open(path, encoding="utf-8") as f:
            d = json.load(f)
        print(f"Using the cached response from {d['retrieved']} ({path}; --refresh fetches again)")
        return d["url"], [tuple(a) for a in d["achievements"]], d.get("title"), d["retrieved"]
    url, achs, title = fetch()
    retrieved = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    os.makedirs(cache, exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        json.dump({"url": url, "retrieved": retrieved, "title": title, "achievements": achs}, f, indent=1)
    return url, achs, title, retrieved


def from_api(appid, key):
    q = urllib.parse.urlencode({"key": key, "appid": appid, "l": "english"})
    d = json.loads(get("https://api.steampowered.com/ISteamUserStats/GetSchemaForGame/v2/?" + q))
    out = []
    for a in d.get("game", {}).get("availableGameStats", {}).get("achievements", []):
        out.append((a.get("name", ""), a.get("displayName", ""), a.get("description", ""), bool(a.get("hidden"))))
    # The url as recorded: without the key.
    url = f"https://api.steampowered.com/ISteamUserStats/GetSchemaForGame/v2/?appid={appid}&l=english"
    return url, out, d.get("game", {}).get("gameName")


def from_community(appid):
    url = f"https://steamcommunity.com/stats/{appid}/achievements/?l=english"
    page = get(url)
    m = re.search(r"<title>[^<]*::\s*(.*?)\s*::[^<]*</title>", page)
    title = m.group(1).strip() if m else None
    return url, community_achievements(page), title


def community_achievements(page):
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


MAPS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "maps")


def load_map(folder, tid):
    """maps/<TID>.txt -> {list id: game key}; {} when there is none. '#' starts a comment."""
    path = os.path.join(folder, tid.upper() + ".txt") if tid else None
    out = {}
    if not path or not os.path.exists(path):
        return out, None
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.split("#", 1)[0].strip()
            if "=" not in line:
                continue
            a, b = (x.strip() for x in line.split("=", 1))
            if a and b:
                out[a] = b
    return out, path


def clean(s):
    return " ".join(s.replace("|", "/").split())


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("game", help="Steam app id or game name")
    ap.add_argument("--tid", help="Switch title id (16 hex digits): names the file <TID>.txt")
    ap.add_argument("--key", default=os.environ.get("STEAM_API_KEY"), help="Steam Web API key (optional)")
    ap.add_argument("--out", default="lists", help="output folder (default: lists)")
    ap.add_argument("--cache", help="response cache folder (default: <out>/.cache)")
    ap.add_argument("--refresh", action="store_true", help="fetch again even when a cached response exists")
    ap.add_argument("--maps", default=MAPS, help="id map folder (default: the repo's maps/)")
    args = ap.parse_args()

    if args.tid and not re.fullmatch(r"[0-9A-Fa-f]{16}", args.tid):
        sys.exit("--tid must be 16 hex digits")
    appid, name = find_app(args.game)
    cache = args.cache or os.path.join(args.out, ".cache")
    kind = "api" if args.key else "community"
    url, achs, title, retrieved = cached(cache, f"steam_{appid}_{kind}", args.refresh,
                                         lambda: from_api(appid, args.key) if args.key else from_community(appid))
    name = name or title
    if not achs:
        sys.exit(f"No achievements found for Steam app {appid}.")

    idmap, map_path = load_map(args.maps, args.tid)
    if idmap:
        achs = [(idmap.get(a[0], a[0]),) + tuple(a[1:]) for a in achs]
        print(f"Ids mapped to the game's keys: {sum(1 for k in idmap)} from {map_path}")
    os.makedirs(args.out, exist_ok=True)
    path = os.path.join(args.out, (args.tid.upper() if args.tid else f"steam_{appid}") + ".txt")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("# TrophyScout reference list: id | name | description | hidden\n")
        f.write(f"# source: Steam {appid}{' ' + name if name else ''}\n")
        f.write(f"# url: {url}\n# retrieved: {retrieved}\n# appid: {appid}\n")
        if name:
            f.write(f"# title: {clean(name)}\n")
        if args.tid:
            f.write(f"# tid: {args.tid.upper()}\n")
        if idmap:
            f.write(f"# ids: the game's own keys from maps/{args.tid.upper()}.txt ({len(idmap)} mapped)\n")
        for api, disp, desc, hidden in achs:
            f.write(f"{clean(api)} | {clean(disp)} | {clean(desc)}{' | hidden' if hidden else ''}\n")
    print(f"{len(achs)} achievements -> {path}")
    if args.tid:
        print(f"Copy it to sdmc:/switch/TrophyScout/lists/{args.tid.upper()}.txt")


if __name__ == "__main__":
    main()
