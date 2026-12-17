#pragma once

// Batch pipeline (PC only): runs the stages over every game of an input folder.
//
// <out>/state.json          tool version, the current batch (planned / done / the game + stage in progress) and,
//                           per game, the fingerprint of its inputs and the hash of the draft last written
// <out>/games/<id>/         report.json (always: resume and the summary read it), report.txt, hook/, cache/
// <out>/drafts/<id>.json    TrophyNX draft (+ .provenance.json); a hand-edited or "_reviewed" one is never replaced
//                           without --overwrite-reviewed (the new one is written as .json.new)
// <out>/reviewed/<id>.json  yours: checked, never written
// <out>/summary.{json,txt}  the batch's outcome by category
#include "stages.h"

#include <string>
#include <vector>

namespace scout {

// Returns the process exit code: 0 the batch ran (see the summary for each game's outcome), 2 bad input.
int runBatch(const BatchOptions& o);

bool matchesFilter(const GameInput& g, const std::vector<std::string>& filters);
json::Value summarize(const std::vector<json::Value>& reports, const std::vector<std::string>& run_kind);
std::string summaryText(const json::Value& summary);

} // namespace scout
