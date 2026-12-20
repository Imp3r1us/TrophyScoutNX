// A tiny Switch program shaped like a stripped port of a PS3 / Vita / PS4 / PS5 game, for tests/native_test.sh
// (built without exported symbols: only strings survive, as in real ports). One variant per define:
//   SONY_QUEUE   the port's trophy module (netTrophy.c): sceNpTrophyInit / CreateContext stubs that log their name,
//                a state machine task, an "UNLOCK Thread" calling an unnamed sceNpTrophyUnlockTrophy stub
//                (ctx, handle, w2, &platinum = -1), and the main thread's netTrophyUnlock(id) queue, called by a
//                game dispatcher that checks 1..12. Expected: the queue hooked with w0, 13 slots, the stub as fallback.
//   SONY_DIRECT  a sceNpTrophyUnlockTrophy stub that logs its name, called by the game with the id in w2.
//   SONY_DEAD    a sceNpTrophyUnlockTrophy stub nothing calls, a sceNpTrophyGetTrophyInfo stub the game calls with
//                the same shape (a query), and look-alike strings (atrophy.c, UI text): nothing must be hooked.
#include <switch.h>
#include <stddef.h>

extern "C" {
volatile int g_sink;
const char* volatile g_log;
void* volatile g_fn;
int g_ctx, g_handle;

__attribute__((noipa)) void npLog(const char* fn) { g_log = fn; }   // the port's "not implemented" log line

#ifdef SONY_QUEUE
static const char kFile[] = "D:/Projects/FAKE-NSW/skeleton/src/net/netTrophy.c";
struct Node {
    Node* next;
    Node* prev;
    int id;
    int pad;
};
static Node* g_queue;
static void* volatile g_task;
static int g_cur, g_state;
static char g_pool[1024];
static size_t g_used;

__attribute__((noipa)) void* debugAlloc(size_t n, const char* file, int line) {
    g_log = file;
    g_sink += line;
    void* p = g_pool + g_used;
    g_used += n;
    return p;
}
__attribute__((noipa)) int initStub(void* opt) {
    npLog("sceNpTrophyInit");
    return opt ? 1 : 0;
}
__attribute__((noipa)) int contextStub(int* ctx, const void* a, const void* b, unsigned long c) {
    npLog("sceNpTrophyCreateContext");
    *ctx = a || b || c;
    return 0;
}
__attribute__((noipa)) int handleStub(int* h) {   // sceNpTrophyCreateHandle, its log line stripped
    *h = 0;
    return 0;
}
__attribute__((noipa)) int unlockStub(int ctx, int handle, int id, int* platinum) {   // sceNpTrophyUnlockTrophy, stripped
    (void)ctx, (void)handle, (void)id;
    *platinum = -1;
    return 0;
}
__attribute__((noipa)) int taskCreate(const char* name, void (*proc)(void)) {
    g_log = name;
    g_fn = reinterpret_cast<void*>(proc);
    return 1;
}
__attribute__((noipa)) int spawnThread(const char* name, void* (*entry)(void*)) {
    g_log = name;
    g_fn = reinterpret_cast<void*>(entry);
    return 0;
}
__attribute__((noipa)) void* unlockThread(void*) {
    int handle;
    int platinum = -1;
    int ret = handleStub(&handle);
    if (ret == 0) ret = unlockStub(g_ctx, handle, g_cur, &platinum);
    g_sink += ret + platinum;
    return nullptr;
}
__attribute__((noipa)) void netTrophyProc(void) {
    switch (g_state) {
    case 0:
        if (initStub(nullptr) == 0) {
            contextStub(&g_ctx, nullptr, nullptr, 0);
            g_state = 1;
        }
        break;
    case 1:
        if (g_queue) {
            g_cur = g_queue->id;
            spawnThread("UNLOCK Thread", unlockThread);
            g_state = 2;
        }
        break;
    default:
        if (g_queue) g_queue = g_queue->next;
        g_state = 1;
        break;
    }
}
__attribute__((noipa)) void netTrophyStart(void) {
    debugAlloc(16, kFile, 217);
    g_task = reinterpret_cast<void*>(static_cast<long>(taskCreate("netTrophyProc", netTrophyProc)));
}
__attribute__((noipa)) void netTrophyUnlock(int id) {   // the main thread's side: queue the id
    if (!g_task) return;
    Node* n = static_cast<Node*>(debugAlloc(sizeof(Node), kFile, 355));
    n->next = nullptr;
    n->prev = nullptr;
    n->id = id;
    Node* q = g_queue;
    if (!q) {
        g_queue = n;
        return;
    }
    while (q->next) q = q->next;
    q->next = n;
    n->prev = q;
}
__attribute__((noipa)) int awardTrophy(int id) {   // the game's dispatcher
    if (id < 1 || id > 12) return 0;
    netTrophyUnlock(id);
    return 1;
}
#endif

#if defined(SONY_DIRECT) || defined(SONY_DEAD)
__attribute__((noipa, used)) int unlockTrophy(int ctx, int handle, int id, int* platinum) {
    npLog("sceNpTrophyUnlockTrophy");
    g_sink += ctx + handle + id;
    *platinum = -1;
    return 0;
}
#endif
#ifdef SONY_DIRECT
// Never run: moves the end of .text so the hook's code has room after it in this tiny program.
asm(".text\n.balign 16\n.skip 1536\n");
__attribute__((noipa)) void giveTrophy(int id) {
    int platinum = -1;
    unlockTrophy(g_ctx, g_handle, id, &platinum);
    g_sink += platinum;
}
#endif
#ifdef SONY_DEAD
__attribute__((noipa)) int initStub(void) {
    npLog("sceNpTrophyInit");
    return 0;
}
__attribute__((noipa)) int trophyInfo(int ctx, int handle, int id, int* info) {   // sceNpTrophyGetTrophyInfo
    npLog("sceNpTrophyGetTrophyInfo");
    g_sink += ctx + handle + id;
    *info = -1;
    return 0;
}
__attribute__((noipa)) void showTrophy(int id) {
    int info = -1;
    trophyInfo(g_ctx, g_handle, id, &info);
    g_sink += info;
}
__attribute__((noipa)) void effects(void) {
    npLog("D:/Projects/FAKE-NSW/src/fx/atrophy.c");
    npLog("Trophy unlocked!");
}
#endif
}

int main() {
#ifdef SONY_QUEUE
    netTrophyStart();
    awardTrophy(3);
    awardTrophy(g_sink & 7);
    netTrophyUnlock(5);
#endif
#ifdef SONY_DIRECT
    giveTrophy(4);
    giveTrophy(9);
#endif
#ifdef SONY_DEAD
    initStub();
    showTrophy(2);
    effects();
#endif
    return g_sink;
}
