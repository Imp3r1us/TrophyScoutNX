#pragma once

// Reference lists: the same game's achievements on PC / PS4 (sdmc:/switch/TrophyScout/lists/<TID>.txt, made by
// tools/fetch_steam.py or pasted from a trophy list), matched to what the analysis found in the Switch code.
//
// File format, one achievement per line ('#' starts a comment, "# source: ..." names the list):
//     id | name | description | hidden        (Steam: the id is the API name, e.g. ACH_CLK_MOON_4)
//     name | description                       (no id: PS4 lists)
// A file with no '|' at all is read as name / description line pairs (a trophy list copied from a web page).
//
// Matching, best first, one reference entry per found name:
//     "id"    same id once case, separators and ACH_ / ACHIEVEMENT_ / TROPHY_ prefixes are ignored;
//     "name"  the found id spells the reference name (Game_Completed / "Game Completed");
//     "guess" the words agree, abbreviations included (ACH_CLK_MOON_4 ~ Moon_Cloak4: clk ~ cloak), numbers equal.
// Portable (no libnx).
#include <string>
#include <utility>
#include <vector>

struct Analysis;

namespace reflist {

struct Entry {
    std::string id;     // may be empty
    std::string name;
    std::string desc;
    bool hidden = false;
};

struct List {
    std::string source;         // "Steam 1497440 COCOON", or the file name
    std::vector<Entry> entries;
    // Other "# key: value" header lines (tools/fetch_steam.py writes url, retrieved, tid, title, appid): provenance.
    std::vector<std::pair<std::string, std::string>> meta;
    std::string metaValue(const std::string& key) const;
};

bool parse(const std::string& text, List& out, std::string& why);
bool load(const std::string& path, List& out, std::string& why);

struct Match {
    int ref = -1;               // index in List::entries, -1 = none
    std::string how;            // "id", "name", "guess"
    int score = 0;
};

// One Match per found name (enum members, ids found as strings), one-to-one, best scores first.
std::vector<Match> match(const List& list, const std::vector<std::string>& found);

// Matches the list to the analysis' enum members and ids and stores it in a.reference / a.reference_source.
// Returns how many entries matched.
size_t apply(const List& list, Analysis& a);

// Lists whose ids are one prefix + a number (Steam's ACHIEVEMENT_00 .. ACHIEVEMENT_47) in the same order as the
// game's enum (EAchievement 0 .. 47): for each value, the index of the id with that number (or number - 1, when the
// list counts from 1), -1 if none. All -1 unless the ids are numbered that way and most values find one.
std::vector<int> byNumber(const std::vector<std::string>& ref_ids, const std::vector<long long>& values);

// Exposed for the tests.
std::vector<std::string> words(const std::string& s);
int similarity(const std::string& found, const Entry& ref, std::string& how);

} // namespace reflist
