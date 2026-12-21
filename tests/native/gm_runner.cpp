// A stripped-down YoYo VM runner for tests/native_test.sh: the bytecode's call instruction reaches DoCall, which
// gets a script with Script_Data (bounds check, then the array behind a global, through the GOT with -fPIC) and
// tail-calls the script entry with (CScript*, argc, RValue* args). hook::makeGameMaker must find that entry from
// DoCall's error message and hook it for game.win's unlock script only.
#include <cstdio>

struct RValue {
    void* ptr;
    int flags, kind;
};
struct CScript {
    const char* name;
    unsigned* code;
};
struct ScriptList {
    long length;
    CScript** items;
};

ScriptList g_scriptList;
int g_numScripts;
volatile long g_sink;
typedef void (*Builtin)(RValue* result, int argc, RValue* args);
Builtin g_builtins[4];

extern "C" __attribute__((noinline, noipa)) void YYError(const char* msg) { std::puts(msg); }

__attribute__((noinline, noipa)) CScript* Script_Data(int index) {
    if (index < 0 || index >= g_numScripts) return nullptr;
    return g_scriptList.items[index];
}

// The script entry: runs a script's bytecode (here: adds up its arguments' kinds).
__attribute__((noinline, noipa)) void PerformScript(CScript* script, int argc, RValue* args, void* self) {
    long sum = reinterpret_cast<long>(self);
    for (int i = 0; i < argc; ++i) sum += args[i].kind;
    g_sink = sum + (script ? static_cast<long>(script->code[0]) : 0);
}

__attribute__((noinline, noipa)) void DoCall(unsigned instr, RValue* sp, int* operand, void* self) {
    const int id = *operand;
    if (id >= 100000) return PerformScript(Script_Data(id - 100000), static_cast<int>(instr & 0xFFFF), sp, self);
    if (id < 0 || id >= 4 || !g_builtins[id]) {
        YYError("DoCall :: Execution Engine type error");
        return;
    }
    RValue result{};
    g_builtins[id](&result, static_cast<int>(instr & 0xFFFF), sp);
}

static void builtinShow(RValue*, int argc, RValue*) { g_sink += argc; }

int main(int argc, char**) {
    static unsigned code[1] = {0x9D000000u};
    static CScript scripts[3] = {{"trophy_init", code}, {"achievement_get_state", code}, {"trophy_unlock", code}};
    static CScript* items[3] = {&scripts[0], &scripts[1], &scripts[2]};
    g_scriptList.length = 3;
    g_scriptList.items = items;
    g_numScripts = 3;
    g_builtins[0] = builtinShow;
    static char ruins[] = "ruins";
    static char* ref[1] = {ruins};
    RValue arg{ref, 0, 1};
    int id = 100002 + argc - 1;
    DoCall(0xD9020001u, &arg, &id, nullptr);
    id = argc - 1;
    DoCall(0xD9020001u, &arg, &id, nullptr);
    return static_cast<int>(g_sink & 1);
}
