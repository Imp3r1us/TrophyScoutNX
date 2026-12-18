// PC test of the parser, keyword scanner and analyzer on tests/make_test_nso.py's synthetic NSO.
// Run: sh tests/run.sh (needs g++ and python3; the devkitpro/devkita64 Docker image has both).
#include "analyzer.h"
#include "game_selector.h"
#include "nso.h"
#include "scanner.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

static int failures = 0;
int runNcaTests();
int runEngineTests();
int runHookTests();
int runReflistTests();
int runIl2cppTests();

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);      \
            ++failures;                                                      \
        }                                                                    \
    } while (0)

static bool hasText(const std::vector<FoundString>& v, const char* t) {
    return std::any_of(v.begin(), v.end(), [&](const FoundString& f) { return f.text == t; });
}

static std::string readFile(const std::string& p) {
    std::string out;
    FILE* f = std::fopen(p.c_str(), "rb");
    if (!f) return out;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    std::fclose(f);
    return out;
}

int main(int argc, char** argv) {
    const std::string dir = argc > 1 ? argv[1] : "/tmp";
    const std::string nso_path = dir + "/test.nso";
    const std::string bin_path = dir + "/test.bin";

    // Helpers
    CHECK(analyzer::looksLikeAchievementId("NEW_ACHIEVEMENT_1_5"));
    CHECK(analyzer::looksLikeAchievementId("ACH_BOSS_RUSH"));
    CHECK(analyzer::looksLikeAchievementId("Trophy_AllCollectibles"));
    CHECK(!analyzer::looksLikeAchievementId("AchievementManager"));
    CHECK(!analyzer::looksLikeAchievementId("UnlockAchievement"));
    CHECK(!analyzer::looksLikeAchievementId("Achievements"));
    CHECK(!analyzer::looksLikeAchievementId("achievements.dat"));
    CHECK(!analyzer::looksLikeAchievementId("achievement_post_score"));         // GameMaker API
    CHECK(!analyzer::looksLikeAchievementId("achievement_show_leaderboards"));
    CHECK(!analyzer::looksLikeAchievementId("YoYo_AchievementsAvailable"));
    CHECK(!analyzer::looksLikeAchievementId("comsachievementcache"));
    CHECK(!analyzer::looksLikeAchievementId("TKoU.UniversalAchievementSystem.Core.dll"));
    CHECK(analyzer::looksLikeAchievementId("achievement_complete_game"));
    CHECK(analyzer::looksLikeAchievementId("Trophy_KillBoss"));
    CHECK(!analyzer::looksLikeAchievementId("APOSTROPHE"));
    CHECK(!analyzer::looksLikeAchievementId("_trophySprites"));
    CHECK(!analyzer::looksLikeAchievementId("AchieveTypes"));
    CHECK(!analyzer::looksLikeAchievementId("NotifyAchievementDb"));
    CHECK(!analyzer::looksLikeAchievementId("AchievementWriteDelegate__DelegateSignature"));
    CHECK(!analyzer::looksLikeAchievementId("SteamAPI_ISteamUserStats_GetAchievementAndUnlockTime"));
    CHECK(analyzer::looksLikeAchievementId("ACHIEVEMENT_HERO_OF_LEGEND"));
    CHECK(analyzer::looksLikeAchievementId("ACH_12"));
    // Among Us (0100B0C013912000): Epic Online Services SDK names, not achievements.
    for (const char* x : {"EOS_Achievements_CopyAchievementDefinitionV2ByIndex", "EOS_Achievements_QueryDefinitions",
                          "EOS_Achievements_PlayerAchievement_Release", "statName2AchievementProgressValues",
                          "CopyAchievementDefinitionV2ByAchievementId", "Addnotifyachievementsunlockedv2ApiLatest",
                          "CopyAchievementDefinitionV2ByIndexOptionsInternal", "HiddenAchievementIds_DEPRECATED"}) {
        CHECK(!analyzer::looksLikeAchievementId(x));
    }
    // ...and random strings ending in ".sv" are not save files.
    for (const char* x : {"m4Y.SV", "bGk.sV", ",.sv", "pP.sAv", "..sV"}) CHECK(!analyzer::looksLikeSaveHint(x));
    for (const char* x : {"game.sav", "0.sav", "Save0.sv", "SLOT1.SAV", "save:/data.sav", "profile.dat"}) {
        CHECK(analyzer::looksLikeSaveHint(x));
    }
    // Seen on console (17 Dec 2026): ports' PS4/PS5/Xbox code and other code names taken for ids.
    for (const char* x : {"PS4TrophyManager", "PS5TrophyManager", "PS5TrophyId", "PS4TrophyId", "PS4AchievementsWorker",
                          "PS4AchievementManager", "XB1AchievementManager", "PS3GotAchivement",
                          "ACHIEVEMENTS_ERR_NOT_AUTHORIZED", "ACHIEVEMENTS_ERR_INVALID_PARAMETER", "UserAchievementStored_t",
                          "GSClientAchievementStatus_t", "m_bAchieved", "m_burnAchievementFilter", "Dev_UIAchievementWidget",
                          "BPF_GetCurrentAchievementsToUnlock", "AchievementItemList_27_60B71A0F4832E9040221909BE2F01440",
                          "ComuAchieve.ftd", "FLD_LMAP_SPOT_TROPHY_PROC", "IDS_RR2P_GOAL_TROPHY",
                          "BP_LibraryAchievements_C", "BPE_UnlockAchievement_Debug", "bpp__AchievementID__pf__const",
                          "bpp__bFoundAchievement__pf", "AchievementTable_DataFormatter", "TestAchievement1"}) {
        if (analyzer::looksLikeAchievementId(x)) std::printf("  taken for an id: %s\n", x);
        CHECK(!analyzer::looksLikeAchievementId(x));
    }
    for (const char* x : {"ACH_PLATH3_IT08_XboxOneG", "PS4_TROPHY_01", "achievement_0000003", "ach_new_beginning",
                          "ACHIEVEMENT_BONDS_OF_BLACK_BLOOD", "Trophy_01", "ACH_BEAT_PSYCH", "ACH_TRIAL_AND_ERROR"}) {
        if (!analyzer::looksLikeAchievementId(x)) std::printf("  not taken for an id: %s\n", x);
        CHECK(analyzer::looksLikeAchievementId(x));
    }
    CHECK(analyzer::isAchievementEnumName("TrophyId"));
    CHECK(analyzer::isAchievementEnumName("AchType"));
    CHECK(analyzer::isAchievementEnumName("EAchId"));
    CHECK(!analyzer::isAchievementEnumName("Achilles"));
    CHECK(!analyzer::isAchievementEnumName("CoachType"));
    CHECK(analyzer::isAchievementEnumName("EAchievementType"));
    CHECK(!analyzer::isAchievementEnumName("Apostrophe"));
    CHECK(!analyzer::isAchievementEnumName("BossAchievementDelayValue"));
    CHECK(!analyzer::isAchievementEnumName("EAchievementStatus"));
    CHECK(analyzer::isAchievementEnumName("AchievementEventType"));
    CHECK(analyzer::isSentinelMember("None"));
    CHECK(analyzer::isSentinelMember("MAX"));
    CHECK(analyzer::isSentinelMember("TROPHY_COUNT"));
    CHECK(!analyzer::isSentinelMember("FirstStep"));
    CHECK(!analyzer::isSentinelMember("Maximalist"));
    CHECK(analyzer::looksLikeAchievementId("EAchievementType::EPILOGUE_CLEAR"));
    CHECK(analyzer::looksLikeAchievementId("EKSBitFlag::LF_MS_SIN_40_HINT_10Times_Achievement"));
    CHECK(!analyzer::looksLikeAchievementId("EAchievementStatus::NONE"));
    CHECK(!analyzer::looksLikeAchievementId("EAchievementType::ACHIEVEMENT_TYPE_MAX"));
    CHECK(!analyzer::looksLikeAchievementId("EFoo::BAR"));
    CHECK(!analyzer::looksLikeAchievementId("com.megacrit.cardcrawl.screens.stats.AchievementItem"));
    CHECK(analyzer::prettyAchievementName("EAchievementType::EPILOGUE_CLEAR") == "Epilogue Clear");
    CHECK(analyzer::prettyAchievementName("Moon_Cloak4") == "Moon Cloak 4");
    CHECK(!analyzer::looksLikeKey("a_aAaAa_99999999"));
    CHECK(!analyzer::looksLikeKey("AAAA-1111-BBBB-2"));
    CHECK(analyzer::looksLikeKey("0123456789abcdef"));
    CHECK(analyzer::looksLikeSaveHint("save:/slot%d.sav"));
    CHECK(analyzer::looksLikeSaveHint("profile.dat"));
    CHECK(!analyzer::looksLikeSaveHint("textures/rock.dat"));
    CHECK(analyzer::looksLikeKey("DUMMYkey0123456789DUMMYkey012345"));
    CHECK(!analyzer::looksLikeKey("abcdefghijklmnopabcdefghijklmnop"));
    CHECK(analyzer::prettyAchievementName("NEW_ACHIEVEMENT_1_5") == "Achievement 1 5");
    CHECK(analyzer::prettyAchievementName("ACH_BOSS_RUSH") == "Boss Rush");
    CHECK(analyzer::prettyAchievementName("Trophy_AllCollectibles") == "All Collectibles");
    CHECK(analyzer::slugify("Boss Rush!") == "boss_rush");

    // NSO -> decompressed binary (LZ4 .rodata with a match)
    NsoDecompressResult nso = nso::parseAndDecompressNso(nso_path, bin_path);
    if (!nso.success) std::printf("nso error: %s\n", nso.error.c_str());
    CHECK(nso.success);
    CHECK(nso.segments.size() == 3 && nso.segments[1].compressed);
    CHECK(nso.dynsym.size == 6 * 24);
    CHECK(nso.build_id_hex.compare(0, 16, "0001020304050607") == 0);

    // Keyword scan still works
    ScanResult scan = scanner::scanBinaryChunked(bin_path, nso, {"achievement", "trophy"});
    CHECK(scan.success);
    CHECK(scan.matches.size() >= 6);

    // Analysis
    Analysis a = analyzer::analyze(bin_path, nso);
    if (!a.success) std::printf("analysis error: %s\n", a.error.c_str());
    CHECK(a.success);
    CHECK(a.build_id == "0001020304050607");
    CHECK(std::find(a.engines.begin(), a.engines.end(), "Unity (il2cpp)") != a.engines.end());
    CHECK(a.reader_guess == "json");
    CHECK(hasText(a.achievement_ids, "NEW_ACHIEVEMENT_1_5"));
    CHECK(hasText(a.achievement_ids, "ACH_BOSS_RUSH"));
    CHECK(hasText(a.achievement_ids, "Trophy_AllCollectibles"));
    CHECK(hasText(a.achievement_ids, "Data_Trophy_Gold"));          // from .data
    CHECK(!hasText(a.achievement_ids, "AchievementManager"));
    CHECK(hasText(a.achievement_strings, "AchievementManager"));
    CHECK(hasText(a.achievement_strings, "Achievement unlocked: %s"));
    CHECK(hasText(a.achievement_ids, "ACH_SECRET_ENDING"));         // UTF-16LE
    CHECK(!hasText(a.achievement_ids, "APOSTROPHE"));
    CHECK(!hasText(a.achievement_strings, "APOSTROPHE"));
    CHECK(!hasText(a.achievement_ids, "HandleAchievementUnlocked"));
    CHECK(a.achievement_ids.size() == 5);                           // duplicates (the LZ4 match) are merged
    CHECK(hasText(a.save_hints, "save:/slot%d.sav"));
    CHECK(hasText(a.save_hints, "profile.dat"));
    CHECK(!hasText(a.save_hints, "textures/rock.dat"));
    CHECK(hasText(a.key_candidates, "DUMMYkey0123456789DUMMYkey012345"));
    // .dynstr is read as symbols, not as strings
    CHECK(!hasText(a.achievement_strings, "_ZN17AchievementSystem6UnlockEi"));

    CHECK(a.symbols_total == 5);
    CHECK(a.symbols_imported == 3);
    CHECK(a.functions_exported == 2);
    bool found_export = false, found_save_import = false;
    for (const auto& s : a.symbols) {
        if (s.name == "AchievementSystem::Unlock(int)" && s.address == 0x1234 && s.category == "achievement") found_export = true;
        if (s.imported && s.name.find("nn::fs::MountSaveData") == 0) found_save_import = true;
    }
    CHECK(found_export);
    CHECK(found_save_import);
    CHECK(std::find(a.features.begin(), a.features.end(), "mounts its save with nn::fs::MountSaveData") != a.features.end());
    CHECK(std::find(a.features.begin(), a.features.end(), "AES from nn::crypto: the save may be encrypted") != a.features.end());

    // Outputs
    std::string err;
    const std::string report = dir + "/analysis.txt";
    const std::string draft = dir + "/draft.json";
    CHECK(analyzer::writeReport(report, "Test Game", "0100000000001000", nso, a, err));
    CHECK(analyzer::writeTrophyDraft(draft, "0100000000001000", "Test \"Game\"", a, err));
    const std::string d = readFile(draft);
    CHECK(d.find("\"title_id\": \"0100000000001000\"") != std::string::npos);
    CHECK(d.find("\"name\": \"Test \\\"Game\\\"\"") != std::string::npos);
    CHECK(d.find("\"path\": \"ACH_BOSS_RUSH\"") != std::string::npos);
    CHECK(d.find("\"id\": \"boss_rush\"") != std::string::npos);
    CHECK(d.find("\"slot%d.sav\"") == std::string::npos);           // format strings aren't save file names
    CHECK(d.find("\"profile.dat\"") != std::string::npos);

    std::printf("%s\n", readFile(report).c_str());
    std::printf("%s\n", d.c_str());
    failures += runNcaTests();
    failures += runEngineTests();
    failures += runHookTests();
    failures += runReflistTests();
    failures += runIl2cppTests();
    std::printf(failures ? "%d FAILURE(S)\n" : "all checks passed\n", failures);
    return failures ? 1 : 0;
}
