// AES-128 for the PC tests (the console uses libnx). Plain table-free implementation, checked against
// FIPS-197 in host_test.cpp. Encrypt helpers are only for building test NCAs.
#include "crypto.h"

#include <cstring>

namespace {

u8 xtime(u8 x) { return static_cast<u8>((x << 1) ^ ((x & 0x80) ? 0x1B : 0)); }

u8 gmul(u8 a, u8 b) {
    u8 p = 0;
    while (b) {
        if (b & 1) p ^= a;
        a = xtime(a);
        b >>= 1;
    }
    return p;
}

struct Tables {
    u8 sbox[256];
    u8 inv[256];
    Tables() {
        // S-box from the multiplicative inverse and the affine transform.
        for (int i = 0; i < 256; ++i) {
            u8 x = 0;
            if (i) {
                for (int j = 1; j < 256; ++j) {
                    if (gmul(static_cast<u8>(i), static_cast<u8>(j)) == 1) {
                        x = static_cast<u8>(j);
                        break;
                    }
                }
            }
            u8 s = x;
            for (int r = 1; r <= 4; ++r) s ^= static_cast<u8>((x << r) | (x >> (8 - r)));
            s ^= 0x63;
            sbox[i] = s;
            inv[s] = static_cast<u8>(i);
        }
    }
};

const Tables& T() {
    static Tables t;
    return t;
}

void expandKey(const u8 key[16], u8 rk[176]) {
    std::memcpy(rk, key, 16);
    u8 rcon = 1;
    for (int i = 16; i < 176; i += 4) {
        u8 t[4];
        std::memcpy(t, rk + i - 4, 4);
        if (i % 16 == 0) {
            const u8 tmp = t[0];
            t[0] = static_cast<u8>(T().sbox[t[1]] ^ rcon);
            t[1] = T().sbox[t[2]];
            t[2] = T().sbox[t[3]];
            t[3] = T().sbox[tmp];
            rcon = xtime(rcon);
        }
        for (int j = 0; j < 4; ++j) rk[i + j] = static_cast<u8>(rk[i - 16 + j] ^ t[j]);
    }
}

void addRoundKey(u8 s[16], const u8* rk) {
    for (int i = 0; i < 16; ++i) s[i] ^= rk[i];
}

void encryptBlock(const u8 rk[176], u8 s[16]) {
    addRoundKey(s, rk);
    for (int round = 1; round <= 10; ++round) {
        for (int i = 0; i < 16; ++i) s[i] = T().sbox[s[i]];
        u8 t[16];
        for (int c = 0; c < 4; ++c) {
            for (int r = 0; r < 4; ++r) t[c * 4 + r] = s[((c + r) % 4) * 4 + r];   // ShiftRows
        }
        if (round != 10) {
            for (int c = 0; c < 4; ++c) {
                u8* col = t + c * 4;
                const u8 a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
                col[0] = static_cast<u8>(gmul(a0, 2) ^ gmul(a1, 3) ^ a2 ^ a3);
                col[1] = static_cast<u8>(a0 ^ gmul(a1, 2) ^ gmul(a2, 3) ^ a3);
                col[2] = static_cast<u8>(a0 ^ a1 ^ gmul(a2, 2) ^ gmul(a3, 3));
                col[3] = static_cast<u8>(gmul(a0, 3) ^ a1 ^ a2 ^ gmul(a3, 2));
            }
        }
        std::memcpy(s, t, 16);
        addRoundKey(s, rk + round * 16);
    }
}

void decryptBlock(const u8 rk[176], u8 s[16]) {
    addRoundKey(s, rk + 160);
    for (int round = 9; round >= 0; --round) {
        u8 t[16];
        for (int c = 0; c < 4; ++c) {
            for (int r = 0; r < 4; ++r) t[((c + r) % 4) * 4 + r] = s[c * 4 + r];   // InvShiftRows
        }
        for (int i = 0; i < 16; ++i) t[i] = T().inv[t[i]];
        addRoundKey(t, rk + round * 16);
        if (round != 0) {
            for (int c = 0; c < 4; ++c) {
                u8* col = t + c * 4;
                const u8 a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
                col[0] = static_cast<u8>(gmul(a0, 14) ^ gmul(a1, 11) ^ gmul(a2, 13) ^ gmul(a3, 9));
                col[1] = static_cast<u8>(gmul(a0, 9) ^ gmul(a1, 14) ^ gmul(a2, 11) ^ gmul(a3, 13));
                col[2] = static_cast<u8>(gmul(a0, 13) ^ gmul(a1, 9) ^ gmul(a2, 14) ^ gmul(a3, 11));
                col[3] = static_cast<u8>(gmul(a0, 11) ^ gmul(a1, 13) ^ gmul(a2, 9) ^ gmul(a3, 14));
            }
        }
        std::memcpy(s, t, 16);
    }
}

void xts(const u8 key[32], u8* data, size_t size, u64 first_sector, size_t sector_size, bool enc) {
    u8 rk1[176], rk2[176];
    expandKey(key, rk1);
    expandKey(key + 16, rk2);
    for (size_t off = 0; off < size; off += sector_size) {
        u8 tweak[16] = {};
        u64 sector = first_sector + off / sector_size;
        for (int i = 15; i >= 0 && sector; --i) {   // Nintendo: big-endian sector number
            tweak[i] = static_cast<u8>(sector & 0xFF);
            sector >>= 8;
        }
        encryptBlock(rk2, tweak);
        for (size_t b = 0; b < sector_size; b += 16) {
            u8* blk = data + off + b;
            for (int i = 0; i < 16; ++i) blk[i] ^= tweak[i];
            if (enc) encryptBlock(rk1, blk);
            else decryptBlock(rk1, blk);
            for (int i = 0; i < 16; ++i) blk[i] ^= tweak[i];
            const u8 carry = tweak[15] >> 7;   // multiply by x in GF(2^128), little-endian
            for (int i = 15; i > 0; --i) tweak[i] = static_cast<u8>((tweak[i] << 1) | (tweak[i - 1] >> 7));
            tweak[0] = static_cast<u8>(tweak[0] << 1);
            if (carry) tweak[0] ^= 0x87;
        }
    }
}

} // namespace

