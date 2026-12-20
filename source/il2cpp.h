#pragma once

// Unity il2cpp global-metadata.dat (versions 23-31, and Unity 6's 35-107), read on demand: types, methods,
// parameters, fields with their constant values, images. Record layouts changed across versions (and v24 came
// in three without saying which): up to v31 the layout whose every record checks out is used. From v35 the
// layout follows from the version, and from v38 indexes are 1, 2 or 4 bytes wide by the size of the table they
// point into (the header gives each table's count).
#include "types.h"

#include <string>
#include <vector>

namespace il2cpp {

struct TypeDef {
    std::string name, ns;
    s32 byval_type = -1;     // index of this type in the binary's type table: what parameters refer to
    s32 parent_type = -1;    // its base class, as a type table index (compare with byval_type)
    s32 field_start = -1;
    u16 field_count = 0;
    s32 method_start = -1;
    u16 method_count = 0;
    std::string full() const { return ns.empty() ? name : ns + "." + name; }
};

struct MethodDef {
    std::string name;
    s32 declaring_type = -1;
    s32 param_start = -1;
    u16 param_count = 0;
    u32 token = 0;           // 0x06xxxxxx: its row (xxxxxx) indexes its image's method pointer table (v24.2+)
    u16 flags = 0;           // 0x10 static, 0x400 abstract
    s32 method_index = -1;   // v23 - v24.1: row in the binary's single method pointer table (-1: no code)
};

struct ParamDef {
    std::string name;
    s32 type = -1;           // compare with TypeDef::byval_type
};

struct FieldDef {
    std::string name;
    s32 type = -1;           // index in the binary's type table (its own entry: field attributes are part of it)
};

struct ImageDef {
    std::string name;        // "Assembly-CSharp.dll"
    s32 type_start = 0;
    u32 type_count = 0;
};

struct EnumMember {
    std::string name;
    s64 value = 0;
};

struct Enum {
    s32 type_index = -1;
    std::string ns, name;
    std::vector<EnumMember> members;
};

class Metadata {
public:
    bool load(std::vector<u8> bytes, std::string& why);

    u32 version() const { return version_; }
    // Method pointers are found by token from v24.2 on (per-image tables); older files use other tables.
    bool tokensUsable() const { return methods_ok_ && !old_methods_; }
    // v23 - v24.1: methods carry a methodIndex into one table of the whole program (Il2CppCodeRegistration).
    bool methodIndexUsable() const { return methods_ok_ && old_methods_; }

    size_t typeCount() const { return td_count_; }
    size_t methodCount() const { return m_count_; }
    size_t imageCount() const { return img_count_; }
    TypeDef type(size_t i) const;
    MethodDef method(size_t i) const;
    ParamDef param(size_t i) const;
    size_t fieldCount() const { return fld_count_; }
    FieldDef field(size_t i) const;   // {nameIndex, typeIndex, token}
    ImageDef image(size_t i) const;
    std::string imageOfType(s32 type_index) const;

    // Every enum (first field "value__"), with its members' constant values.
    std::vector<Enum> enums() const;

    std::string str(u32 index) const;

    // String literals (C# "..." in the code), by literal index: "" when out of range or unread. Records are
    // {length, dataIndex} up to v31; from v35 they are tried as that, else as {dataIndex} alone.
    size_t literalCount() const { return lit_count_; }
    std::string literal(u32 i) const;
    // v23 - v24.x: metadataUsagePairs {destinationIndex, encodedSourceIndex}: which metadata each of the binary's
    // usage slots holds (type in the top 3 bits, 5 = string literal). Empty from v27 (the slots encode it).
    std::vector<std::pair<u32, u32>> usagePairs() const;

private:
    void findLiterals();
    u32 rd32(u64 at) const;
    s32 rds32(u64 at) const { return static_cast<s32>(rd32(at)); }
    u16 rd16(u64 at) const;
    // An index of `width` bytes; all ones (0xFF, 0xFFFF, -1) is "none" (-1).
    s32 rdIndex(u64 at, u32 width) const;
    bool loadV35(std::string& why);

    std::vector<u8> m_;
    u32 version_ = 0;
    u64 str_off_ = 0, str_size_ = 0;
    u64 td_off_ = 0, fld_off_ = 0, fdv_off_ = 0, fdv_size_ = 0, data_off_ = 0, data_size_ = 0;
    u64 meth_off_ = 0, par_off_ = 0, img_off_ = 0;
    size_t td_count_ = 0, fld_count_ = 0, m_count_ = 0, par_count_ = 0, img_count_ = 0;
    // layouts
    u32 td_rec_ = 0, td_byval_ = 0, td_field_start_ = 0, td_field_count_ = 0, td_method_start_ = 0, td_method_count_ = 0;
    u32 td_parent_ = 0;
    u32 fld_rec_ = 0, par_rec_ = 0, par_type_ = 0, img_rec_ = 0;
    u32 m_rec_ = 0, m_pstart_ = 0, m_token_ = 0, m_flags_ = 0, m_pcount_ = 0, m_index_ = 0;
    u32 m_decl_ = 4, img_type_start_ = 8, img_type_count_ = 12, fdv_rec_ = 12, fdv_data_ = 8;
    // index widths (4 bytes up to v35)
    u32 w_type_ = 4, w_td_ = 4, w_field_ = 4, w_method_ = 4, w_param_ = 4, w_data_ = 4;
    bool methods_ok_ = false, old_methods_ = false;
    u64 lit_off_ = 0, lit_data_off_ = 0, lit_data_size_ = 0, pairs_off_ = 0, pairs_size_ = 0;
    size_t lit_count_ = 0;
    u32 lit_rec_ = 8;
};

// The largest header metadataExtent accepts (Unity 6 headers are about 0x1A0 bytes): read this many bytes.
constexpr size_t kMetadataHeaderMax = 0x400;

// The size of the global-metadata.dat starting at p (avail bytes readable there), as found in a game's memory:
// magic 0xFAB11BAF, version, then one entry per table up to the first table's offset (the header size), each
// {offset, size}, from v38 {offset, size, count}; the file ends at the furthest table. 0 when p isn't such a
// header. want_version 0 takes 16-107 (v108 is refused like Metadata::load does); else only that version.
u64 metadataExtent(const u8* p, size_t avail, u32 want_version);

} // namespace il2cpp
