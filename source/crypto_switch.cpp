#include "crypto.h"

#include <switch.h>

namespace crypto {

void aesEcbDecryptBlock(const u8 key[16], const u8 in[16], u8 out[16]) {
    Aes128Context ctx;
    aes128ContextCreate(&ctx, key, false);
    aes128DecryptBlock(&ctx, out, in);
}

void aesXtsDecrypt(const u8 key[32], u8* data, size_t size, u64 first_sector, size_t sector_size) {
    Aes128XtsContext ctx;
    aes128XtsContextCreate(&ctx, key, key + 16, false);
    for (size_t off = 0; off < size; off += sector_size) {
        aes128XtsContextResetSector(&ctx, first_sector + off / sector_size, true);
        aes128XtsDecrypt(&ctx, data + off, data + off, sector_size);
    }
}

void aesCtrCrypt(const u8 key[16], const u8 iv[16], u8* data, size_t size) {
    Aes128CtrContext ctx;
    aes128CtrContextCreate(&ctx, key, iv);
    aes128CtrCrypt(&ctx, data, data, size);
}

} // namespace crypto
