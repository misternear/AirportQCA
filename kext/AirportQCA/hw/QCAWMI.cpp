//
//  QCAWMI.cpp
//  AirportQCA - Qualcomm Atheros QCA9377 Native macOS Driver
//

#include "QCAWMI.hpp"
#include "QCAPCIDevice.hpp"
#include "QCAHTC.hpp"

namespace {
static const u16 TAG_ARRAY_UINT32 = 16;
static const u16 TAG_ARRAY_BYTE = 17;
static const u16 TAG_ARRAY_STRUCT = 18;
static const u16 TAG_ARRAY_FIXED_STRUCT = 19;
static const u16 TAG_STRUCT_SERVICE_READY = 32;
static const u16 TAG_STRUCT_HOST_MEM_REQ = 34;
static const u16 TAG_STRUCT_READY = 35;
static const u16 TAG_STRUCT_SCAN_EVENT = 36;
static const u16 TAG_STRUCT_VDEV_START_RESPONSE = 40;
static const u16 TAG_STRUCT_MGMT_RX_HEADER = 44;
static const u16 TAG_STRUCT_INIT = 74;
static const u16 TAG_STRUCT_RESOURCE_CONFIG = 75;
static const u16 TAG_STRUCT_HOST_MEM_CHUNK = 76;
static const u16 TAG_STRUCT_START_SCAN = 77;
static const u16 TAG_STRUCT_STOP_SCAN = 78;
static const u16 TAG_STRUCT_SCAN_CHAN_LIST = 79;
static const u16 TAG_STRUCT_CHANNEL = 80;
static const u16 TAG_STRUCT_PDEV_SET_PARAM = 82;
static const u16 TAG_STRUCT_PDEV_SET_WMM = 83;
static const u16 TAG_STRUCT_WMM_AC = 84;
static const u16 TAG_STRUCT_VDEV_CREATE = 86;
static const u16 TAG_STRUCT_VDEV_DELETE = 87;
static const u16 TAG_STRUCT_VDEV_START = 88;
static const u16 TAG_STRUCT_VDEV_UP = 92;
static const u16 TAG_STRUCT_VDEV_STOP = 93;
static const u16 TAG_STRUCT_VDEV_DOWN = 94;
static const u16 TAG_STRUCT_INSTALL_KEY = 96;
static const u16 TAG_STRUCT_PEER_CREATE = 97;
static const u16 TAG_STRUCT_PEER_DELETE = 98;
static const u16 TAG_STRUCT_PEER_SET_PARAM = 100;
static const u16 TAG_STRUCT_PEER_ASSOC = 101;
static const u16 TAG_STRUCT_VHT_RATE_SET = 102;

static const u32 WMI_RX_DECAP_NATIVE_WIFI = 1;
static const u16 WMI_EVENT_SERVICE_READY = 1;
static const u16 WMI_EVENT_READY = 2;
static const u32 WMI_EVENT_SCAN = 0x3001;
static const u32 WMI_EVENT_VDEV_START_RESPONSE = 0x5001;
static const u32 WMI_EVENT_MGMT_RX = 0x7001;

static const u32 WMI_RX_STATUS_ERR_CRC = 0x01;
static const u32 WMI_RX_STATUS_ERR_DECRYPT = 0x08;
static const u32 WMI_RX_STATUS_ERR_KEY_CACHE_MISS = 0x20;
static const u32 WMI_SCAN_EVENT_COMPLETED = 1U << 1;
static const u32 WMI_SCAN_EVENT_START_FAILED = 1U << 6;

static const u32 WMI_TLV_ABI_VER0 = 0x01000000;
static const u32 WMI_TLV_ABI_VER1 = 53;
static const u32 WMI_TLV_ABI_NS0 = 0x5F414351;
static const u32 WMI_TLV_ABI_NS1 = 0x00004C4D;
static const u32 WMI_TLV_ABI_NS2 = 0;
static const u32 WMI_TLV_ABI_NS3 = 0;

static const u32 kScratchBytes = 8192;
static const u32 kPollBytes = 4096;
static const u32 kCmdBytes = 2048;

struct __attribute__((packed)) WmiTlvHeader { __le16 len; __le16 tag; };
struct __attribute__((packed)) WmiMgmtRxHeader {
    __le32 channel, snr, rate, phyMode, frameLength, status, rssi[4];
};
struct PendingMgmtFrame {
    u32 channel, snr, status, frameLength;
    u8 frame[0];
};
struct __attribute__((packed)) WmiAbiVersion { __le32 ver0, ver1, ns0, ns1, ns2, ns3; };
struct __attribute__((packed)) WmiServiceReady {
    __le32 build;
    WmiAbiVersion abi;
    __le32 phyCaps, maxFrag, rfChains, htCaps, vhtCaps, vhtMcs;
    __le32 minTxPower, maxTxPower, sysCaps, minPktSize, maxBeaconIe;
    __le32 numMemReqs;
};
struct __attribute__((packed)) WmiHostMemReq { __le32 reqId, unitSize, unitInfo, numUnits; };
struct __attribute__((packed)) WmiHostMemChunk { __le32 reqId, addressLow, size, addressHigh; };
struct __attribute__((packed)) WmiMacAddress { u8 address[6]; u8 padding[2]; };
struct __attribute__((packed)) WmiVdevCreate { __le32 id, type, subtype; WmiMacAddress mac; };
struct __attribute__((packed)) WmiVdevId { __le32 id; };
struct __attribute__((packed)) WmiVdevUp { __le32 id, associationId; WmiMacAddress bssid; };
struct __attribute__((packed)) WmiPeerCreate { __le32 vdevId; WmiMacAddress mac; __le32 type; };
struct __attribute__((packed)) WmiPeerDelete { __le32 vdevId; WmiMacAddress mac; };
struct __attribute__((packed)) WmiPeerSetParam { __le32 vdevId; WmiMacAddress mac; __le32 paramId, paramValue; };
struct __attribute__((packed)) WmiPdevSetParam { __le32 pdevId, paramId, paramValue; };
struct __attribute__((packed)) WmiWmmParams { __le32 cwMin, cwMax, aifs, txop, acm, noAck; };
struct __attribute__((packed)) WmiPeerAssoc {
    WmiMacAddress mac;
    __le32 vdevId, newAssociation, associationId, flags, caps, listenInterval;
    __le32 htCaps, maxMpdu, mpduDensity, rateCaps, nss, vhtCaps, phyMode;
    __le32 htInfo[2], numLegacyRates, numHtRates;
};
struct __attribute__((packed)) WmiVhtRates { __le32 rxMaxRate, rxMcsSet, txMaxRate, txMcsSet; };
struct __attribute__((packed)) WmiKeySequence { __le32 low, high; };
struct __attribute__((packed)) WmiInstallKey {
    __le32 vdevId;
    WmiMacAddress peer;
    __le32 index, flags, cipher;
    WmiKeySequence rsc, globalRsc, tsc;
    u8 wpiRsc[16], wpiTsc[16];
    __le32 keyLength, txMicLength, rxMicLength;
};
struct __attribute__((packed)) WmiSSID { __le32 length; u8 bytes[32]; };
struct __attribute__((packed)) WmiChannel {
    __le32 frequency, center1, center2, flags, regInfo0, regInfo1;
};
struct __attribute__((packed)) WmiVdevStart {
    __le32 vdevId, requestorId, beaconInterval, dtimPeriod, flags;
    WmiSSID ssid;
    __le32 beaconRate, beaconPower, noaCount, disableHwAck;
};
struct __attribute__((packed)) WmiScanCommon {
    __le32 scanId, requestorId, vdevId, priority, notifyEvents;
    __le32 activeDwell, passiveDwell, minRest, maxRest, repeatProbe;
    __le32 probeSpacing, idleTime, maxScanTime, probeDelay, scanFlags;
};
struct __attribute__((packed)) WmiStartScan {
    WmiScanCommon common;
    __le32 burstDuration, numChannels, numBssids, numSsids, ieLength, numProbes;
    WmiMacAddress mac, mask;
};
struct __attribute__((packed)) WmiStopScan {
    __le32 requestorId, scanId, reqType, vdevId;
};
struct __attribute__((packed)) WmiInitCommand { WmiAbiVersion abi; __le32 numChunks; };
struct __attribute__((packed)) WmiReadyEvent { WmiAbiVersion abi; u8 mac[6]; u8 pad[2]; __le32 status; };
struct __attribute__((packed)) WmiResourceConfig {
    __le32 numVdevs, numPeers, numOffloadPeers, numOffloadReorder, numPeerKeys, numTids;
    __le32 astSkid, txChainMask, rxChainMask, rxTimeout[4], rxDecap;
    __le32 scanPending, bmissVdevs, roamVdevs, roamProfiles;
    __le32 multicastGroups, multicastElems, multicastMode, txLogSize, wdsEntries;
    __le32 dmaBurst, aggregateDelimiter, skipDefragCheck, vowConfig, gtkVdevs;
    __le32 msduDesc, maxFragEntries, tdlsVdevs, tdlsEntries, beaconVdevs;
    __le32 multicastFilters, wowFilters, keepAlivePatterns, keepAliveSize;
    __le32 tdlsSleepSta, tdlsBufferSta, wmiSeparate, ocbVdevs, ocbChannels, ocbSchedules, hostCaps;
};
static_assert(sizeof(WmiResourceConfig) == 176, "ath10k WMI-TLV resource ABI mismatch");
static_assert(offsetof(WmiServiceReady, numMemReqs) == 72, "ath10k service-ready ABI mismatch");

static u32 readLE32(const u8 *p) {
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}
static void appendTlv(u8 *dst, u32 *offset, u16 tag, const void *data, u16 len) {
    WmiTlvHeader h = { cpu_to_le16(len), cpu_to_le16(tag) };
    memcpy(dst + *offset, &h, sizeof(h));
    *offset += sizeof(h);
    if (len && data) memcpy(dst + *offset, data, len);
    else if (len) memset(dst + *offset, 0, len);
    *offset += len;
}
static u32 chanToFreq(u32 c) {
    return c <= 13 ? 2407 + c * 5 : (c == 14 ? 2484 : 5000 + c * 5);
}

static PendingMgmtFrame *copyMgmtFromEvent(const u8 *event, u32 eventLength)
{
    if (!event || eventLength < sizeof(__le32) ||
        (readLE32(event) & 0x00ffffff) != WMI_EVENT_MGMT_RX) return nullptr;

    const WmiMgmtRxHeader *rx = nullptr;
    const u8 *frame = nullptr;
    u32 frameTlvLength = 0;
    u32 offset = sizeof(__le32);
    while (offset + sizeof(WmiTlvHeader) <= eventLength) {
        WmiTlvHeader tlv;
        memcpy(&tlv, event + offset, sizeof(tlv));
        offset += sizeof(tlv);
        const u16 tag = le16_to_cpu(tlv.tag);
        const u16 length = le16_to_cpu(tlv.len);
        if (length > eventLength - offset) return nullptr;
        if (tag == TAG_STRUCT_MGMT_RX_HEADER && length >= sizeof(WmiMgmtRxHeader))
            rx = reinterpret_cast<const WmiMgmtRxHeader *>(event + offset);
        else if (tag == TAG_ARRAY_BYTE) {
            frame = event + offset;
            frameTlvLength = length;
        }
        offset += length;
    }
    if (!rx || !frame) return nullptr;

    const u32 length = le32_to_cpu(rx->frameLength);
    const u32 status = le32_to_cpu(rx->status);
    const u32 channel = le32_to_cpu(rx->channel);
    const u32 snr = le32_to_cpu(rx->snr);
    if (!length || length > frameTlvLength || length > 2048 ||
        (status & (WMI_RX_STATUS_ERR_CRC | WMI_RX_STATUS_ERR_DECRYPT |
                   WMI_RX_STATUS_ERR_KEY_CACHE_MISS))) return nullptr;
    if (length < 24 || (frame[0] & 0x0c) != 0) return nullptr;

    auto copy = static_cast<PendingMgmtFrame *>(IOMalloc(sizeof(PendingMgmtFrame) + length));
    if (!copy) return nullptr;
    copy->channel = channel;
    copy->snr = snr;
    copy->status = status;
    copy->frameLength = length;
    memcpy(copy->frame, frame, length);
    return copy;
}

static bool isScanCompleteEvent(const u8 *event, u32 length)
{
    if (!event || length < sizeof(__le32) ||
        (readLE32(event) & 0x00ffffff) != WMI_EVENT_SCAN) return false;
    u32 offset = sizeof(__le32);
    while (offset + sizeof(WmiTlvHeader) <= length) {
        WmiTlvHeader header;
        memcpy(&header, event + offset, sizeof(header));
        offset += sizeof(header);
        const u16 tag = le16_to_cpu(header.tag);
        const u16 tlvLength = le16_to_cpu(header.len);
        if (tlvLength > length - offset) return false;
        if (tag == TAG_STRUCT_SCAN_EVENT && tlvLength >= 24) {
            const u32 eventType = readLE32(event + offset);
            return (eventType & (WMI_SCAN_EVENT_COMPLETED | WMI_SCAN_EVENT_START_FAILED)) != 0;
        }
        offset += tlvLength;
    }
    return false;
}

static bool parseVdevStartEvent(const u8 *event, u32 length, u32 *outVdev, u32 *outStatus)
{
    if (!event || length < sizeof(__le32) ||
        (readLE32(event) & 0x00ffffff) != WMI_EVENT_VDEV_START_RESPONSE) return false;
    u32 offset = sizeof(__le32);
    while (offset + sizeof(WmiTlvHeader) <= length) {
        WmiTlvHeader header;
        memcpy(&header, event + offset, sizeof(header));
        offset += sizeof(header);
        const u16 tag = le16_to_cpu(header.tag);
        const u16 tlvLength = le16_to_cpu(header.len);
        if (tlvLength > length - offset) return false;
        if (tag == TAG_STRUCT_VDEV_START_RESPONSE && tlvLength >= 16) {
            if (outVdev) *outVdev = readLE32(event + offset);
            if (outStatus) *outStatus = readLE32(event + offset + 12);
            return true;
        }
        offset += tlvLength;
    }
    return false;
}
} // namespace

