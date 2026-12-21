#include "nca.h"
#include "crypto.h"
#include "nso.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

namespace nca {

namespace {

constexpr size_t kHeaderSize = 0xC00;
constexpr size_t kMediaUnit = 0x200;
constexpr size_t kChunk = 256 * 1024;

u32 rd32(const u8* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<u32>(p[3]) << 24); }
u64 rd64(const u8* p) { return rd32(p) | (static_cast<u64>(rd32(p + 4)) << 32); }

std::string str(const char* fmt, unsigned long long a = 0, unsigned long long b = 0, unsigned long long c = 0) {
    char buf[256];
    std::snprintf(buf, sizeof(buf), fmt, a, b, c);
    return buf;
}

struct Section {
    u64 start = 0;              // in the NCA
    u64 end = 0;
    u8 fs_type = 0;             // 0 RomFS, 1 PFS0
    u8 hash_type = 0;           // 2 HierarchicalSha256
    u8 enc_type = 0;            // 1 none, 2 XTS, 3 CTR, 4 BKTR
    u8 ctr_high[8] = {};        // counter bytes 0..7
    u64 pfs0_offset = 0;        // from the section start
    u64 pfs0_size = 0;
};

// Reads [offset, offset+n) of the NCA, decrypted with the section's CTR key.
class SectionReader {
public:
    SectionReader(const Source& src, const Section& sec, const u8 key[16]) : src_(src), sec_(sec) {
        std::memcpy(key_, key, 16);
    }

