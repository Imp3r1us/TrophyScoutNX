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

# Native (any engine) hook finder, end to end on a tiny libnx program.
sh tests/native_test.sh
