// Unity 6 metadata (v39): a tiny synthetic file with 1-byte indexes (few types, parameters and containers), so
// the variable widths and their "none" values (0xFF) are read right. Graveyard Keeper 2's real v39 file (2- and
// 4-byte indexes) was checked by hand with tests/il2cpp_survey and tests/hook_cli.
#include "il2cpp.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int g_fail = 0;
#define ICHECK(c)                                                         \
    do {                                                                  \
        if (!(c)) {                                                       \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);      \
            ++g_fail;                                                     \
        }                                                                 \
    } while (0)

struct Buf {
    std::vector<u8> b;
    void u8_(unsigned v) { b.push_back(static_cast<u8>(v)); }
    void u16_(unsigned v) { u8_(v & 0xFF); u8_((v >> 8) & 0xFF); }
    void u32_(u32 v) { for (int i = 0; i < 4; ++i) u8_((v >> (8 * i)) & 0xFF); }
};

std::vector<u8> buildV39() {
    // Strings.
    std::string strs(1, '\0');
    auto S = [&](const char* s) {
        const u32 at = static_cast<u32>(strs.size());
        strs += s;
        strs.push_back('\0');
        return at;
    };
    const u32 sEnum = S("AchievementId"), sNs = S("Game"), sValue = S("value__"), sOne = S("ACH_ONE"),
              sTwo = S("ACH_TWO"), sCls = S("AchievementsSystem"), sUnlock = S("Unlock"), sId = S("id"),
              sImg = S("Assembly-CSharp.dll");

    // Type definitions (T = 1 byte, TD 1, GC 1, others 4): record 72 bytes.
    Buf td;
    auto typeDef = [&](u32 name, u32 byval, s32 field_start, u16 fields, s32 method_start, u16 methods) {
        td.u32_(name);
        td.u32_(sNs);
        td.u8_(byval);                  // byval type
        td.u8_(0xFF);                   // declaring type: none
        td.u8_(0);                      // parent
        td.u8_(0xFF);                   // generic container: none
        td.u32_(0);                     // flags
        td.u32_(static_cast<u32>(field_start));
        td.u32_(static_cast<u32>(method_start));
        for (int i = 0; i < 5; ++i) td.u32_(0xFFFFFFFFu);   // event, property, nested, interfaces, vtable
        td.u32_(0);                     // interface offsets start
        td.u16_(methods);
        td.u16_(0);
        td.u16_(fields);
        for (int i = 0; i < 5; ++i) td.u16_(0);
        td.u32_(0);                     // bitfield
        td.u32_(0x02000000u);           // token
    };
    typeDef(sEnum, 7, 0, 3, -1, 0);
    typeDef(sCls, 8, -1, 0, 0, 1);

    // Fields (name, type T, token): value__, ACH_ONE, ACH_TWO.
    Buf fld;
    for (u32 n : {sValue, sOne, sTwo}) {
        fld.u32_(n);
        fld.u8_(7);
        fld.u32_(0x04000000u);
    }
    // Default values (field 4, type T, data 4) and their compressed data: 1 -> 0x02, 2 -> 0x04.
    Buf fdv, data;
    data.u8_(0x02);
    data.u8_(0x04);
    for (u32 k = 0; k < 2; ++k) {
        fdv.u32_(k + 1);
        fdv.u8_(7);
        fdv.u32_(k);
    }
    // Parameters (name, token, type T): Unlock(AchievementId id).
    Buf par;
    par.u32_(sId);
    par.u32_(0x08000001u);
    par.u8_(7);
    // Methods: name, declaring TD, return T, return token, param start P, GC, token, flags, iflags, slot, count.
    Buf meth;
    meth.u32_(sUnlock);
    meth.u8_(1);
    meth.u8_(0);
    meth.u32_(0);
    meth.u8_(0);
    meth.u8_(0xFF);
    meth.u32_(0x06000001u);
    meth.u16_(0x0006);
    meth.u16_(0);
    meth.u16_(0xFFFF);
    meth.u16_(1);
    // Image: name, assembly, first type TD, count, exported start TD, exported count, entry point, token,
    // attribute start, attribute count.
    Buf img;
    img.u32_(sImg);
    img.u32_(0);
    img.u8_(0);
    img.u32_(2);
    img.u8_(0xFF);
    img.u32_(0);
    img.u32_(0xFFFFFFFFu);
    img.u32_(1);
    img.u32_(0);
    img.u32_(0);
    // Interface offsets: one {type T, offset} pair, so the type index width (1) can be measured.
    Buf io;
    io.u8_(0);
    io.u32_(0);

    // Sections in order; header of 31 {offset, size, count}.
    struct Sec { const std::vector<u8>* d; u32 count; };
    const std::vector<u8> sv(strs.begin(), strs.end()), none;
    Sec secs[31] = {};
    for (auto& x : secs) x = {&none, 0};
    secs[2] = {&sv, 0};
    secs[5] = {&meth.b, 1};
    secs[7] = {&fdv.b, 2};
    secs[8] = {&data.b, 2};
    secs[10] = {&par.b, 1};
    secs[11] = {&fld.b, 3};
    secs[18] = {&io.b, 1};
    secs[19] = {&td.b, 2};
    secs[20] = {&img.b, 1};
    Buf out;
    out.u32_(0xFAB11BAFu);
    out.u32_(39);
    u32 at = 8 + 31 * 12;
    for (const auto& x : secs) {
        out.u32_(at);
        out.u32_(static_cast<u32>(x.d->size()));
        out.u32_(x.count);
        at += static_cast<u32>(x.d->size());
    }
    for (const auto& x : secs) out.b.insert(out.b.end(), x.d->begin(), x.d->end());
    return out.b;
}

