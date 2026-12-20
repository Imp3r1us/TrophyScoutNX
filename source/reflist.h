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
//
// Reverse search (Finder): the other way round, every string the analysis reads (main's ASCII / UTF-16 strings, the
// game's files, il2cpp names and literals, GameMaker's strings) is searched for each entry's id, name and description,
// so an entry is located even where its id doesn't look like an achievement id. A name or description found next to
// an identifier (a localisation key: "ACH_BOSS_RUSH_NAME") gives the game's own key for it, and that key can match an
// enum member / id left unmatched (how = "text").
// Portable (no libnx).
#include "analyzer.h"
#include "types.h"

#include <string>
#include <unordered_map>
#include <utility>
#include <vector>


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

inline constexpr size_t kMaxSightings = 6;

class Finder {
public:
    explicit Finder(const List& list);
    // One string read by the analysis (Analysis::string_observer).
    void onString(const std::string& s, const std::string& where, u64 offset);
    // Sightings of entry i (in list order), all of them counted, the first kMaxSightings kept.
    const std::vector<RefSighting>& sightings(size_t i) const { return seen_[i]; }
    size_t count(size_t i) const { return counts_[i]; }
    size_t strings() const { return strings_; }
    size_t entriesSeen() const;

private:
    struct Pattern {
        size_t entry;
        const char* kind;
        size_t len;   // normalised length, with its leading / trailing space
    };
    void add(size_t entry, const char* kind, const std::string& norm);
    void build();
    bool record(size_t entry, const char* kind, const std::string& s, const std::string& where, u64 offset,
                const std::string& beside);

    std::vector<int> next_;                        // automaton over 37 symbols (a-z, 0-9, space), node * 37 + symbol
    std::vector<int> fail_;
    std::vector<std::vector<int>> out_;            // patterns ending at a node (own, and through fail links)
    std::vector<Pattern> patterns_;
    std::unordered_map<std::string, std::vector<size_t>> joined_ids_;   // words joined: ACH_CLK_MOON_4 -> clkmoon4
    // Whole strings (normalised) equal to an id or a name: one-word ids and names count only that way.
    std::unordered_map<std::string, std::vector<std::pair<size_t, const char*>>> whole_;
    std::vector<std::vector<RefSighting>> seen_;
    std::vector<size_t> counts_;
    size_t strings_ = 0;
    // The last string of the same source, and the sightings waiting for the next one (their key may follow them).
    std::string last_, last_where_;
    std::vector<std::pair<size_t, size_t>> pending_;   // entry, index in seen_[entry]
};

// The identifier-like key in or beside a string that holds an achievement's name / description, empty if none.
std::string keyBeside(const std::string& hit_string, const std::string& neighbour);
// A localisation key without its name / description part: ACH_BOSS_RUSH_NAME -> ACH_BOSS_RUSH.
std::string stripKeySuffix(const std::string& key);
// Text as the Finder compares it: words (case / digit boundaries split), lower case, one space apart, with a space
// at both ends; noise words kept. "Don't Hang Up!" -> " don t hang up ".
std::string normalise(const std::string& s);
// The same without splitting words at case changes or digits: how names and descriptions are compared.
std::string plainNormalise(const std::string& s);

// Matches the list to the analysis' enum members and ids and stores it in a.reference / a.reference_source.
// With a finder, also stores where each entry showed up, and matches unmatched ones through the game's keys.
// Returns how many entries matched.
size_t apply(const List& list, Analysis& a, const Finder* finder = nullptr);

// Lists whose ids are one prefix + a number (Steam's ACHIEVEMENT_00 .. ACHIEVEMENT_47) in the same order as the
// game's enum (EAchievement 0 .. 47): for each value, the index of the id with that number (or number - 1, when the
// list counts from 1), -1 if none. All -1 unless the ids are numbered that way and most values find one.
std::vector<int> byNumber(const std::vector<std::string>& ref_ids, const std::vector<long long>& values);

// Names for a numbered hook: for each value (an enum's, or a Sony trophy id when sony is set), the index of its
// reference entry, -1 if none. Numbered ids go through byNumber (Steam's ACHIEVEMENT_000 is Sony's id 0, the
// Platinum, on ports that kept Sony's numbering: Persona 4 Golden's TROPHY_34 = ACHIEVEMENT_034, checked in-game).
// A Sony hook with a list without ids (a PSN / Vita / PS4 trophy list, in the console's order, Platinum first) goes
// by position when the counts agree: as many entries as ids (with the Platinum) or one fewer (without it). how says
// which rule named them, "" when none did.
std::vector<int> forValues(const std::vector<RefAchievement>& ref, const std::vector<long long>& values, bool sony,
                           std::string& how);

// Exposed for the tests.
std::vector<std::string> words(const std::string& s);
int similarity(const std::string& found, const Entry& ref, std::string& how);

} // namespace reflist