QCAWMI::QCAWMI(QCAPCIDevice *pci)
    : fPci(pci), fMemChunkCount(0),
      fEventLock(IOLockAlloc()), fTxLock(IOLockAlloc()),
      fPendingScanCompletions(0),
      fTxScratch(static_cast<u8 *>(IOMalloc(kCmdBytes))),
      fRxScratch(static_cast<u8 *>(IOMalloc(kScratchBytes))),
      fPollScratch(static_cast<u8 *>(IOMalloc(kPollBytes))),
      fCmdScratch(static_cast<u8 *>(IOMalloc(kCmdBytes))),
      fBssCache(static_cast<QCABss::Cache *>(IOMalloc(sizeof(QCABss::Cache))))
{
    memset(fMemChunks, 0, sizeof(fMemChunks));
    memset(fMemChunkCmds, 0, sizeof(fMemChunkCmds));
    memset(fMemChunkAddrs, 0, sizeof(fMemChunkAddrs));
    memset(fMemReqIds, 0, sizeof(fMemReqIds));
    if (fBssCache) memset(fBssCache, 0, sizeof(*fBssCache));
}

QCAWMI::~QCAWMI()
{
    for (u32 i = 0; i < fMemChunkCount; ++i) {
        if (fPci) fPci->unmapDmaBuffer(&fMemChunkCmds[i]);
        if (fMemChunks[i]) {
            fMemChunks[i]->complete();
            fMemChunks[i]->release();
        }
    }
    if (fTxScratch) { IOFree(fTxScratch, kCmdBytes); fTxScratch = nullptr; }
    if (fRxScratch) { IOFree(fRxScratch, kScratchBytes); fRxScratch = nullptr; }
    if (fPollScratch) { IOFree(fPollScratch, kPollBytes); fPollScratch = nullptr; }
    if (fCmdScratch) { IOFree(fCmdScratch, kCmdBytes); fCmdScratch = nullptr; }
    if (fBssCache) { IOFree(fBssCache, sizeof(QCABss::Cache)); fBssCache = nullptr; }
    if (fEventLock) { IOLockFree(fEventLock); fEventLock = nullptr; }
    if (fTxLock) { IOLockFree(fTxLock); fTxLock = nullptr; }
}

