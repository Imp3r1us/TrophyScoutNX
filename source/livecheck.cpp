#include "livecheck.h"

#include "game_selector.h"
#include "hook.h"

#include <switch.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace livecheck {

namespace {

// Atmosphere's dmnt:cht (not in libnx): the commands EdiZon / Breeze use.
struct Extents {
    u64 base;
    u64 size;
};
struct CheatProcessMetadata {
    u64 process_id;
    u64 title_id;
    Extents main_nso;
    Extents heap;
    Extents alias;
    Extents address_space;
    u8 main_nso_build_id[0x20];
};
static_assert(sizeof(CheatProcessMetadata) == 0x70, "dmnt:cht metadata");

Service g_srv;

Result hasCheatProcess(bool& out) {
    u8 v = 0;
    const Result rc = serviceDispatchOut(&g_srv, 65000, v);
    out = R_SUCCEEDED(rc) && (v & 1);
    return rc;
}
Result getMetadata(CheatProcessMetadata& out) { return serviceDispatchOut(&g_srv, 65002, out); }
Result forceOpen() { return serviceDispatch(&g_srv, 65003); }
Result readMemory(u64 address, void* buffer, size_t size) {
    const struct {
        u64 address;
        u64 size;
    } in = {address, size};
    return serviceDispatchIn(&g_srv, 65102, in, .buffer_attrs = {SfBufferAttr_HipcMapAlias | SfBufferAttr_Out},
                             .buffers = {{buffer, size}}, );
}

std::string fmt(const char* f, unsigned long long a, unsigned long long b = 0) {
    char buf[256];
    std::snprintf(buf, sizeof(buf), f, a, b);
    return buf;
}

std::string readText(const std::string& path) {
    std::string s;
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) return s;
    char buf[4096];
    for (size_t n; (n = std::fread(buf, 1, sizeof(buf), fp)) > 0;) s.append(buf, n);
    std::fclose(fp);
    return s;
}

bool fileExists(const std::string& path) {
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (fp) std::fclose(fp);
    return fp != nullptr;
}