    bool read(u64 offset, u8* out, size_t n) {
        if (n == 0) return true;
        const u64 begin = offset & ~static_cast<u64>(0xF);
        const u64 end = (offset + n + 0xF) & ~static_cast<u64>(0xF);
        const size_t len = static_cast<size_t>(end - begin);
        if (buf_.size() < len) buf_.resize(len);
        if (end > src_.size || !src_.read(begin, buf_.data(), len)) return false;
        if (sec_.enc_type == 3) {
            u8 iv[16];
            std::memcpy(iv, sec_.ctr_high, 8);
            u64 ctr = begin >> 4;
            for (int i = 15; i >= 8; --i) {
                iv[i] = static_cast<u8>(ctr & 0xFF);
                ctr >>= 8;
            }
            crypto::aesCtrCrypt(key_, iv, buf_.data(), len);
        }
        std::memcpy(out, buf_.data() + (offset - begin), n);
        return true;
    }

private:
    const Source& src_;
    const Section& sec_;
    u8 key_[16];
    std::vector<u8> buf_;
};

// Decrypts the header and finds the section key. Shared by the ExeFS and RomFS readers.
bool prepare(const Source& src, const KeySet& ks, const TicketLookup& ticket, u8 (&hdr)[kHeaderSize],
             u8 (&ctr_key)[16], std::string& why, const std::function<void(const std::string&)>& note) {
    if (!ks.has_header_key) {
        why = "header_key missing from prod.keys";
        return false;
    }
    if (src.size < kHeaderSize) {
        why = "NCA too small";
        return false;
    }

    // 1. Header: AES-XTS, 0x200-byte sectors from 0.
    if (!src.read(0, hdr, kHeaderSize)) {
        why = "can't read the NCA header";
        return false;
    }
    crypto::aesXtsDecrypt(ks.header_key, hdr, kHeaderSize, 0, kMediaUnit);
    if (std::memcmp(hdr + 0x200, "NCA3", 4) != 0) {
        char magic[5] = {};
        for (int i = 0; i < 4; ++i) {
            const char c = static_cast<char>(hdr[0x200 + i]);
            magic[i] = (c >= 0x20 && c < 0x7F) ? c : '?';
        }
        why = std::string("header doesn't decrypt to NCA3 (got \"") + magic +
              "\"): wrong header_key, or an old NCA2/NCA0 game";
        return false;
    }

    const u8 content_type = hdr[0x205];
    const u8 kaek_index = hdr[0x207];
    const u8 keygen = hdr[0x206] > hdr[0x220] ? hdr[0x206] : hdr[0x220];
    const int key_idx = keygen > 0 ? keygen - 1 : 0;
    const u8* rights_id = hdr + 0x230;
    bool has_rights = false;
    for (int i = 0; i < 16; ++i) has_rights |= rights_id[i] != 0;
    note(str("  nca: NCA3, content type %llu, key generation %llu, key area key %llu", content_type, keygen, kaek_index) +
         (has_rights ? ", rights id " + keys::hexOf(rights_id, 16) : ", no rights id"));
    if (content_type != 0) {
        why = "not a program NCA";
        return false;
    }

    // 2. Section key.
    if (has_rights) {
        // Title keys come encrypted with titlekek_XX, in the ticket and in title.keys alike (Lockpick_RCM and hactool
        // write the ticket's field). Candidates, in order: title.keys decrypted, the ticket decrypted, title.keys as
        // is (a tool that wrote decrypted keys). The first one under which the ExeFS reads "PFS0" is kept; with no
        // ExeFS to try it on, the first one.
        const std::string rid = keys::hexOf(rights_id, 16);
        struct Candidate {
            u8 key[16];
            std::string from;
        };
        std::vector<Candidate> cands;
        std::string missing;   // why a candidate couldn't be made
        auto withTitlekek = [&](const u8 enc[16], const std::string& from) {
            if (!ks.has_titlekek[key_idx]) {
                missing = str("titlekek_%02llx missing from prod.keys: dump a complete prod.keys with an up-to-date Lockpick_RCM",
                              key_idx);
                return;
            }
            Candidate c;
            crypto::aesEcbDecryptBlock(ks.titlekek[key_idx].data(), enc, c.key);
            c.from = from + str(", titlekek_%02llx", key_idx);
            cands.push_back(c);
        };
        auto it = ks.title_keys.find(rid);
        if (it != ks.title_keys.end()) withTitlekek(it->second.data(), "title.keys");
        u8 enc[16];
        std::string twhy;
        if (ticket && ticket(rights_id, enc, twhy)) withTitlekek(enc, "the ticket");
        if (it != ks.title_keys.end()) {
            Candidate c;
            std::memcpy(c.key, it->second.data(), 16);
            c.from = "title.keys, used as is";
            cands.push_back(c);
        }
        if (cands.empty()) {
            why = !missing.empty() ? missing
                                   : "no title key for rights id " + rid + ": " + (twhy.empty() ? "no ticket" : twhy) +
                                         ". Dump title.keys with Lockpick_RCM";
            return false;
        }
        size_t pick = 0;
        bool tried = false;
        for (int i = 0; i < 4 && !tried; ++i) {   // the ExeFS: a CTR-encrypted PFS0 section
            const u8* entry = hdr + 0x240 + i * 0x10;
            const u8* fsh = hdr + 0x400 + i * 0x200;
            Section sec;
            sec.start = static_cast<u64>(rd32(entry)) * kMediaUnit;
            sec.end = static_cast<u64>(rd32(entry + 4)) * kMediaUnit;
            sec.enc_type = fsh[4];
            const u64 pfs = sec.start + rd64(fsh + 0x40);
            if (fsh[2] != 1 || sec.enc_type != 3 || sec.end <= sec.start || pfs + 0x10 > sec.end || sec.end > src.size)
                continue;
            for (int j = 0; j < 8; ++j) sec.ctr_high[j] = fsh[0x140 + 7 - j];
            tried = true;
            pick = cands.size();
            for (size_t k = 0; k < cands.size() && pick == cands.size(); ++k) {
                SectionReader rd(src, sec, cands[k].key);
                u8 ph[4];
                if (rd.read(pfs, ph, sizeof(ph)) && std::memcmp(ph, "PFS0", 4) == 0) pick = k;
            }
            if (pick == cands.size()) {
                std::string list;
                for (const Candidate& c : cands) list += (list.empty() ? "" : "; ") + c.from;
                note("  nca: no title key decrypts the ExeFS (tried " + list + ")");
                pick = 0;
            }
        }
        std::memcpy(ctr_key, cands[pick].key, 16);
        note("  nca: title key from " + cands[pick].from + (tried ? "" : " (not checked: no ExeFS)"));
    } else {
        if (kaek_index != 0) {
            why = str("key area uses key %llu (ocean/system), only application keys are supported", kaek_index);
            return false;
        }
        if (!ks.has_key_area_key_application[key_idx]) {
            why = str("key_area_key_application_%02llx missing from prod.keys: dump a complete prod.keys with an up-to-date Lockpick_RCM", key_idx);
            return false;
        }
        crypto::aesEcbDecryptBlock(ks.key_area_key_application[key_idx].data(), hdr + 0x300 + 2 * 16, ctr_key);
        note(str("  nca: key area decrypted with key_area_key_application_%02llx", key_idx));
    }

    return true;
}

bool readBucketTree(const std::function<bool(u64, u8*, size_t)>& read, u64 table_off, u64 table_size, const u8* header,
                    size_t entry_size, std::vector<u8>& entries, u64& end_offset, std::string& why);

// [12.0.0+] NCA compression (fs header 0x178: table offset, table size, bucket tree header). It sits above the
// IVFC data level: the table and the blocks' physical offsets are in that level, and the RomFS is its
// decompressed view. Entries (0x18): virtual offset, physical offset, type (0 stored, 1 zeros, 3 LZ4), level,
// reserved, physical size.
CompressedStats g_stats;

double secondsSince(std::chrono::steady_clock::time_point t) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
}