void QCAWMI::reset()
{
    if (fEventLock) IOLockLock(fEventLock);
    if (fTxLock) IOLockLock(fTxLock);
    for (u32 i = 0; i < fMemChunkCount; ++i) {
        if (fPci) fPci->unmapDmaBuffer(&fMemChunkCmds[i]);
        if (fMemChunks[i]) {
            fMemChunks[i]->complete();
            fMemChunks[i]->release();
            fMemChunks[i] = nullptr;
        }
        fMemChunkAddrs[i] = 0;
        fMemReqIds[i] = 0;
    }
    fMemChunkCount = 0;
    fPendingScanCompletions = 0;
    if (fBssCache) memset(fBssCache, 0, sizeof(*fBssCache));
    if (fTxLock) IOLockUnlock(fTxLock);
    if (fEventLock) IOLockUnlock(fEventLock);
}

bool QCAWMI::init()
{
    reset();
    qca_info("Initializing WMI-TLV control plane");
    return fEventLock && fTxLock && fTxScratch && fRxScratch && fPollScratch && fCmdScratch && fBssCache;
}

int QCAWMI::sendWmiCmd(u32 cmdId, const void *payload, u32 len)
{
    if (!fTxLock || !fTxScratch || len + 4 > kCmdBytes) return -1;
    QCAHTC *htc = fPci->getHTC();
    if (!htc) return -1;

    IOLockLock(fTxLock);
    __le32 *hdr = (__le32 *)fTxScratch;
    hdr[0] = cpu_to_le32(cmdId);
    if (payload && len > 0) memcpy(fTxScratch + 4, payload, len);
    const int res = htc->send(ATH10K_HTC_EP_1, fTxScratch, len + 4);
    IOLockUnlock(fTxLock);
    return res;
}

int QCAWMI::receiveEvent(u32 expectedEvent, void *payload, u32 *length)
{
    if (!fEventLock) return -1;
    IOLockLock(fEventLock);
    const int result = receiveEventLocked(expectedEvent, payload, length);
    const u32 pendingScanCompletions = fPendingScanCompletions;
    fPendingScanCompletions = 0;
    IOLockUnlock(fEventLock);
    for (u32 i = 0; i < pendingScanCompletions; ++i) fPci->notifyScanComplete();
    return result;
}

int QCAWMI::receiveEventLocked(u32 expectedEvent, void *payload, u32 *length)
{
    QCAHTC *htc = fPci->getHTC();
    if (!htc || !payload || !length || !fRxScratch || *length < sizeof(__le32)) return -1;
    int timeout = 5000;
    while (timeout-- > 0) {
        u32 eventLength = kScratchBytes;
        if (htc->recv(ATH10K_HTC_EP_1, fRxScratch, &eventLength) == 0) {
            if (eventLength < sizeof(__le32)) return -1;
            u32 eventId = readLE32(fRxScratch) & 0x00ffffff;
            if (eventId != expectedEvent) {
                if (isScanCompleteEvent(fRxScratch, eventLength)) ++fPendingScanCompletions;
                qca_warn("Ignoring WMI event 0x%x while waiting for 0x%x", eventId, expectedEvent);
            } else {
                u32 dataLength = eventLength - sizeof(__le32);
                if (dataLength > *length) return -1;
                memcpy(payload, fRxScratch + sizeof(__le32), dataLength);
                *length = dataLength;
                return 0;
            }
        } else {
            qca_mdelay(1);
        }
    }
    return -1;
}

