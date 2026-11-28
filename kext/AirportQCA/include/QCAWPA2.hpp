//
//  QCAWPA2.hpp
//  AirportQCA - Kernel-space WPA2-PSK 4-way handshake supplicant & crypto.
//

#ifndef _QCA_WPA2_HPP_
#define _QCA_WPA2_HPP_

#include "qca_compat.h"

extern "C" void read_random(void *buffer, u_int numBytes);

namespace QCAWPA2 {

inline void wipe(void *p, size_t n) {
    volatile u8 *b = (volatile u8 *)p;
    while (n--) *b++ = 0;
}

inline bool equal(const u8 *a, const u8 *b, size_t n) {
    u8 d = 0;
    for (size_t i = 0; i < n; ++i) d |= a[i] ^ b[i];
    return d == 0;
}

inline u16 le16(const u8 *p) { return (u16)(p[0] | ((u16)p[1] << 8)); }
inline u16 be16(const u8 *p) { return (u16)(((u16)p[0] << 8) | p[1]); }
inline void put16(u8 *p, u16 n) { p[0] = (u8)(n >> 8); p[1] = (u8)n; }
inline u64 be64(const u8 *p) {
    u64 n = 0;
    for (unsigned i = 0; i < 8; ++i) n = (n << 8) | p[i];
    return n;
}

inline u32 rol32(u32 v, u32 bits) { return (v << bits) | (v >> (32 - bits)); }

struct SHA1Context {
    u32 state[5];
    u64 totalBytes;
    u8 buffer[64];
    size_t bufferUsed;

    void init() {
        state[0] = 0x67452301u;
        state[1] = 0xefcdab89u;
        state[2] = 0x98badcfeu;
        state[3] = 0x10325476u;
        state[4] = 0xc3d2e1f0u;
        totalBytes = 0;
        bufferUsed = 0;
    }

    void compress(const u8 *block) {
        u32 w[80];
        for (int i = 0; i < 16; ++i) {
            w[i] = ((u32)block[i * 4] << 24) | ((u32)block[i * 4 + 1] << 16) |
                   ((u32)block[i * 4 + 2] << 8) | (u32)block[i * 4 + 3];
        }
        for (int i = 16; i < 80; ++i) {
            w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        }
        u32 a = state[0], b = state[1], c = state[2], d = state[3], e = state[4];
        for (int i = 0; i < 80; ++i) {
            u32 f, k;
            if (i < 20) {
                f = (b & c) | ((~b) & d);
                k = 0x5a827999u;
            } else if (i < 40) {
                f = b ^ c ^ d;
                k = 0x6ed9eba1u;
            } else if (i < 60) {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8f1bbcdcu;
            } else {
                f = b ^ c ^ d;
                k = 0xca62c1d6u;
            }
            u32 temp = rol32(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rol32(b, 30); b = a; a = temp;
        }
        state[0] += a; state[1] += b; state[2] += c; state[3] += d; state[4] += e;
        wipe(w, sizeof(w));
    }

    void update(const u8 *data, size_t len) {
        totalBytes += len;
        while (len > 0) {
            size_t room = 64 - bufferUsed;
            size_t copy = len < room ? len : room;
            memcpy(buffer + bufferUsed, data, copy);
            bufferUsed += copy;
            data += copy;
            len -= copy;
            if (bufferUsed == 64) {
                compress(buffer);
                bufferUsed = 0;
            }
        }
    }

    void finish(u8 digest[20]) {
        u64 totalBits = totalBytes * 8;
        u8 pad = 0x80;
        update(&pad, 1);
        pad = 0x00;
        while (bufferUsed != 56) update(&pad, 1);
        u8 lenBytes[8];
        for (int i = 0; i < 8; ++i) lenBytes[7 - i] = (u8)(totalBits >> (i * 8));
        update(lenBytes, 8);
        for (int i = 0; i < 5; ++i) {
            digest[i * 4 + 0] = (u8)(state[i] >> 24);
            digest[i * 4 + 1] = (u8)(state[i] >> 16);
            digest[i * 4 + 2] = (u8)(state[i] >> 8);
            digest[i * 4 + 3] = (u8)state[i];
        }
        wipe(buffer, sizeof(buffer));
        wipe(state, sizeof(state));
    }
};

struct KernelCrypto {
    static bool random(u8 *out, size_t len) {
        if (!out || !len) return false;
        read_random(out, (u_int)len);
        return true;
    }

