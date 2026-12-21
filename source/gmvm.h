#pragma once

// GameMaker bytecode games (the VM runner: data.win / game.win holds the compiled scripts, main is YoYo's runner).
// Finds the game's own achievement script (trophy_unlock, unlock_achievement...) and the string ids its call sites
// pass, so the runner can be hooked where it starts a script (hook::makeGameMaker). Portable: tested on a PC.
#include "types.h"

#include <functional>
#include <string>
#include <vector>

namespace gmvm {

struct Script {
    std::string name;                // "trophy_unlock" (SCPT name)
    int index = -1;                  // its SCPT index: the runner's script number (call operand - 100000)
    int bytecode = 0;                // GEN8 bytecode version
    size_t calls = 0;                // call sites with a string first argument
    std::vector<std::string> ids;    // those strings, first seen first ("ruins", "mouse"...)
    // The ids in the game's own order: the code that pushes all of them (trophy_init's table), first push first.
    // numbers[k]: the number pushed just before order[k] there ("1", "item_1"...: its PSN trophy number), or -1.
    std::vector<std::string> order;
    std::vector<int> numbers;
    std::string order_from;          // the code entry it came from ("gml_Script_trophy_init")
    std::vector<std::string> log;    // what was looked at, and why scripts were left out
    std::string why;                 // empty when found
    bool found() const { return index >= 0 && !ids.empty(); }
};

// A script name that unlocks an achievement: an achievement word and an unlocking verb, no query / save / UI word.
// Shared with the YYC hook (gml_Script_ names, lower case).
bool unlockScriptName(const std::string& lower_name);

// Reads the FORM file through `read` (offsets in the file). Only bytecode 15-17 (GameMaker Studio 1.4 / 2.x).
Script findUnlockScript(u64 size, const std::function<bool(u64 offset, void* buf, size_t n)>& read);

} // namespace gmvm