void QCAWMI::pollEvents()
{
    QCAHTC *htc = fPci->getHTC();
    if (!htc || !fEventLock || !fPollScratch) return;

    u32 completedScans = 0;
    u32 vdevStartStatus = 0xffffffffu;
    bool haveVdevStart = false;
    u32 vdevStartId = 0;
    PendingMgmtFrame *mgmts[32] = {};
    u32 mgmtCount = 0;

    IOLockLock(fEventLock);
    for (u32 count = 0; count < 32; ++count) {
        u32 eventLength = kPollBytes;
        if (htc->recv(ATH10K_HTC_EP_1, fPollScratch, &eventLength) != 0) break;
        if (eventLength < sizeof(__le32)) continue;

        const u32 eventId = readLE32(fPollScratch) & 0x00ffffff;
        if (eventId == WMI_EVENT_MGMT_RX) {
            if (mgmtCount < 32) {
                PendingMgmtFrame *m = copyMgmtFromEvent(fPollScratch, eventLength);
                if (m) mgmts[mgmtCount++] = m;
            }
        } else if (eventId == WMI_EVENT_SCAN) {
            if (isScanCompleteEvent(fPollScratch, eventLength)) ++completedScans;
        } else if (eventId == WMI_EVENT_VDEV_START_RESPONSE) {
            if (parseVdevStartEvent(fPollScratch, eventLength, &vdevStartId, &vdevStartStatus))
                haveVdevStart = true;
        }
    }
    IOLockUnlock(fEventLock);

    for (u32 i = 0; i < mgmtCount; ++i) {
        PendingMgmtFrame *m = mgmts[i];
        const u16 fc = (u16)((u16)m->frame[0] | ((u16)m->frame[1] << 8));
        const u16 subtype = fc & 0x00fc;
        if (subtype == 0x0080 || subtype == 0x0050) {
            if (fBssCache) QCABss::recordBeacon(fBssCache, m->frame, m->frameLength, m->channel, m->snr);
            fPci->reportScanBeacon(m->frame, m->frameLength, m->channel, m->snr);
        } else {
            fPci->handleMgmtRx(m->frame, m->frameLength, m->channel, m->snr);
        }
        IOFree(m, sizeof(*m) + m->frameLength);
    }
    if (haveVdevStart) fPci->handleVdevStartResponse(vdevStartId, vdevStartStatus);
    for (u32 i = 0; i < completedScans; ++i) fPci->notifyScanComplete();
}

int QCAWMI::waitServiceReady()
{
    u8 *event = static_cast<u8 *>(IOMalloc(kScratchBytes));
    if (!event) return -1;
    u32 eventLength = kScratchBytes;
    if (receiveEvent(WMI_EVENT_SERVICE_READY, event, &eventLength) != 0) {
        qca_err("Timed out waiting for WMI_SERVICE_READY");
        IOFree(event, kScratchBytes);
        return -1;
    }
    bool foundService = false, foundRequests = false;
    u32 offset = 0, expectedRequests = 0, allocatedRequests = 0;
    while (offset + sizeof(WmiTlvHeader) <= eventLength) {
        WmiTlvHeader h;
        memcpy(&h, event + offset, sizeof(h));
        offset += sizeof(h);
        u16 tag = le16_to_cpu(h.tag), len = le16_to_cpu(h.len);
        if (len > eventLength - offset) { IOFree(event, kScratchBytes); return -1; }
        if (tag == TAG_STRUCT_SERVICE_READY) {
            if (len < sizeof(WmiServiceReady)) { IOFree(event, kScratchBytes); return -1; }
            WmiServiceReady ready;
            memcpy(&ready, event + offset, sizeof(ready));
            if (le32_to_cpu(ready.abi.ver0) != WMI_TLV_ABI_VER0 ||
                le32_to_cpu(ready.abi.ns0) != WMI_TLV_ABI_NS0 ||
                le32_to_cpu(ready.abi.ns1) != WMI_TLV_ABI_NS1 ||
                le32_to_cpu(ready.abi.ns2) != WMI_TLV_ABI_NS2 ||
                le32_to_cpu(ready.abi.ns3) != WMI_TLV_ABI_NS3) {
                IOFree(event, kScratchBytes);
                return -1;
            }
            expectedRequests = le32_to_cpu(ready.numMemReqs);
            if (expectedRequests > 16) { IOFree(event, kScratchBytes); return -1; }
            foundService = true;
        } else if (tag == TAG_ARRAY_STRUCT) {
            u32 sub = 0;
            while (sub + sizeof(WmiTlvHeader) <= len) {
                WmiTlvHeader child;
                memcpy(&child, event + offset + sub, sizeof(child));
                sub += sizeof(child);
                u16 childTag = le16_to_cpu(child.tag), childLen = le16_to_cpu(child.len);
                if (childLen > len - sub) { IOFree(event, kScratchBytes); return -1; }
                if (childTag == TAG_STRUCT_HOST_MEM_REQ && childLen == sizeof(WmiHostMemReq)) {
                    if (foundRequests || allocatedRequests >= 16) { IOFree(event, kScratchBytes); return -1; }
                    WmiHostMemReq req;
                    memcpy(&req, event + offset + sub, sizeof(req));
                    u32 units = le32_to_cpu(req.numUnits);
                    u32 flags = le32_to_cpu(req.unitInfo);
                    if (flags & (1U << 2)) units = 55;
                    else if (flags & (1U << 1)) units = 34;
                    else if (flags & (1U << 0)) units = 5;
                    u32 unitSize = le32_to_cpu(req.unitSize);
                    if (!units || !unitSize || units > 2048 || unitSize > 1024 * 1024 ||
                        units > UINT32_MAX / ((unitSize + 3) & ~3U)) {
                        IOFree(event, kScratchBytes);
                        return -1;
                    }
                    u32 poolSize = units * ((unitSize + 3) & ~3U);
                    IOBufferMemoryDescriptor *mem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
                        kernel_task, kIODirectionInOut | kIOMemoryHostPhysicallyContiguous,
                        poolSize, 0x00000000FFFFFFFFULL);
                    IODMACommand *cmd = nullptr;
                    u64 dmaAddr = 0;
                    if (!mem || mem->prepare() != kIOReturnSuccess ||
                        !fPci->mapDmaBuffer(mem, &cmd, &dmaAddr)) {
                        if (mem) { mem->complete(); mem->release(); }
                        IOFree(event, kScratchBytes);
                        return -1;
                    }
                    memset(mem->getBytesNoCopy(), 0, poolSize);
                    fPci->syncDmaBuffer(cmd, 0, poolSize, true);
                    fMemChunks[fMemChunkCount] = mem;
                    fMemChunkCmds[fMemChunkCount] = cmd;
                    fMemChunkAddrs[fMemChunkCount] = dmaAddr;
                    fMemReqIds[allocatedRequests++] = le32_to_cpu(req.reqId);
                    ++fMemChunkCount;
                }
                sub += childLen;
            }
            foundRequests = true;
        }
        offset += len;
    }
    IOFree(event, kScratchBytes);
    if (!foundService || (expectedRequests && (!foundRequests || allocatedRequests != expectedRequests))) {
        qca_err("WMI_SERVICE_READY memory request set is incomplete");
        return -1;
    }
    qca_info("WMI_SERVICE_READY accepted; allocated %u DMA chunks", fMemChunkCount);
    return 0;
}

