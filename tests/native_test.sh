#!/bin/sh
# End to end for makeNative: builds tests/native/fake_game.cpp into an NSO (devkitA64 + libnx, symbols exported)
# and checks that both of its unlock functions are found: Achievements::Unlock(int) by symbol, UnlockByName by
# the ids of tests/native/list.txt passed as strings. Then tests/native/sony_game.cpp, built stripped (no exported
# symbols), for the Sony NP Trophy step. Run in the devkitpro/devkita64 image.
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
for v in queue direct dead; do
    def=-DSONY_$(echo $v | tr a-z A-Z)
    $B/aarch64-none-elf-g++ -O2 -march=armv8-a+crc+crypto -mtp=soft -fPIE -specs=$L/switch.specs -I$L/include $def \
        tests/native/sony_game.cpp -L$L/lib -lnx -o "$out/sony_$v.elf"
    /opt/devkitpro/tools/bin/elf2nso "$out/sony_$v.elf" "$out/sony_$v.nso" >/dev/null
done
# A YoYo VM runner (GameMaker bytecode games): -fPIC, so its globals go through the GOT like the real runner's.
mkdir -p "$out/gm" "$out/gm_nowin"
$B/aarch64-none-elf-g++ -O2 -fPIC -march=armv8-a+crc+crypto -mtp=soft -specs=$L/switch.specs -I$L/include \
    tests/native/gm_runner.cpp -L$L/lib -lnx -o "$out/gm_runner.elf"
/opt/devkitpro/tools/bin/elf2nso "$out/gm_runner.elf" "$out/gm/main.nso" >/dev/null
cp "$out/gm/main.nso" "$out/gm_nowin/main.nso"
python3 tests/make_test_gamewin.py "$out/gm/game.win"
g++ -std=c++17 -O2 -Wall -Wextra -Isource tests/hook_cli.cpp source/hook.cpp source/level5.cpp source/gmvm.cpp source/json.cpp source/il2cpp.cpp source/analyzer.cpp \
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
# Sony port, stripped: the main thread's queue (w0) wins over the worker thread's unnamed unlock stub (w2, fallback);
# ids 1..12 from the dispatcher's range check, 13 slots with the Platinum's 0; the patch passes hook::verify.
TS_DIRECT_REPORT=1 "$out/hook_cli" "$out/sony_queue.nso" native "$out/sony_queue" FAKE fake > "$out/sony_queue.txt" 2>&1 || true
for want in "seed \"sceNpTrophyInit\" (Sony trophy API sceNpTrophyInit, not an unlock)" "trophy source file" \
            "left out sceNpTrophyCreateContext stub at main+.*: setup or teardown API" \
            "candidate sceNpTrophyUnlockTrophy-shaped stub sub_.* (number id in w2, called by main+.* with x3 = a stack slot set to -1" \
            "fallback (not hooked) sceNpTrophyUnlockTrophy-shaped stub sub_.*(number) at main+.* (w2)" \
            "ids 1..12 seen" "13 slots (TROPHY_0..12)" "id 0 is never passed, it is the Platinum" \
            "check patch structure: ok" "direct report: routine at" "^hook trophy unlock queue sub_.*(number) at .* (w0)"; do
    grep -q "$want" "$out/sony_queue.txt" || { echo "FAIL (sony queue): $want"; cat "$out/sony_queue.txt"; fail=1; }
done
# A named unlock stub the game calls, id in w2.
"$out/hook_cli" "$out/sony_direct.nso" native "$out/sony_direct" FAKE fake > "$out/sony_direct.txt" 2>&1 || true
for want in "candidate sceNpTrophyUnlockTrophy at .* (number id in w2, named stub, 1 live call(s)" "check patch structure: ok" \
            "^hook sceNpTrophyUnlockTrophy(number) at .* (w2)"; do
    grep -q "$want" "$out/sony_direct.txt" || { echo "FAIL (sony direct): $want"; cat "$out/sony_direct.txt"; fail=1; }
done
# Negative: an unlock stub nothing calls, a query stub called like an unlock, look-alike strings: no hook.
"$out/hook_cli" "$out/sony_dead.nso" native "$out/sony_dead" FAKE fake > "$out/sony_dead.txt" 2>&1 || true
for want in "left out sceNpTrophyUnlockTrophy stub at main+.*: disabled on Switch (nothing calls it)" \
            "left out sceNpTrophyGetTrophyInfo stub at main+.*: a query API" "^no hook: "; do
    grep -q "$want" "$out/sony_dead.txt" || { echo "FAIL (sony dead): $want"; cat "$out/sony_dead.txt"; fail=1; }
done
! grep -qi "atrophy\|^hook \|Trophy unlocked" "$out/sony_dead.txt" || { echo "FAIL (sony dead): hooked, or a look-alike string taken as a seed"; cat "$out/sony_dead.txt"; fail=1; }
# GameMaker bytecode: game.win's trophy_unlock (script 2) hooked at the runner's script entry, found from DoCall.
"$out/hook_cli" "$out/gm/main.nso" gamemaker "$out/gm/out" FAKE fake > "$out/gm.txt" 2>&1 || true
for want in "game.win: left out script achievement_get_state" \
            "game.win: script trophy_unlock (number 2): 3 call(s) with a string, 2 id(s)" \
            "VM runner: Script_Data at main+.* (scripts through the GOT slot main+.*, array at +8), script entry at main+" \
            "hooked trophy_unlock (script 2, bytecode 16) by name: 2 names from 3 call site(s) in game.win" \
            "check patch structure: ok" "^hook gml_Script_trophy_unlock(name) via the VM's script entry at"; do
    grep -q "$want" "$out/gm.txt" || { echo "FAIL (gamemaker vm): $want"; cat "$out/gm.txt"; fail=1; }
done
"$out/hook_cli" "$out/gm_nowin/main.nso" gamemaker "$out/gm_nowin/out" FAKE fake > "$out/gm_nowin.txt" 2>&1 || true
grep -q "bytecode games need game.win's scripts" "$out/gm_nowin.txt" || { echo "FAIL (gamemaker vm): no game.win"; cat "$out/gm_nowin.txt"; fail=1; }
# SHOW=1: print the Sony logs too
[ -n "$SHOW" ] && grep -h -E "seed|Sony|stub|candidate|left out|fallback|^hook|no hook|slots" "$out"/sony_*.txt
[ $fail = 0 ] && echo "native: all checks passed"
exit $fail