struct Compressed {
    Source under;
    std::vector<u8> entries;
    u64 end = 0;
    std::vector<u8> in, block;
    u64 block_virt = ~static_cast<u64>(0);

    size_t count() const { return entries.size() / 0x18; }

    bool read(u64 off, u8* out, size_t n) {
        if (off + n > end) return false;
        while (n) {
            size_t lo = 0, hi = count();
            while (hi - lo > 1) {
                const size_t mid = (lo + hi) / 2;
                if (rd64(&entries[mid * 0x18]) <= off) lo = mid; else hi = mid;
            }
            if (count() == 0 || rd64(&entries[lo * 0x18]) > off) return false;
            const u8* e = &entries[lo * 0x18];
            const u64 virt = rd64(e), phys = rd64(e + 8);
            const u8 type = e[0x10];
            const u32 psize = rd32(e + 0x14);
            const u64 next = lo + 1 < count() ? rd64(&entries[(lo + 1) * 0x18]) : end;
            if (off >= next) return false;
            const size_t part = static_cast<size_t>(next - off < n ? next - off : n);
            if (type == 0) {
                const auto t0 = std::chrono::steady_clock::now();
                if (!under.read(phys + (off - virt), out, part)) return false;
                g_stats.read_seconds += secondsSince(t0);
                g_stats.read_bytes += part;
            } else if (type == 1) {
                std::memset(out, 0, part);
            } else if (type == 3) {
                if (block_virt != virt) {
                    const u64 vsize = next - virt;
                    if (vsize > kMaxBlock || psize > kMaxBlock) return false;
                    in.resize(psize);
                    block.resize(static_cast<size_t>(vsize));
                    std::string err;
                    block_virt = ~static_cast<u64>(0);
                    const auto t0 = std::chrono::steady_clock::now();
                    if (!under.read(phys, in.data(), psize)) return false;
                    const auto t1 = std::chrono::steady_clock::now();
                    if (!nso::decompressLz4Block(in.data(), psize, block.data(), block.size(), err)) return false;
                    g_stats.read_seconds += std::chrono::duration<double>(t1 - t0).count();
                    g_stats.lz4_seconds += secondsSince(t1);
                    g_stats.blocks += 1;
                    g_stats.read_bytes += psize;
                    g_stats.out_bytes += block.size();
                    block_virt = virt;
                }
                std::memcpy(out, block.data() + (off - virt), part);
                g_stats.calls += 1;
            } else {
                return false;
            }
            out += part;
            off += part;
            n -= part;
        }
        return true;
    }

    static constexpr u64 kMaxBlock = 16 * 1024 * 1024;
};

