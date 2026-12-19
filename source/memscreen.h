#pragma once

// The "Memory search" screen (L on the game list, with the game running and TrophyScout opened from the album over
// it): memsearch's searches, refinements, pointer paths and TrophyNX rules, all with Up/Down/Left/Right/A/B/X/Y
// and a number picker (Y: the system keyboard where it opens). Switch only.
#include "game_selector.h"

#include <string>
#include <vector>

namespace memscreen {

// Attaches to the running game and loads its search from the SD card. False (why) without a game or dmnt:cht.
bool open(const std::vector<GameTarget>& targets, std::string& why);

enum class Step { Stay, Redraw, Leave };
Step update(u64 kDown, bool press_up, bool press_down);
void render(size_t keyword_count, bool applet_mode);
void close();

} // namespace memscreen
