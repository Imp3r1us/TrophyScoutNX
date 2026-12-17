#pragma once

// Batch pipeline (PC only, not part of the NRO): the per-game achievement feasibility report.
// Every field is documented in docs/BATCH.md; toJson() / validate() are the format's reference.
// Statuses are a set per achievement candidate, never one success flag: a hook candidate is not a working
// achievement until a validation record (the exact test performed) says so.
#include "json.h"

#include <string>
#include <utility>
#include <vector>

namespace scout {

inline constexpr const char* kReportSchema = "trophyscout.feasibility";
inline constexpr int kReportSchemaVersion = 1;
inline constexpr const char* kPipelineVersion = "1.0";

// How something is known.
enum class Basis {
    Observed,    // read directly: a string at an offset, an enum member, a symbol, a byte that changed
    Heuristic,   // inferred: a name match, a guessed hook target, a field's category
    Generated,   // produced by this tool: a draft rule, a hook patch
    Validated,   // a validation record (docs/BATCH.md, validation.txt) says it was tested
    Manual       // given by the user: an events file line
};
const char* basisName(Basis b);

struct Evidence {
    Basis basis = Basis::Observed;
    std::string what;   // "string in main", "enum member", "hook target"...
    std::string ref;    // "main .rodata+0x1234", "global-metadata.dat: AchievementType.Boss = 3", a path...
};

enum class Status {
    ExternalDefinitionFound,
    InternalIdentifierFound,
    CandidateConditionFound,
    CandidateHookFound,
    CandidateSaveFieldFound,
    Generated,
    TestedOnPc,
    ValidatedOnSwitch,
    ManualReviewRequired,
    Unsupported,
};
const char* statusName(Status s);
bool statusFromName(const std::string& n, Status& out);

// A test someone performed (validation.txt); the pipeline never writes these itself.
struct ValidationRecord {
    std::string kind;          // "pc" or "switch"
    std::string achievement;   // id or name
    std::string result;        // "pass" or "fail"
    std::string date;
    std::string procedure;     // what was done, exactly
};

struct Candidate {
    std::string key;                    // normalized, for matching only
    std::string id, name, desc;         // original text
    std::vector<Status> statuses;       // canonical order, no duplicates
    std::vector<Evidence> evidence;
    std::vector<std::string> sources;   // provenance of external definitions
};

bool hasStatus(const Candidate& c, Status s);
// Adds s when its preconditions hold (docs/BATCH.md, "Status transitions"); else returns false with why.
bool addStatus(Candidate& c, Status s, const Evidence& e, std::string& why);

enum class StageState { Completed, Skipped, Failed };
const char* stageStateName(StageState s);
struct StageRun {
    std::string name;
    int version = 0;
    StageState state = StageState::Skipped;
    std::string reason;   // skipped: the missing prerequisite; failed: the error; completed: a one-line result
};

// Tiers (docs/BATCH.md): 1 validate a candidate, 2 supply a missing prerequisite, 3 investigate evidence,
// 4 gather more data, 5 manual reverse engineering.
struct Recommendation {
    int tier = 5;
    std::string action;
    std::string reason;
    std::vector<std::string> evidence;   // what supports it
    std::vector<std::string> missing;    // the prerequisite it asks for
};

struct PipelineCheck {   // a check this run performed (draft schema, duplicate ids...)
    std::string name;
    bool ok = true;
    std::string detail;
};

struct Report {
    json::Value game = json::Value::object();         // title_id, title, version, build_id, identified_by, inputs
    json::Value engine = json::Value::object();       // name(s), confidence, evidence
    json::Value resources = json::Value::object();    // executables, metadata, symbols, files
    json::Value findings = json::Value::array();      // achievement-related strings, enums, symbols
    json::Value external_lists = json::Value::object();
    json::Value hooks = json::Value::array();
    json::Value save_analysis = json::Value::object();
    json::Value outputs = json::Value::object();
    std::vector<Candidate> candidates;
    std::vector<StageRun> stages;
    std::vector<std::string> errors, warnings, missing_prerequisites;
    std::vector<Recommendation> recommendations;
    std::vector<ValidationRecord> validation;
    std::vector<PipelineCheck> checks;

    // Find or create the candidate for an id / name (normalized key).
    Candidate& candidate(const std::string& id, const std::string& name = std::string());
    const StageRun* stage(const std::string& name) const;
};

std::string normKey(const std::string& s);   // lower case letters and digits only; ACH_ / TROPHY_ prefixes dropped

json::Value toJson(const Report& r);
std::string toText(const Report& r);
// Checks a report (as written) against the format: required members, types, known status / basis / state names,
// and the rule that validated_on_switch / tested_on_pc need a matching validation record.
bool validate(const json::Value& report, std::vector<std::string>& problems);

// Reads validation.txt: "switch | ACH_ID | pass | 2026-12-17 | what was done" per line ('#' comments).
bool parseValidation(const std::string& text, std::vector<ValidationRecord>& out, std::string& why);

// Helpers for building JSON.
json::Value jstr(const std::string& s);
json::Value jnum(long long n);
json::Value jbool(bool b);
json::Value jstrs(const std::vector<std::string>& v);
json::Value jevidence(const Evidence& e);

} // namespace scout
