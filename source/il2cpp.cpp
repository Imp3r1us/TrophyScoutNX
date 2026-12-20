#include "il2cpp.h"

#include <algorithm>
#include <climits>
#include <unordered_map>

namespace il2cpp {

namespace {

// il2cpp's compressed signed integers (metadata v29+ constants).
bool readCompressed(const std::vector<u8>& m, u64 at, s64& out) {
    if (at >= m.size()) return false;
    const u8 b = m[at];
    u32 u;
    if ((b & 0x80) == 0) {
        u = b;
    } else if ((b & 0xC0) == 0x80) {
        if (at + 2 > m.size()) return false;
        u = (static_cast<u32>(b & 0x3F) << 8) | m[at + 1];
    } else if ((b & 0xE0) == 0xC0) {
        if (at + 4 > m.size()) return false;
        u = (static_cast<u32>(b & 0x1F) << 24) | (static_cast<u32>(m[at + 1]) << 16) | (m[at + 2] << 8) | m[at + 3];
    } else if (b == 0xF0) {
        if (at + 5 > m.size()) return false;
        u = m[at + 1] | (m[at + 2] << 8) | (m[at + 3] << 16) | (static_cast<u32>(m[at + 4]) << 24);
    } else if (b == 0xFE) {
        u = 0xFFFFFFFEu;
    } else if (b == 0xFF) {
        u = 0xFFFFFFFFu;
    } else {
        return false;
    }
    if (u == 0xFFFFFFFFu) {
        out = INT32_MIN;
    } else {
        const s64 v = u >> 1;
        out = (u & 1) ? -(v + 1) : v;
    }
    return true;
}

struct TypeLayout {
    u32 rec, byval, field_start, method_start, method_count, field_count, fld_rec, par_rec, par_type;
    bool old_methods;   // v24.0 / 24.1: methods carry methodIndex instead of using tokens
};

} // namespace

u32 Metadata::rd32(u64 at) const {
    if (at + 4 > m_.size()) return 0;
    return m_[at] | (m_[at + 1] << 8) | (m_[at + 2] << 16) | (static_cast<u32>(m_[at + 3]) << 24);
}

u16 Metadata::rd16(u64 at) const {
    if (at + 2 > m_.size()) return 0;
    return static_cast<u16>(m_[at] | (m_[at + 1] << 8));
}

s32 Metadata::rdIndex(u64 at, u32 width) const {
    if (width == 1) {
        if (at >= m_.size()) return -1;
        return m_[at] == 0xFF ? -1 : m_[at];
    }
    if (width == 2) {
        const u16 v = rd16(at);
        return v == 0xFFFF ? -1 : v;
    }
    return rds32(at);
}

namespace {

u32 widthFor(u32 count) { return count <= 0xFF ? 1 : count <= 0xFFFF ? 2 : 4; }

} // namespace

// Unity 6 (v35+): layouts from the version and, from v38, the header's per-table counts. Section order (each
// {offset, size} before v38, {offset, size, count} from it): stringLiteral, stringLiteralData, string, events,
// properties, methods, parameterDefaultValues, fieldDefaultValues, fieldAndParameterDefaultValueData,
// fieldMarshaledSizes, parameters, fields, genericParameters, genericParameterConstraints, genericContainers,
// nestedTypes, interfaces, vtableMethods, interfaceOffsets, typeDefinitions, [v104+ typeInlineArrays], images.
// Widths (Cpp2IL's reading of il2cpp): v38 Type / TypeDefinition / GenericContainer, v39 Parameter, v104
// interface / event / property / nested type, v105 Method, v106 Field / GenericParameter / DefaultValueData.
bool Metadata::loadV35(std::string& why) {
    const u32 v = version_;
    const u32 stride = v >= 38 ? 12 : 8;
    auto sec = [&](u32 i, u64& off, u64& size, u32& count) {
        const u64 at = 8 + static_cast<u64>(i) * stride;
        off = rd32(at);
        size = rd32(at + 4);
        count = stride == 12 ? rd32(at + 8) : 0;
        return off + size <= m_.size();
    };
    u64 o[32] = {}, z[32] = {};
    u32 c[32] = {};
    const u32 n_sections = v >= 104 ? 22 : 21;
    for (u32 i = 0; i < n_sections; ++i) {
        if (!sec(i, o[i], z[i], c[i])) {
            why = "metadata tables out of range";
            return false;
        }
    }
    enum { kStr = 2, kEvents = 3, kProps = 4, kMethods = 5, kFdv = 7, kData = 8, kParams = 10, kFields = 11,
           kGParams = 12, kGCont = 14, kNested = 15, kIfaceOff = 18, kTypes = 19 };
    const u32 kImages = v >= 104 ? 21 : 20;

    u32 w_gc = 4, w_event = 4, w_prop = 4, w_nested = 4, w_io = 4;
    if (v >= 38) {
        if (c[kIfaceOff] == 0 || z[kIfaceOff] % c[kIfaceOff] != 0 || z[kIfaceOff] / c[kIfaceOff] <= 4) {
            // No interface offsets to measure the binary's type index by: try the widths in turn below.
            w_type_ = 0;
        } else {
            w_type_ = static_cast<u32>(z[kIfaceOff] / c[kIfaceOff] - 4);
        }
        w_td_ = widthFor(c[kTypes]);
        w_gc = widthFor(c[kGCont]);
        if (v >= 39) w_param_ = widthFor(c[kParams]);
        if (v >= 104) {
            w_io = widthFor(c[kIfaceOff]);
            w_event = widthFor(c[kEvents]);
            w_prop = widthFor(c[kProps]);
            w_nested = widthFor(c[kNested]);
        }
        if (v >= 105) w_method_ = widthFor(c[kMethods]);
        if (v >= 106) {
            w_field_ = widthFor(c[kFields]);
            w_data_ = widthFor(c[kData]);
        }
    }
    (void)kGParams;

    str_off_ = o[kStr];
    str_size_ = z[kStr];
    meth_off_ = o[kMethods];
    fdv_off_ = o[kFdv];
    fdv_size_ = z[kFdv];
    data_off_ = o[kData];
    data_size_ = z[kData];
    par_off_ = o[kParams];
    fld_off_ = o[kFields];
    td_off_ = o[kTypes];
    img_off_ = o[kImages];

    const u32 type_widths_to_try[] = {1, 2, 4};
    for (u32 wt : type_widths_to_try) {
        if (w_type_ != 0 && wt != w_type_) continue;
        const u32 T = wt;
        // Type definition: name, namespace, byval, declaring, parent (T each), generic container, flags,
        // field, method, event, property, nested, interfaces, vtable (4), interface offsets, 8 u16 counts
        // (method, property, field, event, nested, vtable, interfaces, interface offsets), bitfield, token.
        u32 at = 8;
        td_byval_ = at;
        td_parent_ = at + 2 * T;
        at += 3 * T + w_gc + 4;
        td_field_start_ = at;
        at += w_field_;
        td_method_start_ = at;
        at += w_method_ + w_event + w_prop + w_nested + w_io + 4 + w_io;
        td_method_count_ = at;
        td_field_count_ = at + 4;
        td_rec_ = at + 16 + 8;
        // Method: name, declaring type (TD), return type (T), return parameter token, parameter start (P),
        // generic container, token, flags, iflags, slot, parameter count.
        m_decl_ = 4;
        m_pstart_ = 4 + w_td_ + T + 4;
        m_token_ = m_pstart_ + w_param_ + w_gc;
        m_flags_ = m_token_ + 4;
        m_pcount_ = m_token_ + 10;
        m_rec_ = m_token_ + 12;
        fld_rec_ = 4 + T + 4;
        par_type_ = 8;
        par_rec_ = 8 + T;
        fdv_rec_ = w_field_ + T + w_data_;
        fdv_data_ = w_field_ + T;
        // Image: name, assembly, first type (TD), type count, exported start (TD), exported count, entry point
        // (method), token, attribute start, attribute count.
        img_type_start_ = 8;
        img_type_count_ = 8 + w_td_;
        img_rec_ = 8 + w_td_ + 4 + w_td_ + 4 + w_method_ + 4 + 8;

        const bool sizes_fit = td_rec_ && z[kTypes] % td_rec_ == 0 && z[kMethods] % m_rec_ == 0 &&
                               z[kFields] % fld_rec_ == 0 && z[kParams] % par_rec_ == 0 && z[kFdv] % fdv_rec_ == 0 &&
                               z[kImages] % img_rec_ == 0;
        if (!sizes_fit) continue;
        td_count_ = static_cast<size_t>(z[kTypes] / td_rec_);
        m_count_ = static_cast<size_t>(z[kMethods] / m_rec_);
        fld_count_ = static_cast<size_t>(z[kFields] / fld_rec_);
        par_count_ = static_cast<size_t>(z[kParams] / par_rec_);
        img_count_ = static_cast<size_t>(z[kImages] / img_rec_);
        if (v >= 38 && (td_count_ != c[kTypes] || m_count_ != c[kMethods] || fld_count_ != c[kFields] ||
                        par_count_ != c[kParams] || img_count_ != c[kImages])) {
            continue;
        }
        // Every type's fields and methods in range, every method's declaring type and parameters.
        bool ok = true;
        for (size_t t = 0; t < td_count_ && ok; ++t) {
            const u64 r = td_off_ + t * td_rec_;
            const s32 fs = rdIndex(r + td_field_start_, w_field_);
            const u32 fc = rd16(r + td_field_count_);
            ok = rd32(r) < str_size_ && (fs < 0 ? fc == 0 : static_cast<u64>(fs) + fc <= fld_count_);
        }
        for (size_t i = 0; i < m_count_ && ok; ++i) {
            const u64 r = meth_off_ + i * m_rec_;
            const s32 decl = rdIndex(r + m_decl_, w_td_);
            const s32 ps = rdIndex(r + m_pstart_, w_param_);
            const u32 pc = rd16(r + m_pcount_);
            ok = rd32(r) < str_size_ && decl >= 0 && static_cast<size_t>(decl) < td_count_ &&
                 (pc == 0 || (ps >= 0 && static_cast<u64>(ps) + pc <= par_count_)) && (rd32(r + m_token_) >> 24) == 0x06;
        }
        if (!ok) continue;
        w_type_ = T;
        methods_ok_ = true;
        old_methods_ = false;
        findLiterals();
        return true;
    }
    why = "unexpected record sizes for metadata v" + std::to_string(v);
    return false;
}

std::string Metadata::str(u32 index) const {
    if (index >= str_size_) return std::string();
    const char* p = reinterpret_cast<const char*>(&m_[str_off_ + index]);
    size_t n = 0;
    while (index + n < str_size_ && p[n] && n < 1024) ++n;
    return std::string(p, n);
}

bool Metadata::load(std::vector<u8> bytes, std::string& why) {
    m_ = std::move(bytes);
    if (m_.size() < 0x100 || rd32(0) != 0xFAB11BAFu) {
        why = "not an il2cpp metadata file";
        return false;
    }
    version_ = rd32(4);
    if ((version_ < 23 || version_ > 31) && (version_ < 35 || version_ > 107)) {
        why = "metadata version " + std::to_string(version_) + " not supported";
        return false;
    }
    if (version_ >= 35) return loadV35(why);
    auto table = [&](u32 at, u64& off, u64& size) {
        off = rd32(at);
        size = rd32(at + 4);
        return off + size <= m_.size();
    };
    u64 meth_size, par_size, fld_size, td_size, img_size;
    if (!table(24, str_off_, str_size_) || !table(48, meth_off_, meth_size) || !table(64, fdv_off_, fdv_size_) ||
        !table(72, data_off_, data_size_) || !table(88, par_off_, par_size) || !table(96, fld_off_, fld_size) ||
        !table(160, td_off_, td_size) || !table(version_ == 23 ? 176 : 168, img_off_, img_size)) {
        why = "metadata tables out of range";
        return false;
    }

    // Type definitions: the layout whose every record checks out.
    static const TypeLayout kV27[] = {{88, 8, 32, 36, 64, 68, 12, 12, 8, false}};
    static const TypeLayout kV24[] = {{104, 12, 48, 52, 80, 84, 16, 16, 12, true},    // 24.0
                                      {100, 8, 44, 48, 76, 80, 12, 12, 8, true},      // 24.1
                                      {92, 8, 36, 40, 68, 72, 12, 12, 8, false}};     // 24.2 - 24.5
    const TypeLayout* first = version_ >= 27 ? kV27 : kV24;   // v23 has v24.0's records
    const TypeLayout* last = version_ >= 27 ? kV27 + 1 : kV24 + 3;
    const TypeLayout* lay = nullptr;
    for (const TypeLayout* lp = first; lp != last; ++lp) {
        const TypeLayout& l = *lp;
        if (td_size == 0 || td_size % l.rec != 0 || fld_size % l.fld_rec != 0 || par_size % l.par_rec != 0) continue;
        const u64 nf = fld_size / l.fld_rec;
        bool ok = true;
        for (u64 t = 0; t < td_size && ok; t += l.rec) {
            const u64 td = td_off_ + t;
            const s32 fs = rds32(td + l.field_start);
            const u32 fc = rd16(td + l.field_count);
            ok = rd32(td) < str_size_ && rd32(td + 4) < str_size_ &&
                 (fs == -1 ? fc == 0 : fs >= 0 && static_cast<u64>(fs) + fc <= nf);
        }
        if (ok) {
            lay = &l;
            break;
        }
    }
    if (!lay || fdv_size_ % 12 != 0) {
        why = "unexpected record sizes for metadata v" + std::to_string(version_);
        return false;
    }
    td_rec_ = lay->rec;
    td_byval_ = lay->byval;
    td_parent_ = lay->byval + (version_ >= 27 ? 8 : 12);   // v27: declaring, parent; v24: byref, declaring, parent
    td_field_start_ = lay->field_start;
    td_field_count_ = lay->field_count;
    td_method_start_ = lay->method_start;
    td_method_count_ = lay->method_count;
    fld_rec_ = lay->fld_rec;
    par_rec_ = lay->par_rec;
    par_type_ = lay->par_type;
    old_methods_ = lay->old_methods;
    td_count_ = static_cast<size_t>(td_size / td_rec_);
    fld_count_ = static_cast<size_t>(fld_size / fld_rec_);
    par_count_ = static_cast<size_t>(par_size / par_rec_);

    // Methods: {record, parameterStart, token, flags, parameterCount}. v31 added returnParameterToken.
    struct MLayout {
        u32 rec, pstart, token, flags, pcount, index;
    };
    static const MLayout kM240[] = {{56, 12, 44, 48, 54, 24}};   // v23 too
    static const MLayout kM241[] = {{52, 12, 40, 44, 50, 20}};
    static const MLayout kM31[] = {{36, 16, 24, 28, 34, 0}, {32, 12, 20, 24, 30, 0}};
    static const MLayout kM[] = {{32, 12, 20, 24, 30, 0}};
    const MLayout* mfirst = lay->rec >= 104 ? kM240 : lay->rec == 100 ? kM241 : version_ >= 31 ? kM31 : kM;
    const size_t mcount = (version_ >= 31 && lay->rec == 88) ? 2 : 1;
    for (const MLayout* mp = mfirst; mp != mfirst + mcount; ++mp) {
        const MLayout& l = *mp;
        if (meth_size == 0 || meth_size % l.rec != 0) continue;
        bool ok = true;
        for (u64 o = 0; o < meth_size && ok; o += l.rec) {
            const u64 r = meth_off_ + o;
            const s32 decl = rds32(r + 4);
            const s32 ps = rds32(r + l.pstart);
            const u32 pc = rd16(r + l.pcount);
            ok = rd32(r) < str_size_ && decl >= 0 && static_cast<size_t>(decl) < td_count_ &&
                 (pc == 0 || (ps >= 0 && static_cast<u64>(ps) + pc <= par_count_)) && (rd32(r + l.token) >> 24) == 0x06;
        }
        if (ok) {
            m_rec_ = l.rec;
            m_pstart_ = l.pstart;
            m_token_ = l.token;
            m_flags_ = l.flags;
            m_pcount_ = l.pcount;
            m_index_ = l.index;
            m_count_ = static_cast<size_t>(meth_size / l.rec);
            methods_ok_ = true;
            break;
        }
    }

    // Images: 40 bytes from 24.1 on, 32 in 24.0, 24 in 23.
    for (u32 rec : {40u, 32u, 24u}) {
        if (img_size == 0 || img_size % rec != 0) continue;
        bool ok = true;
        for (u64 o = 0; o < img_size && ok; o += rec) {
            const std::string n = str(rd32(img_off_ + o));
            ok = (n.size() > 4 && n.compare(n.size() - 4, 4, ".dll") == 0) || n == "__Generated";   // v31 adds __Generated
        }
        if (ok) {
            img_rec_ = rec;
            img_count_ = static_cast<size_t>(img_size / rec);
            break;
        }
    }
    if (version_ < 27) {   // images, assemblies, metadataUsageLists, metadataUsagePairs (after rgctxEntries up to v24.1)
        const u32 at = (version_ == 23 || old_methods_ ? 176 : 168) + 24;
        u64 off, size;
        if (table(at, off, size) && size % 8 == 0) {
            pairs_off_ = off;
            pairs_size_ = size;
        }
    }
    findLiterals();
    return true;
}

void Metadata::findLiterals() {
    const u32 stride = version_ >= 38 ? 12 : 8;
    const u64 lo = rd32(8), lsize = rd32(12);
    const u64 dat = version_ >= 35 ? rd32(8 + stride) : rd32(16);
    const u64 dsize = version_ >= 35 ? rd32(12 + stride) : rd32(20);
    if (lo + lsize > m_.size() || dat + dsize > m_.size()) return;
    // {length, dataIndex}: every literal inside the data, in order.
    auto fits = [&](u32 rec) {
        if (lsize == 0 || lsize % rec != 0) return false;
        u64 prev = 0;
        for (u64 o = 0; o < lsize; o += rec) {
            const u64 len = rec == 8 ? rd32(lo + o) : 0;
            const u64 idx = rd32(lo + o + (rec == 8 ? 4 : 0));
            if (idx < prev || idx + len > dsize) return false;
            prev = idx;
        }
        return true;
    };
    for (u32 rec : {8u, 4u}) {
        if (rec == 4 && version_ < 35) break;
        if (!fits(rec)) continue;
        lit_off_ = lo;
        lit_rec_ = rec;
        lit_count_ = static_cast<size_t>(lsize / rec);
        lit_data_off_ = dat;
        lit_data_size_ = dsize;
        return;
    }
}

std::string Metadata::literal(u32 i) const {
    if (i >= lit_count_) return std::string();
    const u64 r = lit_off_ + static_cast<u64>(i) * lit_rec_;
    u64 idx, len;
    if (lit_rec_ == 8) {
        len = rd32(r);
        idx = rd32(r + 4);
    } else {
        idx = rd32(r);
        len = (i + 1 < lit_count_ ? rd32(r + 4) : lit_data_size_) - idx;
    }
    if (idx + len > lit_data_size_ || len > 4096) return std::string();
    return std::string(reinterpret_cast<const char*>(&m_[lit_data_off_ + idx]), static_cast<size_t>(len));
}

std::vector<std::pair<u32, u32>> Metadata::usagePairs() const {
    std::vector<std::pair<u32, u32>> out;
    for (u64 o = 0; o < pairs_size_; o += 8) out.emplace_back(rd32(pairs_off_ + o), rd32(pairs_off_ + o + 4));
    return out;
}

TypeDef Metadata::type(size_t i) const {
    TypeDef t;
    if (i >= td_count_) return t;
    const u64 r = td_off_ + i * td_rec_;
    t.name = str(rd32(r));
    t.ns = str(rd32(r + 4));
    t.byval_type = rdIndex(r + td_byval_, w_type_);
    if (td_parent_) t.parent_type = rdIndex(r + td_parent_, w_type_);
    t.field_start = rdIndex(r + td_field_start_, w_field_);
    t.field_count = rd16(r + td_field_count_);
    t.method_start = rdIndex(r + td_method_start_, w_method_);
    t.method_count = rd16(r + td_method_count_);
    return t;
}

MethodDef Metadata::method(size_t i) const {
    MethodDef d;
    if (!methods_ok_ || i >= m_count_) return d;
    const u64 r = meth_off_ + i * m_rec_;
    d.name = str(rd32(r));
    d.declaring_type = rdIndex(r + m_decl_, w_td_);
    d.param_start = rdIndex(r + m_pstart_, w_param_);
    d.param_count = rd16(r + m_pcount_);
    d.token = rd32(r + m_token_);
    d.flags = rd16(r + m_flags_);
    if (old_methods_) d.method_index = rds32(r + m_index_);
    return d;
}

ParamDef Metadata::param(size_t i) const {
    ParamDef p;
    if (i >= par_count_) return p;
    const u64 r = par_off_ + i * par_rec_;
    p.name = str(rd32(r));
    p.type = rdIndex(r + par_type_, w_type_);
    return p;
}

ImageDef Metadata::image(size_t i) const {
    ImageDef d;
    if (i >= img_count_) return d;
    const u64 r = img_off_ + i * img_rec_;
    d.name = str(rd32(r));
    d.type_start = rdIndex(r + img_type_start_, w_td_);
    d.type_count = rd32(r + img_type_count_);
    return d;
}

std::string Metadata::imageOfType(s32 type_index) const {
    for (size_t i = 0; i < img_count_; ++i) {
        const ImageDef d = image(i);
        if (type_index >= d.type_start && static_cast<u64>(type_index) < static_cast<u64>(d.type_start) + d.type_count) {
            return d.name;
        }
    }
    return std::string();
}

FieldDef Metadata::field(size_t i) const {
    FieldDef f;
    if (i >= fld_count_) return f;
    const u64 r = fld_off_ + i * fld_rec_;
    f.name = str(rd32(r));
    f.type = rdIndex(r + 4, w_type_);
    return f;
}

std::vector<Enum> Metadata::enums() const {
    std::vector<Enum> out;
    std::unordered_map<u32, u32> defaults;   // field index -> offset of its constant in the data blob
    defaults.reserve(static_cast<size_t>(fdv_size_ / fdv_rec_));
    for (u64 i = 0; i + fdv_rec_ <= fdv_size_; i += fdv_rec_) {
        const s32 field = rdIndex(fdv_off_ + i, w_field_);
        const s32 data = rdIndex(fdv_off_ + i + fdv_data_, w_data_);
        if (field >= 0 && data >= 0) defaults[static_cast<u32>(field)] = static_cast<u32>(data);
    }
    auto fieldName = [&](u64 fi) { return str(rd32(fld_off_ + fi * fld_rec_)); };

    for (size_t t = 0; t < td_count_; ++t) {
        const TypeDef td = type(t);
        if (td.field_start < 0 || td.field_count < 2 ||
            static_cast<u64>(td.field_start) + td.field_count > fld_count_) {
            continue;
        }
        if (fieldName(static_cast<u64>(td.field_start)) != "value__") continue;   // an enum's value field
        Enum e;
        e.type_index = static_cast<s32>(t);
        e.name = td.name;
        e.ns = td.ns;
        std::vector<std::pair<std::string, u32>> raw;
        for (u16 k = 1; k < td.field_count; ++k) {
            const u32 fi = static_cast<u32>(td.field_start) + k;
            const auto it = defaults.find(fi);
            if (it == defaults.end() || it->second >= data_size_) continue;
            raw.emplace_back(fieldName(fi), it->second);
        }
        // Width of raw values (v24-27): the smallest gap between members' data, 1 to 8 bytes.
        u32 width = 4;
        if (raw.size() >= 2) {
            std::vector<u32> at;
            for (const auto& r : raw) at.push_back(r.second);
            std::sort(at.begin(), at.end());
            u32 gap = 0xFFFFFFFFu;
            for (size_t k = 1; k < at.size(); ++k) {
                if (at[k] != at[k - 1]) gap = std::min(gap, at[k] - at[k - 1]);
            }
            if (gap == 1 || gap == 2 || gap == 8) width = gap;
        }
        for (const auto& r : raw) {
            EnumMember mbr;
            mbr.name = r.first;
            const u64 at = data_off_ + r.second;
            if (version_ >= 29) {
                if (!readCompressed(m_, at, mbr.value)) continue;
            } else {
                if (at + width > m_.size()) continue;
                s64 v = 0;
                for (u32 b = 0; b < width; ++b) v |= static_cast<s64>(m_[at + b]) << (8 * b);
                if (width < 8 && ((v >> (8 * width - 1)) & 1)) v -= (s64(1) << (8 * width));
                mbr.value = v;
            }
            e.members.push_back(std::move(mbr));
        }
        if (!e.members.empty()) out.push_back(std::move(e));
    }
    return out;
}

u64 metadataExtent(const u8* p, size_t avail, u32 want_version) {
    auto rd = [p](size_t at) {
        return p[at] | (p[at + 1] << 8) | (p[at + 2] << 16) | (static_cast<u32>(p[at + 3]) << 24);
    };
    if (avail < 16 || rd(0) != 0xFAB11BAFu) return 0;
    const u32 v = rd(4);
    if (want_version ? v != want_version : (v < 16 || v > 107)) return 0;
    const u32 stride = v >= 38 ? 12 : 8;
    const u32 header = rd(8);
    if (header < 0x80 || header > kMetadataHeaderMax || header > avail || (header - 8) % stride) return 0;
    u64 end = header;
    for (u32 h = 8; h + stride <= header; h += stride) {
        const u64 off = rd(h), size = rd(h + 4);
        if (off == 0 && size == 0) continue;
        if (off < header || off + size > 0x10000000) return 0;
        end = std::max(end, off + size);
    }
    return end;
}

} // namespace il2cpp
