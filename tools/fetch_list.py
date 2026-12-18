#!/usr/bin/env python3
"""Achievement lists from other stores (PS4 / PS5, Xbox, GOG, Epic, Origin...), when Steam's doesn't fit.

1. Which versions exist (Exophase's public search; only the game's name is sent):

       python tools/fetch_list.py search "SUPERHOT"

   prints each store's version, its achievement count and its page.

2. Open the page you want in your browser, save it (Ctrl+S, "web page, HTML only"), then:

       python tools/fetch_list.py import page.html --tid 01001A500E8B4000 --source "PS4 trophy list"

   writes lists/<TID>.txt (name | description, PS / Xbox ids when the page has them). Pages from Exophase,
   PSNProfiles, TrueTrophies / TrueAchievements and most trophy sites work: each achievement's title and
   description are found by their class names. A text file works too (copied from the page: name and
   description on alternate lines, or "name | description" lines).

The pages themselves are read only from what you saved: these sites block scripts, and this tool doesn't try to
get around that. maps/<TID>.txt (see fetch_steam.py) is applied the same way. Lists are for your own use: don't
commit them (lists/ is in .gitignore).
"""
import argparse
import datetime
import html
import json
import os
import re
import sys
import urllib.parse
import urllib.request
from html.parser import HTMLParser

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fetch_steam import MAPS, clean, load_map  # noqa: E402

UA = {"User-Agent": "TrophyScout-list-fetcher/0.7"}


def get(url):
    req = urllib.request.Request(url, headers=UA)
    with urllib.request.urlopen(req, timeout=30) as r:
        return r.read().decode("utf-8", "replace")


def search(term):
    """[(title, platforms, awards, url)] from Exophase's public game search."""
    q = urllib.parse.urlencode({"q": term})
    d = json.loads(get("https://api.exophase.com/public/archive/games?" + q))
    out = []
    for g in d.get("games", {}).get("list", []):
        plats = ", ".join(p.get("name", "") for p in g.get("platforms") or [])
        out.append((g.get("title", ""), plats, g.get("total_awards", 0), g.get("endpoint_awards", "")))
    return out


# Class names of an achievement's parts, on the sites people save pages from.
TITLE = re.compile(r"(^|[\s_-])(award-title|achievement-title|trophy-title|title|name|ach-name|trophy-name)($|[\s_-])", re.I)
DESC = re.compile(r"(desc|description|award-description|achievement-description|trophy-description)", re.I)
ITEM = re.compile(r"(^|[\s_-])(award|achievement|trophy|ach)($|[\s_-])", re.I)
SKIP = {"script", "style", "noscript", "svg", "head"}


class Parts(HTMLParser):
    """Text of each element whose class says title or description, in page order, with the id-like data
    attributes of the achievement element around it (data-award-id, data-trophy-id...)."""

    def __init__(self):
        super().__init__(convert_charrefs=True)
        self.stack = []          # [tag, kind or None, text parts, item ids]
        self.parts = []          # (kind, text, item ids)
        self.skip = 0

    def handle_starttag(self, tag, attrs):
        a = dict(attrs)
        if tag in SKIP:
            self.skip += 1
        if tag in ("br", "img", "hr", "input", "meta", "link"):
            return
        cls = a.get("class") or ""
        kind = "title" if TITLE.search(cls) else "desc" if DESC.search(cls) else None
        ids = {k: v for k, v in a.items() if v and re.fullmatch(r"data-(award|trophy|achievement|ach)-?id", k)}
        if not ids and ITEM.search(cls):
            ids = {"item": "1"}
        self.stack.append([tag, kind, [], ids])

    def handle_endtag(self, tag):
        if tag in SKIP:
            self.skip = max(0, self.skip - 1)
        while self.stack:
            t, kind, text, _ = self.stack.pop()
            if kind and "".join(text).strip():
                ids = {}
                for e in self.stack:
                    ids.update(e[3])
                self.parts.append((kind, " ".join("".join(text).split()), ids))
            elif text and self.stack:
                self.stack[-1][2].extend(text)
            if t == tag:
                break

    def handle_data(self, data):
        if self.skip or not self.stack:
            return
        for e in reversed(self.stack):   # text belongs to the nearest title / description, else bubbles up
            if e[1]:
                e[2].append(data)
                return
        self.stack[-1][2].append(data)


