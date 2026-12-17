// A tiny Switch program shaped like a native port, for tests/native_test.sh: an exported Achievements::Unlock(int)
// (called with constants, built with -DWITH_NUMBER), and UnlockByName(const char*) called with the ids of tests/native/list.txt.
#include <switch.h>
volatile int g_sink;
const char* volatile g_last;
#ifdef WITH_NUMBER
struct Achievements {
    void Unlock(int id);
};
__attribute__((noinline)) void Achievements::Unlock(int id) { g_sink += id * 3 + 1; }
Achievements g_ach;
#endif
__attribute__((noinline)) void UnlockByName(const char* id) { g_last = id; g_sink ^= id[0]; }
__attribute__((noinline)) void ShowText(const char* s) { g_last = s; }
int main() {
#ifdef WITH_NUMBER
    g_ach.Unlock(2);
    g_ach.Unlock(7);
#endif
    UnlockByName("ACH_FIRST_STEP");
    UnlockByName("ACH_BOSS_DOWN");
    UnlockByName("ACH_ALL_DONE");
    ShowText("Hello");
    return g_sink;
}
