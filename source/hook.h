#pragma once

// Unlock hook for Unity il2cpp games: when the game unlocks an achievement it calls one of its own methods with
// the achievement's enum value (Cocoon: PlatformManager.TriggerAchievementUnlock(AchievementType)). On Switch that
// call goes to a platform layer that records nothing TrophyNX can read. The hook is an Atmosphere exefs patch
// (IPS, for one exact build of main) that makes such methods first set bit <value> of a small bit array in
// main's free memory; TrophyNX's live module reads that bit array ("memory" rules, cmp "&") and unlocks.
//
// Everything is found automatically:
//  - main: segments, MOD0 / dynamic relocations (to follow pointers), the free space after .text (code) and
//    after .bss (the bit array);
//  - metadata: the enums named after achievements, the methods with code that take one as their first
//    parameter and whose name unlocks (Unlock / Award / Trigger...), their address through the image's
//    method pointer table (Il2CppCodeGenModule, found by its name);
//  - patch: per method, its first instruction becomes a branch to a code cave that sets the bit, replays that
//    instruction and branches back. Methods starting with a PC-relative instruction are left out.
// Portable (no libnx): the console app and tests/hook_cli.cpp use it.
#include "gmvm.h"
#include "il2cpp.h"
#include "types.h"

#include <string>
#include <vector>

namespace hook {

struct Target {
    std::string method;      // "Geometric.Platform.PlatformManager.TriggerAchievementUnlock(achievementType)"
    u64 address = 0;         // offset in main
    u32 arg_register = 0;    // w0..w7 holding the enum value
    u32 first_instruction = 0;
    u64 cave = 0;            // where its cave code goes
    s32 id_field = -1;       // >= 0: the register holds an object; its id (System.String) is at this offset
    s32 require_true = -1;   // >= 0: counts only when this register (a bool parameter) is true
    bool mid = false;        // hooked inside a function (not at its entry): the cave keeps x8-x17 and the flags
};

struct Achievement {
    std::string name;        // enum member
    s64 value = 0;
    std::string display;     // from the PC / PS4 reference list, when it matched
    std::string desc;
    bool hidden = false;
};

// One pre-flight check, shown at the top of the Hook tab and in the log: what passed and what refused the hook.
struct Check {
    std::string name;     // "metadata", "first instruction", "callers", "memory after .bss", "code room", "ids"
    bool ok = true;
    std::string detail;   // "method counts 24572 vs 26648", "3 left out (PC-relative)", "124 bytes free, 127 needed"
};

struct Result {
    bool ok = false;
    std::string why;                    // when !ok
    std::vector<Check> checks;
    std::vector<std::string> log;       // what was looked at and why each candidate was kept or left out

