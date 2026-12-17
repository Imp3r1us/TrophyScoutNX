#!/bin/sh
# Host tests: builds the portable sources with g++ and runs them on a synthetic NSO.
# From the project root:  docker run --rm -v "$PWD":/src -w /src devkitpro/devkita64 sh tests/run.sh
set -e
out=$(mktemp -d)
python3 tests/make_test_nso.py "$out/test.nso"
g++ -std=gnu++17 -fno-exceptions -fno-rtti -Wall -Wextra -O1 -Isource \
    tests/host_test.cpp tests/nca_test.cpp tests/engines_test.cpp tests/hook_test.cpp tests/reflist_test.cpp tests/crypto_host.cpp \
    source/nso.cpp source/scanner.cpp source/analyzer.cpp source/keys.cpp source/nca.cpp \
    source/romfs.cpp source/engines.cpp source/il2cpp.cpp source/hook.cpp source/json.cpp source/reflist.cpp -o "$out/host_test"
"$out/host_test" "$out"

# PC batch pipeline (pc/, docs/BATCH.md): unit tests, then the real binary end to end on synthetic games.
g++ -std=gnu++17 -fno-exceptions -fno-rtti -Wall -Wextra -O1 -Isource -Ipc \
    tests/batch_test.cpp pc/batch.cpp pc/stages.cpp pc/report.cpp pc/discover.cpp pc/providers.cpp pc/saves.cpp \
    source/nso.cpp source/analyzer.cpp source/engines.cpp source/romfs.cpp source/il2cpp.cpp source/hook.cpp \
    source/json.cpp source/reflist.cpp -o "$out/batch_test"
"$out/batch_test" "$out" "$out/test.nso"
python3 tests/make_batch_fixture.py "$out/test.nso" "$out/fx"
SCOUT_BATCH_BIN="$out/scout_batch" sh tools/batch.sh --stages > /dev/null
python3 tests/batch_e2e.py "$out/scout_batch" "$out/fx" "$out"
python3 tests/fetch_steam_test.py

# Native (any engine) hook finder, end to end on a tiny libnx program.
sh tests/native_test.sh
