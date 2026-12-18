#!/usr/bin/env python3
"""Offline test of tools/fetch_steam.py: the network is replaced by canned responses (tests/run.sh runs it).
Checks ambiguity handling, the provenance header and the response cache."""
import io
import json
import os
import sys
import tempfile
from contextlib import redirect_stderr, redirect_stdout

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
sys.dont_write_bytecode = True
import fetch_steam  # noqa: E402

failures = 0
calls = []
SEARCH = {"items": [{"id": 10, "name": "Space Game"}, {"id": 11, "name": "Space Game: Remastered"},
                    {"id": 12, "name": "Space Game 2"}]}
PAGE = ('<title>Steam Community :: Space Game :: Achievements</title>'
        '{"internal_key":1,"api_name":"ACH_WIN","name":"Winner","description":"Win | once","hidden":false,"groupid":0}')


def fake_get(url):
    calls.append(url)
    if "storesearch" in url:
        return json.dumps(SEARCH)
    return PAGE


def check(cond, what):
    global failures
    if not cond:
        print("FAIL", what)
        failures += 1


fetch_steam.get = fake_get
# Several results, one exact title: that one.
with redirect_stdout(io.StringIO()):
    check(fetch_steam.find_app("space game") == (10, "Space Game"), "exact title picked")
# Several results, no exact title: refused (exit 3), never guessed.
err = io.StringIO()
try:
    with redirect_stderr(err), redirect_stdout(io.StringIO()):
        fetch_steam.find_app("space")
    check(False, "ambiguous search must stop")
except SystemExit as e:
    check(e.code == 3 and "Ambiguous" in err.getvalue() and "Space Game 2" in err.getvalue(), "ambiguous: candidates listed")

with tempfile.TemporaryDirectory() as d:
    argv = ["fetch_steam.py", "10", "--tid", "0100000000001000", "--out", d]
    sys.argv = argv
    calls.clear()
    with redirect_stdout(io.StringIO()):
        fetch_steam.main()
    with open(os.path.join(d, "0100000000001000.txt"), encoding="utf-8") as f:
        text = f.read()
    for want in ("# source: Steam 10 Space Game", "# url: https://steamcommunity.com/stats/10/achievements/",
                 "# retrieved: ", "# appid: 10", "# title: Space Game", "# tid: 0100000000001000",
                 "ACH_WIN | Winner | Win / once"):
        check(want in text, "list has " + want)
    check(len(calls) == 1, "one request")
    calls.clear()
    with redirect_stdout(io.StringIO()) as out:
        fetch_steam.main()
    check(not calls and "cached response" in out.getvalue(), "second run uses the cache")
    sys.argv = argv + ["--refresh"]
    with redirect_stdout(io.StringIO()):
        fetch_steam.main()
    check(len(calls) == 1, "--refresh fetches again")

# maps/<TID>.txt replaces the list's ids by the game's own keys.
with tempfile.TemporaryDirectory() as d:
    maps = os.path.join(d, "maps")
    os.makedirs(maps)
    with open(os.path.join(maps, "0100000000001000.txt"), "w", encoding="utf-8") as f:
        f.write("# comment\nACH_WIN = win_key  # trailing\n")
    sys.argv = ["fetch_steam.py", "10", "--tid", "0100000000001000", "--out", d, "--maps", maps]
    with redirect_stdout(io.StringIO()):
        fetch_steam.main()
    with open(os.path.join(d, "0100000000001000.txt"), encoding="utf-8") as f:
        text = f.read()
    check("win_key | Winner | Win / once" in text and "# ids: the game's own keys" in text, "map applied")

print("fetch_steam: all checks passed" if not failures else "fetch_steam: %d FAILURE(S)" % failures)
sys.exit(1 if failures else 0)