int QCAWMI::waitReady(u8 mac[6])
{
    if (!mac) return -1;
    u8 *event = static_cast<u8 *>(IOMalloc(1024));
    if (!event) return -1;
    u32 eventLength = 1024;
    if (receiveEvent(WMI_EVENT_READY, event, &eventLength) != 0) {
        IOFree(event, 1024);
        return -1;
    }
    u32 offset = 0;
    while (offset + sizeof(WmiTlvHeader) <= eventLength) {
        WmiTlvHeader h;
        memcpy(&h, event + offset, sizeof(h));
        offset += sizeof(h);
        u16 tag = le16_to_cpu(h.tag), len = le16_to_cpu(h.len);
        if (len > eventLength - offset) break;
        if (tag == TAG_STRUCT_READY && len >= sizeof(WmiReadyEvent)) {
            WmiReadyEvent ready;
            memcpy(&ready, event + offset, sizeof(ready));
            if (le32_to_cpu(ready.status) == 0) {
                memcpy(mac, ready.mac, 6);
                IOFree(event, 1024);
                return 0;
            }
            break;
        }
        offset += len;
    }
    IOFree(event, 1024);
    return -1;
}

int QCAWMI::sendInitCmd()
{
    u8 *payload = static_cast<u8 *>(IOMalloc(1536));
    if (!payload) return -1;
    memset(payload, 0, 1536);
    u32 offset = 0;
    WmiInitCommand init = {};
    init.abi.ver0 = cpu_to_le32(WMI_TLV_ABI_VER0);
    init.abi.ver1 = cpu_to_le32(WMI_TLV_ABI_VER1);
    init.abi.ns0 = cpu_to_le32(WMI_TLV_ABI_NS0);
    init.abi.ns1 = cpu_to_le32(WMI_TLV_ABI_NS1);
    init.abi.ns2 = cpu_to_le32(WMI_TLV_ABI_NS2);
    init.abi.ns3 = cpu_to_le32(WMI_TLV_ABI_NS3);
    init.numChunks = cpu_to_le32(fMemChunkCount);
    appendTlv(payload, &offset, TAG_STRUCT_INIT, &init, sizeof(init));

    WmiResourceConfig cfg = {};
    cfg.numVdevs = cpu_to_le32(4);
    cfg.numPeers = cpu_to_le32(33);
    cfg.numPeerKeys = cpu_to_le32(2);
    cfg.numTids = cpu_to_le32(66);
    cfg.astSkid = cpu_to_le32(0x10);
    cfg.txChainMask = cpu_to_le32(1);
    cfg.rxChainMask = cpu_to_le32(1);
    cfg.rxDecap = cpu_to_le32(WMI_RX_DECAP_NATIVE_WIFI);
    for (unsigned i = 0; i < 3; ++i) cfg.rxTimeout[i] = cpu_to_le32(0x64);
    cfg.rxTimeout[3] = cpu_to_le32(0x28);
    cfg.scanPending = cpu_to_le32(4);
    cfg.bmissVdevs = cpu_to_le32(4);
    cfg.roamVdevs = cpu_to_le32(4);
    cfg.roamProfiles = cpu_to_le32(8);
    cfg.txLogSize = cpu_to_le32(0x400);
    cfg.wdsEntries = cpu_to_le32(0x20);
    cfg.gtkVdevs = cpu_to_le32(2);
    cfg.msduDesc = cpu_to_le32(1056);
    cfg.maxFragEntries = cpu_to_le32(2);
    cfg.tdlsVdevs = cpu_to_le32(1);
    cfg.tdlsEntries = cpu_to_le32(0x20);
    cfg.beaconVdevs = cpu_to_le32(2);
    cfg.multicastFilters = cpu_to_le32(5);
    cfg.wowFilters = cpu_to_le32(22);
    cfg.keepAlivePatterns = cpu_to_le32(6);
    cfg.tdlsSleepSta = cpu_to_le32(1);
    cfg.tdlsBufferSta = cpu_to_le32(1);
    appendTlv(payload, &offset, TAG_STRUCT_RESOURCE_CONFIG, &cfg, sizeof(cfg));

    u32 chunkBytes = fMemChunkCount * (sizeof(WmiTlvHeader) + sizeof(WmiHostMemChunk));
    WmiTlvHeader arrayHeader = { cpu_to_le16((u16)chunkBytes), cpu_to_le16(TAG_ARRAY_STRUCT) };
    memcpy(payload + offset, &arrayHeader, sizeof(arrayHeader));
    offset += sizeof(arrayHeader);
    for (u32 i = 0; i < fMemChunkCount; ++i) {
        WmiHostMemChunk chunk = {};
        u64 paddr = fMemChunkAddrs[i];
        chunk.reqId = cpu_to_le32(fMemReqIds[i]);
        chunk.addressLow = cpu_to_le32((u32)paddr);
        chunk.size = cpu_to_le32((u32)fMemChunks[i]->getLength());
        chunk.addressHigh = cpu_to_le32((u32)(paddr >> 32));
        appendTlv(payload, &offset, TAG_STRUCT_HOST_MEM_CHUNK, &chunk, sizeof(chunk));
    }
    fPci->setDiagProp("QCAWmiInitChunks", fMemChunkCount);
    fPci->setDiagProp("QCAWmiInitBytes", offset);
    qca_info("Sending WMI-TLV INIT with %u firmware memory chunks", fMemChunkCount);
    const int res = sendWmiCmd(WMI_INIT_CMDID, payload, offset);
    IOFree(payload, 1536);
    return res;
}

int QCAWMI::setPdevParam(u32 paramId, u32 value)
{
    WmiPdevSetParam cmd = { cpu_to_le32(0), cpu_to_le32(paramId), cpu_to_le32(value) };
    u8 tlv[sizeof(WmiTlvHeader) + sizeof(cmd)];
    u32 offset = 0;
    appendTlv(tlv, &offset, TAG_STRUCT_PDEV_SET_PARAM, &cmd, sizeof(cmd));
    return sendWmiCmd(WMI_PDEV_SET_PARAM_CMDID, tlv, offset);
}

