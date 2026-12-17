#pragma once

// Appends timestamped lines to sdmc:/switch/TrophyScout/log.txt (opened and closed for each line, so a
// crash loses nothing). Read it over USB to see why a step failed.
namespace applog {

void setPath(const char* path);
void write(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

} // namespace applog