    static bool hmac(const u8 *key, size_t keyLen, const u8 *msg, size_t msgLen, u8 digest[20]) {
        u8 keyBlock[64] = {};
        if (keyLen > 64) {
            SHA1Context ctx;
            ctx.init();
            ctx.update(key, keyLen);
            ctx.finish(keyBlock);
        } else {
            memcpy(keyBlock, key, keyLen);
        }
        u8 ipad[64], opad[64];
        for (int i = 0; i < 64; ++i) {
            ipad[i] = (u8)(keyBlock[i] ^ 0x36);
            opad[i] = (u8)(keyBlock[i] ^ 0x5c);
        }
        u8 inner[20];
        SHA1Context ctx;
        ctx.init();
        ctx.update(ipad, 64);
        ctx.update(msg, msgLen);
        ctx.finish(inner);

        ctx.init();
        ctx.update(opad, 64);
        ctx.update(inner, 20);
        ctx.finish(digest);

        wipe(keyBlock, sizeof(keyBlock));
        wipe(ipad, sizeof(ipad));
        wipe(opad, sizeof(opad));
        wipe(inner, sizeof(inner));
        return true;
    }

    static u8 xtime(u8 x) { return (u8)((x << 1) ^ ((x & 0x80) ? 0x1b : 0x00)); }
    static u8 mul(u8 a, u8 b) {
        u8 res = 0;
        for (int i = 0; i < 8; ++i) {
            if (b & 1) res ^= a;
            a = xtime(a);
            b >>= 1;
        }
        return res;
    }

