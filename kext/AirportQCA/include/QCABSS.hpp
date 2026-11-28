//
//  QCABSS.hpp
//  AirportQCA - 802.11 BSS cache, IE parser, and STA Auth/Assoc builders.
//

#ifndef _QCA_BSS_HPP_
#define _QCA_BSS_HPP_

#include "qca_compat.h"
#include "QCAWPA2.hpp"

namespace QCABss {

static constexpr u32 kMaxBssEntries = 64;
static constexpr u32 kMaxBeaconFrame = 1024;

struct Entry {
    bool valid;
    bool htPresent;
    bool htOperation;
    bool vhtPresent;
    bool vhtOperation;
    bool wmmPresent;
    bool wmmVendor;
    bool privacy;
    bool rsnPresent;
    bool wpaPresent;

    u8 bssid[6];
    u8 ssid[32];
    u8 ssidLength;
    u8 rxChannel;
    u8 advertisedChannel;
    u8 wmmCount;

    int32_t rssi;
    int32_t noise;
    u32 snr;
    u32 seen;
    u16 capabilities;
    u16 beaconInterval;
    u8 dtimPeriod;

    u8 rates[32];
    u8 rateCount;
    u8 rsn[257];
    u16 rsnLength;

    u8 ht[26];
    u8 htOp[22];
    u8 vht[12];
    u8 vhtOp[5];
    u8 wmm[16];

