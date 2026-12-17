#!/usr/bin/env python3
"""End-to-end test of scout_batch on tests/make_batch_fixture.py's synthetic games (tests/run.sh runs it).
Usage: batch_e2e.py <scout_batch binary> <fixture dir> <work dir>
Runs the real binary several times: first run, unchanged re-run (cache), a hand-edited draft, a changed input,
an interrupted batch resumed, a dry run. Exits 1 on the first failed check."""
import json
import os
import subprocess
import sys

binary, fx, work = sys.argv[1], sys.argv[2], sys.argv[3]
games, lists = os.path.join(fx, "games"), os.path.join(fx, "lists")
out = os.path.join(work, "batch-out")
G1 = "0100000000001000"
failures = 0


def check(cond, what):
    global failures
    if not cond:
        print("FAIL", what)
        failures += 1


def run(*extra):
    p = subprocess.run([binary, games, out, "--lists", lists] + list(extra), capture_output=True, text=True)
    return p.returncode, p.stdout + p.stderr


def report(gid):
    with open(os.path.join(out, "games", gid, "report.json"), encoding="utf-8") as f:
        return json.load(f)


def summary():
    with open(os.path.join(out, "summary.json"), encoding="utf-8") as f:
        return json.load(f)


def cand(r, ident):
    for c in r["achievements"]:
        if c["id"] == ident or c["name"] == ident:
            return c
    return None


def tree():
    snap = {}
    for root, _, files in os.walk(work):
        for n in files:
            p = os.path.join(root, n)
            st = os.stat(p)
            snap[p] = (st.st_size, st.st_mtime_ns)
    return snap


# 1. First run: every game gets a report, failures don't stop the batch.
code, log = run()
check(code == 0, "first run exits 0: " + log[-400:])
for gid in (G1, "0100000000002000", "0100000000003000", "0100000000004000"):
    check(os.path.exists(os.path.join(out, "games", gid, "report.json")), gid + " has a report")
    check(os.path.exists(os.path.join(out, "games", gid, "report.txt")), gid + " has a text report")
s = summary()
c = s["counts"]
check(c["discovered"] == "4" if isinstance(c["discovered"], str) else c["discovered"] == 4, "4 discovered")
check(int(c["unsupported"]) == 2, "2 unsupported (random bytes, no main)")
check(int(c["partial"]) == 1, "1 partial (corrupted NSO)")
check(int(c["complete"]) == 1, "1 complete")
check(int(c["with_external_list"]) == 1, "1 game with an external list")
check(int(c["with_promising_save_fields"]) == 1, "1 game with promising save fields")
unsup = {u["id"]: u["reason"] for u in s["unsupported"]}
check("no NSO0 magic" in unsup.get("0100000000002000", ""), "random main: reason given")
check("no main" in unsup.get("0100000000003000", ""), "missing main: reason given")

r4 = report("0100000000004000")
st4 = {x["name"]: x for x in r4["stages"]}
check(st4["main"]["state"] == "failed" and st4["main"]["reason"], "corrupted NSO: main stage failed with its error")
check(st4["recommend"]["state"] == "completed", "corrupted NSO: later stages still ran")

r = report(G1)
check(r["schema"] == "trophyscout.feasibility" and int(r["schema_version"]) == 1, "schema named")
check(r["game"]["title"] == "Test Game One" and r["game"]["version"] == "1.0.2", "identity from info.txt")
check(r["engine"]["confidence"] == "medium", "engine from main only: medium confidence")
stages = {x["name"]: x for x in r["stages"]}
check(stages["unity_il2cpp"]["state"] == "skipped" and stages["unity_il2cpp"]["reason"].startswith("missing: global-metadata.dat"),
      "Unity without metadata: skipped, prerequisite named")
check(any("global-metadata.dat" in m for m in r["missing_prerequisites"]), "missing metadata listed")
check(stages["unreal_reflection"]["reason"].startswith("n/a"), "Unreal stage not applicable")
check(stages["hook"]["state"] == "completed", "hook stage ran")
check(r["hooks"][0]["finder"] == "native" and not r["hooks"][0]["ok"], "hook: any-engine finder, no hook on the synthetic main")

srcs = {os.path.basename(x["path"]): x for x in r["external_lists"]["sources"]}
check(srcs[G1 + ".txt"]["status"] == "accepted", "list named after the title id accepted")
check(srcs[G1 + ".txt"]["url"].startswith("https://") and srcs[G1 + ".txt"]["retrieved"], "provenance kept")
check(srcs["ps4_list.txt"]["status"] == "accepted", "list with the tid header accepted")
check(srcs["same_title.txt"]["status"] == "rejected" and "title alone" in srcs["same_title.txt"]["why"], "title-only list rejected")
check(srcs["other_tid.txt"]["status"] == "rejected", "list of another title rejected")
defs = [d for d in r["external_lists"]["definitions"] if d["name"] == "Boss Rush"]
check(len(defs) == 1 and len(defs[0]["sources"]) == 2, "Boss Rush deduplicated, both sources kept")

boss = cand(r, "ACH_BOSS_RUSH")
check(boss is not None, "ACH_BOSS_RUSH candidate")
if boss:
    stt = boss["statuses"]
    for want in ("external_definition_found", "internal_identifier_found", "candidate_save_field_found", "generated",
                 "validated_on_switch"):
        check(want in stt, "ACH_BOSS_RUSH has " + want)
    check("manual_review_required" not in stt, "validated candidate needs no review")
    check(any(e["basis"] == "validated" for e in boss["evidence"]), "validation evidence attached")