    static bool decrypt(const u8 key[16], const u8 in[16], u8 out[16]) {
        static const u8 sbox[256] = {
            0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
            0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
            0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
            0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
            0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
            0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
            0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
            0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
            0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
            0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
            0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
            0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
            0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
            0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
            0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
            0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
        };
        static const u8 rsbox[256] = {
            0x52,0x09,0x6a,0xd5,0x30,0x36,0xa5,0x38,0xbf,0x40,0xa3,0x9e,0x81,0xf3,0xd7,0xfb,
            0x7c,0xe3,0x39,0x82,0x9b,0x2f,0xff,0x87,0x34,0x8e,0x43,0x44,0xc4,0xde,0xe9,0xcb,
            0x54,0x7b,0x94,0x32,0xa6,0xc2,0x23,0x3d,0xee,0x4c,0x95,0x0b,0x42,0xfa,0xc3,0x4e,
            0x08,0x2e,0xa1,0x66,0x28,0xd9,0x24,0xb2,0x76,0x5b,0xa2,0x49,0x6d,0x8b,0xd1,0x25,
            0x72,0xf8,0xf6,0x64,0x86,0x68,0x98,0x16,0xd4,0xa4,0x5c,0xcc,0x5d,0x65,0xb6,0x92,
            0x6c,0x70,0x48,0x50,0xfd,0xed,0xb9,0xda,0x5e,0x15,0x46,0x57,0xa7,0x8d,0x9d,0x84,
            0x90,0xd8,0xab,0x00,0x8c,0xbc,0xd3,0x0a,0xf7,0xe4,0x58,0x05,0xb8,0xb3,0x45,0x06,
            0xd0,0x2c,0x1e,0x8f,0xca,0x3f,0x0f,0x02,0xc1,0xaf,0xbd,0x03,0x01,0x13,0x8a,0x6b,
            0x3a,0x91,0x11,0x41,0x4f,0x67,0xdc,0xea,0x97,0xf2,0xcf,0xce,0xf0,0xb4,0xe6,0x73,
            0x96,0xac,0x74,0x22,0xe7,0xad,0x35,0x85,0xe2,0xf9,0x37,0xe8,0x1c,0x75,0xdf,0x6e,
            0x47,0xf1,0x1a,0x71,0x1d,0x29,0xc5,0x89,0x6f,0xb7,0x62,0x0e,0xaa,0x18,0xbe,0x1b,
            0xfc,0x56,0x3e,0x4b,0xc6,0xd2,0x79,0x20,0x9a,0xdb,0xc0,0xfe,0x78,0xcd,0x5a,0xf4,
            0x1f,0xdd,0xa8,0x33,0x88,0x07,0xc7,0x31,0xb1,0x12,0x10,0x59,0x27,0x80,0xec,0x5f,
            0x60,0x51,0x7f,0xa9,0x19,0xb5,0x4a,0x0d,0x2d,0xe5,0x7a,0x9f,0x93,0xc9,0x9c,0xef,
            0xa0,0xe0,0x3b,0x4d,0xae,0x2a,0xf5,0xb0,0xc8,0xeb,0xbb,0x3c,0x83,0x53,0x99,0x61,
            0x17,0x2b,0x04,0x7e,0xba,0x77,0xd6,0x26,0xe1,0x69,0x14,0x63,0x55,0x21,0x0c,0x7d
        };
        static const u8 rcon[11] = {0x00,0x01,0x02,0x04,0x08,0x10,0x20,0x40,0x80,0x1b,0x36};

        u8 rk[176];
        memcpy(rk, key, 16);
        for (int i = 4; i < 44; ++i) {
            u8 t[4];
            memcpy(t, &rk[(i - 1) * 4], 4);
            if ((i % 4) == 0) {
                u8 tmp = t[0];
                t[0] = sbox[t[1]] ^ rcon[i / 4];
                t[1] = sbox[t[2]];
                t[2] = sbox[t[3]];
                t[3] = sbox[tmp];
            }
            for (int j = 0; j < 4; ++j) rk[i * 4 + j] = rk[(i - 4) * 4 + j] ^ t[j];
        }

        u8 s[16];
        memcpy(s, in, 16);
        auto addKey = [&](int round) {
            for (int i = 0; i < 16; ++i) s[i] ^= rk[round * 16 + i];
        };
        auto invShiftRows = [&]() {
            u8 t;
            t = s[13]; s[13] = s[9]; s[9] = s[5]; s[5] = s[1]; s[1] = t;
            t = s[2]; s[2] = s[10]; s[10] = t; t = s[6]; s[6] = s[14]; s[14] = t;
            t = s[3]; s[3] = s[7]; s[7] = s[11]; s[11] = s[15]; s[15] = t;
        };
        auto invSubBytes = [&]() {
            for (int i = 0; i < 16; ++i) s[i] = rsbox[s[i]];
        };
        auto invMixCols = [&]() {
            for (int c = 0; c < 4; ++c) {
                int i = c * 4;
                u8 a0 = s[i], a1 = s[i + 1], a2 = s[i + 2], a3 = s[i + 3];
                s[i + 0] = mul(a0, 14) ^ mul(a1, 11) ^ mul(a2, 13) ^ mul(a3, 9);
                s[i + 1] = mul(a0, 9)  ^ mul(a1, 14) ^ mul(a2, 11) ^ mul(a3, 13);
                s[i + 2] = mul(a0, 13) ^ mul(a1, 9)  ^ mul(a2, 14) ^ mul(a3, 11);
                s[i + 3] = mul(a0, 11) ^ mul(a1, 13) ^ mul(a2, 9)  ^ mul(a3, 14);
            }
        };

        addKey(10);
        for (int round = 9; round >= 1; --round) {
            invShiftRows();
            invSubBytes();
            addKey(round);
            invMixCols();
        }
        invShiftRows();
        invSubBytes();
        addKey(0);
        memcpy(out, s, 16);
        wipe(rk, sizeof(rk));
        wipe(s, sizeof(s));
        return true;
    }
};

static constexpr u8 stationRSN[] = {48,20,1,0,0,15,172,4,1,0,0,15,172,4,1,0,0,15,172,2,0,0};
static constexpr u8 stationRSNTKIP[] = {48,20,1,0,0,15,172,2,1,0,0,15,172,4,1,0,0,15,172,2,0,0};
static constexpr u8 cipherTKIP = 2, cipherCCMP = 4;

inline bool suite(const u8 *p, u8 type) { return !p[0] && p[1] == 15 && p[2] == 172 && p[3] == type; }

inline u8 wpa2GroupCipher(const u8 *ie, size_t n) {
    if (!ie || n < 8 || n > 257 || ie[0] != 48 || (size_t)ie[1] + 2 != n || le16(ie + 2) != 1) return 0;
    if (suite(ie + 4, cipherTKIP)) return cipherTKIP;
    if (suite(ie + 4, cipherCCMP)) return cipherCCMP;
    return 0;
}

inline const u8 *stationRSNForGroup(u8 group, size_t &n) {
    if (group == cipherCCMP) { n = sizeof(stationRSN); return stationRSN; }
    if (group == cipherTKIP) { n = sizeof(stationRSNTKIP); return stationRSNTKIP; }
    n = 0;
    return nullptr;
}

inline bool supportsWPA2(const u8 *ie, size_t n) {
    if (n < 20 || n > 257 || !wpa2GroupCipher(ie, n)) return false;
    size_t p = 8; bool pair = false, psk = false;
    for (unsigned section = 0; section < 2; ++section) {
        if (n - p < 2) return false;
        unsigned count = le16(ie + p); p += 2;
        if (!count || count > (n - p) / 4) return false;
        for (unsigned i = 0; i < count; ++i, p += 4) {
            if (suite(ie + p, section ? 2 : 4)) {
                if (section) psk = true; else pair = true;
            }
        }
    }
    if (n > p) {
        if (n - p < 2) return false;
        u16 caps = le16(ie + p); p += 2;
        if (caps & ((1u << 6) | (1u << 9) | (1u << 13))) return false;
    }
    if (n > p) {
        if (n - p < 2) return false;
        unsigned count = le16(ie + p); p += 2;
        if (count > (n - p) / 16) return false;
        p += 16 * count;
    }
    if (n > p) {
        if (n - p != 4) return false;
        p += 4;
    }
    return p == n && pair && psk;
}

class Supplicant {
    u8 pmk[32]{}, ptk[48]{}, snonce[32]{}, anonce[32]{}, local[6]{}, ap[6]{};
    u8 apRSN[257]{}, savedM3[512]{}, m2[160]{}, m4[128]{};
    u8 scratchCheck[512]{}, scratchPlain[384]{};
    size_t rsnLength = 0, savedLength = 0, m2Length = 0, m4Length = 0;
    u64 replay1 = 0, replay3 = 0;
    unsigned state = 0;
    u8 establishedPTK[48]{}, establishedANonce[32]{}, establishedSNonce[32]{}, currentGTK[32]{};
    u8 savedGroup[512]{}, groupAck[128]{};
    size_t savedGroupLength = 0, groupAckLength = 0;
    u64 groupReplay = 0;
    u8 currentGTKIndex = 0, groupCipher = 0;
    bool pairRekey = false;

