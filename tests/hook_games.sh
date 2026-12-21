#!/bin/sh
# Makes the unlock hook for every switch-output/work/<TID>/ with a main_copy.nso (+ global-metadata.dat for Unity),
# into switch-output/hooks/<TID>/ (same tree as the SD card root).
set -e
out=/tmp/tscout
mkdir -p "$out"
g++ -std=c++17 -O2 -Wall -Wextra -Isource tests/hook_cli.cpp source/hook.cpp source/level5.cpp source/gmvm.cpp source/json.cpp source/il2cpp.cpp source/analyzer.cpp source/reflist.cpp \
    source/nso.cpp -o "$out/hook_cli"
for d in switch-output/work/*/; do
    tid=$(basename "$d")
    [ -s "$d/main_copy.nso" ] || continue
    meta="$d/global-metadata.dat"
    [ -s "$meta" ] || meta=-   # no metadata: the Unreal path
    ev=switch-output/events/$tid.txt   # GameMaker: id | gml function lines
    [ -s "$ev" ] && meta="events=$ev"
    echo "######## $tid"
    ref=switch-output/lists/$tid.txt   # tools/fetch_steam.py --tid $tid --out switch-output/lists
    if [ -s "$ref" ]; then
        "$out/hook_cli" "$d/main_copy.nso" "$meta" "switch-output/hooks/$tid" "$tid" "$tid" "$ref" || true
    else
        "$out/hook_cli" "$d/main_copy.nso" "$meta" "switch-output/hooks/$tid" "$tid" || true
    fi
done