namespace crypto {

void aesEcbDecryptBlock(const u8 key[16], const u8 in[16], u8 out[16]) {
    u8 rk[176];
    expandKey(key, rk);
    std::memcpy(out, in, 16);
    decryptBlock(rk, out);
}

void aesEcbEncryptBlock(const u8 key[16], const u8 in[16], u8 out[16]) {
    u8 rk[176];
    expandKey(key, rk);
    std::memcpy(out, in, 16);
    encryptBlock(rk, out);
}

void aesXtsDecrypt(const u8 key[32], u8* data, size_t size, u64 first_sector, size_t sector_size) {
    xts(key, data, size, first_sector, sector_size, false);
}

void aesXtsEncrypt(const u8 key[32], u8* data, size_t size, u64 first_sector, size_t sector_size) {
    xts(key, data, size, first_sector, sector_size, true);
}

void aesCtrCrypt(const u8 key[16], const u8 iv[16], u8* data, size_t size) {
    u8 rk[176];
    expandKey(key, rk);
    u8 ctr[16];
    std::memcpy(ctr, iv, 16);
    for (size_t off = 0; off < size; off += 16) {
        u8 ks[16];
        std::memcpy(ks, ctr, 16);
        encryptBlock(rk, ks);
        for (size_t i = 0; i < 16 && off + i < size; ++i) data[off + i] ^= ks[i];
        for (int i = 15; i >= 0; --i) {
            if (++ctr[i] != 0) break;
        }
    }
}

} // namespace crypto