    bool derive() {
        static constexpr char label[] = "Pairwise key expansion";
        u8 input[sizeof(label) + 76 + 1]{}, digest[20]{};
        memcpy(input, label, sizeof(label));
        size_t at = sizeof(label);
        auto less = [](const u8 *a, const u8 *b, size_t n) {
            for (size_t i = 0; i < n; ++i) {
                if (a[i] != b[i]) return a[i] < b[i];
            }
            return false;
        };
        bool swap = less(local, ap, 6);
        memcpy(input + at, swap ? local : ap, 6);
        memcpy(input + at + 6, swap ? ap : local, 6);
        at += 12;
        swap = less(snonce, anonce, 32);
        memcpy(input + at, swap ? snonce : anonce, 32);
        memcpy(input + at + 32, swap ? anonce : snonce, 32);
        for (unsigned block = 0; block < 3; ++block) {
            input[sizeof(input) - 1] = (u8)block;
            if (!KernelCrypto::hmac(pmk, 32, input, sizeof(input), digest)) {
                wipe(input, sizeof(input)); wipe(digest, sizeof(digest));
                return false;
            }
            memcpy(ptk + 20 * block, digest, block == 2 ? 8 : 20);
        }
        wipe(input, sizeof(input)); wipe(digest, sizeof(digest));
        return true;
    }

    bool mic(u8 *p, size_t n) {
        u8 digest[20]{};
        bool ok = KernelCrypto::hmac(ptk, 16, p, n, digest);
        if (ok) memcpy(p + 81, digest, 16);
        wipe(digest, 20);
        return ok;
    }

