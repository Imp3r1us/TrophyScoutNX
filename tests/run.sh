#!/bin/sh
# Host tests: builds the portable sources with g++ and runs them on a synthetic NSO.
# From the project root:  docker run --rm -v "$PWD":/src -w /src devkitpro/devkita64 sh tests/run.sh
# Also runs on a plain Linux host with g++, python3 and zlib (no devkitpro): the libnx end-to-end check is then skipped.
# OUT=<dir> keeps the outputs there (default: a new temporary folder).
set -e
out=${OUT:-$(mktemp -d)}
mkdir -p "$out"
python3 tests/make_test_nso.py "$out/test.nso"
python3 tests/make_test_gamewin.py "$out/game.win"
python3 tests/make_test_gamewin.py "$out/game14.win" 14
g++ -std=gnu++17 -fno-exceptions -fno-rtti -Wall -Wextra -O1 -Isource \
    tests/host_test.cpp tests/nca_test.cpp tests/engines_test.cpp tests/hook_test.cpp tests/reflist_test.cpp tests/steam_test.cpp tests/update_test.cpp tests/memsearch_test.cpp tests/il2cpp_test.cpp tests/discovery_test.cpp tests/gmvm_test.cpp tests/truetrophies_test.cpp tests/level5_test.cpp tests/crypto_host.cpp \
    source/nso.cpp source/scanner.cpp source/analyzer.cpp source/keys.cpp source/nca.cpp \
    source/romfs.cpp source/engines.cpp source/il2cpp.cpp source/hook.cpp source/level5.cpp source/gmvm.cpp source/json.cpp source/reflist.cpp source/steam.cpp source/truetrophies.cpp source/update.cpp source/memsearch.cpp source/discovery.cpp source/observe.cpp -o "$out/host_test"
"$out/host_test" "$out"

# NACP names ([21.0.0+] Deflate-compressed titles): zlib's header from the Switch portlibs, the host's libz.
if [ -f /usr/include/zlib.h ]; then zinc=; zlib=-lz
else zinc="-idirafter /opt/devkitpro/portlibs/switch/include"; zlib=/usr/lib/x86_64-linux-gnu/libz.so.1; fi
g++ -std=gnu++17 -Wall -Wextra -O1 -Isource $zinc \
    tests/nacp_test.cpp source/nacp_title.cpp $zlib -o "$out/nacp_test"
"$out/nacp_test"

# PC batch pipeline (pc/, docs/BATCH.md): unit tests, then the real binary end to end on synthetic games.
g++ -std=gnu++17 -fno-exceptions -fno-rtti -Wall -Wextra -O1 -Isource -Ipc \
    tests/batch_test.cpp pc/batch.cpp pc/stages.cpp pc/report.cpp pc/discover.cpp pc/providers.cpp pc/saves.cpp \
    source/nso.cpp source/analyzer.cpp source/engines.cpp source/romfs.cpp source/il2cpp.cpp source/hook.cpp source/level5.cpp source/gmvm.cpp \
    source/json.cpp source/reflist.cpp source/discovery.cpp source/observe.cpp -o "$out/batch_test"
"$out/batch_test" "$out" "$out/test.nso"
python3 tests/make_batch_fixture.py "$out/test.nso" "$out/fx"
SCOUT_BATCH_BIN="$out/scout_batch" sh tools/batch.sh --stages > /dev/null
python3 tests/batch_e2e.py "$out/scout_batch" "$out/fx" "$out"
python3 tests/fetch_steam_test.py
python3 tools/make_maps.py --check
python3 tests/fetch_list_test.py

# Hook code (0.15.20+) run in an emulator: the direct report with and without TrophyNX's port, the 0x10801 latch,
# the string caves and the resync trigger. Needs the Python "unicorn" package (pip install unicorn); skipped without
# it. A failure fails the run (its FAIL lines shown).
g++ -std=gnu++17 -O1 -Isource tests/report_emit.cpp source/hook.cpp source/level5.cpp source/gmvm.cpp source/il2cpp.cpp source/analyzer.cpp source/nso.cpp \
    source/scanner.cpp source/engines.cpp source/romfs.cpp source/json.cpp source/reflist.cpp -o "$out/report_emit"
"$out/report_emit" "$out"
if python3 -c "import unicorn" 2>/dev/null; then
    if python3 tests/report_emu.py "$out" > "$out/report_emu.txt"; then echo "report_emu: $(grep -c '^ok' "$out/report_emu.txt") checks, $(tail -1 "$out/report_emu.txt")"
    else grep -v '^ok' "$out/report_emu.txt"; exit 1; fi
else echo "report_emu: skipped (pip install unicorn to run it)"; fi

# Native (any engine) hook finder, end to end on a tiny libnx program (needs devkitA64 + libnx).
if [ -x /opt/devkitpro/devkitA64/bin/aarch64-none-elf-g++ ]; then sh tests/native_test.sh
else echo "native_test: skipped (no devkitA64)"; fi

# All-games hook table (tests/corpus.sh): only when a corpus of real games is mounted at /corpus
# (docker run ... -v <corpus>:/corpus). A game that hooked in tests/corpus_baseline.txt and no longer does fails.
if [ -d /corpus ]; then
    sh tests/corpus.sh /corpus | tail -n +2 | grep -E "REGRESSION|gain|no regression|app path" || true
    sh tests/corpus.sh /corpus > /dev/null
fi