def from_html(text):
    p = Parts()
    p.feed(text)
    p.close()
    out = []
    for kind, t, ids in p.parts:
        if kind == "title":
            if out and not out[-1][1] and out[-1][0] == t:
                continue
            aid = next((v for k, v in ids.items() if k != "item"), "")
            out.append([t, "", aid])
        elif out and not out[-1][1]:
            out[-1][1] = t
    # Titles without a description are page headings, not achievements, unless none has one.
    with_desc = [a for a in out if a[1]]
    return [tuple(a) for a in (with_desc or out)]


def from_text(text):
    lines = [html.unescape(x).strip() for x in text.splitlines()]
    lines = [x for x in lines if x and not x.startswith("#")]
    if any("|" in x for x in lines):
        out = []
        for x in lines:
            f = [c.strip() for c in x.split("|")]
            out.append((f[0], f[1] if len(f) > 1 else "", ""))
        return out
    return [(lines[i], lines[i + 1] if i + 1 < len(lines) else "", "") for i in range(0, len(lines), 2)]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("search", help="list a game's versions on each store (Exophase)")
    s.add_argument("game")
    i = sub.add_parser("import", help="make a list from a page saved in your browser, or a text file")
    i.add_argument("file")
    i.add_argument("--tid", required=True, help="Switch title id (16 hex digits)")
    i.add_argument("--source", help='what the page is, e.g. "PS4 trophy list" (default: the file name)')
    i.add_argument("--out", default="lists", help="output folder (default: lists)")
    i.add_argument("--maps", default=MAPS, help="id map folder (default: the repo's maps/)")
    args = ap.parse_args()

    if args.cmd == "search":
        rows = search(args.game)
        if not rows:
            sys.exit(f"Nothing found for {args.game!r}.")
        for title, plats, n, url in rows:
            print(f"{n:4} {title}  [{plats}]\n     {url}")
        print("\nOpen one in your browser, save it (Ctrl+S) and run: fetch_list.py import <file> --tid <TID>")
        return

    if not re.fullmatch(r"[0-9A-Fa-f]{16}", args.tid):
        sys.exit("--tid must be 16 hex digits")
    with open(args.file, encoding="utf-8", errors="replace") as f:
        text = f.read()
    achs = from_html(text) if re.search(r"<(html|div|li|table)\b", text, re.I) else from_text(text)
    achs = [a for a in achs if a[0]]
    if not achs:
        sys.exit("No achievements found in the page: save the page itself (HTML), or copy its list as text.")
    idmap, map_path = load_map(args.maps, args.tid)
    tid = args.tid.upper()
    os.makedirs(args.out, exist_ok=True)
    path = os.path.join(args.out, tid + ".txt")
    retrieved = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("# TrophyScout reference list: id | name | description\n")
        f.write(f"# source: {args.source or os.path.basename(args.file)}\n")
        f.write(f"# imported: {retrieved} from {os.path.basename(args.file)}\n# tid: {tid}\n")
        if idmap:
            f.write(f"# ids: the game's own keys from maps/{tid}.txt ({len(idmap)} mapped)\n")
        for name, desc, aid in achs:
            key = idmap.get(aid, idmap.get(name, aid))
            f.write(f"{clean(key)} | {clean(name)} | {clean(desc)}\n")
    print(f"{len(achs)} achievements -> {path}")
    if map_path:
        print(f"Ids mapped from {map_path} (by the page's id or by name)")
    print(f"Copy it to sdmc:/switch/TrophyScout/lists/{tid}.txt")


if __name__ == "__main__":
    main()