    size_t response(u8 *frame, const u8 *request, bool second, bool group = false) {
        size_t rsnBytes = 0;
        const u8 *rsn = stationRSNForGroup(groupCipher, rsnBytes);
        if (second && !rsn) return 0;
        size_t n = 99 + (second ? rsnBytes : 0);
        wipe(frame, n + 14);
        memcpy(frame, ap, 6);
        memcpy(frame + 6, local, 6);
        frame[12] = 0x88; frame[13] = 0x8e;
        u8 *p = frame + 14;
        p[0] = request[0]; p[1] = 3;
        put16(p + 2, (u16)(n - 4));
        p[4] = 2;
        put16(p + 5, second ? 0x010a : (group ? 0x0302 : 0x030a));
        memcpy(p + 9, request + 9, 8);
        if (second) {
            memcpy(p + 17, snonce, 32);
            put16(p + 97, (u16)rsnBytes);
            memcpy(p + 99, rsn, rsnBytes);
        }
        return mic(p, n) ? n + 14 : 0;
    }

    bool unwrap(const u8 *in, size_t n, u8 *out) {
        if (n < 24 || n > 392 || (n % 8)) return false;
        u8 a[8], b[16], dec[16];
        memcpy(a, in, 8);
        memcpy(out, in + 8, n - 8);
        size_t blocks = n / 8 - 1;
        bool ok = true;
        for (int j = 5; j >= 0 && ok; --j) {
            for (size_t i = blocks; i > 0; --i) {
                memcpy(b, a, 8);
                u64 t = blocks * (unsigned)j + i;
                for (unsigned k = 0; k < 8; ++k) b[7 - k] ^= (u8)(t >> (8 * k));
                memcpy(b + 8, out + 8 * (i - 1), 8);
                if (!KernelCrypto::decrypt(ptk + 16, b, dec)) { ok = false; break; }
                memcpy(a, dec, 8);
                memcpy(out + 8 * (i - 1), dec + 8, 8);
            }
        }
        for (u8 c : a) if (c != 0xa6) ok = false;
        wipe(a, 8); wipe(b, 16); wipe(dec, 16);
        if (!ok) wipe(out, n - 8);
        return ok;
    }

public:
    enum Result { Ignore, Reply, Keys, Fatal, GroupKeys, PairKeys };
    static constexpr size_t keyPayloadLength = 56;
    u8 output[160]{}, keys[keyPayloadLength]{};
    size_t outputLength = 0;
    const char *error = "none";

    ~Supplicant() { reset(); }
    void reset() { wipe(this, sizeof(*this)); error = "none"; }

    bool begin(const u8 *master, const u8 *station, const u8 *bssid, const u8 *rsn, size_t n) {
        reset();
        if (!supportsWPA2(rsn, n)) return false;
        u8 nonce[32];
        if (!KernelCrypto::random(nonce, sizeof(nonce))) return false;
        groupCipher = wpa2GroupCipher(rsn, n);
        memcpy(pmk, master, 32);
        memcpy(snonce, nonce, 32);
        wipe(nonce, sizeof(nonce));
        memcpy(local, station, 6);
        memcpy(ap, bssid, 6);
        memcpy(apRSN, rsn, n);
        rsnLength = n;
        state = 1;
        return true;
    }

    Result fail(const char *reason) { error = reason; return Fatal; }

