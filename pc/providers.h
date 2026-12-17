#pragma once

// Batch pipeline (PC only): external achievement lists (PC / PS4) for a game, from any number of providers.
//
// A provider only finds list files and says why each one may be this game's (its signals); fetching from the
// network stays in tools/ (tools/fetch_steam.py writes the reflist format with url / retrieved / tid / title /
// appid header lines). Signals:
//   strong: the list is in the game's folder, its file is named after the title id, its "# tid:" header is the
//           title id, its "# appid:" header is the game's steam_appid (info.txt);
//   weak:   its "# title:" header (or source) is the game's title.
// A weak list is used only when the game's own ids corroborate it (at least min(3, entries) entries found in main
// by id); weak lists of several different games are all marked ambiguous and none is used. A list whose tid header
// names another title is rejected. Accepted lists are merged and deduplicated, keeping every source.
#include "discover.h"
#include "reflist.h"

#include <string>
#include <vector>

namespace scout {

struct ListSource {
    std::string provider;   // "game-folder", "lists-dir"
    std::string path;
    reflist::List list;
    std::string url, retrieved, tid, title, appid;   // provenance, from the header
    std::vector<std::string> signals;
    bool strong = false;
    size_t id_overlap = 0;      // entries whose id was found in the game (reflist "id" matches)
    std::string status;         // accepted, ambiguous, rejected
    std::string why;
};

class ListProvider {
public:
    virtual ~ListProvider() = default;
    virtual const char* name() const = 0;
    // Every list that may be this game's, with its signals (status is decided by resolveLists).
    virtual std::vector<ListSource> find(const GameInput& g) const = 0;
};

class GameFolderProvider : public ListProvider {
public:
    const char* name() const override { return "game-folder"; }
    std::vector<ListSource> find(const GameInput& g) const override;
};

// A folder of reference lists: TrophyScout's lists/<TID>.txt convention, and any list whose header names the game.
class ListsDirProvider : public ListProvider {
public:
    explicit ListsDirProvider(std::string dir) : dir_(std::move(dir)) {}
    const char* name() const override { return "lists-dir"; }
    std::vector<ListSource> find(const GameInput& g) const override;
    const std::string& dir() const { return dir_; }

private:
    std::string dir_;
};

struct MergedEntry {
    reflist::Entry entry;                    // first source's text, missing parts filled from the others
    std::vector<std::string> sources;        // "Steam 1497440 COCOON (lists-dir: lists/01002E700C366000.txt)"
    std::vector<reflist::Entry> originals;   // each source's own text
};

struct ListResolution {
    std::vector<ListSource> sources;   // every list considered, with its status
    std::vector<MergedEntry> merged;   // accepted lists, deduplicated
    reflist::List combined;            // merged, as one list for reflist::apply
};

// found_ids: the game's own ids (enum members, ids found in main) used to corroborate weak matches.
// cache_dir (optional): every considered list is copied there with a provenance file, so a report can be reproduced.
ListResolution resolveLists(const GameInput& g, const std::vector<const ListProvider*>& providers,
                            const std::vector<std::string>& found_ids, const std::string& cache_dir);

std::vector<MergedEntry> dedupe(const std::vector<ListSource>& accepted);
std::string normText(const std::string& s);   // lower case, letters and digits, single spaces

} // namespace scout
