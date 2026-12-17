#pragma once

#include "gamefiles.h"
#include "types.h"

#include <functional>
#include <string>

namespace exefs {

// Copies "main" (NSO0) out of an installed game's ExeFS to dest_path. Tries the game with its update first
// (the code that actually runs, same build id as in memory), then the base game's program NCA.
// Same approach as TrophyNX's openGameFile("exefs:main"). `why` lists every refused way.
bool copyInstalledMain(u64 title_id,
                       const std::string& dest_path,
                       std::string& why,
                       const std::function<void(u64 done, u64 total)>& progress_cb = nullptr);

// Opens the game's files (romfs): mounted with its update if the system allows it, else decrypted from the
// base game's program NCA with prod.keys. The returned GameFiles keeps what it needs open.
bool openGameFiles(u64 title_id, GameFiles& out, std::string& why);

} // namespace exefs
