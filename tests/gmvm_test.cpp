// GameMaker bytecode reader (source/gmvm.*) on tests/make_test_gamewin.py's FORM files.
#include "gmvm.h"

#include <cstdio>
#include <string>
#include <vector>

#define GCHECK(cond)                                                                \
    do {                                                                            \
        if (!(cond)) {                                                              \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
            ++failures;                                                             \
        }                                                                           \
    } while (0)

static std::vector<u8> readAll(const std::string& path) {
    std::vector<u8> d;
    if (FILE* f = std::fopen(path.c_str(), "rb")) {
        u8 buf[4096];
        for (size_t n; (n = std::fread(buf, 1, sizeof(buf), f)) > 0;) d.insert(d.end(), buf, buf + n);
        std::fclose(f);
    }
    return d;
}

static gmvm::Script readScript(const std::vector<u8>& d) {
    return gmvm::findUnlockScript(d.size(), [&](u64 off, void* buf, size_t n) {
        if (off + n > d.size()) return false;
        std::copy(d.begin() + static_cast<long>(off), d.begin() + static_cast<long>(off + n), static_cast<u8*>(buf));
        return true;
    });
}

int runGmvmTests(const std::string& dir) {
    int failures = 0;
    GCHECK(gmvm::unlockScriptName("trophy_unlock"));
    GCHECK(gmvm::unlockScriptName("gml_script_unlock_achievement"));
    GCHECK(!gmvm::unlockScriptName("trophy_get_state"));
    GCHECK(!gmvm::unlockScriptName("trophy_init"));
    GCHECK(!gmvm::unlockScriptName("unlock_door"));   // no achievement word

    const std::vector<u8> d = readAll(dir + "/game.win");
    GCHECK(!d.empty());
    const gmvm::Script s = readScript(d);
    if (!s.why.empty()) std::printf("gmvm: %s\n", s.why.c_str());
    GCHECK(s.found() && s.name == "trophy_unlock" && s.index == 2 && s.bytecode == 16);
    GCHECK(s.calls == 3);   // the call with a variable has no string
    GCHECK(s.ids == std::vector<std::string>({"ruins", "mouse"}));
    GCHECK(s.order == std::vector<std::string>({"mouse", "ruins"}));   // trophy_init's table, not the calls' order
    GCHECK(s.numbers == std::vector<int>({1, 2}));
    GCHECK(s.order_from == "gml_Script_trophy_init");
    bool left_out = false;
    for (const auto& l : s.log) left_out = left_out || l == "left out script achievement_get_state";
    GCHECK(left_out);

    const gmvm::Script old = readScript(readAll(dir + "/game14.win"));
    GCHECK(!old.found() && old.why == "bytecode version 14 (only 15-17 are read)");
    const std::vector<u8> junk = {'F', 'O', 'R', 'X', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    GCHECK(readScript(junk).why == "not a GameMaker FORM file");
    std::vector<u8> cut(d.begin(), d.begin() + 200);   // chunks past the end: not read
    GCHECK(!readScript(cut).found());

    if (!failures) std::printf("gmvm: all checks passed\n");
    return failures;
}