int QCAWMI::setScanChannelList()
{
    static const u8 chans[] = {
        1,2,3,4,5,6,7,8,9,10,11,12,13,
        36,40,44,48,52,56,60,64,100,104,108,112,116,120,124,128,
        132,136,140,144,149,153,157,161,165
    };
    const u32 n = (u32)sizeof(chans);
    const u32 elemSz = sizeof(WmiTlvHeader) + sizeof(WmiChannel);
    const u32 bufSz = sizeof(WmiTlvHeader) * 2 + 4 + n * elemSz;
    u8 *payload = static_cast<u8 *>(IOMalloc(bufSz));
    if (!payload) return -1;
    memset(payload, 0, bufSz);

    __le32 numChans = cpu_to_le32(n);
    u32 offset = 0;
    appendTlv(payload, &offset, TAG_STRUCT_SCAN_CHAN_LIST, &numChans, 4);
    WmiTlvHeader arr = { cpu_to_le16((u16)(n * elemSz)), cpu_to_le16(TAG_ARRAY_STRUCT) };
    memcpy(payload + offset, &arr, sizeof(arr));
    offset += sizeof(arr);

    for (u32 i = 0; i < n; ++i) {
        WmiChannel c = {};
        const u32 ch = chans[i];
        const u32 freq = chanToFreq(ch);
        c.frequency = cpu_to_le32(freq);
        c.center1 = cpu_to_le32(freq);
        c.flags = cpu_to_le32(ch <= 14 ? 0x81U : 0x80U);
        c.regInfo0 = cpu_to_le32(40U << 8);
        c.regInfo1 = cpu_to_le32(40U << 8);
        appendTlv(payload, &offset, TAG_STRUCT_CHANNEL, &c, sizeof(c));
    }
    const int res = sendWmiCmd(WMI_SCAN_CHAN_LIST_CMDID, payload, offset);
    IOFree(payload, bufSz);
    return res;
}

