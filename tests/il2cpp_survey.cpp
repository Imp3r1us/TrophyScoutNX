// PC: lists the methods of an il2cpp game that look like achievement code, with their parameter types.
// Usage: il2cpp_survey <global-metadata.dat>
#include "il2cpp.h"

#include <cstdio>
#include <map>
#include <string>
#include <vector>

static std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
    return s;
}

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    FILE* fp = std::fopen(argv[1], "rb");
    if (!fp) return 1;
    std::vector<u8> m;
    u8 buf[65536];
    for (size_t n; (n = std::fread(buf, 1, sizeof(buf), fp)) > 0;) m.insert(m.end(), buf, buf + n);
    std::fclose(fp);
    il2cpp::Metadata md;
    std::string why;
    if (!md.load(m, why)) {
        std::printf("load: %s\n", why.c_str());
        return 1;
    }
    std::printf("v%u: %zu types, %zu methods, %zu images, tokens %d, method index %d\n", md.version(), md.typeCount(),
                md.methodCount(), md.imageCount(), md.tokensUsable(), md.methodIndexUsable());
    std::map<s32, std::string> byval;
    for (size_t t = 0; t < md.typeCount(); ++t) {
        const il2cpp::TypeDef td = md.type(t);
        byval[td.byval_type] = td.full();
    }
    const char* keys[] = {"achiev", "achiv", "acheiv", "troph", "steamuserstats", "achmgr.", "achtype"};
    for (size_t i = 0; i < md.methodCount(); ++i) {
        const il2cpp::MethodDef d = md.method(i);
        const std::string owner = md.type(static_cast<size_t>(d.declaring_type)).full();
        const std::string l = lower(owner + "." + d.name);
        bool hit = false;
        for (const char* k : keys) hit |= l.find(k) != std::string::npos;
        if (!hit) continue;
        std::string params;
        for (u16 p = 0; p < d.param_count; ++p) {
            const il2cpp::ParamDef pd = md.param(static_cast<size_t>(d.param_start) + p);
            auto it = byval.find(pd.type);
            params += (p ? ", " : "") + (it == byval.end() ? "#" + std::to_string(pd.type) : it->second) + " " + pd.name;
        }
        std::printf("%s%s.%s(%s)%s idx=%d token=%08X image=%s\n", (d.flags & 0x10) ? "static " : "", owner.c_str(),
                    d.name.c_str(), params.c_str(), (d.flags & 0x400) ? " abstract" : "", d.method_index, d.token,
                    md.imageOfType(d.declaring_type).c_str());
    }
    return 0;
}
