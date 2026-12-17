#include "gamefiles.h"

#include <cstdio>

#include <cstring>
#include <memory>

namespace {

constexpr u32 kEmpty = 0xFFFFFFFFu;
constexpr u64 kMaxTable = 64ull * 1024 * 1024;

u32 rd32(const u8* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<u32>(p[3]) << 24); }
u64 rd64(const u8* p) { return rd32(p) | (static_cast<u64>(rd32(p + 4)) << 32); }

std::string lowerStr(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    }
    return s;
}

} // namespace

const GameFile* GameFiles::find(const std::string& path) const {
    const std::string want = lowerStr(path);
    for (const auto& f : files) {
        if (lowerStr(f.path) == want) return &f;
    }
    return nullptr;
}

namespace romfs {

bool open(u64 image_size,
          const std::function<bool(u64, void*, size_t)>& read,
          GameFiles& out,
          std::string& why) {
    u8 h[0x50];
    if (image_size < sizeof(h) || !read(0, h, sizeof(h))) {
        why = "can't read the RomFS header";
        return false;
    }
    if (rd64(h) != 0x50) {
        why = "not a RomFS (wrong header size: wrong key?)";
        return false;
    }
    const u64 dir_off = rd64(h + 0x18), dir_size = rd64(h + 0x20);
    const u64 file_off = rd64(h + 0x38), file_size = rd64(h + 0x40);
    const u64 data_off = rd64(h + 0x48);
    if (dir_size > kMaxTable || file_size > kMaxTable || dir_off + dir_size > image_size ||
        file_off + file_size > image_size || data_off > image_size) {
        char b[160];
        std::snprintf(b, sizeof(b), "RomFS tables out of range (dirs 0x%llX+0x%llX, files 0x%llX+0x%llX, data 0x%llX, image 0x%llX)",
                      (unsigned long long)dir_off, (unsigned long long)dir_size, (unsigned long long)file_off,
                      (unsigned long long)file_size, (unsigned long long)data_off, (unsigned long long)image_size);
        why = b;
        return false;
    }
    std::vector<u8> dirs(dir_size), files(file_size);
    if (!read(dir_off, dirs.data(), dir_size) || !read(file_off, files.data(), file_size)) {
        why = "can't read the RomFS tables";
        return false;
    }

    // Depth-first walk from the root directory (offset 0); bounded so a corrupt table can't loop forever.
    struct Todo {
        u32 dir;
        std::string path;
    };
    std::vector<Todo> todo{{0, ""}};
    size_t guard = 0;
    while (!todo.empty() && guard++ < 200000) {
        const Todo cur = todo.back();
        todo.pop_back();
        if (static_cast<u64>(cur.dir) + 0x18 > dir_size) continue;
        const u8* d = dirs.data() + cur.dir;

        for (u32 f = rd32(d + 0x0C); f != kEmpty && guard++ < 2000000;) {
            if (static_cast<u64>(f) + 0x20 > file_size) break;
            const u8* e = files.data() + f;
            const u32 name_len = rd32(e + 0x1C);
            if (static_cast<u64>(f) + 0x20 + name_len > file_size) break;
            GameFile gf;
            gf.path = cur.path + "/" + std::string(reinterpret_cast<const char*>(e + 0x20), name_len);
            gf.data_offset = data_off + rd64(e + 0x08);
            gf.size = rd64(e + 0x10);
            if (gf.data_offset + gf.size <= image_size) out.files.push_back(std::move(gf));
            f = rd32(e + 0x04);
        }
        for (u32 c = rd32(d + 0x08); c != kEmpty && guard++ < 2000000;) {
            if (static_cast<u64>(c) + 0x18 > dir_size) break;
            const u8* e = dirs.data() + c;
            const u32 name_len = rd32(e + 0x14);
            if (static_cast<u64>(c) + 0x18 + name_len > dir_size) break;
            todo.push_back({c, cur.path + "/" + std::string(reinterpret_cast<const char*>(e + 0x18), name_len)});
            c = rd32(e + 0x04);
        }
    }

    out.read = [read](const GameFile& f, u64 offset, void* buf, size_t n) {
        if (offset + n > f.size) return false;
        return read(f.data_offset + offset, buf, n);
    };
    return true;
}

} // namespace romfs