    std::string build_id_full;          // hex of the significant bytes: the .ips file name
    std::string build_id;               // first 8 bytes: TrophyNX's "builds" key
    std::string enum_name;              // the enum hooked, or "names (System.String)"
    bool by_name = false;               // string ids: achievement i = ids[i] (hash looked up in the cave)
    bool record = false;                // recording: hook i counts its runs in the u8 at bits + i (no achievements)
    std::vector<Achievement> achievements;
    std::vector<Target> hooks;
    u64 counter = 0;                    // main offset of a u32 call counter (how often a hooked method ran)
    u64 bits = 0;                       // main offset of the bit array: value v -> byte bits + v/8, bit v%8
    u64 report_status = 0;              // main offset of the direct report's 4 status words (0: none)
    std::vector<u8> ips;                // IPS32 patch
    std::string reenabled;              // emptied achievement classes sent back to their base's code ("" none)
    std::string resync;                 // the game's own resync of earned achievements, called by the hook ("" none)
    u64 resync_state = 0;               // its cave's words: runs of the trigger, running, calls started (0: none)
    std::string engine;                 // unity, unreal, gamemaker, native, events, record: hook.txt's signatures
    std::vector<std::string> signatures;   // per hook (verify fills them): "<bytes hex> <mask hex>", see signature()
};

// main_nso: main as an NSO file (work/<id>/main_copy.nso). metadata: global-metadata.dat. string_ids: the
// achievements' names (PC list ids first, then ids found in the game), for games that unlock by name. list_ids: how
// many of string_ids come from the PC list (the first ones; all of them by default): numbered hooks size from those.
Result make(const std::string& main_nso, const std::vector<u8>& metadata,
            const std::vector<std::string>& string_ids = std::vector<std::string>(), size_t list_ids = static_cast<size_t>(-1));

// TrophyNX game list with one "memory" achievement per enum member (the hook's alone).
std::string trophyList(const Result& r, const std::string& title_id, const std::string& game_name);

// Adds the hook to an existing TrophyNX list (existing empty: a new list). An achievement the list already has
// (same id or name) keeps its rule, with the hook's beside it as "_hook_rule" (TrophyNX 0.38.1+: either unlocks;
// a created list is laid over the game's own); one without a rule takes the hook's; the others are added with "_source": "trophyscout-hook".
// unmergeList takes out exactly that (remove_file: the list was the hook's alone).
struct MergeStats {
    size_t kept = 0;     // achievements the list had
    size_t added = 0;    // new, with the hook's rule
    size_t filled = 0;   // had no rule, took the hook's
    size_t beside = 0;   // kept their rule, the hook's beside it
    size_t left_out = 0; // by name, with a PC list: names that matched none of its achievements (their bit stays)
    size_t alt = 0;      // by name: a second name for an achievement already there ("_hook_alt_rules", not read)
};
bool mergeList(const std::string& existing, const Result& r, const std::string& title_id, const std::string& game_name,
               std::string& out, MergeStats& st, std::string& why);
bool unmergeList(const std::string& existing, std::string& out, bool& remove_file, std::string& why);

// Writes <dir>/atmosphere/exefs_patches/TrophyScout_<TID>/<build>.ips, <dir>/switch/TrophyNX/games/<TID>.json
// and <dir>/README.txt: the same tree as the SD card's root.
bool writeFiles(const Result& r, const std::string& dir, const std::string& title_id, const std::string& game_name,
                std::string& why, bool readme = true, bool with_list = true);

// On the SD card itself (root "sdmc:"). install() adds the hook to TrophyNX's list for the game (mergeList; the
// list as it was is copied to <TID>.json.bak first) and uninstall() takes the hook's part out again.
bool installed(const Result& r, const std::string& root, const std::string& title_id);
bool install(const Result& r, const std::string& root, const std::string& title_id, const std::string& game_name,
             std::string& why, MergeStats* stats = nullptr);
bool uninstall(const Result& r, const std::string& root, const std::string& title_id, std::string& why);

// hook.txt in the package (and on the SD card's copy, switch/TrophyScout/hooks/<TID>/): what the console's
// "check the running game" needs to read the hook's memory in the game.
struct Info {
    std::string build;                          // build_id_full
    u64 counter = 0, bits = 0;
    bool by_name = false;
    bool record = false;                        // run counters (u8 at bits + hook index), not achievements
    int report = -1;                            // the patch carries the direct report: 1 / 0, -1 = hook.txt before 0.15.21
    u64 report_status = 0;                      // its status words (attempts, connect result, send result), 0.16.5+
    bool report_latch = false;                  // 4th status word: 0x10801 latched (no more connects this run), 0.16.7+
    u64 resync_state = 0;                       // the resync cave's words (runs, running, calls started), 0.16.7+
    std::string resync;                         // what it calls, from where
    struct Sig {                                // "sig" lines, 0.16.7+: see signatureAt
        u64 address = 0;
        std::vector<u8> bytes, mask;
        std::string engine, identity;
    };
    std::vector<Sig> sigs;
    std::vector<std::pair<u64, u32>> hooks;     // method address, the branch the patch puts there
    std::vector<std::string> methods;
    std::vector<Achievement> achievements;      // value, name, display
};
std::string infoText(const Result& r);
// The direct report (each new bit also sent to TrophyNX's tnx:hook port) is off unless switched on: its
// svcSendSyncRequest blocks the game's thread until TrophyNX answers, and TrophyNX never has (0.16.17).
void setDirectReport(bool on);
bool directReport();
bool hasReport(const Result& r);   // the patch carries the direct report (its log says where the routine is)
bool parseInfo(const std::string& text, Info& out, std::string& why);

// Update-resilient signatures. The kSignatureWords instructions from a hook's target (clipped at .text's end), each
// masked where it depends on where code or data sit: adr/adrp, b/bl, b.cond, cbz/cbnz, tbz/tbnz and literal loads
// lose their offsets, and an add / ldr / str whose base an adrp in the window set loses its :lo12: immediate.
// hook.txt: "sig <address> <masked bytes hex> <byte mask hex> <engine> <identity>" (verify() computes them).
constexpr u32 kSignatureWords = 16;
u32 signatureMask(u32 instruction, u32 page_regs);
bool signatureAt(const std::vector<u8>& mem, u64 at, u64 text_lo, u64 text_hi, std::vector<u8>& bytes, std::vector<u8>& mask);
// Where an old build's hooks are in a new main: each signature searched over all of .text. "same" / "moved": one
// match (found[0]); "ambiguous": several (up to 8 listed), "missing": none; never a guess between them.
struct Retarget {
    u64 old_address = 0;
    std::string engine, identity;
    size_t matches = 0;
    std::vector<u64> found;
    std::string status;   // same, moved, ambiguous, missing, no signature
};
bool retarget(const std::string& new_main_nso, const Info& old, std::vector<Retarget>& out, std::string& why);
std::vector<Retarget> retargetImage(const std::vector<u8>& mem, u64 text_off, u64 text_size, const Info& old);
std::string retargetLine(const Retarget& t);   // "moved 0x1A37EF0 -> 0x1A38F10  unity Geometric...(achievementType)"

// Unreal Engine games: the enums of achievement ids in main's reflection data (UENUMs), for the analysis.
struct NamedEnum {
    std::string name;
    std::vector<il2cpp::EnumMember> members;
};
std::vector<NamedEnum> unrealAchievementEnums(const std::string& main_nso, std::string& why);

// GameMaker (YYC) games: ports often drop the achievement calls, but the scripts and object events that earned
// them are still in main, by name. An events file (switch/TrophyScout/events/<TID>.txt) lists, one per line,
// "id | gml function | note"; each line's function sets bit <line index> when it runs. Hook code goes after .text,
// or into a dead old script (named *old*, that nothing calls) when .text has no room.
struct EventSpec {
    std::string id, function, note;
};
bool parseEvents(const std::string& text, std::vector<EventSpec>& out, std::string& why);
// An events line's function: a GameMaker script or event name, an Unreal UFUNCTION name (its exec thunk), a Unity
// method "Class.Method" or "Namespace.Class.Method[/paramcount]" (with metadata), or an offset "main+0x1234" (any
// game). Each hooked function sets its line's bit when it runs: achievements for games whose port dropped them.
Result makeEvents(const std::string& main_nso, const std::vector<EventSpec>& events,
                  const std::vector<u8>& metadata = std::vector<u8>());
// Recording, to find the events: most functions that don't run every frame (user / other events, Destroy,
// alarms, keys, collisions, scripts, Create) each count their runs in a u8; the console's check compares them
// between two checks.
// Outside GameMaker (an events file whose first line is "record"): Unity methods (with metadata) or Unreal
// UFUNCTIONs whose names sound like events (complete, defeat, boss, collect...), as many as there are bytes free.
Result makeRecord(const std::string& main_nso, const std::vector<u8>& metadata = std::vector<u8>());
// GameMaker without an events file: the game's own achievement script hooked by name when there is one
// (trigger_steam_achievement("ACH_CAT"): the string's FNV-1a looked up in the names' table), else recording.
// Bytecode games (no gml_ table in main: YoYo's VM runner) need `vm`, the script found in game.win
// (gmvm::findUnlockScript): the runner's script entry is hooked and fires for that script only.
Result makeGameMaker(const std::string& main_nso, const std::vector<std::string>& string_ids,
                     const gmvm::Script* vm = nullptr);
// The VM runner's places (main offsets): Script_Data's table pointer (a GOT slot, the array at +array_off), and
// the function DoCall tail-calls with (CScript*, argc, RValue* args): every script the bytecode calls.
struct GmVmRunner {
    u64 script_data = 0, got = 0, entry = 0;
    u32 array_off = 0;
};
bool gmVmRunner(const std::string& main_nso, GmVmRunner& out, std::string& why);
u32 bytesHash(const std::string& s);   // FNV-1a over the bytes (GameMaker strings)

// Any engine, when the others found nothing: (1) exported C++ symbols that unlock (Achievements::Unlock(int),
// UnlockTrophy(const char*)), with the register the callers fill; (2) else the known ids (PC list) as C or
// UTF-16 strings in main and the one function they are passed to. A number sets that bit, a name its own bit.
// Functions nothing calls on Switch are left out.
Result makeNative(const std::string& main_nso, const std::vector<std::string>& string_ids);
// Level-5 games with a 32-bit main (Ni no Kuni): the PlayStation version's trophy conditions (level5.h), checked from
// the condition functions the game itself calls; TROPHY_<n> bits by PSN number. Only titles with built-in rules.
Result makeLevel5(const std::string& main_nso, const std::string& tid);
// Name rules shared by every engine (recording, spare room, the native search). See docs/HOOK_FINDERS.md (recording, events).
int eventScore(const std::string& name);          // > 0: sounds like a moment worth an achievement (BossKilled)
bool libraryScope(const std::string& scope);      // third-party library code (FMOD, Wwise, Newtonsoft...)
bool queryName(const std::string& name);          // asks rather than does (IsUnlocked, GetAchievement)
bool spareWord(const std::string& name);          // Debug / Cheat / Test / Dbg as a whole word
bool unsafeToEmpty(const std::string& method);    // returns something or the runtime calls it: never a bare ret

// The name of a method that resends the achievements already earned (SyncAchievementUnlockState,
// RetryAllAchievements); not debug, cheat or reset ones.
bool resyncName(const std::string& name);

struct NativeName {
    std::string scope, name;
    bool nested = false;
    char kind = 0;   // first parameter: 'i' integer, 'e' enum, 's' const char*, 'w' const char16_t*, 0 none / other
};
bool demangleFirst(const std::string& mangled, NativeName& out);
std::vector<u32> cstrCaveCode(u64 cave, u64 counter, u64 bits, u32 arg_register, bool wide, const std::vector<u32>& table,
                              u32 displaced, u64 back, u64 report = 0);

// Adds a check (or updates the one of that name) and logs it.
void addCheck(Result& r, const std::string& name, bool ok, const std::string& detail);
// After any make*(): the checks the log tells (candidates left out for a PC-relative first instruction or no
// callers, no room for code or bits), and the hook itself.
void summarize(Result& r);

// Exposed for the tests.
// vm (bytecode runner): first checks x0 == scripts[index] (loaded through the GOT slot: [[got] + array_off] +
// index * 8), then args = x2 (the RValues themselves) and argc = w1; without vm, YYC's x3 argc, x4 RValue** args.
struct GmVmCall {
    u64 got = 0;
    u32 array_off = 0, index = 0;
};
std::vector<u32> gmStringCaveCode(u64 cave, u64 counter, u64 bits, const std::vector<u32>& table, u32 displaced, u64 back,
                                  u64 report = 0, const GmVmCall* vm = nullptr);
std::vector<u32> recordCaveCode(u64 cave, u64 slot, u32 displaced, u64 back);
// The resync trigger's cave (see addResync): u32 runs at state, running at state + 4, calls started at state + 8.
std::vector<u32> resyncCave(u64 cave, u64 state, u64 resync, const std::vector<u32>& moves, u32 displaced, u64 back);
std::vector<u32> eventCaveCode(u64 cave, u64 counter, u64 bits, u32 bit, u32 displaced, u64 back, u64 report = 0);
std::vector<u32> caveCode(u64 cave, u64 counter, u64 bits, u32 arg_register, u32 limit, u32 displaced, u64 back,
                          u64 report = 0);
// caveCode for a hook inside a function, where x8-x17 and the flags may be live: they are kept on the stack (0x60
// bytes below sp) around it, and restored before the moved instruction. That instruction must not be PC-relative
// and arg_register must not be x9-x13 (the cave's own).
std::vector<u32> midCaveCode(u64 cave, u64 counter, u64 bits, u32 arg_register, u32 limit, u32 displaced, u64 back,
                             u64 report = 0);
std::vector<u32> stringCaveCode(u64 cave, u64 counter, u64 bits, u32 arg_register, const std::vector<u32>& table,
                                u32 displaced, u64 back, s32 id_field = -1, s32 require_true = -1, u64 report = 0);
u32 stringHash(const std::string& utf8);
bool pcRelative(u32 instruction);
bool movable(u32 instruction);   // can start a hooked function (PC-relative ones are rebuilt; literal SIMD loads can't)
// Unreal name hook: reads the FName in xN from the name pool (blocks = &Blocks[0]), lowercase, "_<number-1>" when
// it has a number, hashes it (ueNameHash of the ids) and sets the matching bit. progress: only when s0 >= 100.
std::vector<u32> ueNameCaveCode(u64 cave, u64 counter, u64 bits, u64 blocks, u32 n, bool progress,
                                const std::vector<u32>& table, u32 displaced, u64 back, u64 report = 0);
u32 ueNameHash(std::string id);
// Direct report to TrophyNX (its module's "tnx:hook" port, sys-trophynx 0.32.0+): when a cave sets a bit that was clear,
// it also calls one shared routine with x9 = the bit's byte and w13 = its mask. The routine connects to the port,
// sends {'TNXH', 1, build id bytes 0-7, main offset of the byte, mask} with the game's process id, closes the
// session and returns; no port (older TrophyNX, module off) = nothing sent. The bit array stays the fallback.
// Uses x9-x16 and the flags only (the caves run at a function's entry), keeps x0-x8 and the stack.
// status (0.16.5): main offset of 4 u32 (16-aligned) the routine fills for the check: attempts, ConnectToNamedPort's
// result, SendSyncRequest's result (0 = none), and (0.16.7) the latch: 0x10801 (LimitReached) once a connect got it,
// after which the routine returns at once for the rest of the run (no more svcs; the bits are still set).
std::vector<u32> reportCode(u64 at, const std::string& build_id_hex, u64 status = 0);
constexpr u64 kReportSize = 64 * 4;   // reportCode's size, 16-aligned
// The 5 instructions after a bit's strb (flags from tst of the old byte and the mask): b.ne past them; add x9, x9,
// #byte_off; stp x29, x30; bl report; ldp. mask_imm >= 0: the mask is that constant (mov w13 before the bl, 6 then).
void appendReport(std::vector<u32>& c, u64 cave, u64 report, u32 byte_off, s32 mask_imm = -1);
// tst wOld, w13 (before the orr): flags for appendReport.
inline u32 tstMask(u32 old_reg) { return 0x6A000000u | (13u << 16) | (old_reg << 5) | 31u; }

// Appends to the cave `c` (at `cave`) the instruction found at `from`, rebuilt for its new place, and `b back`.
void appendMoved(std::vector<u32>& c, u64 cave, u32 instruction, u64 from, u64 back);

// Structural check of a finished hook against the exact main it was made for, independent of the finder that
// made it: the IPS parses, every record lies in main's code segment (.text and the room up to .rodata) and none
// overlaps another with different bytes, each hooked function still starts with the instruction the hook moved (same
// build), its entry becomes a `b` to its own cave, the cave leads back (a `b` to the next instruction, or the moved
// control flow), every patched `b` lands in code, and the counter and bits sit in the free bytes after .bss.
// Adds the check "patch structure"; on any failure the hook is refused (ok = false, why says the first problem):
// an unverifiable patch is never offered as installable. Returns the check's result (true when there is no hook).
bool verify(const std::string& main_nso, Result& r);
// The same on an already decompressed image (tests): mem = main from offset 0, text/ro/end/mapped as loadImage.
bool verifyImage(const std::vector<u8>& mem, u64 text_off, u64 text_size, u64 ro_off, u64 end, u64 mapped, Result& r,
                 std::vector<std::string>& problems);

// What main's code says about a function, for ranking candidates (discovery.h): how it is reached and whether
// it does anything. Read-only, any engine.
struct CodeFacts {
    u64 address = 0;
    bool in_text = false;       // inside .text
    u32 first = 0;              // first instruction
    bool stub = false;          // a bare ret, or "mov w0, #imm; ret" (emptied on this port)
    bool tail = false;          // starts with a b (a thunk / tail call)
    u32 length = 0;             // instructions up to the first ret (capped at 4096)
    u32 calls_out = 0;          // bl in that body
    u32 direct_calls = 0;       // bl to it
    u32 tail_calls = 0;         // b to it
    u32 pointers = 0;           // relocated pointers to it (method tables, vtables, delegates)
    u32 tested_after = 0;       // bl sites followed at once by a test of w0 / x0 (cbz, tbz, cmp): a query's callers
};
bool codeFacts(const std::string& main_nso, const std::vector<u64>& addresses, std::vector<CodeFacts>& out, std::string& why);

} // namespace hook