// Puts the section's compression layer, if it has one, over `view` (its IVFC data level).
bool applyCompression(const u8* fsh, Source& view, std::string& why, const std::function<void(const std::string&)>& note) {
    const u64 table_off = rd64(fsh + 0x178), table_size = rd64(fsh + 0x178 + 8);
    if (table_size == 0) return true;
    if (table_off + table_size > view.size) {
        why = "the compression table is out of the RomFS level";
        note("  nca: " + why);
        return false;
    }
    auto st = std::make_shared<Compressed>();
    st->under = view;
    auto rd = [&](u64 off, u8* b, size_t n) { return view.read(off, b, n); };
    if (!readBucketTree(rd, table_off, table_size, fsh + 0x178 + 0x10, 0x18, st->entries, st->end, why)) {
        why = "compression table: " + why;
        note("  nca: " + why);
        return false;
    }
    u64 counts[5] = {};
    for (size_t k = 0; k < st->count(); ++k) {
        const u8* e = &st->entries[k * 0x18];
        const u64 next = k + 1 < st->count() ? rd64(e + 0x18) : st->end;
        if (k > 0 && rd64(e) <= rd64(e - 0x18)) {
            why = "compression table out of order";
            note("  nca: " + why);
            return false;
        }
        const u8 type = e[0x10];
        if (type == 0 || type == 1 || type == 3) {
            ++counts[type];
        } else {
            why = str("compressed RomFS block of an unknown type %llu (not supported)", type);
            note("  nca: " + why);
            return false;
        }
        if (type == 3 && (next - rd64(e) > Compressed::kMaxBlock || rd32(e + 0x14) > Compressed::kMaxBlock)) {
            why = "compressed RomFS block too large";
            note("  nca: " + why);
            return false;
        }
        if (type != 1 && rd64(e + 8) + (type == 0 ? next - rd64(e) : rd32(e + 0x14)) > view.size) {
            why = "compressed RomFS block out of the RomFS level";
            note("  nca: " + why);
            return false;
        }
    }
    note(str("  nca: compressed RomFS: %llu LZ4 blocks, %llu stored, %llu zero", counts[3], counts[0], counts[1]) +
         str(", 0x%llX bytes decompressed", st->end));
    view.size = st->end;
    view.read = [st](u64 off, void* b, size_t n) { return st->read(off, static_cast<u8*>(b), n); };
    return true;
}

} // namespace

bool extractExefsFile(const Source& src,
                      const KeySet& ks,
                      const TicketLookup& ticket,
                      const char* name,
                      const std::function<bool(const u8*, size_t)>& sink,
                      u64& out_size,
                      std::string& why,
                      const std::function<void(u64, u64)>& progress,
                      const Log& log) {
    auto note = [&](const std::string& s) {
        if (log) log(s);
    };
    out_size = 0;

    u8 hdr[kHeaderSize];
    u8 ctr_key[16];
    if (!prepare(src, ks, ticket, hdr, ctr_key, why, note)) return false;

    // 3. Sections: the ExeFS is a PFS0 section holding `name`.
    for (int i = 0; i < 4; ++i) {
        const u8* entry = hdr + 0x240 + i * 0x10;
        const u8* fsh = hdr + 0x400 + i * 0x200;
        Section sec;
        sec.start = static_cast<u64>(rd32(entry)) * kMediaUnit;
        sec.end = static_cast<u64>(rd32(entry + 4)) * kMediaUnit;
        if (sec.end <= sec.start) continue;
        sec.fs_type = fsh[2];
        sec.hash_type = fsh[3];
        sec.enc_type = fsh[4];
        for (int j = 0; j < 8; ++j) sec.ctr_high[j] = fsh[0x140 + 7 - j];
        note(str("  nca: section %llu fs type %llu, hash type %llu", i, sec.fs_type, sec.hash_type) +
             str(", encryption %llu, 0x%llX bytes", sec.enc_type, sec.end - sec.start));
        if (sec.fs_type != 1) continue;
        if (sec.hash_type != 2) {
            note("  nca: PFS0 with an unsupported hash layout, skipped");
            continue;
        }
        if (sec.enc_type != 1 && sec.enc_type != 3) {
            note("  nca: PFS0 with an unsupported encryption, skipped");
            continue;
        }
        sec.pfs0_offset = rd64(fsh + 0x40);
        sec.pfs0_size = rd64(fsh + 0x48);
        if (sec.start + sec.pfs0_offset + 0x10 > sec.end || sec.end > src.size) continue;

        SectionReader rd(src, sec, ctr_key);
        const u64 pfs = sec.start + sec.pfs0_offset;
        u8 ph[0x10];
        if (!rd.read(pfs, ph, sizeof(ph))) continue;
        if (std::memcmp(ph, "PFS0", 4) != 0) {
            note("  nca: section doesn't decrypt to PFS0 (wrong key?)");
            why = "the ExeFS didn't decrypt (wrong title key or key area key?)";
            continue;
        }
        const u32 count = rd32(ph + 4);
        const u32 strtab = rd32(ph + 8);
        if (count == 0 || count > 64 || strtab > 0x10000) continue;
        std::vector<u8> table(count * 0x18 + strtab + 1, 0);
        if (!rd.read(pfs + 0x10, table.data(), table.size() - 1)) continue;
        const u64 data_start = pfs + 0x10 + table.size() - 1;
        const char* names = reinterpret_cast<const char*>(table.data() + count * 0x18);

        std::string listed;
        for (u32 f = 0; f < count; ++f) {
            const u8* e = table.data() + f * 0x18;
            const u32 name_off = rd32(e + 0x10);
            if (name_off >= strtab) continue;
            const std::string fname = names + name_off;
            listed += (listed.empty() ? "" : " ") + fname;
            if (fname != name) continue;

            const u64 off = data_start + rd64(e);
            const u64 size = rd64(e + 8);
            if (off + size > sec.end) {
                why = std::string(name) + " runs past the end of its section";
                return false;
            }
            note(std::string("  nca: ") + name + str(" found in section %llu, 0x%llX bytes", i, size));
            std::vector<u8> chunk(kChunk);
            u64 done = 0;
            if (progress) progress(0, size);
            while (done < size) {
                const size_t n = static_cast<size_t>(size - done < kChunk ? size - done : kChunk);
                if (!rd.read(off + done, chunk.data(), n)) {
                    why = "read error in the NCA";
                    return false;
                }
                if (!sink(chunk.data(), n)) {
                    why = "write error";
                    return false;
                }
                done += n;
                if (progress) progress(done, size);
            }
            out_size = size;
            return true;
        }
        note("  nca: PFS0 files: " + listed);
    }
    if (why.empty()) why = std::string("no ExeFS with \"") + name + "\" in this NCA";
    return false;
}