// Recording hooks: u8 run counters. Each check keeps the last two snapshots (on the SD card, for this game
// process); the events that ran since the last check but not in the interval before are the candidates.
void recordCheck(u64 base, u64 pid, const std::string& tid, const hook::Info& info, std::vector<std::string>& L) {
    const size_t n = info.hooks.size();
    size_t active = 0;
    for (size_t i = 0; i < n; ++i) {
        u32 word = 0;
        active += R_SUCCEEDED(readMemory(base + info.hooks[i].first, &word, sizeof(word))) && word == info.hooks[i].second;
    }
    L.push_back(fmt("Recording: %llu of %llu functions patched in the running game", active, n));
    if (active == 0) {
        L.push_back("The patch isn't applied: restart the game after installing it (Hook tab, Y twice).");
        return;
    }
    std::vector<u8> cur(n, 0);
    for (size_t at = 0; at < n; at += 0x800) {
        readMemory(base + info.bits + at, cur.data() + at, std::min<size_t>(0x800, n - at));
    }
    // Snapshot file: "TSR1", pid, n, has_a, a[n], b[n].
    const std::string path = std::string(selector::kHooksDir) + "/" + tid + "/record.snap";
    std::vector<u8> a, b;
    bool has_a = false;
    if (FILE* fp = std::fopen(path.c_str(), "rb")) {
        char magic[4] = {};
        u64 old_pid = 0;
        u32 old_n = 0;
        u8 ha = 0;
        if (std::fread(magic, 1, 4, fp) == 4 && std::memcmp(magic, "TSR1", 4) == 0 && std::fread(&old_pid, 8, 1, fp) == 1 &&
            std::fread(&old_n, 4, 1, fp) == 1 && std::fread(&ha, 1, 1, fp) == 1 && old_pid == pid && old_n == n) {
            a.resize(n);
            b.resize(n);
            if (std::fread(a.data(), 1, n, fp) == n && std::fread(b.data(), 1, n, fp) == n) {
                has_a = ha != 0;
            } else {
                b.clear();
            }
        }
        std::fclose(fp);
    }
    L.push_back("");
    if (b.empty()) {
        L.push_back("Snapshot taken. Go back to the game, do nothing for a few seconds, then press - again.");
    } else {
        std::vector<std::pair<int, size_t>> fresh;   // runs (mod 256), hook index
        size_t ran = 0, noisy = 0;
        for (size_t i = 0; i < n; ++i) {
            const int d2 = static_cast<u8>(cur[i] - b[i]);
            if (!d2) continue;
            ++ran;
            if (has_a && static_cast<u8>(b[i] - a[i])) {
                ++noisy;   // ran in the interval before too: runs all the time
                continue;
            }
            fresh.emplace_back(d2, i);
        }
        std::sort(fresh.begin(), fresh.end());
        if (has_a) {
            L.push_back(fmt("Since the last check %llu functions ran; %llu also ran in the interval before (left out).",
                            ran, noisy));
            L.push_back(fmt("Ran only since the last check: %llu  (times, mod 256)", fresh.size()));
        } else {
            L.push_back(fmt("Since the last check %llu functions ran (check again after doing nothing for a few", ran));
            L.push_back("seconds to leave out the ones that run all the time):");
        }
        for (size_t k = 0; k < fresh.size() && k < 400; ++k) {   // fewest runs first
            L.push_back(fmt("  %3llu  ", fresh[k].first) + info.methods[fresh[k].second]);
        }
        if (fresh.size() > 400) L.push_back(fmt("  ... and %llu more", fresh.size() - 400));
        L.push_back("");
        L.push_back("Next: do the next action, then - again; or do nothing, then - again to reset the baseline.");
    }
    // Keep the last two snapshots.
    if (FILE* fp = std::fopen(path.c_str(), "wb")) {
        const u32 n32 = static_cast<u32>(n);
        const u8 ha = b.empty() ? 0 : 1;
        std::fwrite("TSR1", 1, 4, fp);
        std::fwrite(&pid, 8, 1, fp);
        std::fwrite(&n32, 4, 1, fp);
        std::fwrite(&ha, 1, 1, fp);
        const std::vector<u8>& older = b.empty() ? cur : b;
        std::fwrite(older.data(), 1, n, fp);
        std::fwrite(cur.data(), 1, n, fp);
        std::fclose(fp);
    } else {
        L.push_back("(couldn't save the snapshot in " + path + ")");
    }
}

} // namespace

