#include "nca.h"
#include "crypto.h"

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
        const std::string rid = keys::hexOf(rights_id, 16);
        auto it = ks.title_keys.find(rid);
        if (it != ks.title_keys.end()) {
            std::memcpy(ctr_key, it->second.data(), 16);
            note("  nca: title key from title.keys");
        } else {
            u8 enc[16];
            std::string twhy;
            if (!ticket || !ticket(rights_id, enc, twhy)) {
                why = "no title key for rights id " + rid + ": " + (twhy.empty() ? "no ticket" : twhy) +
                      ". Dump title.keys with Lockpick_RCM";
                return false;
            }
            if (!ks.has_titlekek[key_idx]) {
                why = str("titlekek_%02llx missing from prod.keys: dump a complete prod.keys with an up-to-date Lockpick_RCM", key_idx);
                return false;
            }
            crypto::aesEcbDecryptBlock(ks.titlekek[key_idx].data(), enc, ctr_key);
            note(str("  nca: title key from the ticket, titlekek_%02llx", key_idx));
        }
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
        // [15.0.0+] sparse (0x148) and compressed (0x178) sections: their storage isn't the plain CTR data.
        if (rd64(fsh + 0x148 + 8) != 0) {
            why = "the RomFS section is sparse (not supported)";
            note("  nca: RomFS section is sparse, skipped");
            continue;
        }
        if (rd64(fsh + 0x178 + 8) != 0) {
            why = "the RomFS section is compressed (not supported)";
            note("  nca: RomFS section is compressed, skipped");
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
        why.clear();
        return true;
    }
    if (why.empty()) why = "no RomFS section in this NCA";
    return false;
}

} // namespace nca