ghost = cand(r, "Ghost")
check(ghost is not None and ghost["statuses"][0] == "external_definition_found", "Ghost: external only")
check(ghost is not None and "tested_on_pc" not in ghost["statuses"], "a record for an ungenerated achievement doesn't apply")
check(any("Ghost" in w or "ACH_NOT_IN_GAME" in w for w in r["warnings"]), "ignored validation record warned")
check(r["validation"]["status"] == "some_validated_on_switch", "validation status")
check(any(t["procedure"].startswith("SYNTHETIC") for t in r["validation"]["tests"]), "exact procedure recorded")

files = {f["path"]: f for f in r["save_analysis"]["files"]}
check(files["enc.dat"]["format"] == "high_entropy" and "encrypted" in files["enc.dat"]["limitation"], "encrypted save: limitation")
check(not files["enc.dat"]["fields"], "encrypted save: not read as raw values")
check(files["progress.gz"]["format"] == "gzip" and files["progress.gz"]["limitation"], "gzip save: limitation")
flds = {f["location"]: f for f in files["slot.bin"]["fields"]}
check(flds["0x0010"]["category"] == "boolean_flag" and flds["0x0010"]["event_specific"], "slot flag: event-specific")
check(flds["0x0020"]["endianness"] == "big" and flds["0x0020"]["category"] == "counter", "slot counter: big endian")
check(flds["0x0030"]["noise"], "slot timestamp: noise")
jf = {f["location"]: f for f in files["save.json"]["fields"]}
check(jf["stats.playTime"]["category"] == "playtime_like" and jf["stats.playTime"]["noise"], "playTime: noise")
check(jf["lastSaved"]["category"] == "timestamp_like", "lastSaved: timestamp")
check("ACH_BOSS_RUSH" in jf["stats.bossRush"]["correlation"], "bossRush key correlated")
check(all(x["reason"] and (x["evidence"] or x["missing"]) for x in r["recommendations"]), "every recommendation has a reason and evidence")
tiers = [int(x["tier"]) for x in r["recommendations"]]
check(tiers == sorted(tiers), "recommendations ranked by tier")
draft = os.path.join(out, "drafts", G1 + ".json")
check(os.path.exists(draft) and os.path.exists(os.path.join(out, "drafts", G1 + ".provenance.json")), "draft + provenance")
check(any(x["name"] == "draft schema" and x["ok"] for x in r["validation"]["pipeline_checks"]), "draft schema check passed")
check(os.path.exists(os.path.join(out, "games", G1, "cache", "lists", "provenance.json")), "lists cached with provenance")

# 2. Same inputs, same tool: nothing re-analyzed.
code, log = run()
check(log.count("unchanged, skipped") == 4, "second run: 4 unchanged\n" + log[:600])

# 3. A draft edited by hand is kept; the new one goes beside it. Only explicit permission replaces it.
with open(draft, encoding="utf-8") as f:
    text = f.read()
with open(draft, "w", encoding="utf-8") as f:
    f.write(text.replace('"Test Game One"', '"Test Game One (reviewed by me)"', 1))
code, log = run("--force")
with open(draft, encoding="utf-8") as f:
    check("reviewed by me" in f.read(), "hand-edited draft kept")
check(os.path.exists(draft + ".new"), "new draft written beside it")
check(int(summary()["counts"]["drafts_kept_reviewed"]) == 1, "summary counts the kept draft")
code, log = run("--force", "--game", G1, "--overwrite-reviewed")
with open(draft, encoding="utf-8") as f:
    check("reviewed by me" not in f.read(), "--overwrite-reviewed replaces it")

# 4. A changed input re-analyzes that game only.
with open(os.path.join(games, G1, "info.txt"), "a", encoding="utf-8") as f:
    f.write("# touched\n")
code, log = run()
check(log.count("unchanged, skipped") == 3 and "] " + G1 in log, "changed input: only that game re-analyzed\n" + log[:600])

# 5. An interrupted batch: the game it stopped in resumes without the stage it stopped in.
state_path = os.path.join(out, "state.json")
with open(state_path, encoding="utf-8") as f:
    state = json.load(f)
state["batch"]["status"] = "running"
state["batch"]["done"] = ["0100000000002000"]
state["batch"]["current"] = {"game": G1, "stage": "hook"}
with open(state_path, "w", encoding="utf-8") as f:
    json.dump(state, f)
code, log = run("--resume")
check("resuming batch" in log, "resume announced")
hook = [x for x in report(G1)["stages"] if x["name"] == "hook"][0]
check(hook["state"] == "failed" and "previous run stopped" in hook["reason"], "stage it stopped in: failed, not re-run")
check([x for x in report(G1)["stages"] if x["name"] == "recommend"][0]["state"] == "completed", "other stages ran")
check(any(g["run"] == "done earlier in this batch" for g in summary()["games"]), "done games not redone")
code, log = run("--resume")
check("nothing to resume" in log, "finished batch: nothing to resume")

# 6. Dry run writes nothing.
before = tree()
code, log = run("--dry-run", "--force")
check(code == 0 and "dry run" in log and "would run" in log, "dry run plans")
check(tree() == before, "dry run wrote nothing")

# 7. Filters and limits.
code, log = run("--force", "--max", "1")
check(log.count("[1/1]") == 1, "--max 1 runs one game")

print("batch e2e: all checks passed" if not failures else "batch e2e: %d FAILURE(S)" % failures)
sys.exit(1 if failures else 0)
