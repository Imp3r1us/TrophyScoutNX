#!/bin/sh
# Runs tests/analyze_main.cpp on every switch-output/work/<TID>/main_copy.nso (and global-metadata.dat, Unity
# il2cpp games: its enums) -> switch-output/pc-check/
set -e
out=/tmp/tscout
mkdir -p "$out" switch-output/pc-check
g++ -std=c++17 -O2 -Isource tests/analyze_main.cpp source/nso.cpp source/analyzer.cpp source/engines.cpp source/romfs.cpp source/il2cpp.cpp source/reflist.cpp source/hook.cpp source/level5.cpp source/gmvm.cpp source/json.cpp -o "$out/analyze_main"
for d in switch-output/work/*/; do
    tid=$(basename "$d")
    if [ -s "$d/global-metadata.dat" ]; then
        "$out/analyze_main" --metadata "$d/global-metadata.dat" > "switch-output/pc-check/${tid}_enums.txt"
        head -1 "switch-output/pc-check/${tid}_enums.txt"
    fi
    [ -s "$d/main_copy.nso" ] || continue
    "$out/analyze_main" "$d/main_copy.nso" switch-output/pc-check "$tid"
done
