#include "exefs.h"
#include "applog.h"
#include "keys.h"
#include "nca.h"
#include "gamefiles.h"

#include <switch.h>
#include <cstdio>
#include <cstring>
#include <memory>

// fsp-srv refuses to mount a program's code for homebrew (2002-6001) and fsp-ldr belongs to the loader
// (2021-0003), so main is read from the raw program NCA (ncm) and decrypted with the player's prod.keys.

namespace exefs {

namespace {

std::string rcText(Result rc) {
    char b[48];
    std::snprintf(b, sizeof(b), "%04u-%04u (0x%X)", 2000 + R_MODULE(rc), R_DESCRIPTION(rc), static_cast<unsigned>(rc));
    return b;
}

struct ProgramNca {
    NcmStorageId storage = NcmStorageId_None;
    NcmContentId id {};
    u32 version = 0;
    std::string label;
};

bool findProgramNca(u64 meta_id, const char* label, ProgramNca& out) {
    const NcmStorageId storages[] = {NcmStorageId_SdCard, NcmStorageId_BuiltInUser};
    for (NcmStorageId sid : storages) {
        NcmContentMetaDatabase db;
        if (R_FAILED(ncmOpenContentMetaDatabase(&db, sid))) continue;
        NcmContentMetaKey key;
        Result rc = ncmContentMetaDatabaseGetLatestContentMetaKey(&db, &key, meta_id);
        if (R_SUCCEEDED(rc)) rc = ncmContentMetaDatabaseGetContentIdByType(&db, &out.id, &key, NcmContentType_Program);
        ncmContentMetaDatabaseClose(&db);
        if (R_FAILED(rc)) continue;
        out.storage = sid;
        out.version = key.version;
        out.label = label;
        applog::write("  ncm: %s %016llX v%u program NCA %s on %s", label, static_cast<unsigned long long>(meta_id),
                      key.version, keys::hexOf(out.id.c, 16).c_str(),
                      sid == NcmStorageId_SdCard ? "the SD card" : "console memory");
        return true;
    }
    applog::write("  ncm: no %s program NCA (%016llX)", label, static_cast<unsigned long long>(meta_id));
    return false;
}

// ES (the ticket service): libnx has no wrapper. Commands as in nxdumptool.
Result esGetTicketData(Service* es, u32 cmd, const u8 rights_id[16], void* buf, size_t size, u64* out_size) {
    struct {
        u8 rid[16];
    } in;
    std::memcpy(in.rid, rights_id, 16);
    return serviceDispatchInOut(es, cmd, in, *out_size,
                                .buffer_attrs = {SfBufferAttr_HipcMapAlias | SfBufferAttr_Out},
                                .buffers = {{buf, size}});
}

// Encrypted title key of a common ticket. Personalized tickets are encrypted for this console (RSA):
// title.keys (Lockpick_RCM) is the way for those.
bool ticketTitleKey(const u8 rights_id[16], u8 enc_title_key[16], std::string& why) {
    Service es;
    Result rc = smGetService(&es, "es");
    if (R_FAILED(rc)) {
        why = "ticket service unavailable " + rcText(rc);
        applog::write("  es: %s", why.c_str());
        return false;
    }
    std::unique_ptr<u8[]> tik(new (std::nothrow) u8[0x400]);
    u64 size = 0;
    bool ok = false;
    if (tik) {
        std::memset(tik.get(), 0, 0x400);
        rc = esGetTicketData(&es, 16, rights_id, tik.get(), 0x400, &size);
        applog::write("  es: common ticket: %s", R_SUCCEEDED(rc) ? "found" : rcText(rc).c_str());
        if (R_SUCCEEDED(rc) && size >= 0x180) {
            u32 sig = 0;
            std::memcpy(&sig, tik.get(), 4);
            size_t data = 0;
            if (sig == 0x10000 || sig == 0x10003) data = 0x240;
            else if (sig == 0x10001 || sig == 0x10004) data = 0x140;
            else if (sig == 0x10002 || sig == 0x10005) data = 0x80;
            if (data && data + 0x170 <= size) {
                if (std::memcmp(tik.get() + data + 0x160, rights_id, 16) != 0) {
                    why = "the ticket is for another rights id";
                } else if (tik[data + 0x141] != 0) {
                    why = "personalized ticket";
                } else {
                    std::memcpy(enc_title_key, tik.get() + data + 0x40, 16);
                    ok = true;
                }
            } else {
                why = "unknown ticket format";
            }
        } else {
            u64 psize = 0;
            const Result prc = esGetTicketData(&es, 17, rights_id, tik.get(), 0x400, &psize);
            applog::write("  es: personalized ticket: %s", R_SUCCEEDED(prc) ? "found" : rcText(prc).c_str());
            why = R_SUCCEEDED(prc) ? "personalized ticket (eShop purchase): its title key is encrypted for this "
                                     "console; put title.keys from Lockpick_RCM on the SD card"
                                   : "no ticket for this game " + rcText(rc);
        }
    } else {
        why = "out of memory";
    }
    serviceClose(&es);
    if (!ok) applog::write("  es: %s", why.c_str());
    return ok;
}

bool extractFrom(const ProgramNca& p, const KeySet& ks, const std::string& dest_path, std::string& why,
                 const std::function<void(u64, u64)>& progress_cb) {
    NcmContentStorage cs;
    Result rc = ncmOpenContentStorage(&cs, p.storage);
    if (R_FAILED(rc)) {
        why = "content storage " + rcText(rc);
        return false;
    }
    s64 size = 0;
    rc = ncmContentStorageGetSizeFromContentId(&cs, &size, &p.id);
    if (R_FAILED(rc) || size <= 0) {
        why = "NCA size " + rcText(rc);
        ncmContentStorageClose(&cs);
        return false;
    }

    nca::Source src;
    src.size = static_cast<u64>(size);
    Result last_read = 0;
    src.read = [&](u64 off, void* buf, size_t n) {
        constexpr size_t kMax = 0x100000;
        for (size_t done = 0; done < n;) {
            const size_t part = (n - done < kMax) ? n - done : kMax;
            last_read = ncmContentStorageReadContentIdFile(&cs, static_cast<u8*>(buf) + done, part, &p.id,
                                                           static_cast<s64>(off + done));
            if (R_FAILED(last_read)) return false;
            done += part;
        }
        return true;
    };

    FILE* out = std::fopen(dest_path.c_str(), "wb");
    if (!out) {
        why = "can't write " + dest_path;
        ncmContentStorageClose(&cs);
        return false;
    }

    u64 written = 0;
    bool ok = nca::extractExefsFile(
        src, ks, ticketTitleKey, "main",
        [&](const u8* data, size_t n) { return std::fwrite(data, 1, n, out) == n; },
        written, why, progress_cb,
        [](const std::string& line) { applog::write("%s", line.c_str()); });
    if (std::fclose(out) != 0 && ok) {
        why = "failed to flush " + dest_path;
        ok = false;
    }
    if (R_FAILED(last_read)) why += " (ncm read " + rcText(last_read) + ")";
    ncmContentStorageClose(&cs);
    if (ok) applog::write("exefs: main copied from the %s (%llu bytes)", p.label.c_str(), static_cast<unsigned long long>(written));
    return ok;
}

} // namespace

bool copyInstalledMain(u64 title_id,
                       const std::string& dest_path,
                       std::string& why,
                       const std::function<void(u64, u64)>& progress_cb) {
    why.clear();
    applog::write("exefs: reading main of %016llX", static_cast<unsigned long long>(title_id));

    KeySet ks;
    keys::loadDefault(ks);
    size_t kaek = 0, tkek = 0;
    for (int i = 0; i < 32; ++i) {
        kaek += ks.has_key_area_key_application[i];
        tkek += ks.has_titlekek[i];
    }
    applog::write("  keys: %s; header_key %s, %zu key_area_key_application, %zu titlekek, %zu title keys",
                  ks.loaded_from.empty() ? "no prod.keys / title.keys found" : ks.loaded_from.c_str(),
                  ks.has_header_key ? "ok" : "MISSING", kaek, tkek, ks.title_keys.size());
    if (!ks.has_header_key) {
        why = "prod.keys not found (or no header_key in it). Dump it with Lockpick_RCM and put it in "
              "sdmc:/switch/prod.keys";
        return false;
    }

    Result rc = ncmInitialize();
    if (R_FAILED(rc)) {
        why = "ncm " + rcText(rc);
        return false;
    }

    // The update's program NCA holds the code that runs (a complete ExeFS); then the base game's.
    ProgramNca cands[2];
    int n = 0;
    if (findProgramNca(title_id + 0x800, "update", cands[n])) ++n;
    if (findProgramNca(title_id, "base game", cands[n])) ++n;

    bool ok = false;
    std::string all;
    for (int i = 0; i < n && !ok; ++i) {
        std::string w;
        ok = extractFrom(cands[i], ks, dest_path, w, progress_cb);
        if (!ok) {
            applog::write("exefs: %s: %s", cands[i].label.c_str(), w.c_str());
            all += cands[i].label + ": " + w + "; ";
        }
    }
    ncmExit();

    if (!ok) {
        if (n == 0) all = "no program NCA installed (game card?)  ";
        why = all.substr(0, all.size() - 2);
    }
    return ok;
}

namespace {

struct MountState {
    FsFileSystem fs {};
    FsFile file {};
    std::string open_path;
    bool has_file = false;
    bool fs_open = false;
    ~MountState() {
        if (has_file) fsFileClose(&file);
        if (fs_open) fsFsClose(&fs);
    }
};

void walkDir(FsFileSystem* fs, const std::string& dir, GameFiles& out, int depth) {
    if (depth > 32) return;
    FsDir d;
    char path[FS_MAX_PATH] = {0};
    std::snprintf(path, sizeof(path), "%s", dir.empty() ? "/" : dir.c_str());
    if (R_FAILED(fsFsOpenDirectory(fs, path, FsDirOpenMode_ReadDirs | FsDirOpenMode_ReadFiles, &d))) return;
    std::unique_ptr<FsDirectoryEntry[]> ents(new (std::nothrow) FsDirectoryEntry[64]);
    std::vector<std::string> subdirs;
    while (ents) {
        s64 n = 0;
        if (R_FAILED(fsDirRead(&d, &n, 64, ents.get())) || n <= 0) break;
        for (s64 i = 0; i < n; ++i) {
            const std::string full = dir + "/" + ents[i].name;
            if (ents[i].type == FsDirEntryType_Dir) {
                subdirs.push_back(full);
            } else {
                GameFile f;
                f.path = full;
                f.size = static_cast<u64>(ents[i].file_size);
                out.files.push_back(std::move(f));
            }
        }
    }
    fsDirClose(&d);
    for (const auto& sd : subdirs) walkDir(fs, sd, out, depth + 1);
}

bool openMounted(u64 title_id, GameFiles& out, std::string& why) {
    auto st = std::make_shared<MountState>();
    Result rc = fsOpenFileSystemWithPatch(&st->fs, title_id, FsFileSystemType_ContentData);
    applog::write("  romfs: mount with its update: %s", R_SUCCEEDED(rc) ? "ok" : rcText(rc).c_str());
    if (R_SUCCEEDED(rc)) {
        out.how = "mounted with its update";
    } else {
        why += "mount with update " + rcText(rc) + "; ";
        rc = fsOpenDataFileSystemByProgramId(&st->fs, title_id);
        applog::write("  romfs: mount by program id: %s", R_SUCCEEDED(rc) ? "ok" : rcText(rc).c_str());
        if (R_FAILED(rc)) {
            why += "mount by program id " + rcText(rc) + "; ";
            return false;
        }
        out.how = "mounted (base game)";
    }
    st->fs_open = true;
    walkDir(&st->fs, "", out, 0);
    out.read = [st](const GameFile& f, u64 off, void* buf, size_t n) {
        if (!st->has_file || st->open_path != f.path) {
            if (st->has_file) fsFileClose(&st->file);
            st->has_file = false;
            char path[FS_MAX_PATH] = {0};
            std::snprintf(path, sizeof(path), "%s", f.path.c_str());
            if (R_FAILED(fsFsOpenFile(&st->fs, path, FsOpenMode_Read, &st->file))) return false;
            st->has_file = true;
            st->open_path = f.path;
        }
        for (size_t done = 0; done < n;) {
            u64 got = 0;
            if (R_FAILED(fsFileRead(&st->file, static_cast<s64>(off + done), static_cast<u8*>(buf) + done, n - done,
                                    FsReadOption_None, &got)) || got == 0) {
                return false;
            }
            done += static_cast<size_t>(got);
        }
        return true;
    };
    return true;
}

// One open NCA (its content storage stays open while the game's files are read).
struct NcaFile {
    NcmContentStorage cs {};
    NcmContentId id {};
    bool cs_open = false;
    ~NcaFile() {
        if (cs_open) ncmContentStorageClose(&cs);
    }
};
struct NcmSession {
    ~NcmSession() { ncmExit(); }
};

bool openNca(const ProgramNca& p, std::shared_ptr<NcmSession> session, nca::Source& src, std::string& why) {
    auto f = std::make_shared<NcaFile>();
    f->id = p.id;
    Result rc = ncmOpenContentStorage(&f->cs, p.storage);
    if (R_FAILED(rc)) {
        why += p.label + " content storage " + rcText(rc) + "; ";
        return false;
    }
    f->cs_open = true;
    s64 size = 0;
    if (R_FAILED(ncmContentStorageGetSizeFromContentId(&f->cs, &size, &f->id)) || size <= 0) {
        why += p.label + " NCA size; ";
        return false;
    }
    src.size = static_cast<u64>(size);
    src.read = [f, session](u64 off, void* buf, size_t n) {
        constexpr size_t kMax = 0x100000;
        for (size_t done = 0; done < n;) {
            const size_t part = (n - done < kMax) ? n - done : kMax;
            if (R_FAILED(ncmContentStorageReadContentIdFile(&f->cs, static_cast<u8*>(buf) + done, part, &f->id,
                                                            static_cast<s64>(off + done)))) {
                return false;
            }
            done += part;
        }
        return true;
    };
    return true;
}

bool openRaw(u64 title_id, GameFiles& out, std::string& why) {
    KeySet ks;
    if (!keys::loadDefault(ks)) {
        why += "no prod.keys for the raw read; ";
        return false;
    }
    Result rc = ncmInitialize();
    if (R_FAILED(rc)) {
        why += "ncm " + rcText(rc) + "; ";
        return false;
    }
    auto session = std::make_shared<NcmSession>();   // ncmExit once nothing reads anymore
    ProgramNca base, update;
    if (!findProgramNca(title_id, "base game", base)) {
        why += "no base game program NCA; ";
        return false;
    }
    nca::Source base_src;
    if (!openNca(base, session, base_src, why)) return false;
    auto logLine = [](const std::string& l) { applog::write("%s", l.c_str()); };

    // With its update: the update's RomFS is a BKTR patch over the base game's (matches the update's main).
    nca::Source view;
    std::string w;
    bool patched = false;
    nca::Source upd_src;
    if (findProgramNca(title_id + 0x800, "update", update) && openNca(update, session, upd_src, w)) {
        patched = nca::openPatchedRomfs(base_src, upd_src, ks, ticketTitleKey, view, w, logLine);
        if (!patched) {
            applog::write("  romfs: update over the base game: %s", w.c_str());
            why += "update (BKTR): " + w + "; ";
        }
    }
    if (patched) {
        GameFiles tmp;
        if (romfs::open(view.size, view.read, tmp, w)) {
            out = std::move(tmp);
            out.how = "update applied over the base game (BKTR), decrypted with prod.keys";
            return true;
        }
        applog::write("  romfs: update over the base game: %s", w.c_str());
        why += "patched RomFS: " + w + "; ";
    }
    if (!nca::openRomfs(base_src, ks, ticketTitleKey, view, w, logLine)) {
        why += "base game NCA: " + w + "; ";
        return false;
    }
    if (!romfs::open(view.size, view.read, out, w)) {
        why += "RomFS: " + w + "; ";
        return false;
    }
    out.how = update.label.empty() ? "base game NCA, decrypted with prod.keys"
                                   : "base game NCA, decrypted with prod.keys (update changes not included)";
    return true;
}

} // namespace

bool openGameFiles(u64 title_id, GameFiles& out, std::string& why) {
    why.clear();
    applog::write("romfs: opening the files of %016llX", static_cast<unsigned long long>(title_id));
    out = GameFiles();
    if (openMounted(title_id, out, why) || (out = GameFiles(), openRaw(title_id, out, why))) {
        applog::write("romfs: %zu files (%s)", out.files.size(), out.how.c_str());
        why.clear();
        return true;
    }
    if (why.size() >= 2) why.resize(why.size() - 2);
    applog::write("romfs: failed: %s", why.c_str());
    return false;
}

} // namespace exefs