// A metadata header alone: n entries of `stride` bytes (8, or 12 from v38 with a count), each table 0x100 bytes
// right after the header. Returns the header; `end` gets where the last table ends.
std::vector<u8> headerOnly(u32 version, u32 n, u32 stride, u64& end) {
    Buf out;
    out.u32_(0xFAB11BAFu);
    out.u32_(version);
    u32 at = 8 + n * stride;
    for (u32 i = 0; i < n; ++i) {
        out.u32_(at);
        out.u32_(0x100);
        if (stride == 12) out.u32_(5);   // a count: misread as the next offset with 8-byte entries
        at += 0x100;
    }
    end = at;
    return out.b;
}

} // namespace

int runIl2cppTests() {
    il2cpp::Metadata md;
    std::string why;
    ICHECK(md.load(buildV39(), why));
    if (!why.empty()) std::printf("  v39: %s\n", why.c_str());
    ICHECK(md.version() == 39);
    ICHECK(md.typeCount() == 2 && md.methodCount() == 1 && md.imageCount() == 1);
    ICHECK(md.tokensUsable());
    const il2cpp::TypeDef e = md.type(0), cls = md.type(1);
    ICHECK(e.full() == "Game.AchievementId" && e.byval_type == 7 && e.field_start == 0 && e.field_count == 3);
    ICHECK(cls.name == "AchievementsSystem" && cls.field_start == -1 && cls.method_start == 0 && cls.method_count == 1);
    const il2cpp::MethodDef m = md.method(0);
    ICHECK(m.name == "Unlock" && m.declaring_type == 1 && m.param_start == 0 && m.param_count == 1 && m.token == 0x06000001u);
    ICHECK(md.param(0).name == "id" && md.param(0).type == e.byval_type);
    ICHECK(md.image(0).name == "Assembly-CSharp.dll" && md.image(0).type_start == 0 && md.image(0).type_count == 2);
    ICHECK(md.imageOfType(1) == "Assembly-CSharp.dll");
    const auto enums = md.enums();
    ICHECK(enums.size() == 1 && enums[0].members.size() == 2);
    if (enums.size() == 1 && enums[0].members.size() == 2) {
        ICHECK(enums[0].members[0].name == "ACH_ONE" && enums[0].members[0].value == 1);
        ICHECK(enums[0].members[1].name == "ACH_TWO" && enums[0].members[1].value == 2);
    }
    // v108 moved code tables into the metadata: refused, not misread.
    std::vector<u8> v108 = buildV39();
    v108[4] = 108;
    ICHECK(!md.load(v108, why) && why.find("108") != std::string::npos);
    // Dumping metadata from memory (livecheck): the header check and the file size, every supported version.
    {
        u64 end = 0;
        for (u32 v : {24u, 31u, 35u}) {
            const std::vector<u8> h = headerOnly(v, 30, 8, end);
            ICHECK(il2cpp::metadataExtent(h.data(), h.size(), 0) == end);
            ICHECK(il2cpp::metadataExtent(h.data(), h.size(), v) == end);
        }
        for (u32 v : {38u, 39u, 107u}) {
            const std::vector<u8> h = headerOnly(v, 31, 12, end);   // 380 bytes: not a multiple of 8
            ICHECK(il2cpp::metadataExtent(h.data(), h.size(), 0) == end);
            ICHECK(il2cpp::metadataExtent(h.data(), h.size(), v) == end);
            ICHECK(il2cpp::metadataExtent(h.data(), h.size(), v == 39 ? 38 : 39) == 0);   // another version asked
            const std::vector<u8> h8 = headerOnly(v, 31, 8, end);   // 8-byte entries under a v38+ version
            ICHECK(il2cpp::metadataExtent(h8.data(), h8.size(), 0) == 0);
        }
        std::vector<u8> h = headerOnly(108, 31, 12, end);
        ICHECK(il2cpp::metadataExtent(h.data(), h.size(), 0) == 0);
        h = headerOnly(39, 31, 12, end);
        h[8 + 12 * 3] = 0x10;   // a table inside the header
        h[8 + 12 * 3 + 1] = 0;
        ICHECK(il2cpp::metadataExtent(h.data(), h.size(), 0) == 0);
        ICHECK(il2cpp::metadataExtent(h.data(), 100, 0) == 0);   // header not all readable
        const std::vector<u8> f = buildV39();
        ICHECK(il2cpp::metadataExtent(f.data(), f.size(), 0) == f.size());
    }
    std::printf(g_fail ? "il2cpp: %d FAILURE(S)\n" : "il2cpp: all checks passed\n", g_fail);
    return g_fail;
}
