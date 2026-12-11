// Small AES-128 (encrypt direction only, as CTR mode needs) for Kestrel's 3DS loader. Our own straightforward
// implementation of FIPS-197; used where OpenSSL is not available (the phone/web build).
#pragma once
#include <cstdint>
#include <cstring>

namespace aes {

struct Ctx { uint8_t rk[176]; };

inline const uint8_t* sbox() {
    static uint8_t s[256]; static bool init = false;
    if (!init) {
        // build the S-box from the multiplicative inverse in GF(2^8) plus the affine map
        uint8_t p = 1, q = 1;
        do {
            p = p ^ (uint8_t)(p << 1) ^ ((p & 0x80) ? 0x1B : 0);                 // p *= 3
            q ^= q << 1; q ^= q << 2; q ^= q << 4; if (q & 0x80) q ^= 0x09;     // q /= 3
            uint8_t x = q ^ (uint8_t)((q << 1) | (q >> 7)) ^ (uint8_t)((q << 2) | (q >> 6)) ^
                        (uint8_t)((q << 3) | (q >> 5)) ^ (uint8_t)((q << 4) | (q >> 4));
            s[p] = x ^ 0x63;
        } while (p != 1);
        s[0] = 0x63; init = true;
    }
    return s;
}
inline uint8_t xt(uint8_t x) { return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1B : 0)); }

inline void init(Ctx& c, const uint8_t key[16]) {
    const uint8_t* S = sbox();
    std::memcpy(c.rk, key, 16);
    uint8_t rcon = 1;
    for (int i = 16; i < 176; i += 4) {
        uint8_t t[4] = {c.rk[i - 4], c.rk[i - 3], c.rk[i - 2], c.rk[i - 1]};
        if (i % 16 == 0) {
            uint8_t a = t[0]; t[0] = S[t[1]] ^ rcon; t[1] = S[t[2]]; t[2] = S[t[3]]; t[3] = S[a];
            rcon = xt(rcon);
        }
        for (int k = 0; k < 4; k++) c.rk[i + k] = c.rk[i - 16 + k] ^ t[k];
    }
}

inline void encrypt(const Ctx& c, const uint8_t in[16], uint8_t out[16]) {
    const uint8_t* S = sbox();
    uint8_t s[16];
    for (int i = 0; i < 16; i++) s[i] = in[i] ^ c.rk[i];
    for (int r = 1; r <= 10; r++) {
        uint8_t t[16];
        for (int i = 0; i < 16; i++) t[i] = S[s[(i + 4 * (i % 4)) % 16]];   // SubBytes + ShiftRows (column-major)
        if (r < 10)
            for (int col = 0; col < 4; col++) {
                uint8_t* a = t + 4 * col;
                uint8_t a0 = a[0], a1 = a[1], a2 = a[2], a3 = a[3], all = a0 ^ a1 ^ a2 ^ a3;
                a[0] ^= all ^ xt(a0 ^ a1); a[1] ^= all ^ xt(a1 ^ a2); a[2] ^= all ^ xt(a2 ^ a3); a[3] ^= all ^ xt(a3 ^ a0);
            }
        for (int i = 0; i < 16; i++) s[i] = t[i] ^ c.rk[16 * r + i];
    }
    std::memcpy(out, s, 16);
}

// CTR mode in place; ctr is the 128-bit big-endian counter for the first block (advanced here)
inline void ctr_xcrypt(const uint8_t key[16], uint8_t ctr[16], uint8_t* buf, size_t len) {
    Ctx c; init(c, key);
    uint8_t ks[16];
    for (size_t off = 0; off < len; off += 16) {
        encrypt(c, ctr, ks);
        size_t n = len - off < 16 ? len - off : 16;
        for (size_t i = 0; i < n; i++) buf[off + i] ^= ks[i];
        for (int i = 15; i >= 0 && ++ctr[i] == 0; i--) {}
    }
}

} // namespace aes
