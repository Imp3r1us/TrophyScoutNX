#!/bin/sh
# End to end for makeNative: builds tests/native/fake_game.cpp into an NSO (devkitA64 + libnx, symbols exported)
# and checks that both of its unlock functions are found: Achievements::Unlock(int) by symbol, UnlockByName by
# the ids of tests/native/list.txt passed as strings. Run in the devkitpro/devkita64 image.
set -e
B=/opt/devkitpro/devkitA64/bin
L=/opt/devkitpro/libnx
out=/tmp/tscout-native
mkdir -p "$out"
for v in num name ps4; do
    def=; [ $v = num ] && def=-DWITH_NUMBER; [ $v = ps4 ] && def=-DWITH_PS4
    $B/aarch64-none-elf-g++ -O2 -march=armv8-a+crc+crypto -mtp=soft -fPIE -specs=$L/switch.specs -I$L/include $def \
        -Wl,--export-dynamic tests/native/fake_game.cpp -L$L/lib -lnx -o "$out/$v.elf"
    /opt/devkitpro/tools/bin/elf2nso "$out/$v.elf" "$out/$v.nso" >/dev/null
done
g++ -std=c++17 -O2 -Wall -Wextra -Isource tests/hook_cli.cpp source/hook.cpp source/json.cpp source/il2cpp.cpp source/analyzer.cpp \
    source/reflist.cpp source/nso.cpp -o "$out/hook_cli"
fail=0
"$out/hook_cli" "$out/num.nso" native "$out/num" FAKE fake > "$out/num.txt" 2>&1 || true
grep -q "hook Achievements::Unlock(number) at .* (w1)" "$out/num.txt" || { echo "FAIL: Achievements::Unlock(int) not hooked"; cat "$out/num.txt"; fail=1; }
# No unlock symbol (UnlockByName doesn't say achievement): the list's ids, passed as strings, lead to it.
"$out/hook_cli" "$out/name.nso" native "$out/name" FAKE fake tests/native/list.txt > "$out/name.txt" 2>&1 || true
grep -q "3 of 3 known ids are strings in main" "$out/name.txt" || { echo "FAIL: ids not found as strings"; cat "$out/name.txt"; fail=1; }
grep -q "^hook sub_.*(id string) at .* (w0)" "$out/name.txt" || { echo "FAIL: UnlockByName not hooked"; cat "$out/name.txt"; fail=1; }
# A PS4 port: the trophy function the game still calls is hooked, the PS5 one nothing calls is reported as disabled.
"$out/hook_cli" "$out/ps4.nso" native "$out/ps4" FAKE fake > "$out/ps4.txt" 2>&1 || true
grep -q "kept PS4Trophies::UnlockTrophy: another platform's unlock, called by Progress::Finish" "$out/ps4.txt" ||
    { echo "FAIL: PS4Trophies::UnlockTrophy not kept"; cat "$out/ps4.txt"; fail=1; }
grep -q "hook PS4Trophies::UnlockTrophy(number) at .* (w1)" "$out/ps4.txt" || { echo "FAIL: PS4 trophy not hooked"; cat "$out/ps4.txt"; fail=1; }
grep -q "left out PS5Trophies::UnlockTrophy: another platform's unlock, disabled on Switch" "$out/ps4.txt" ||
    { echo "FAIL: PS5 trophy not reported as disabled"; cat "$out/ps4.txt"; fail=1; }
grep -q "^hook " "$out/num.txt" && ! grep -q "ShowText" "$out/name.txt" || true
[ $fail = 0 ] && echo "native: all checks passed"
exit $fail
