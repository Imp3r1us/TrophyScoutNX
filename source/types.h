#pragma once

// libnx integer types on the console; plain typedefs on a PC, so the NSO parser, the scanner and the
// analyzer can be built and tested there (tests/host_test.cpp).
#ifdef __SWITCH__
#include <switch.h>
#else
#include <cstdint>
typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t  s32;
typedef int64_t  s64;
#endif