    u8 lastBeacon[kMaxBeaconFrame];
    u32 lastBeaconLength;
};

struct Cache {
    Entry entries[kMaxBssEntries];
    u32 count;
};

inline u16 le16(const u8 *p) { return (u16)(p[0] | ((u16)p[1] << 8)); }
inline u32 le32(const u8 *p) {
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}
inline void putLe16(u8 *p, u16 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }

inline bool validEdca(const u8 *v, u32 n, u8 *out, u8 &count) {
    if (!v || !out || n != 18) return false;
    u32 seen = 0;
    for (u32 i = 0; i < 4; ++i) {
        const u8 *ac = v + 2 + 4 * i;
        const u32 aci = (ac[0] >> 5) & 3;
        if ((seen & (1u << aci)) || (ac[0] & 0x80) || !(ac[0] & 15) ||
            (ac[1] & 15) > (ac[1] >> 4))
            return false;
        seen |= 1u << aci;
        for (u32 j = 0; j < 4; ++j) out[4 * aci + j] = ac[j];
    }
    count = v[0] & 15;
    return seen == 15;
}

inline bool validWmm(const u8 *v, u32 n, u8 *out, u8 &count) {
    if (!v || n != 24 || v[0] || v[1] != 0x50 || v[2] != 0xf2 ||
        v[3] != 2 || v[4] != 1 || v[5] != 1)
        return false;
    return validEdca(v + 6, n - 6, out, count);
}

inline Entry *find(Cache *cache, const u8 bssid[6]) {
    if (!cache || !bssid) return nullptr;
    for (u32 i = 0; i < cache->count; ++i) {
        if (cache->entries[i].valid && memcmp(cache->entries[i].bssid, bssid, 6) == 0)
            return &cache->entries[i];
    }
    return nullptr;
}

inline Entry *recordBeacon(Cache *cache, const u8 *frame, u32 bytes, u32 channel, u32 snr) {
    if (!cache || !frame || bytes < 36 || channel == 0 || channel > 196) return nullptr;
    const u16 fc = le16(frame);
    const u16 st = fc & 0x00fc;
    if (st != 0x0080 && st != 0x0050) return nullptr;
    const u8 *bssid = frame + 16;
    if (bssid[0] & 1) return nullptr;

    Entry *dst = find(cache, bssid);
    if (!dst) {
        if (cache->count < kMaxBssEntries) {
            dst = &cache->entries[cache->count++];
            memset(dst, 0, sizeof(*dst));
        } else {
            u32 victim = 0;
            for (u32 i = 1; i < cache->count; ++i) {
                if (cache->entries[i].seen < cache->entries[victim].seen) victim = i;
            }
            dst = &cache->entries[victim];
            memset(dst, 0, sizeof(*dst));
        }
    }

    dst->valid = true;
    memcpy(dst->bssid, bssid, 6);
    dst->rxChannel = (u8)channel;
    dst->snr = snr;
    dst->noise = -95;
    int32_t rssi = (int32_t)(snr > 255 ? 255 : snr) + dst->noise;
    dst->rssi = rssi > 0 ? 0 : rssi;
    dst->seen++;
    dst->beaconInterval = le16(frame + 32);
    if (!dst->beaconInterval) dst->beaconInterval = 100;
    dst->capabilities = le16(frame + 34);
    dst->privacy = (dst->capabilities & 0x10u) != 0;
    dst->dtimPeriod = 1;

    if (st == 0x0080 || !dst->lastBeaconLength) {
        u32 copyLen = bytes <= kMaxBeaconFrame ? bytes : kMaxBeaconFrame;
        memcpy(dst->lastBeacon, frame, copyLen);
        dst->lastBeaconLength = copyLen;
    }

    u8 dsChan = 0, htChan = 0;
    bool haveSsid = false, haveRates = false;
    u8 tmpRates[32] = {}, tmpRateCnt = 0;
    for (u32 p = 36; p + 2 <= bytes;) {
        const u8 id = frame[p], len = frame[p + 1];
        if ((u32)len + 2 > bytes - p) break;
        const u8 *v = frame + p + 2;
        if (id == 0 && !haveSsid && len <= 32) {
            haveSsid = true;
            if (len > 0 && v[0] != 0) {
                dst->ssidLength = len;
                memcpy(dst->ssid, v, len);
            }
        } else if ((id == 1 || id == 50) && len > 0) {
            haveRates = true;
            for (u32 i = 0; i < len && tmpRateCnt < 32; ++i) tmpRates[tmpRateCnt++] = v[i];
        } else if (id == 3 && len == 1 && v[0] >= 1 && v[0] <= 14) {
            dsChan = v[0];
        } else if (id == 5 && len >= 4 && v[1] > 0) {
            dst->dtimPeriod = v[1];
        } else if (id == 45 && len == 26) {
            dst->htPresent = true;
            memcpy(dst->ht, v, 26);
        } else if (id == 61 && len == 22 && v[0] > 0) {
            dst->htOperation = true;
            htChan = v[0];
            memcpy(dst->htOp, v, 22);
        } else if (id == 191 && len == 12) {
            dst->vhtPresent = true;
            memcpy(dst->vht, v, 12);
        } else if (id == 192 && len == 5) {
            dst->vhtOperation = true;
            memcpy(dst->vhtOp, v, 5);
        } else if (id == 12 && len == 18) {
            u8 ac[16] = {}, cnt = 0;
            if (validEdca(v, len, ac, cnt) && !dst->wmmPresent) {
                dst->wmmPresent = true; dst->wmmVendor = false; dst->wmmCount = cnt;
                memcpy(dst->wmm, ac, 16);
            }
        } else if (id == 221 && len >= 6 && v[0] == 0 && v[1] == 0x50 && v[2] == 0xf2 &&
                   v[3] == 2 && v[4] == 1 && v[5] == 1) {
            u8 ac[16] = {}, cnt = 0;
            if (validWmm(v, len, ac, cnt)) {
                dst->wmmPresent = true; dst->wmmVendor = true; dst->wmmCount = cnt;
                memcpy(dst->wmm, ac, 16);
            }
        } else if (id == 48 && len >= 4) {
            dst->rsnPresent = true;
            dst->rsnLength = (u16)(len + 2);
            if (dst->rsnLength <= sizeof(dst->rsn)) memcpy(dst->rsn, frame + p, dst->rsnLength);
        } else if (id == 221 && len >= 4 && v[0] == 0 && v[1] == 0x50 && v[2] == 0xf2 && v[3] == 1) {
            dst->wpaPresent = true;
        }
        p += (u32)len + 2;
    }
    if (haveRates && tmpRateCnt) {
        dst->rateCount = tmpRateCnt;
        memcpy(dst->rates, tmpRates, tmpRateCnt);
    }
    dst->advertisedChannel = htChan ? htChan : (dsChan ? dsChan : (u8)channel);
    return dst;
}

inline bool supportedRate(u8 v, bool fiveGhz) {
    u8 r = v & 0x7f;
    return (!fiveGhz && (r == 2 || r == 4 || r == 11 || r == 22)) ||
           r == 12 || r == 18 || r == 24 || r == 36 || r == 48 || r == 72 || r == 96 || r == 108;
}

inline u32 buildAuthFrame(u8 *out, u32 cap, const u8 local[6], const u8 bssid[6], u16 seq) {
    if (!out || cap < 30) return 0;
    memset(out, 0, 30);
    out[0] = 0xb0;
    memcpy(out + 4, bssid, 6);
    memcpy(out + 10, local, 6);
    memcpy(out + 16, bssid, 6);
    putLe16(out + 22, (u16)((seq & 0xfff) << 4));
    putLe16(out + 24, 0); /* Open System */
    putLe16(out + 26, 1); /* Transaction sequence 1 */
    putLe16(out + 28, 0);
    return 30;
}

inline u32 buildAssocReqFrame(u8 *out, u32 cap,
                              const u8 local[6], const u8 bssid[6], u16 seq,
                              const u8 *ssid, u8 ssidLen,
                              const Entry *bss, bool secure, u8 groupCipher,
                              bool useHt, bool useVht, u16 localHtCaps, u32 localVhtCaps,
                              u16 vhtRxMap, u16 vhtTxMap, u8 widthMhz, bool fiveGhz) {
    if (!out || cap < 256 || ssidLen > 32) return 0;
    memset(out, 0, 256);
    out[0] = 0x00;
    memcpy(out + 4, bssid, 6);
    memcpy(out + 10, local, 6);
    memcpy(out + 16, bssid, 6);
    putLe16(out + 22, (u16)((seq & 0xfff) << 4));

    u16 capab = 0x0001; /* ESS */
    if (bss) capab |= (bss->capabilities & 0x0420);
    else capab |= 0x0420; /* short slot + short preamble */
    if (secure) capab |= 0x0010;
    putLe16(out + 24, capab);
    putLe16(out + 26, 10); /* Listen Interval */

    u32 n = 28;
    out[n++] = 0; out[n++] = ssidLen;
    if (ssidLen && ssid) { memcpy(out + n, ssid, ssidLen); n += ssidLen; }

    u8 rates[32] = {};
    u8 rateCount = 0;
    if (bss && bss->rateCount > 0) {
        for (u32 i = 0; i < bss->rateCount && rateCount < 32; ++i) {
            if (supportedRate(bss->rates[i], fiveGhz)) rates[rateCount++] = bss->rates[i];
        }
    }
    if (!rateCount) {
        if (fiveGhz) {
            static const u8 d5[] = {0x8c, 0x12, 0x98, 0x24, 0xb0, 0x48, 0x60, 0x6c};
            memcpy(rates, d5, sizeof(d5)); rateCount = sizeof(d5);
        } else {
            static const u8 d2[] = {0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24, 0x30, 0x48, 0x60, 0x6c};
            memcpy(rates, d2, sizeof(d2)); rateCount = sizeof(d2);
        }
    }
    u8 first = rateCount < 8 ? rateCount : 8;
    out[n++] = 1; out[n++] = first;
    memcpy(out + n, rates, first); n += first;
    if (rateCount > 8) {
        out[n++] = 50; out[n++] = (u8)(rateCount - 8);
        memcpy(out + n, rates + 8, rateCount - 8); n += (rateCount - 8);
    }

    if (secure) {
        size_t rsnLen = 0;
        const u8 *rsn = QCAWPA2::stationRSNForGroup(groupCipher ? groupCipher : QCAWPA2::cipherCCMP, rsnLen);
        if (!rsn || n + rsnLen > cap) return 0;
        memcpy(out + n, rsn, rsnLen);
        n += (u32)rsnLen;
    }

    if (!bss || bss->wmmPresent) {
        if (n + 9 > cap) return 0;
        static const u8 wmm[] = {221, 7, 0, 0x50, 0xf2, 2, 0, 1, 0};
        memcpy(out + n, wmm, sizeof(wmm));
        n += sizeof(wmm);
    }

    if (useHt && n + 28 <= cap) {
        out[n++] = 45; out[n++] = 26;
        u8 *h = out + n; n += 26;
        putLe16(h, localHtCaps);
        h[2] = 0x1b; /* Max A-MPDU exponent=3 (64K), MPDU density=6 (8us) */
        h[3] = 0xff; /* 1SS MCS 0..7 */
        h[15] = 0x01;
    }

    if (useVht && n + 17 <= cap) {
        out[n++] = 191; out[n++] = 12;
        u8 *v = out + n; n += 12;
        v[0] = (u8)localVhtCaps;
        v[1] = (u8)(localVhtCaps >> 8);
        v[2] = (u8)(localVhtCaps >> 16);
        v[3] = (u8)(localVhtCaps >> 24);
        putLe16(v + 4, vhtRxMap);
        putLe16(v + 8, vhtTxMap);

        out[n++] = 199; out[n++] = 1;
        out[n++] = (u8)(widthMhz == 80 ? 2 : (widthMhz == 40 ? 1 : 0));
    }
    return n;
}

} // namespace QCABss

#endif /* _QCA_BSS_HPP_ */
