#pragma once

// "Check the running game": reads an installed unlock hook's memory in the running game through Atmosphere's
// cheat service (dmnt:cht), with TrophyScout opened from the album while the game is suspended. Shows whether
// the patch is applied, how often the hooked methods ran, and which achievements were recorded.
#include "ui.h"

namespace livecheck {

// The tab to show; title gets the game's title id.
ui::ResultTab run(std::string& title);

} // namespace livecheck