    Result receive(const u8 *frame, size_t length) {
        outputLength = 0;
        if (!state || length < 113 || length > 512 ||
            !equal(frame, local, 6) || !equal(frame + 6, ap, 6) ||
            frame[12] != 0x88 || frame[13] != 0x8e)
            return Ignore;
        const u8 *p = frame + 14;
        size_t n = (size_t)be16(p + 2) + 4;
        if ((p[0] != 1 && p[0] != 2) || p[1] != 3 || p[4] != 2 || n < 99 ||
            n > length - 14 || (size_t)be16(p + 97) + 99 != n)
            return Ignore;
        u16 info = be16(p + 5);
        u64 replay = be64(p + 9);
        if (info == 0x008a) {
            if (be16(p + 7) != 16) return Ignore;
            u8 nz = 0;
            for (unsigned i = 0; i < 32; ++i) nz |= p[17 + i];
            if (!nz) return Ignore;
            if (state >= 3) {
                if (replay <= replay3 || replay <= groupReplay || equal(p + 17, anonce, 32)) return Ignore;
                if (!KernelCrypto::random(snonce, 32)) return fail("rekey-nonce");
                memcpy(anonce, p + 17, 32);
                if (!derive()) return fail("rekey-derive");
                pairRekey = true;
                state = 2;
            }
            if (state == 2 && (replay < replay1 || !equal(p + 17, anonce, 32))) return Ignore;
            if (state == 1) {
                memcpy(anonce, p + 17, 32);
                if (!derive()) return fail("ptk-derive");
            }
            replay1 = replay;
            m2Length = response(m2, p, true);
            if (!m2Length) return fail("m2-mic");
            memcpy(output, m2, m2Length);
            outputLength = m2Length;
            state = 2;
            return Reply;
        }
        if (state >= 3 && info == 0x1382) {
            if (replay < groupReplay || replay <= replay3) return Ignore;
            if (replay == groupReplay) {
                if (n != savedGroupLength || !equal(p, savedGroup, n)) return Ignore;
                memcpy(output, groupAck, groupAckLength);
                outputLength = groupAckLength;
                return Reply;
            }
            u8 candidate[keyPayloadLength]{};
            memcpy(scratchCheck, p, n); wipe(scratchCheck + 81, 16);
            bool verified = mic(scratchCheck, n) && equal(scratchCheck + 81, p + 81, 16);
            wipe(scratchCheck, sizeof(scratchCheck));
            if (!verified) return Ignore;
            size_t encrypted = be16(p + 97);
            if (!unwrap(p + 99, encrypted, scratchPlain)) { wipe(scratchPlain, sizeof(scratchPlain)); return fail("gtk-unwrap"); }
            size_t bytes = encrypted - 8, at = 0;
            bool haveGTK = false, valid = true;
            memcpy(candidate + 50, p + 65, 6);
            candidate[48] = groupCipher;
            while (at < bytes) {
                if (scratchPlain[at] == 221 && (at + 1 == bytes || scratchPlain[at + 1] == 0)) {
                    for (size_t j = at + 1; j < bytes; ++j) if (scratchPlain[j]) valid = false;
                    break;
                }
                if (bytes - at < 2 || (size_t)scratchPlain[at + 1] + 2 > bytes - at) { valid = false; break; }
                size_t len = (size_t)scratchPlain[at + 1] + 2;
                if (scratchPlain[at] == 48 && (len != rsnLength || !equal(scratchPlain + at, apRSN, len))) valid = false;
                if (scratchPlain[at] == 221 && len >= 6 && suite(scratchPlain + at + 2, 1)) {
                    const size_t gtkBytes = groupCipher == cipherTKIP ? 32 : 16;
                    if (haveGTK || len != 8 + gtkBytes || (scratchPlain[at + 6] & 0xf8) || scratchPlain[at + 7]) valid = false;
                    else { candidate[49] = scratchPlain[at + 6] & 3; memcpy(candidate + 16, scratchPlain + at + 8, gtkBytes); }
                    haveGTK = true;
                }
                at += len;
            }
            if (!valid || !haveGTK) { wipe(candidate, sizeof(candidate)); wipe(scratchPlain, sizeof(scratchPlain)); return fail("gtk-kde"); }
            const size_t gtkBytes = groupCipher == cipherTKIP ? 32 : 16;
            const bool sameKey = equal(currentGTK, candidate + 16, gtkBytes);
            if (sameKey && currentGTKIndex != candidate[49]) { wipe(candidate, sizeof(candidate)); wipe(scratchPlain, sizeof(scratchPlain)); return fail("gtk-reuse"); }
            groupAckLength = response(groupAck, p, false, true);
            if (!groupAckLength) { wipe(candidate, sizeof(candidate)); wipe(scratchPlain, sizeof(scratchPlain)); return fail("gtk-ack-mic"); }
            memcpy(savedGroup, p, n); savedGroupLength = n; groupReplay = replay;
            memcpy(output, groupAck, groupAckLength); outputLength = groupAckLength;
            if (!sameKey) {
                memcpy(keys, candidate, keyPayloadLength);
                memcpy(currentGTK, candidate + 16, gtkBytes);
                currentGTKIndex = candidate[49];
            }
            wipe(candidate, sizeof(candidate)); wipe(scratchPlain, sizeof(scratchPlain));
            return sameKey ? Reply : GroupKeys;
        }
        if (info != 0x13ca) return Ignore;
        if (state < 2 || be16(p + 7) != 16 || !equal(p + 17, anonce, 32)) return Ignore;
        if (state >= 3) {
            if (replay == replay3 && n == savedLength && equal(p, savedM3, n)) {
                memcpy(output, m4, m4Length); outputLength = m4Length; return Reply;
            }
            if (replay > replay3 && n == savedLength && equal(p + 65, savedM3 + 65, 8) && equal(p + 97, savedM3 + 97, n - 97)) {
                memcpy(scratchCheck, p, n); wipe(scratchCheck + 81, 16);
                bool verified = mic(scratchCheck, n) && equal(scratchCheck + 81, p + 81, 16);
                wipe(scratchCheck, sizeof(scratchCheck));
                if (verified) {
                    m4Length = response(m4, p, false);
                    if (!m4Length) return fail("m4-retry-mic");
                    replay3 = replay; memcpy(savedM3, p, n); memcpy(output, m4, m4Length); outputLength = m4Length;
                    return Reply;
                }
            }
            return Ignore;
        }
        if (replay <= replay1) return Ignore;
        memcpy(scratchCheck, p, n); wipe(scratchCheck + 81, 16);
        if (!mic(scratchCheck, n)) { wipe(scratchCheck, sizeof(scratchCheck)); return fail("m3-hmac"); }
        bool verified = equal(scratchCheck + 81, p + 81, 16);
        wipe(scratchCheck, sizeof(scratchCheck));
        if (!verified) return pairRekey ? Ignore : fail("m3-bad-mic");
        size_t encrypted = be16(p + 97);
        if (!unwrap(p + 99, encrypted, scratchPlain)) { wipe(scratchPlain, sizeof(scratchPlain)); return fail("m3-unwrap"); }
        size_t bytes = encrypted - 8, at = 0;
        bool haveRSN = false, haveGTK = false, valid = true;
        u8 candidate[keyPayloadLength]{};
        memcpy(candidate, ptk + 32, 16);
        memcpy(candidate + 50, p + 65, 6);
        candidate[48] = groupCipher;
        while (at < bytes) {
            if (scratchPlain[at] == 221 && (at + 1 == bytes || scratchPlain[at + 1] == 0)) {
                for (size_t j = at + 1; j < bytes; ++j) if (scratchPlain[j]) valid = false;
                break;
            }
            if (bytes - at < 2 || (size_t)scratchPlain[at + 1] + 2 > bytes - at) { valid = false; break; }
            size_t len = (size_t)scratchPlain[at + 1] + 2;
            if (scratchPlain[at] == 48) {
                if (haveRSN || len != rsnLength || !equal(scratchPlain + at, apRSN, len)) valid = false;
                haveRSN = true;
            }
            if (scratchPlain[at] == 221 && len >= 6 && suite(scratchPlain + at + 2, 1)) {
                const size_t gtkBytes = groupCipher == cipherTKIP ? 32 : 16;
                if (haveGTK || len != 8 + gtkBytes || (scratchPlain[at + 6] & 0xf8) || scratchPlain[at + 7]) valid = false;
                else { candidate[49] = scratchPlain[at + 6] & 3; memcpy(candidate + 16, scratchPlain + at + 8, gtkBytes); }
                haveGTK = true;
            }
            at += len;
        }
        if (!valid || !haveRSN || !haveGTK) { wipe(candidate, sizeof(candidate)); wipe(scratchPlain, sizeof(scratchPlain)); return fail("m3-kde"); }
        memcpy(keys, candidate, sizeof(keys));
        wipe(candidate, sizeof(candidate)); wipe(scratchPlain, sizeof(scratchPlain));
        m4Length = response(m4, p, false);
        if (!m4Length) return fail("m4-mic");
        memcpy(savedM3, p, n); savedLength = n; replay3 = replay; state = 3;
        const bool wasRekey = pairRekey;
        memcpy(establishedPTK, ptk, 48); memcpy(establishedANonce, anonce, 32); memcpy(establishedSNonce, snonce, 32);
        memcpy(currentGTK, keys + 16, groupCipher == cipherTKIP ? 32 : 16);
        currentGTKIndex = keys[49];
        pairRekey = false;
        memcpy(output, m4, m4Length); outputLength = m4Length;
        return wasRekey ? PairKeys : Keys;
    }
};

} // namespace QCAWPA2

#endif /* _QCA_WPA2_HPP_ */
