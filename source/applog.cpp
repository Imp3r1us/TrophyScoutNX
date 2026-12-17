#include "applog.h"

#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <string>

namespace applog {

namespace {
std::string g_path;
}

void setPath(const char* path) {
    g_path = path ? path : "";
}

void write(const char* fmt, ...) {
    if (g_path.empty()) return;
    FILE* fp = std::fopen(g_path.c_str(), "ab");
    if (!fp) return;

    const std::time_t now = std::time(nullptr);
    char stamp[32] = "";
    if (const std::tm* t = std::localtime(&now)) std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", t);
    std::fprintf(fp, "[%s] ", stamp);

    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(fp, fmt, ap);
    va_end(ap);
    std::fputc('\n', fp);
    std::fclose(fp);
}

} // namespace applog
