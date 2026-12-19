#include "dmnt.h"

namespace dmnt {

namespace {
Service g_srv;
bool g_open = false;

Result hasCheatProcess(bool& out) {
    u8 v = 0;
    const Result rc = serviceDispatchOut(&g_srv, 65000, v);
    out = R_SUCCEEDED(rc) && (v & 1);
    return rc;
}
Result getMetadata(CheatProcessMetadata& out) { return serviceDispatchOut(&g_srv, 65002, out); }
Result forceOpen() { return serviceDispatch(&g_srv, 65003); }

bool inside(u64 a, const Extents& e) { return e.size && a >= e.base && a - e.base < e.size; }
} // namespace

Open open(CheatProcessMetadata& meta) {
    if (!g_open) {
        if (R_FAILED(smGetService(&g_srv, "dmnt:cht"))) return Open::NoService;
        g_open = true;
    }
    bool has = false;
    hasCheatProcess(has);
    if (!has && R_FAILED(forceOpen())) {
        close();
        return Open::NoGame;
    }
    meta = {};
    if (R_FAILED(getMetadata(meta))) {
        close();
        return Open::NoMetadata;
    }
    return Open::Ok;
}

void close() {
    if (g_open) serviceClose(&g_srv);
    g_open = false;
}

Result readMemory(u64 address, void* buffer, size_t size) {
    const struct {
        u64 address;
        u64 size;
    } in = {address, size};
    return serviceDispatchIn(&g_srv, 65102, in, .buffer_attrs = {SfBufferAttr_HipcMapAlias | SfBufferAttr_Out},
                             .buffers = {{buffer, size}}, );
}

Result queryMemory(u64 address, MemInfo& out) { return serviceDispatchInOut(&g_srv, 65104, address, out); }

std::vector<Range> dataRegions(const CheatProcessMetadata& meta) {
    std::vector<Range> out;
    for (u64 addr = 0;;) {
        MemInfo mi = {};
        if (R_FAILED(queryMemory(addr, mi)) || mi.size == 0) break;
        const u64 next = mi.addr + mi.size;
        // Read + write, not executable, mapped (type 0 = free), not device / io memory (type 1).
        if ((mi.perm & 3) == 3 && !(mi.perm & 4) && mi.type > 1) {
            const int kind = inside(mi.addr, meta.main_nso) ? 0 : inside(mi.addr, meta.heap) ? 1 : inside(mi.addr, meta.alias) ? 2 : 3;
            out.push_back(Range{mi.addr, mi.size, kind});
        }
        if (next <= addr) break;
        addr = next;
    }
    return out;
}

} // namespace dmnt
