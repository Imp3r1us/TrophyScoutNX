// The updater's portable part (source/update.h): GitHub's release JSON, version.json, versions, paths.
#include "update.h"

#include <cstdio>
#include <string>

namespace {
int g_fail = 0;
#define UCHECK(c)                                                        \
    do {                                                                 \
        if (!(c)) {                                                      \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);     \
            ++g_fail;                                                    \
        }                                                                \
    } while (0)

const char* kSha = "523c65f3beb8fd1bc78eaf99649753f8d5c6652a8c230e400f5d43f8d02658fa";

// Shaped like api.github.com/repos/<repo>/releases/latest (v0.16.7's, trimmed).
std::string releaseJson(const std::string& tag, bool digest, bool manifest) {
    std::string a = R"({"name":"TrophyScout-x-sd.zip","size":973565,"browser_download_url":"https://github.com/o/r/releases/download/v/x.zip"},)";
    a += R"({"name":"TrophyScout.nro","size":1943749,"browser_download_url":"https://github.com/o/r/releases/download/)" + tag +
         R"(/TrophyScout.nro")" + (digest ? std::string(R"(,"digest":"sha256:)") + kSha + "\"" : std::string()) + "}";
    if (manifest) a += R"(,{"name":"version.json","size":300,"browser_download_url":"https://github.com/o/r/releases/download/v/version.json"})";
    return R"({"tag_name":")" + tag + R"(","body":"## TrophyScout\n\n- Sony trophy names\r\n- Updater\n\n### Install\n","assets":[)" + a + "]}";
}
} // namespace

int runUpdateTests() {
    using update::State;
    UCHECK(update::compareVersions("0.16.10", "0.16.9") == 1);
    UCHECK(update::compareVersions("v0.16.7", "0.16.7") == 0);
    UCHECK(update::compareVersions("0.16", "0.16.1") == -1);
    UCHECK(update::compareVersions("1.0.0", "0.99.99") == 1);

    update::Release r;
    std::string why;
    UCHECK(update::parseRelease(releaseJson("v0.16.8", true, false), r, why));
    UCHECK(r.version == "0.16.8" && r.nro_size == 1943749 && r.sha256 == kSha && r.manifest_url.empty());
    UCHECK(r.nro_url == "https://github.com/o/r/releases/download/v0.16.8/TrophyScout.nro");
    UCHECK(r.notes.size() == 2 && r.notes[0] == "Sony trophy names" && r.notes[1] == "Updater");

    // States: newer release, same build, same version other bytes, older release, no checksum.
    UCHECK(update::decide("0.16.7", "", r) == State::Available);
    UCHECK(update::decide("0.16.8", kSha, r) == State::UpToDate);
    UCHECK(update::decide("0.16.8", std::string(64, '0'), r) == State::Different);
    UCHECK(update::decide("0.17.0", "", r) == State::Newer);
    update::Release nosum;
    UCHECK(update::parseRelease(releaseJson("v0.16.8", false, false), nosum, why) && nosum.sha256.empty());
    UCHECK(update::decide("0.16.7", "", nosum) == State::Error);

    // version.json gives the checksum; one that contradicts GitHub's digest or size is refused.
    update::Release m;
    UCHECK(update::parseRelease(releaseJson("v0.16.8", false, true), m, why) && !m.manifest_url.empty());
    const std::string manifest = std::string(R"({"app_version":"0.16.8","files":[{"path":"switch/TrophyScout.nro","asset":"TrophyScout.nro","sha256":")") +
                                 kSha + R"(","size":1943749}]})";
    UCHECK(update::parseManifest(manifest, m, why) && m.sha256 == kSha);
    update::Release bad = r;
    const std::string other = std::string(R"({"files":[{"path":"switch/TrophyScout.nro","sha256":")") + std::string(64, 'a') +
                              R"(","size":1943749}]})";
    UCHECK(!update::parseManifest(other, bad, why) && why.find("differs") != std::string::npos);
    bad = r;
    UCHECK(!update::parseManifest(R"({"files":[]})", bad, why));

    // Not a release, no .nro, a download outside github.com: refused.
    UCHECK(!update::parseRelease("<html>", r, why));
    UCHECK(!update::parseRelease(R"({"tag_name":"v1.0.0","assets":[]})", r, why));
    UCHECK(!update::parseRelease(R"({"tag_name":"v1.0.0","assets":[{"name":"TrophyScout.nro","size":1,"browser_download_url":"https://evil.example/TrophyScout.nro"}]})", r, why));

    // The running file.
    char a0[] = "sdmc:/switch/TrophyScout-sony2.nro";
    char a1[] = "/switch/TrophyScout.nro";
    char a2[] = "romfs:/x";
    char* v0[] = {a0};
    char* v1[] = {a1};
    char* v2[] = {a2};
    UCHECK(update::selfPath(1, v0) == "sdmc:/switch/TrophyScout-sony2.nro");
    UCHECK(update::selfPath(1, v1) == "sdmc:/switch/TrophyScout.nro");
    UCHECK(update::selfPath(1, v2) == update::kDefaultPath);
    UCHECK(update::selfPath(0, nullptr) == update::kDefaultPath);

    const unsigned char b[] = {0x00, 0xab, 0xff};
    UCHECK(update::hex(b, 3) == "00abff");

    std::printf(g_fail ? "update: %d FAILURE(S)\n" : "update: all checks passed\n", g_fail);
    return g_fail;
}
