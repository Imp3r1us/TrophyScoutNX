#pragma once

// AES-128 primitives the NCA reader needs. On the console: libnx (crypto_switch.cpp). On a PC: the tests'
// own AES (tests/crypto_host.cpp).
#include "types.h"

#include <cstddef>

namespace crypto {

void aesEcbDecryptBlock(const u8 key[16], const u8 in[16], u8 out[16]);

// XTS with Nintendo's tweak (sector number big-endian). key = data key (16) then tweak key (16).
void aesXtsDecrypt(const u8 key[32], u8* data, size_t size, u64 first_sector, size_t sector_size);

// CTR: `iv` is the counter of data[0]. Encrypt and decrypt are the same.
void aesCtrCrypt(const u8 key[16], const u8 iv[16], u8* data, size_t size);

} // namespace crypto
