#!/usr/bin/env python3
"""Offline test of tools/fetch_list.py: saved pages shaped like the trophy sites', text lists, maps."""
import io
import os
import sys
import tempfile
from contextlib import redirect_stdout

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
import fetch_list  # noqa: E402

failures = 0


def check(cond, what):
    global failures
    if not cond:
        print("FAIL", what)
        failures += 1


EXOPHASE = """<html><head><title>SUPERHOT Trophies</title><script>var x="<div class='award-title'>no</div>";</script></head>
<body><h2 class="title">SUPERHOT</h2>
<ul><li class="award gold" data-award-id="101"><div class="award-details">
  <div class="award-title"><a href="#">No they didn&#39;t</a></div>
  <div class="award-description"><p>Shoot down a bullet with a bullet.</p></div></div></li>
<li class="award bronze" data-award-id="102"><div class="award-title"><a>So it is possible!</a></div>
  <div class="award-description"><p>Cut a bullet <b>with</b> a katana.</p></div></li></ul></body></html>"""

PSNP = """<html><body><table class="zebra"><tr><td><a class="title" href="/t/1">Ratatatata!</a><br>
Kill 3 Red Dudes with one rifle burst.</td></tr></table>
<div class="trophy"><span class="trophy-name">Bored</span><span class="trophy-desc">Launch every app.</span></div></body></html>"""

a = fetch_list.from_html(EXOPHASE)
check(a == [("No they didn't", "Shoot down a bullet with a bullet.", "101"),
            ("So it is possible!", "Cut a bullet with a katana.", "102")], "exophase-like page: %r" % (a,))
b = fetch_list.from_html(PSNP)
check(("Bored", "Launch every app.", "") in b, "trophy-name / trophy-desc: %r" % (b,))
t = fetch_list.from_text("No they didn't\nShoot down a bullet.\n\nBored\nLaunch every app.\n")
check(t == [("No they didn't", "Shoot down a bullet.", ""), ("Bored", "Launch every app.", "")], "text pairs")

with tempfile.TemporaryDirectory() as d:
    page = os.path.join(d, "page.html")
    with open(page, "w", encoding="utf-8") as f:
        f.write(EXOPHASE)
    maps = os.path.join(d, "maps")
    os.makedirs(maps)
    with open(os.path.join(maps, "0100000000001000.txt"), "w", encoding="utf-8") as f:
        f.write("# test\n101 = bullet_to_bullet\nSo it is possible! = katana_to_bullet\n")
    sys.argv = ["fetch_list.py", "import", page, "--tid", "0100000000001000", "--source", "PS4 trophy list",
                "--out", d, "--maps", maps]
    with redirect_stdout(io.StringIO()):
        fetch_list.main()
    with open(os.path.join(d, "0100000000001000.txt"), encoding="utf-8") as f:
        text = f.read()
    for want in ("# source: PS4 trophy list", "# tid: 0100000000001000", "bullet_to_bullet | No they didn't |",
                 "katana_to_bullet | So it is possible! | Cut a bullet with a katana."):
        check(want in text, "list has " + want)

print("fetch_list: all checks passed" if not failures else "fetch_list: %d FAILURE(S)" % failures)
sys.exit(1 if failures else 0)