CompressedStats compressedStats() { return g_stats; }
void resetCompressedStats() { g_stats = CompressedStats(); }

bool openRomfs(const Source& src, const KeySet& ks, const TicketLookup& ticket, Source& out, std::string& why,
               const Log& log) {
    auto note = [&](const std::string& s) {
        if (log) log(s);
    };
    u8 hdr[kHeaderSize];
    u8 ctr_key[16];
    if (!prepare(src, ks, ticket, hdr, ctr_key, why, note)) return false;

    for (int i = 0; i < 4; ++i) {
        const u8* entry = hdr + 0x240 + i * 0x10;
        const u8* fsh = hdr + 0x400 + i * 0x200;
        Section sec;
        sec.start = static_cast<u64>(rd32(entry)) * kMediaUnit;
        sec.end = static_cast<u64>(rd32(entry + 4)) * kMediaUnit;
        if (sec.end <= sec.start || sec.end > src.size) continue;
        sec.fs_type = fsh[2];
        sec.hash_type = fsh[3];
        sec.enc_type = fsh[4];
        if (sec.fs_type != 0) continue;   // RomFS
        if (sec.enc_type == 4) {
            why = "the RomFS is an update patch (BKTR): read the base game's NCA instead";
            note("  nca: RomFS section is a BKTR patch, skipped");
            continue;
        }
        if (sec.enc_type != 1 && sec.enc_type != 3) {
            why = "unsupported RomFS encryption";
            continue;
        }
        if (sec.hash_type != 3 || std::memcmp(fsh + 0x8, "IVFC", 4) != 0) {
            why = "RomFS without an IVFC header";
            continue;
        }
        // [15.0.0+] sparse sections (0x148): their storage isn't the plain CTR data. Compression (0x178) is undone above.
        if (rd64(fsh + 0x148 + 8) != 0) {
            why = "the RomFS section is sparse (not supported)";
            note("  nca: RomFS section is sparse, skipped");
            continue;
        }
        for (int j = 0; j < 8; ++j) sec.ctr_high[j] = fsh[0x140 + 7 - j];
        const u64 level_off = rd64(fsh + 0x90);    // IVFC level 6 (the data)
        const u64 level_size = rd64(fsh + 0x98);
        if (sec.start + level_off + level_size > sec.end) {
            why = "RomFS level out of range";
            continue;
        }

        struct State {
            Source src;
            Section sec;
            u8 key[16];
            u64 base;
            std::unique_ptr<SectionReader> rd;
        };
        auto st = std::make_shared<State>();
        st->src = src;
        st->sec = sec;
        std::memcpy(st->key, ctr_key, 16);
        st->base = sec.start + level_off;
        st->rd.reset(new SectionReader(st->src, st->sec, st->key));
        out.size = level_size;
        out.read = [st](u64 off, void* buf, size_t n) {
            return st->rd->read(st->base + off, static_cast<u8*>(buf), n);
        };
        note(str("  nca: RomFS in section %llu, 0x%llX bytes", i, level_size));
        if (!applyCompression(fsh, out, why, note)) continue;
        why.clear();
        return true;
    }
    if (why.empty()) why = "no RomFS section in this NCA";
    return false;
}