int QCAWMI::createVdev(u32 vdevId, const u8 *mac)
{
    if (!mac) return -1;
    qca_info("WMI: creating VDEV %u with MAC %02x:%02x:%02x:%02x:%02x:%02x",
             vdevId, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    WmiVdevCreate cmd = {};
    cmd.id = cpu_to_le32(vdevId);
    cmd.type = cpu_to_le32(2); /* WMI_VDEV_TYPE_STA */
    memcpy(cmd.mac.address, mac, 6);
    u8 tlv[sizeof(WmiTlvHeader) + sizeof(cmd)];
    u32 offset = 0;
    appendTlv(tlv, &offset, TAG_STRUCT_VDEV_CREATE, &cmd, sizeof(cmd));
    return sendWmiCmd(WMI_VDEV_CREATE_CMDID, tlv, offset);
}

int QCAWMI::deleteVdev(u32 vdevId)
{
    WmiVdevId cmd = { cpu_to_le32(vdevId) };
    u8 tlv[sizeof(WmiTlvHeader) + sizeof(cmd)];
    u32 offset = 0;
    appendTlv(tlv, &offset, TAG_STRUCT_VDEV_DELETE, &cmd, sizeof(cmd));
    return sendWmiCmd(WMI_VDEV_DELETE_CMDID, tlv, offset);
}

int QCAWMI::startVdevAsync(u32 vdevId, u32 channel, u32 centerChannel, u32 widthMhz,
                           bool useHt, bool useVht, u16 beaconInterval, u8 dtimPeriod,
                           const u8 *ssid, u32 ssidLength)
{
    if (!channel || channel > 196 || ssidLength > 32 || (ssidLength && !ssid)) return -1;
    if (!centerChannel) centerChannel = channel;
    WmiVdevStart cmd = {};
    cmd.vdevId = cpu_to_le32(vdevId);
    cmd.beaconInterval = cpu_to_le32(beaconInterval ? beaconInterval : 100);
    cmd.dtimPeriod = cpu_to_le32(dtimPeriod ? dtimPeriod : 1);
    cmd.ssid.length = cpu_to_le32(ssidLength);
    if (ssidLength) memcpy(cmd.ssid.bytes, ssid, ssidLength);

    WmiChannel chan = {};
    u32 mode;
    if (useVht) mode = widthMhz >= 80 ? 10 : (widthMhz >= 40 ? 9 : 8);
    else if (useHt) mode = channel <= 14 ? (widthMhz >= 40 ? 7 : 5) : (widthMhz >= 40 ? 6 : 4);
    else mode = channel <= 14 ? 1 : 0;

    chan.frequency = cpu_to_le32(chanToFreq(channel));
    chan.center1 = cpu_to_le32(chanToFreq(centerChannel));
    chan.flags = cpu_to_le32(mode | (useHt ? (1u << 11) : 0u) | (useVht ? (1u << 12) : 0u));
    chan.regInfo0 = cpu_to_le32(40U | (40U << 8) | (0x1eU << 16));
    chan.regInfo1 = cpu_to_le32(20U << 8);

    u8 tlv[sizeof(WmiTlvHeader) * 3 + sizeof(cmd) + sizeof(chan)];
    u32 offset = 0;
    appendTlv(tlv, &offset, TAG_STRUCT_VDEV_START, &cmd, sizeof(cmd));
    appendTlv(tlv, &offset, TAG_STRUCT_CHANNEL, &chan, sizeof(chan));
    appendTlv(tlv, &offset, TAG_ARRAY_STRUCT, nullptr, 0);
    qca_info("WMI: starting VDEV %u ch=%u center=%u mode=%u", vdevId, channel, centerChannel, mode);
    return sendWmiCmd(WMI_VDEV_START_REQUEST_CMDID, tlv, offset);
}

int QCAWMI::stopVdev(u32 vdevId)
{
    WmiVdevId cmd = { cpu_to_le32(vdevId) };
    u8 tlv[sizeof(WmiTlvHeader) + sizeof(cmd)];
    u32 offset = 0;
    appendTlv(tlv, &offset, TAG_STRUCT_VDEV_STOP, &cmd, sizeof(cmd));
    return sendWmiCmd(WMI_VDEV_STOP_CMDID, tlv, offset);
}

int QCAWMI::downVdev(u32 vdevId)
{
    WmiVdevId cmd = { cpu_to_le32(vdevId) };
    u8 tlv[sizeof(WmiTlvHeader) + sizeof(cmd)];
    u32 offset = 0;
    appendTlv(tlv, &offset, TAG_STRUCT_VDEV_DOWN, &cmd, sizeof(cmd));
    return sendWmiCmd(WMI_VDEV_DOWN_CMDID, tlv, offset);
}

int QCAWMI::startScan(u32 scanType)
{
    (void)scanType;
    static const u8 channels[] = {
        1,2,3,4,5,6,7,8,9,10,11,12,13,
        36,40,44,48,52,56,60,64,100,104,108,112,116,120,124,128,
        132,136,140,144,149,153,157,161,165
    };
    const u32 numCh = (u32)sizeof(channels);
    const u32 totalSz = sizeof(WmiTlvHeader) * 5 + sizeof(WmiStartScan) + numCh * 4 + sizeof(WmiMacAddress);
    u8 *payload = static_cast<u8 *>(IOMalloc(totalSz));
    if (!payload) return -1;
    memset(payload, 0, totalSz);

    __le32 channelFrequencies[sizeof(channels)];
    for (u32 i = 0; i < numCh; ++i) channelFrequencies[i] = cpu_to_le32(chanToFreq(channels[i]));

    WmiStartScan cmd = {};
    cmd.common.scanId = cpu_to_le32(0xA001);
    cmd.common.requestorId = cpu_to_le32(0xA001);
    cmd.common.vdevId = 0;
    cmd.common.priority = cpu_to_le32(1);
    cmd.common.notifyEvents = cpu_to_le32(0x11F);
    cmd.common.activeDwell = cpu_to_le32(50);
    cmd.common.passiveDwell = cpu_to_le32(110);
    cmd.common.minRest = cpu_to_le32(50);
    cmd.common.maxRest = cpu_to_le32(300);
    cmd.common.maxScanTime = cpu_to_le32(15000);
    cmd.common.probeDelay = cpu_to_le32(5);
    cmd.common.scanFlags = cpu_to_le32(0x30);
    cmd.numChannels = cpu_to_le32(numCh);
    cmd.numBssids = cpu_to_le32(1);
    cmd.numProbes = cpu_to_le32(2);
    memset(cmd.mac.address, 0xff, sizeof(cmd.mac.address));
    memset(cmd.mask.address, 0xff, sizeof(cmd.mask.address));

    u32 offset = 0;
    appendTlv(payload, &offset, TAG_STRUCT_START_SCAN, &cmd, sizeof(cmd));
    appendTlv(payload, &offset, TAG_ARRAY_UINT32, channelFrequencies, (u16)(numCh * 4));
    appendTlv(payload, &offset, TAG_ARRAY_FIXED_STRUCT, nullptr, 0);
    appendTlv(payload, &offset, TAG_ARRAY_FIXED_STRUCT, &cmd.mac, sizeof(cmd.mac));
    appendTlv(payload, &offset, TAG_ARRAY_BYTE, nullptr, 0);
    qca_info("WMI-TLV: starting active scan over %u channels", numCh);
    const int res = sendWmiCmd(WMI_START_SCAN_CMDID, payload, offset);
    IOFree(payload, totalSz);
    return res;
}

int QCAWMI::stopScan()
{
    WmiStopScan cmd = { cpu_to_le32(0xA001), cpu_to_le32(0xA001), cpu_to_le32(2), cpu_to_le32(0) };
    u8 tlv[sizeof(WmiTlvHeader) + sizeof(cmd)];
    u32 offset = 0;
    appendTlv(tlv, &offset, TAG_STRUCT_STOP_SCAN, &cmd, sizeof(cmd));
    return sendWmiCmd(WMI_STOP_SCAN_CMDID, tlv, offset);
}

int QCAWMI::createPeer(u32 vdevId, const u8 *peerMac)
{
    if (!peerMac) return -1;
    qca_info("WMI: creating peer %02x:%02x:%02x:%02x:%02x:%02x",
             peerMac[0], peerMac[1], peerMac[2], peerMac[3], peerMac[4], peerMac[5]);
    WmiPeerCreate cmd = {};
    cmd.vdevId = cpu_to_le32(vdevId);
    memcpy(cmd.mac.address, peerMac, 6);
    cmd.type = cpu_to_le32(0); /* generic BSS peer */
    u8 tlv[sizeof(WmiTlvHeader) + sizeof(cmd)];
    u32 offset = 0;
    appendTlv(tlv, &offset, TAG_STRUCT_PEER_CREATE, &cmd, sizeof(cmd));
    return sendWmiCmd(WMI_PEER_CREATE_CMDID, tlv, offset);
}

int QCAWMI::deletePeer(u32 vdevId, const u8 *peerMac)
{
    if (!peerMac) return -1;
    WmiPeerDelete cmd = {};
    cmd.vdevId = cpu_to_le32(vdevId);
    memcpy(cmd.mac.address, peerMac, 6);
    u8 tlv[sizeof(WmiTlvHeader) + sizeof(cmd)];
    u32 offset = 0;
    appendTlv(tlv, &offset, TAG_STRUCT_PEER_DELETE, &cmd, sizeof(cmd));
    return sendWmiCmd(WMI_PEER_DELETE_CMDID, tlv, offset);
}

int QCAWMI::setPeerParam(u32 vdevId, const u8 *peerMac, u32 paramId, u32 value)
{
    if (!peerMac) return -1;
    WmiPeerSetParam cmd = {};
    cmd.vdevId = cpu_to_le32(vdevId);
    memcpy(cmd.mac.address, peerMac, 6);
    cmd.paramId = cpu_to_le32(paramId);
    cmd.paramValue = cpu_to_le32(value);
    u8 tlv[sizeof(WmiTlvHeader) + sizeof(cmd)];
    u32 offset = 0;
    appendTlv(tlv, &offset, TAG_STRUCT_PEER_SET_PARAM, &cmd, sizeof(cmd));
    return sendWmiCmd(WMI_PEER_SET_PARAM_CMDID, tlv, offset);
}

int QCAWMI::setWmmParams(const u8 wmmParams[16])
{
    if (!wmmParams) return -1;
    const u32 size = 8 + 4 * (sizeof(WmiTlvHeader) + sizeof(WmiWmmParams));
    u8 *payload = static_cast<u8 *>(IOMalloc(size));
    if (!payload) return -1;
    memset(payload, 0, size);
    u32 offset = 0;
    u32 hdrData = 0;
    appendTlv(payload, &offset, TAG_STRUCT_PDEV_SET_WMM, &hdrData, 4);
    for (u32 i = 0; i < 4; ++i) {
        const u8 *ac = wmmParams + i * 4;
        WmiWmmParams p = {};
        p.cwMin = cpu_to_le32((1u << (ac[1] & 15)) - 1);
        p.cwMax = cpu_to_le32((1u << (ac[1] >> 4)) - 1);
        p.aifs = cpu_to_le32(ac[0] & 15);
        p.txop = cpu_to_le32(((u32)ac[2] | ((u32)ac[3] << 8)) * 32);
        p.acm = cpu_to_le32((ac[0] >> 4) & 1);
        appendTlv(payload, &offset, TAG_STRUCT_WMM_AC, &p, sizeof(p));
    }
    const int res = sendWmiCmd(WMI_PDEV_SET_WMM_PARAMS_CMDID, payload, offset);
    IOFree(payload, size);
    return res;
}

int QCAWMI::associatePeer(u32 vdevId, const u8 *peerMac, u16 aid,
                          const QCABss::Entry *bss, bool secure, bool wpaPresent,
                          bool useHt, bool useVht, u16 peerHtCaps, u32 peerVhtCaps,
                          u16 vhtRxMap, u16 vhtTxMap, u8 widthMhz, bool fiveGhz)
{
    if (!peerMac) return -1;
    u8 legacyRates[32] = {};
    u32 legacyCount = 0;
    if (bss && bss->rateCount > 0) {
        for (u32 i = 0; i < bss->rateCount && legacyCount < 32; ++i) {
            if (QCABss::supportedRate(bss->rates[i], fiveGhz))
                legacyRates[legacyCount++] = bss->rates[i] & 0x7f;
        }
    }
    if (!legacyCount) {
        static const u8 fallback[] = {12, 18, 24, 36, 48, 72, 96, 108};
        memcpy(legacyRates, fallback, sizeof(fallback));
        legacyCount = sizeof(fallback);
    }

    u8 htRates[16] = {};
    u32 htCount = 0;
    if (useHt) {
        for (u32 i = 0; i < 8; ++i) htRates[htCount++] = (u8)i; /* 1SS MCS 0..7 */
    }
    const u32 legacyPadded = (legacyCount + 3u) & ~3u;
    const u32 htPadded = (htCount + 3u) & ~3u;
    const u32 totalSize = sizeof(WmiTlvHeader) * 4 + sizeof(WmiPeerAssoc) +
                          legacyPadded + htPadded + sizeof(WmiVhtRates);

    u8 *payload = static_cast<u8 *>(IOMalloc(totalSize));
    if (!payload) return -1;
    memset(payload, 0, totalSize);

    WmiPeerAssoc cmd = {};
    memcpy(cmd.mac.address, peerMac, 6);
    cmd.vdevId = cpu_to_le32(vdevId);
    cmd.newAssociation = cpu_to_le32(1);
    cmd.associationId = cpu_to_le32(aid ? aid : 1);

    u32 flags = (secure ? (5u | (wpaPresent ? 16u : 0u)) : 1u) |
                ((!bss || bss->wmmPresent) ? 2u : 0u) |
                (useHt ? 0x1000u : 0u) | (useVht ? 0x02000000u : 0u);
    if (useHt && widthMhz >= 40) flags |= 0x2000u;
    if (useVht && widthMhz >= 80) flags |= 0x04000000u;
    if (useHt) flags |= 0x200000u; /* WMI_PEER_SMPS_DISABLED */

    cmd.flags = cpu_to_le32(flags);
    cmd.caps = cpu_to_le32(bss ? bss->capabilities : 0x0431u);
    cmd.listenInterval = cpu_to_le32(1);
    cmd.nss = cpu_to_le32(1);
    u32 phyMode;
    if (useVht) phyMode = widthMhz >= 80 ? 10 : (widthMhz >= 40 ? 9 : 8);
    else if (useHt) phyMode = fiveGhz ? (widthMhz >= 40 ? 6 : 4) : (widthMhz >= 40 ? 7 : 5);
    else phyMode = fiveGhz ? 0 : 1;
    cmd.phyMode = cpu_to_le32(phyMode);

    if (useHt) {
        cmd.htCaps = cpu_to_le32(peerHtCaps ? peerHtCaps : 0x006e);
        cmd.maxMpdu = cpu_to_le32(65535);
        cmd.mpduDensity = cpu_to_le32(8);
        cmd.rateCaps = cpu_to_le32(8u | (widthMhz >= 40 ? 2u : 0u) | 4u);
        cmd.numHtRates = cpu_to_le32(htCount);
    }
    if (useVht) cmd.vhtCaps = cpu_to_le32(peerVhtCaps);
    cmd.numLegacyRates = cpu_to_le32(legacyCount);

    WmiVhtRates vht = {};
    if (useVht) {
        vht.rxMcsSet = cpu_to_le32(vhtRxMap);
        vht.txMcsSet = cpu_to_le32(vhtTxMap);
    }

    u32 offset = 0;
    appendTlv(payload, &offset, TAG_STRUCT_PEER_ASSOC, &cmd, sizeof(cmd));
    appendTlv(payload, &offset, TAG_ARRAY_BYTE, legacyRates, (u16)legacyPadded);
    appendTlv(payload, &offset, TAG_ARRAY_BYTE, htRates, (u16)htPadded);
    appendTlv(payload, &offset, TAG_STRUCT_VHT_RATE_SET, &vht, sizeof(vht));

    const int res = sendWmiCmd(WMI_PEER_ASSOC_CMDID, payload, offset);
    IOFree(payload, totalSize);
    return res;
}

int QCAWMI::upVdev(u32 vdevId, u16 aid, const u8 *peerMac)
{
    if (!peerMac) return -1;
    WmiVdevUp up = {};
    up.id = cpu_to_le32(vdevId);
    up.associationId = cpu_to_le32(aid ? aid : 1);
    memcpy(up.bssid.address, peerMac, 6);
    u8 upTlv[sizeof(WmiTlvHeader) + sizeof(up)];
    u32 upOffset = 0;
    appendTlv(upTlv, &upOffset, TAG_STRUCT_VDEV_UP, &up, sizeof(up));
    return sendWmiCmd(WMI_VDEV_UP_CMDID, upTlv, upOffset);
}

int QCAWMI::installKey(u32 vdevId, const u8 *peerMac, u32 keyIndex, bool pairwise,
                       u32 cipher, const u8 *keyBytes, u32 keyLength, const u8 *rsc6)
{
    if (!peerMac || !keyBytes || !keyLength || keyLength > 32) return -1;
    WmiInstallKey cmd = {};
    cmd.vdevId = cpu_to_le32(vdevId);
    memcpy(cmd.peer.address, peerMac, 6);
    cmd.index = cpu_to_le32(keyIndex);
    cmd.flags = cpu_to_le32(pairwise ? 0U : 1U);
    cmd.cipher = cpu_to_le32(cipher);
    cmd.keyLength = cpu_to_le32(keyLength);
    if (!pairwise && cipher == 2 && keyLength == 32) {
        cmd.txMicLength = cpu_to_le32(8);
        cmd.rxMicLength = cpu_to_le32(8);
    }
    if (!pairwise && rsc6) {
        u64 rsc = 0;
        for (u32 i = 0; i < 6; ++i) rsc |= (u64)rsc6[i] << (i * 8);
        cmd.rsc.low = cpu_to_le32((u32)rsc);
        cmd.rsc.high = cpu_to_le32((u32)(rsc >> 32));
    }
    u32 paddedLen = (keyLength + 3u) & ~3u;
    u8 payload[sizeof(WmiTlvHeader) * 2 + sizeof(cmd) + 32] = {};
    u32 offset = 0;
    appendTlv(payload, &offset, TAG_STRUCT_INSTALL_KEY, &cmd, sizeof(cmd));
    WmiTlvHeader keyTlv = { cpu_to_le16((u16)paddedLen), cpu_to_le16(TAG_ARRAY_BYTE) };
    memcpy(payload + offset, &keyTlv, sizeof(keyTlv));
    offset += sizeof(keyTlv);
    memcpy(payload + offset, keyBytes, keyLength);
    offset += paddedLen;
    return sendWmiCmd(WMI_VDEV_INSTALL_KEY_CMDID, payload, offset);
}
