#pragma once

// In-app updater (ZL on the game list), installed the way TrophyNX's is: the latest GitHub release of the
// repository (CI publishes one per version, .github/workflows/release.yml), its TrophyScout.nro downloaded next to
// the running .nro as <file>.new, checked against the release's SHA-256 and size, then swapped in (the old one kept
// as .old until the swap worked). Nothing is replaced unless the download checked out. The app runs from memory
// (no RomFS), so the running file can be replaced; the new version starts on the next launch.
//
// The checksum comes from the release's version.json asset (written by CI: {"app_version", "commit", "files": [{"path":
// "switch/TrophyScout.nro", "asset", "sha256", "size"}]}, TrophyNX's format), else from GitHub's own "digest" of the
// asset ("sha256:<hex>"). A release with neither is refused: nothing unchecked is installed.
//
// This part is portable (parsing, versions, paths): the tests run it on a PC. The network is in update_switch.cpp.
#include <string>
#include <vector>

namespace update {

inline constexpr const char* kRepo = "Imp3r1us/TrophyScoutNX";
inline constexpr const char* kAsset = "TrophyScout.nro";
inline constexpr const char* kDefaultPath = "sdmc:/switch/TrophyScout.nro";

struct Release {
    std::string tag;          // "v0.16.8"
    std::string version;      // "0.16.8"
    std::string nro_url;      // browser download url of TrophyScout.nro
    unsigned long long nro_size = 0;
    std::string sha256;       // lower-case hex, 64 characters; empty until known
    std::string manifest_url; // version.json asset, if the release has one
    std::vector<std::string> notes;   // the release body's "- " lines (what changed), at most 6
};

std::string latestUrl();   // https://api.github.com/repos/<kRepo>/releases/latest

// GitHub's release JSON: tag, the .nro asset (url, size, digest), version.json's url, notes.
bool parseRelease(const std::string& body, Release& out, std::string& why);
// version.json: the .nro's sha256 and size (they must agree with the asset's size when both are known).
bool parseManifest(const std::string& body, Release& r, std::string& why);

// -1 / 0 / 1, numerically per dot-separated part ("0.16.10" > "0.16.9"); a leading 'v' is ignored.
int compareVersions(const std::string& a, const std::string& b);

// The running .nro (argv[0] from the homebrew loader: "sdmc:/switch/TrophyScout-sony2.nro"), else kDefaultPath.
std::string selfPath(int argc, char* argv[]);

enum class State { Error, UpToDate, Newer, Available, Different };
// Available: the release is newer. Different: same version, other bytes (a test build): offered too, said so.
// Newer: this build is newer than the release (not offered: that would go back).
State decide(const std::string& current_version, const std::string& current_sha, const Release& r);
std::string describe(State s, const std::string& current_version, const Release& r);

std::string hex(const unsigned char* data, size_t n);

// The console (update_switch.cpp).
struct Check {
    State state = State::Error;
    std::string message;   // one line for the banner
    Release release;
    std::string self;      // the file it would replace
};
Check check(const std::string& self_path);
// Downloads, checks and swaps in the release's .nro. summary says what happened, also on failure.
bool install(const Check& c, std::string& summary);

} // namespace update