namespace {

// Section of an NCA: its header fields and the section key (after prepare()).
struct OpenedSection {
    Section sec;
    u8 fsh[0x200];
    u8 key[16];
};

bool findRomfsSection(const Source& src, const KeySet& ks, const TicketLookup& ticket, bool want_patch, OpenedSection& out,
                      std::string& why, const std::function<void(const std::string&)>& note) {
    u8 hdr[kHeaderSize];
    if (!prepare(src, ks, ticket, hdr, out.key, why, note)) return false;
    for (int i = 0; i < 4; ++i) {
        const u8* entry = hdr + 0x240 + i * 0x10;
        const u8* fsh = hdr + 0x400 + i * 0x200;
        Section sec;
        sec.start = static_cast<u64>(rd32(entry)) * kMediaUnit;
        sec.end = static_cast<u64>(rd32(entry + 4)) * kMediaUnit;
        if (sec.end <= sec.start || sec.end > src.size) continue;
        sec.fs_type = fsh[2];
        sec.hash_type = fsh[3];
        sec.enc_type = fsh[4];
        if (sec.fs_type != 0) continue;   // RomFS
        if ((sec.enc_type == 4) != want_patch) {
            why = want_patch ? "the update's RomFS isn't a BKTR patch" : "the RomFS is an update patch (BKTR)";
            continue;
        }
        if (!want_patch && sec.enc_type != 1 && sec.enc_type != 3) {
            why = "unsupported RomFS encryption";
            continue;
        }
        if (sec.hash_type != 3 || std::memcmp(fsh + 0x8, "IVFC", 4) != 0) {
            why = "RomFS without an IVFC header";
            continue;
        }
        if (rd64(fsh + 0x148 + 8) != 0) {
            why = "the RomFS section is sparse (not supported)";
            note("  nca: RomFS section is sparse, skipped");
            continue;
        }
        for (int j = 0; j < 8; ++j) sec.ctr_high[j] = fsh[0x140 + 7 - j];
        out.sec = sec;
        std::memcpy(out.fsh, fsh, sizeof(out.fsh));
        note(str("  nca: RomFS in section %llu, encryption %llu, 0x%llX bytes", i, sec.enc_type, sec.end - sec.start));
        why.clear();
        return true;
    }
    if (why.empty()) why = "no RomFS section in this NCA";
    return false;
}

// A bucket tree (fs header: "BKTR", version, entry count; table: node storage, then entry sets of 0x4000 bytes,
// each a 0x10 header (index, count, end offset) and its entries). Only the entries are kept, in order.
constexpr u64 kNodeSize = 0x4000;

bool readBucketTree(const std::function<bool(u64, u8*, size_t)>& read, u64 table_off, u64 table_size, const u8* header,
                    size_t entry_size, std::vector<u8>& entries, u64& end_offset, std::string& why) {
    entries.clear();
    end_offset = 0;
    if (std::memcmp(header, "BKTR", 4) != 0) {
        why = "bucket tree without its BKTR header";
        return false;
    }
    const s32 count = static_cast<s32>(rd32(header + 8));
    if (count < 0 || count > 4000000) {
        why = "bucket tree with a wrong entry count";
        return false;
    }
    if (count == 0) return true;
    const u64 per_set = (kNodeSize - 0x10) / entry_size;
    const u64 sets = (static_cast<u64>(count) + per_set - 1) / per_set;
    const u64 per_node = (kNodeSize - 0x10) / 8;
    u64 l2 = 0;
    if (sets > per_node) {
        const u64 nodes = (sets + per_node - 1) / per_node;
        if (nodes > per_node) {
            why = "bucket tree too large";
            return false;
        }
        l2 = (sets - (per_node - (nodes - 1)) + per_node - 1) / per_node;
    }
    const u64 entry_storage = (1 + l2) * kNodeSize;
    if (entry_storage + sets * kNodeSize > table_size) {
        why = "bucket tree larger than its table";
        return false;
    }
    u8 l1[0x10];
    if (!read(table_off, l1, sizeof(l1))) {
        why = "can't read a bucket tree";
        return false;
    }
    end_offset = rd64(l1 + 8);
    std::vector<u8> set(kNodeSize);
    entries.reserve(static_cast<size_t>(count) * entry_size);
    u64 left = static_cast<u64>(count);
    for (u64 k = 0; k < sets; ++k) {
        if (!read(table_off + entry_storage + k * kNodeSize, set.data(), set.size())) {
            why = "can't read a bucket tree";
            return false;
        }
        const u32 index = rd32(set.data()), n = rd32(set.data() + 4);
        const u64 want = left < per_set ? left : per_set;
        if (index != k || n != want) {
            why = "bucket tree entry set doesn't decrypt (wrong key or layout)";
            return false;
        }
        entries.insert(entries.end(), set.begin() + 0x10, set.begin() + 0x10 + static_cast<long>(n * entry_size));
        left -= n;
    }
    return true;
}

// The update's RomFS: an indirect storage (virtual offset -> base RomFS section or the patch's own data) over
// the base section, the patch data decrypted per subsection (AES-CTR-EX: the counter's generation comes from
// the subsection, the rest as plain CTR).
struct Patched {
    Source base_src, update_src;
    OpenedSection base, upd;
    std::unique_ptr<SectionReader> base_rd;
    std::vector<u8> indirect;   // 0x14 per entry: virtual offset, physical offset, storage index
    u64 indirect_end = 0;
    std::vector<u8> ctrex;      // 0x10 per entry: offset, encryption (0 on, 1 off), reserved, generation
    u64 ctrex_end = 0;
    std::vector<u8> buf;

