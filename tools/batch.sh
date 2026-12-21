#!/bin/sh
# Builds pc/scout_batch (the PC batch pipeline, docs/BATCH.md) with the host g++ and runs it with the given arguments.
# From the project root, on Windows or anywhere with Docker:
#   docker run --rm -v "$PWD":/src -w /src devkitpro/devkita64 sh tools/batch.sh switch-output/work switch-output/batch \
#       --lists switch-output/lists --events switch-output/events
# Any g++ with C++17 works too: sh tools/batch.sh <input> <out> [options]
set -e
bin=${SCOUT_BATCH_BIN:-/tmp/tscout/scout_batch}
mkdir -p "$(dirname "$bin")"
version=$(sed -n 's/^APP_VERSION[[:space:]]*:=[[:space:]]*//p' Makefile | tr -d '\r')
srcs="pc/scout_batch.cpp pc/batch.cpp pc/stages.cpp pc/report.cpp pc/discover.cpp pc/providers.cpp pc/saves.cpp \
      source/nso.cpp source/analyzer.cpp source/engines.cpp source/romfs.cpp source/il2cpp.cpp source/hook.cpp source/level5.cpp source/gmvm.cpp \
      source/json.cpp source/reflist.cpp source/discovery.cpp source/observe.cpp"
# Rebuild only when a source is newer than the binary.
stale=1
if [ -x "$bin" ]; then
    stale=0
    for f in $srcs pc/*.h source/*.h; do [ "$f" -nt "$bin" ] && stale=1 && break; done
fi
if [ $stale = 1 ]; then
    g++ -std=gnu++17 -fno-exceptions -fno-rtti -O2 -Wall -Wextra -Isource -Ipc -DAPP_VERSION_STR="\"$version\"" $srcs -o "$bin"
fi
exec "$bin" "$@"
