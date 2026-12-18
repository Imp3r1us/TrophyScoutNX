#include "livecheck.h"

#include "game_selector.h"
#include "hook.h"
#include "tnxport.h"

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

struct MemInfo {   // svc::MemoryInfo
    u64 addr, size;
    u32 type, attr, perm, ipc_refcount, device_refcount, padding;
};
Result queryMemory(u64 address, MemInfo& out) { return serviceDispatchInOut(&g_srv, 65104, address, out); }

u32 le32(const u8* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<u32>(p[3]) << 24); }

// A Unity game's global-metadata.dat, as il2cpp loaded it: the copy in the RomFS can be the base game's (the
// update's RomFS can't always be read), which doesn't match the update's main. Its header: magic, version, then
// (offset, size) pairs up to the first offset; the file ends at the furthest pair.
bool dumpMetadata(u32 version, const std::string& out_path, std::string& note, bool& none) {
    none = false;
    constexpr size_t kChunk = 0x100000;
    std::vector<u8> buf(kChunk + 0x200);
    u64 best_at = 0, best_size = 0;
    size_t regions = 0;
    for (u64 addr = 0;;) {
        MemInfo mi = {};
        if (R_FAILED(queryMemory(addr, mi)) || mi.size == 0) break;
        const u64 next = mi.addr + mi.size;
        // Readable data (not code), big enough to hold metadata.
        if ((mi.perm & 1) && !(mi.perm & 4) && mi.type != 0 && mi.size >= 0x100000) {
            ++regions;
            for (u64 at = mi.addr; at < next; at += kChunk) {
                const size_t n = static_cast<size_t>(std::min<u64>(kChunk + 0x200, next - at));
                if (R_FAILED(readMemory(at, buf.data(), n))) break;
                for (size_t o = 0; o + 0x200 <= n && o < kChunk; o += 8) {
                    if (le32(&buf[o]) != 0xFAB11BAFu) continue;
                    const u32 v = le32(&buf[o + 4]);
                    if (version ? v != version : (v < 16 || v > 40)) continue;
                    const u32 header = le32(&buf[o + 8]);
                    if (header < 0x80 || header > 0x200 || header % 8) continue;
                    u64 end = header;
                    bool ok = true;
                    for (u32 h = 8; h + 8 <= header && ok; h += 8) {
                        const u32 off = le32(&buf[o + h]), size = le32(&buf[o + h + 4]);
                        ok = (off == 0 && size == 0) || (off >= header && off + static_cast<u64>(size) <= 0x10000000);
                        end = std::max<u64>(end, static_cast<u64>(off) + size);
                    }
                    if (ok && end >= 0x10000 && end > best_size) {
                        best_at = at + o;
                        best_size = end;
                    }
                }
            }
        }
        if (next <= addr) break;
        addr = next;
    }
    if (!best_size) {
        none = true;
        note = fmt("No il2cpp global-metadata.dat found in the game's memory (%llu regions read).", regions, 0);
        return false;
    }
    FILE* fp = std::fopen(out_path.c_str(), "wb");
    if (!fp) {
        note = "Can't write " + out_path;
        return false;
    }
    bool ok = true;
    for (u64 done = 0; done < best_size && ok; done += kChunk) {
        const size_t n = static_cast<size_t>(std::min<u64>(kChunk, best_size - done));
        ok = R_SUCCEEDED(readMemory(best_at + done, buf.data(), n)) && std::fwrite(buf.data(), 1, n, fp) == n;
    }
    std::fclose(fp);
    if (!ok) {
        std::remove(out_path.c_str());
        note = "Couldn't copy global-metadata.dat from the game's memory.";
        return false;
    }
    note = fmt("Took global-metadata.dat from the game's memory (%llu bytes at 0x%llX).", best_size, best_at);
    return true;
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

    // Unity: the metadata that matches the running main, from memory (once per build).
    const std::string work = std::string(selector::kWorkDir) + "/" + tid;
    std::string romfs_md(8, '\0');
    if (FILE* fp = std::fopen((work + "/global-metadata.dat").c_str(), "rb")) {
        romfs_md.resize(std::fread(&romfs_md[0], 1, 8, fp));
        std::fclose(fp);
    } else {
        romfs_md.clear();
    }
    // The marker (build, " none" when the game has no metadata); 0.14.1 wrote a wrong .txt one: not read.
    const std::string mem_md = work + "/global-metadata.mem.dat", mem_txt = work + "/global-metadata.mem.build";
    // Known Unity (the RomFS copy): its version. Otherwise any version, looked for once per build (a game that
    // isn't Unity has none: the marker says so and the next checks skip the search).
    const bool unity = romfs_md.size() == 8 && le32(reinterpret_cast<const u8*>(romfs_md.data())) == 0xFAB11BAFu;
    // Searched again unless the marker names this exact build (in full: a game update changes it).
    std::string marker = readText(mem_txt);
    if (marker.size() >= 5 && marker.compare(marker.size() - 5, 5, " none") == 0) marker.resize(marker.size() - 5);
    if (marker != build) {
        std::string note;
        L.push_back("");
        selector::ensureDirectoryRecursive(work);
        bool none = false;
        const bool got = dumpMetadata(unity ? le32(reinterpret_cast<const u8*>(romfs_md.data()) + 4) : 0, mem_md, note, none);
        if (got || none) {   // not after a read or write error: the next check tries again
            if (FILE* fp = std::fopen(mem_txt.c_str(), "wb")) {
                std::fputs((build + (got ? "" : " none")).c_str(), fp);
                std::fclose(fp);
            }
        }
        L.push_back(note);
        if (got) L.push_back("Analyze the game again (TrophyScout as a full app: hold R on a game) to make its hook with it.");
    }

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
    const bool has_hash = info.by_name && info.bits >= info.counter + 8;   // left out when memory was tight
    if (has_hash) readMemory(meta.main_nso.base + info.counter + 4, &last_hash, sizeof(last_hash));
    L.push_back("");
    L.push_back(fmt("Hooked methods ran %llu time(s) since the game started.", calls));
    s64 top = 0;
    for (const auto& a : info.achievements) top = std::max(top, a.value);
    std::vector<u8> bits(static_cast<size_t>(top / 8 + 1), 0);
    readMemory(meta.main_nso.base + info.bits, bits.data(), bits.size());
    if (has_hash && calls) {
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
    Result port_rc = 0;
    const tnxport::State port = tnxport::probe(&port_rc);
    L.push_back(tnxport::line(port, port_rc, info.report != 0));   // -1: an older hook.txt, may have it
    serviceClose(&g_srv);
    return t;
}

} // namespace livecheck