    size_t nInd() const { return indirect.size() / 0x14; }
    size_t nCtr() const { return ctrex.size() / 0x10; }

    // [off, off+n) of the update section (from its start), through the subsections.
    bool readPatch(u64 off, u8* out, size_t n) {
        while (n) {
            // The last subsection starting at or before off.
            size_t lo = 0, hi = nCtr();
            while (hi - lo > 1) {
                const size_t mid = (lo + hi) / 2;
                if (rd64(&ctrex[mid * 0x10]) <= off) lo = mid; else hi = mid;
            }
            if (nCtr() == 0 || rd64(&ctrex[lo * 0x10]) > off) return false;
            const u8* e = &ctrex[lo * 0x10];
            const u64 sub_end = lo + 1 < nCtr() ? rd64(&ctrex[(lo + 1) * 0x10]) : ctrex_end;
            if (off >= sub_end) return false;
            const size_t part = static_cast<size_t>(sub_end - off < n ? sub_end - off : n);
            const u64 abs = upd.sec.start + off;
            const u64 begin = abs & ~static_cast<u64>(0xF);
            const u64 end = (abs + part + 0xF) & ~static_cast<u64>(0xF);
            const size_t len = static_cast<size_t>(end - begin);
            if (buf.size() < len) buf.resize(len);
            if (end > update_src.size || !update_src.read(begin, buf.data(), len)) return false;
            if (e[8] == 0) {   // encrypted
                u8 iv[16];
                std::memcpy(iv, upd.sec.ctr_high, 4);
                const u32 gen = rd32(e + 0xC);
                for (int i = 0; i < 4; ++i) iv[4 + i] = static_cast<u8>(gen >> (24 - 8 * i));
                u64 ctr = begin >> 4;
                for (int i = 15; i >= 8; --i) {
                    iv[i] = static_cast<u8>(ctr & 0xFF);
                    ctr >>= 8;
                }
                crypto::aesCtrCrypt(upd.key, iv, buf.data(), len);
            }
            std::memcpy(out, buf.data() + (abs - begin), part);
            out += part;
            off += part;
            n -= part;
        }
        return true;
    }

