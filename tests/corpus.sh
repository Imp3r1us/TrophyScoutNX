#!/bin/sh
# All-games hook table: runs the hook search on every game of a corpus folder and compares with
# tests/corpus_baseline.txt. Game files never go in the repo; only this table of addresses does.
#
# Corpus layout: <dir>/<TITLEID>/main_copy.nso, game.txt (line 1 name, line 2 engine: unity, unreal,
# gamemaker or native), optional global-metadata.dat (Unity) and list.txt (a PC list).
#
# Each game runs twice when it has a list (without it, then with it), and each run takes two paths:
#   app     what the console app does for that engine (Unity: methods, Unreal: enum or FName, GameMaker:
#           achievement script else recording, native: the any-engine search)
#   native  the any-engine search (makeNative), whatever the engine: shows what the generic layer finds
#   record  the recording hook (an events file whose first line is "record"): how many functions named
#           like events it counts, without a list only; the console then shows which ones run
#
# Usage (from the repo, in devkitpro/devkita64):
#   sh tests/corpus.sh /corpus            table, then the differences with the baseline
#   sh tests/corpus.sh /corpus --update   also rewrites tests/corpus_baseline.txt
# A game that hooked in the baseline and no longer does, or hooks somewhere else, is a regression:
# the script then exits 1. New hooks are listed as gains.
set -e
CORPUS=${1:?usage: corpus.sh <corpus dir> [--update]}
UPDATE=$2
BIN=/tmp/corpus_hookcli
OUT=/tmp/corpus_out
g++ -std=gnu++17 -O2 -Isource tests/hook_cli.cpp source/hook.cpp source/level5.cpp source/gmvm.cpp source/il2cpp.cpp source/analyzer.cpp source/nso.cpp \
    source/scanner.cpp source/engines.cpp source/romfs.cpp source/json.cpp source/reflist.cpp -o "$BIN"
mkdir -p "$OUT"
RESULTS=/tmp/corpus_results.txt
: > "$RESULTS"

# One line per run: TITLEID|list|path|result|where
run() {   # tid list path mode [list file]
    tid=$1; list=$2; path=$3; mode=$4; lf=$5
    dir="$OUT/$tid-$list-$path"
    mkdir -p "$dir"
    if [ -n "$lf" ]; then log=$("$BIN" "$CORPUS/$tid/main_copy.nso" "$mode" "$dir" "$tid" x "$lf" 2>&1 || true)
    else log=$("$BIN" "$CORPUS/$tid/main_copy.nso" "$mode" "$dir" "$tid" x 2>&1 || true); fi
    hooks=$(printf '%s\n' "$log" | sed -n 's/^hook \(.*\) at \(0x[0-9A-F]*\) (\(w[0-9]*\)).*/\2 \3/p' | sort | tr '\n' ' ' | sed 's/ $//')
    count=$(printf '%s\n' "$log" | sed -n 's/^\([0-9]*\) achievements of \(.*\), ips.*/\1 \2/p' | head -1)
    if [ -n "$hooks" ] && [ "$path" = record ]; then
        n=$(printf '%s\n' "$log" | sed -n 's/^recording \([0-9]*\) functions.*/\1/p' | head -1)
        first=$(printf '%s\n' "$log" | sed -n 's/^hook \(.*\) at 0x.*/\1/p' | head -3 | tr '\n' ',' | sed 's/,$//')
        echo "$tid|$list|$path|hook: $n functions|$first..." >> "$RESULTS"
    elif [ -n "$hooks" ]; then
        echo "$tid|$list|$path|hook: $count|$hooks" >> "$RESULTS"
    else
        why=$(printf '%s\n' "$log" | sed -n 's/^no hook: //p' | head -1 | cut -c1-110)
        [ -z "$why" ] && why=$(printf '%s\n' "$log" | tail -1 | cut -c1-110)
        echo "$tid|$list|$path|none|$why" >> "$RESULTS"
    fi
}

for d in "$CORPUS"/*/; do
    tid=$(basename "$d")
    [ -f "$d/main_copy.nso" ] || continue
    engine=$(sed -n 2p "$d/game.txt")
    case $engine in
        unity) app="$d/global-metadata.dat" ;;
        unreal) app="-" ;;
        gamemaker) app="gamemaker" ;;
        *) app="native" ;;
    esac
    for list in nolist list; do
        lf=
        if [ $list = list ]; then [ -f "$d/list.txt" ] || continue; lf="$d/list.txt"; fi
        run "$tid" $list app "$app" "$lf"
        [ "$app" = native ] || run "$tid" $list native native "$lf"
    done
    case $engine in
        unity) run "$tid" nolist record "record+$d/global-metadata.dat" ;;
        *) run "$tid" nolist record record ;;
    esac
done

# The table, with names.
printf '%-28s %-7s %-7s %-40s %s\n' game list path result where
while IFS='|' read -r tid list path result where; do
    name=$(sed -n 1p "$CORPUS/$tid/game.txt" | cut -c1-27)
    printf '%-28s %-7s %-7s %-40s %s\n' "$name" "$list" "$path" "$(echo "$result" | cut -c1-40)" "$where"
done < "$RESULTS"
hooked=$(grep -c '|app|hook' "$RESULTS" || true)
games=$(ls -d "$CORPUS"/*/ | wc -l)
echo
echo "app path: $hooked hooked run(s); games: $games"

BASE=tests/corpus_baseline.txt
status=0
if [ -f "$BASE" ]; then
    echo "-- against $BASE"
    while IFS='|' read -r tid list path result where; do
        key="$tid|$list|$path|"
        old=$(grep -F "$key" "$BASE" | head -1)
        new=$(grep -F "$key" "$RESULTS" | head -1)
        [ "$old" = "$new" ] && continue
        name=$(sed -n 1p "$CORPUS/$tid/game.txt" 2>/dev/null)
        case "$old" in
            *"|hook"*) echo "REGRESSION $name ($list, $path): was ${old#$key}, now ${new#$key}"; status=1 ;;
            *) case "$new" in
                   *"|hook"*) echo "gain $name ($list, $path): ${new#$key}" ;;
                   *) echo "changed $name ($list, $path): ${new#$key}" ;;
               esac ;;
        esac
    done < "$BASE"
    while IFS='|' read -r tid list path rest; do
        grep -qF "$tid|$list|$path|" "$BASE" || echo "new run: $tid $list $path: $rest"
    done < "$RESULTS"
    [ $status = 0 ] && echo "no regression"
fi
if [ "$UPDATE" = --update ]; then
    cp "$RESULTS" "$BASE"
    echo "baseline written: $BASE"
fi
exit $status