ui::ResultTab run(std::string& title) {
    ui::ResultTab t;
    t.title = "Running game";
    auto& L = t.lines;
    title = "Running game";
    if (R_FAILED(smGetService(&g_srv, "dmnt:cht"))) {
        L.push_back("Atmosphere's cheat service (dmnt:cht) isn't available.");
        return t;
    }
    bool has = false;
    hasCheatProcess(has);
    if (!has && R_FAILED(forceOpen())) {
        L.push_back("No game is running.");
        L.push_back("Start the game, press HOME, then open TrophyScout from the album and press - again.");
        serviceClose(&g_srv);
        return t;
    }
    CheatProcessMetadata meta = {};
    if (R_FAILED(getMetadata(meta))) {
        L.push_back("Couldn't read the running game's details (dmnt:cht).");
        serviceClose(&g_srv);
        return t;
    }
    const std::string tid = selector::titleIdHex(meta.title_id);
    std::string build;
    for (int i = 0; i < 32; ++i) {
        char b[3];
        std::snprintf(b, sizeof(b), "%02X", meta.main_nso_build_id[i]);
        build += b;
    }
    title = tid;
    L.push_back("Game     : " + tid + fmt("  (process %llu)", meta.process_id));
    L.push_back(fmt("main     : 0x%llX, build ", meta.main_nso.base) + build.substr(0, 16));

    const std::string info_path = std::string(selector::kHooksDir) + "/" + tid + "/hook.txt";
    hook::Info info;
    std::string why;
    if (!hook::parseInfo(readText(info_path), info, why)) {
        L.push_back("");
        L.push_back("No hook made for this game by this version of TrophyScout (" + info_path + ").");
        L.push_back("Analyze the game first (hold R on the game, then A on it in TrophyScout).");
        serviceClose(&g_srv);
        return t;
    }
    L.push_back("");
    if (build.compare(0, info.build.size(), info.build) != 0) {
        L.push_back("The hook was made for build " + info.build.substr(0, 16) + ": the game was updated since.");
        L.push_back("Analyze it again to make a new hook.");
        serviceClose(&g_srv);
        return t;
    }
    const std::string ips = "sdmc:/atmosphere/exefs_patches/TrophyScout_" + tid + "/" + info.build + ".ips";
    // Versions before 0.6.0 (GameUnlockNX) installed it under their own name.
    const std::string legacy = "sdmc:/atmosphere/exefs_patches/GameUnlockNX_" + tid + "/" + info.build + ".ips";
    L.push_back(std::string("Patch file: ") + (fileExists(ips)      ? "installed"
                                               : fileExists(legacy) ? "installed (by GameUnlockNX)"
                                                                    : "NOT installed (Hook tab: Y twice)"));
    if (info.record) {
        recordCheck(meta.main_nso.base, meta.process_id, tid, info, L);
        serviceClose(&g_srv);
        return t;
    }
    size_t active = 0;
    for (size_t i = 0; i < info.hooks.size(); ++i) {
        u32 word = 0;
        const bool ok = R_SUCCEEDED(readMemory(meta.main_nso.base + info.hooks[i].first, &word, sizeof(word)));
        const bool patched = ok && word == info.hooks[i].second;
        active += patched;
        L.push_back(std::string(patched ? "  patched     " : ok ? "  NOT patched " : "  unreadable  ") +
                    info.methods[i]);
    }
    if (active == 0) {
        L.push_back("The patch isn't applied in the running game: restart the game after installing it.");
    }
    u32 calls = 0, last_hash = 0;
    readMemory(meta.main_nso.base + info.counter, &calls, sizeof(calls));
    if (info.by_name) readMemory(meta.main_nso.base + info.counter + 4, &last_hash, sizeof(last_hash));
    L.push_back("");
    L.push_back(fmt("Hooked methods ran %llu time(s) since the game started.", calls));
    s64 top = 0;
    for (const auto& a : info.achievements) top = std::max(top, a.value);
    std::vector<u8> bits(static_cast<size_t>(top / 8 + 1), 0);
    readMemory(meta.main_nso.base + info.bits, bits.data(), bits.size());
    if (info.by_name && calls) {
        std::string last = fmt("0x%08llX (not in the list)", last_hash);
        for (const auto& a : info.achievements) {
            if (hook::stringHash(a.name) == last_hash || hook::bytesHash(a.name) == last_hash) last = a.name;
        }
        L.push_back("Last name passed: " + last);
    }
    size_t on = 0, probes = 0, probes_ran = 0;
    std::vector<std::string> got, ran;
    for (size_t i = 0; i < info.achievements.size(); ++i) {
        const auto& a = info.achievements[i];
        const bool probe = a.name.rfind("probe_", 0) == 0;   // events files: a guess, not an achievement
        probes += probe;
        if (a.value < 0 || (bits[static_cast<size_t>(a.value / 8)] >> (a.value % 8) & 1) == 0) continue;
        if (probe) {
            ++probes_ran;
            const std::string fn = i < info.methods.size() ? info.methods[i] : a.name;
            ran.push_back("  ran: " + fn + "  (" + a.name.substr(6) + (a.display.empty() ? "" : ": " + a.display) + ")");
            continue;
        }
        ++on;
        got.push_back("  [x] " + (a.display.empty() ? a.name : a.display + "  (" + a.name + ")"));
    }
    if (probes < info.achievements.size()) {
        L.push_back(fmt("Recorded since the game started: %llu of %llu achievements", on, info.achievements.size() - probes));
        for (const auto& g : got) L.push_back(g);
    }
    if (probes) {
        L.push_back(fmt("Probes (events, not unlocks) that ran: %llu of %llu", probes_ran, probes));
        for (const auto& g : ran) L.push_back(g);
    }
    if (calls == 0 && active) {
        L.push_back("Nothing recorded yet: earn an achievement in the game, then check again.");
    } else if (calls && on == 0 && probes_ran == 0) {
        L.push_back("The methods ran but recorded nothing: their values or names aren't in the list.");
    }
    L.push_back("");
    L.push_back("TrophyNX reads the same bits (its memory rules), as long as Atmosphere's cheats are on.");
    serviceClose(&g_srv);
    return t;
}

} // namespace livecheck