    // [off, off+n) of the patched section's virtual space.
    bool readVirtual(u64 off, u8* out, size_t n) {
        while (n) {
            size_t lo = 0, hi = nInd();
            while (hi - lo > 1) {
                const size_t mid = (lo + hi) / 2;
                if (rd64(&indirect[mid * 0x14]) <= off) lo = mid; else hi = mid;
            }
            if (nInd() == 0 || rd64(&indirect[lo * 0x14]) > off) return false;
            const u8* e = &indirect[lo * 0x14];
            const u64 virt = rd64(e), phys = rd64(e + 8);
            const u32 storage = rd32(e + 0x10);
            const u64 next = lo + 1 < nInd() ? rd64(&indirect[(lo + 1) * 0x14]) : indirect_end;
            if (off >= next) return false;
            const size_t part = static_cast<size_t>(next - off < n ? next - off : n);
            const u64 at = phys + (off - virt);
            bool ok;
            if (storage == 0) ok = base_rd->read(base.sec.start + at, out, part);
            else if (storage == 1) ok = readPatch(at, out, part);
            else ok = false;
            if (!ok) return false;
            out += part;
            off += part;
            n -= part;
        }
        return true;
    }
};

} // namespace

bool openPatchedRomfs(const Source& base, const Source& update, const KeySet& ks, const TicketLookup& ticket, Source& out,
                      std::string& why, const Log& log) {
    auto note = [&](const std::string& s) {
        if (log) log(s);
    };
    auto st = std::make_shared<Patched>();
    st->base_src = base;
    st->update_src = update;
    note("  nca: update NCA");
    if (!findRomfsSection(update, ks, ticket, true, st->upd, why, note)) {
        why = "update: " + why;
        return false;
    }
    note("  nca: base game NCA");
    if (!findRomfsSection(base, ks, ticket, false, st->base, why, note)) {
        why = "base game: " + why;
        return false;
    }
    st->base_rd.reset(new SectionReader(st->base_src, st->base.sec, st->base.key));

    const u8* fsh = st->upd.fsh;
    const u64 ind_off = rd64(fsh + 0x100), ind_size = rd64(fsh + 0x108);
    const u64 ctr_off = rd64(fsh + 0x120), ctr_size = rd64(fsh + 0x128);
    const u64 sec_size = st->upd.sec.end - st->upd.sec.start;
    if (ind_off + ind_size > sec_size || ctr_off + ctr_size > sec_size) {
        why = "update: BKTR tables out of the section";
        return false;
    }
    // The subsection table: plain CTR, the section's own counter.
    Section plain_sec = st->upd.sec;
    plain_sec.enc_type = 3;
    SectionReader plain(st->update_src, plain_sec, st->upd.key);
    auto plainRead = [&](u64 off, u8* b, size_t n) { return plain.read(st->upd.sec.start + off, b, n); };
    if (!readBucketTree(plainRead, ctr_off, ctr_size, fsh + 0x130, 0x10, st->ctrex, st->ctrex_end, why)) {
        why = "update: subsection table: " + why;
        return false;
    }
    if (st->ctrex_end == 0 || st->ctrex_end > ctr_off) st->ctrex_end = ctr_off;
    // The relocation table: through the subsections (plain CTR as a fallback).
    std::string w;
    auto exRead = [&](u64 off, u8* b, size_t n) { return st->readPatch(off, b, n); };
    if (!readBucketTree(exRead, ind_off, ind_size, fsh + 0x110, 0x14, st->indirect, st->indirect_end, w) &&
        !readBucketTree(plainRead, ind_off, ind_size, fsh + 0x110, 0x14, st->indirect, st->indirect_end, why)) {
        why = "update: relocation table: " + w;
        return false;
    }
    note(str("  nca: BKTR: %llu relocations, %llu subsections, 0x%llX bytes", st->nInd(), st->nCtr(), st->indirect_end));

    const u64 level_off = rd64(fsh + 0x90), level_size = rd64(fsh + 0x98);
    if (level_off + level_size > st->indirect_end) {
        why = "update: RomFS level out of range";
        return false;
    }
    out.size = level_size;
    out.read = [st, level_off](u64 off, void* b, size_t n) {
        return st->readVirtual(level_off + off, static_cast<u8*>(b), n);
    };
    // The update's own compression applies over the patched data level. The base game's doesn't matter here:
    // the relocations point into its raw (still compressed) section.
    if (!applyCompression(fsh, out, why, note)) {
        why = "update: " + why;
        return false;
    }
    why.clear();
    return true;
}

} // namespace nca
