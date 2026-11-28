//
// QCAHTT.cpp - QCA9377 HTT 3.x 32-bit transmit/receive data plane.
//

#include "QCAHTT.hpp"
#include "QCAPCIDevice.hpp"
#include "QCACopyEngine.hpp"
#include "QCAHTC.hpp"
#include <IOKit/network/IOOutputQueue.h>

static const u8 HTT_H2T_TX_FRAME = 1;
static const u8 HTT_T2H_VERSION_CONF = 0;
static const u8 HTT_T2H_RX_IND = 1;
static const u8 HTT_T2H_RX_FLUSH = 2;
static const u8 HTT_T2H_PEER_MAP = 3;
static const u8 HTT_T2H_PEER_UNMAP = 4;
static const u8 HTT_T2H_RX_ADDBA = 5;
static const u8 HTT_T2H_RX_DELBA = 6;
static const u8 HTT_T2H_TX_COMPLETE = 7;
static const u8 HTT_T2H_RX_FRAG_IND = 0xa;
static const u8 HTT_T2H_SEC_IND = 0xb;
static const u8 HTT_T2H_MGMT_TX_COMP = 0xe;
static const u8 HTT_T2H_RX_IN_ORD_PADDR_IND = 0x12;

static const u32 HTT_TX_EXT_TID_NON_QOS = 16;
static const u32 HTT_TX_EXT_TID_MGMT = 17;
static const u32 HTT_TX_PEER_INVALID = 0xFFFF;
static const u32 HTT_TX_PREFETCH_BYTES = 128;
static const u32 HTT_DESC_POSTPONED = 1U << 11;

static const u32 HTT_RX_RING_SIZE = 2048;
static const u32 HTT_RX_RING_FILL_LEVEL = (HTT_RX_RING_SIZE / 2) - 1; /* 1023 */
static const u32 HTT_RX_BUFFER_SIZE = 2048;
static const u16 HTT_RX_RING_FLAGS = 0xFFFF;
static const u32 HTT_RX_ASSEMBLY_BYTES = 16384 + 300;
static const u32 HTT_RX_MSG_SCRATCH_BYTES = 2048;
static const u32 HTT_RX_ETH_OUT_BYTES = 2048;

static inline u16 httLe16(const u8 *p) { return (u16)(p[0] | ((u16)p[1] << 8)); }
static inline u16 httBe16(const u8 *p) { return (u16)(((u16)p[0] << 8) | p[1]); }
static inline u32 httLe32(const u8 *p) {
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static IOBufferMemoryDescriptor *allocatePreparedDMA(size_t length)
{
    IOBufferMemoryDescriptor *memory = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, kIODirectionInOut | kIOMemoryHostPhysicallyContiguous,
        length, 0x00000000FFFFFFFFULL);
    if (!memory) return nullptr;
    if (memory->prepare() != kIOReturnSuccess) {
        memory->release();
        return nullptr;
    }
    return memory;
}

struct __attribute__((packed)) htt_rx_desc_offsets32 {
    __le16 mac80211Header;
    __le16 msduPayload;
    __le16 ppduStart;
    __le16 ppduEnd;
    __le16 mpduStart;
    __le16 mpduEnd;
    __le16 msduStart;
    __le16 msduEnd;
    __le16 attention;
    __le16 fragInfo;
};
struct __attribute__((packed)) htt_rx_ring32 {
    __le32 fwIndexAddress;
    __le32 ringAddress;
    __le16 ringLength;
    __le16 bufferSize;
    __le16 flags;
    __le16 initialIndex;
    htt_rx_desc_offsets32 offsets;
};
struct __attribute__((packed)) htt_rx_ring_setup32 {
    u8 ringCount;
    __le16 reserved;
    htt_rx_ring32 ring;
};
struct __attribute__((packed)) htt_rx_ring_command32 {
    u8 messageType;
    htt_rx_ring_setup32 setup;
};
static_assert(sizeof(htt_tx_buffer) == 40, "ath10k QCA9377 HTT TX buffer ABI mismatch");
static_assert(sizeof(htt_rx_ring32) == 36, "ath10k QCA9377 HTT RX ring ABI mismatch");
static_assert(sizeof(htt_rx_ring_command32) == 40, "ath10k QCA9377 HTT RX setup ABI mismatch");

QCAHTT::QCAHTT(QCAPCIDevice *pci)
    : fPci(pci), fNextMsduId(0), fLock(IOLockAlloc()),
      fRxRingMemory(nullptr), fRxBufferMemory(nullptr), fRxIndexMemory(nullptr),
      fRxRingCmd(nullptr), fRxBufferCmd(nullptr), fRxIndexCmd(nullptr),
      fRxRingPaddr(0), fRxBuffersPaddr(0), fRxIndexPaddr(0),
      fRxReadIndex(0), fRxFillIndex(0), fRxMode(0),
      fRxRingIds(static_cast<u16 *>(IOMalloc(sizeof(u16) * HTT_RX_RING_SIZE))),
      fRxBufPaddrs(static_cast<u32 *>(IOMalloc(sizeof(u32) * HTT_RX_RING_FILL_LEVEL))),
      fMetaQueue(static_cast<RxMetaEntry *>(IOMalloc(sizeof(RxMetaEntry) * HTT_RX_RING_SIZE))),
      fMetaRead(0), fMetaWrite(0), fMetaCount(0),
      fRxMsgScratch(static_cast<u8 *>(IOMalloc(HTT_RX_MSG_SCRATCH_BYTES))),
      fRxAssembly(static_cast<u8 *>(IOMalloc(HTT_RX_ASSEMBLY_BYTES))),
      fRxEthOut(static_cast<u8 *>(IOMalloc(HTT_RX_ETH_OUT_BYTES))),
      fSecure(false), fPortAuthorized(false)
{
    memset(fPending, 0, sizeof(fPending));
    memset(fPendingCmds, 0, sizeof(fPendingCmds));
    if (fRxRingIds) memset(fRxRingIds, 0, sizeof(u16) * HTT_RX_RING_SIZE);
    if (fRxBufPaddrs) memset(fRxBufPaddrs, 0, sizeof(u32) * HTT_RX_RING_FILL_LEVEL);
    if (fMetaQueue) memset(fMetaQueue, 0, sizeof(RxMetaEntry) * HTT_RX_RING_SIZE);
}

void QCAHTT::resetForReboot()
{
    if (fLock) IOLockLock(fLock);
    for (u32 i = 0; i < 256; ++i) {
        if (fPci) fPci->unmapDmaBuffer(&fPendingCmds[i]);
        if (fPending[i]) {
            fPending[i]->complete();
            fPending[i]->release();
            fPending[i] = nullptr;
        }
    }
    if (fLock) IOLockUnlock(fLock);
    if (fRxRingIds) memset(fRxRingIds, 0, sizeof(u16) * HTT_RX_RING_SIZE);
    if (fRxBufPaddrs) memset(fRxBufPaddrs, 0, sizeof(u32) * HTT_RX_RING_FILL_LEVEL);
    if (fMetaQueue) memset(fMetaQueue, 0, sizeof(RxMetaEntry) * HTT_RX_RING_SIZE);
    fRxReadIndex = 0;
    fRxFillIndex = 0;
    fRxMode = 0;
    fNextMsduId = 0;
    clearPendingState();
}

void QCAHTT::teardown()
{
    resetForReboot();
    if (fPci) {
        fPci->unmapDmaBuffer(&fRxRingCmd);
        fPci->unmapDmaBuffer(&fRxBufferCmd);
        fPci->unmapDmaBuffer(&fRxIndexCmd);
    }
    if (fRxRingMemory) { fRxRingMemory->complete(); fRxRingMemory->release(); fRxRingMemory = nullptr; }
    if (fRxBufferMemory) { fRxBufferMemory->complete(); fRxBufferMemory->release(); fRxBufferMemory = nullptr; }
    if (fRxIndexMemory) { fRxIndexMemory->complete(); fRxIndexMemory->release(); fRxIndexMemory = nullptr; }
    fRxRingPaddr = 0;
    fRxBuffersPaddr = 0;
    fRxIndexPaddr = 0;
}

QCAHTT::~QCAHTT()
{
    teardown();
    if (fLock) {
        IOLockFree(fLock);
        fLock = nullptr;
    }
    if (fRxRingIds) { IOFree(fRxRingIds, sizeof(u16) * HTT_RX_RING_SIZE); fRxRingIds = nullptr; }
    if (fRxBufPaddrs) { IOFree(fRxBufPaddrs, sizeof(u32) * HTT_RX_RING_FILL_LEVEL); fRxBufPaddrs = nullptr; }
    if (fMetaQueue) { IOFree(fMetaQueue, sizeof(RxMetaEntry) * HTT_RX_RING_SIZE); fMetaQueue = nullptr; }
    if (fRxMsgScratch) { IOFree(fRxMsgScratch, HTT_RX_MSG_SCRATCH_BYTES); fRxMsgScratch = nullptr; }
    if (fRxAssembly) { IOFree(fRxAssembly, HTT_RX_ASSEMBLY_BYTES); fRxAssembly = nullptr; }
    if (fRxEthOut) { IOFree(fRxEthOut, HTT_RX_ETH_OUT_BYTES); fRxEthOut = nullptr; }
}

void QCAHTT::clearPendingState()
{
    fSecure = false;
    fPortAuthorized = false;
    fMetaRead = fMetaWrite = fMetaCount = 0;
}

bool QCAHTT::init()
{
    resetForReboot();
    qca_info("Initializing HTT 3.x data plane");
    QCAHTC *htc = fPci->getHTC();
    if (!htc || !fLock || !fRxRingIds || !fRxBufPaddrs || !fMetaQueue ||
        !fRxMsgScratch || !fRxAssembly || !fRxEthOut) return false;

    u8 versionRequest[4] = { 0, 0, 0, 0 }; /* HTT_H2T_MSG_TYPE_VERSION_REQ */
    if (htc->send(ATH10K_HTC_EP_2, versionRequest, 1) != 0) {
        qca_err("Failed to send HTT VERSION_REQ");
        return false;
    }
    u8 versionResponse[64] = {};
    u32 versionLength = sizeof(versionResponse);
    bool gotVersion = false;
    for (int retry = 0; retry < 1000; ++retry) {
        versionLength = sizeof(versionResponse);
        if (htc->recv(ATH10K_HTC_EP_2, versionResponse, &versionLength) == 0 &&
            versionLength >= 4 && versionResponse[0] == HTT_T2H_VERSION_CONF) {
            gotVersion = true;
            qca_info("HTT version %u.%u confirmed", versionResponse[2], versionResponse[1]);
            break;
        }
        qca_mdelay(1);
    }
    if (!gotVersion) {
        qca_err("Timed out waiting for HTT VERSION_CONF");
        return false;
    }

    const size_t ringBytes = HTT_RX_RING_SIZE * sizeof(__le32);
    const size_t buffersBytes = HTT_RX_RING_FILL_LEVEL * HTT_RX_BUFFER_SIZE;
    if (!fRxRingMemory) {
        fRxRingMemory = allocatePreparedDMA(ringBytes);
        if (!fRxRingMemory || !fRxRingMemory->getBytesNoCopy() ||
            !fPci->mapDmaBuffer(fRxRingMemory, &fRxRingCmd, &fRxRingPaddr)) {
            qca_err("Unable to allocate/map 32-bit HTT RX ring DMA memory");
            return false;
        }
    }
    if (!fRxBufferMemory) {
        fRxBufferMemory = allocatePreparedDMA(buffersBytes);
        if (!fRxBufferMemory || !fRxBufferMemory->getBytesNoCopy() ||
            !fPci->mapDmaBuffer(fRxBufferMemory, &fRxBufferCmd, &fRxBuffersPaddr)) {
            qca_err("Unable to allocate/map 32-bit HTT RX buffer DMA memory");
            return false;
        }
    }
    if (!fRxIndexMemory) {
        fRxIndexMemory = allocatePreparedDMA(sizeof(__le32));
        if (!fRxIndexMemory || !fRxIndexMemory->getBytesNoCopy() ||
            !fPci->mapDmaBuffer(fRxIndexMemory, &fRxIndexCmd, &fRxIndexPaddr)) {
            qca_err("Unable to allocate/map 32-bit HTT RX index DMA memory");
            return false;
        }
    }

    memset(fRxBufferMemory->getBytesNoCopy(), 0, buffersBytes);
    fPci->syncDmaBuffer(fRxBufferCmd, 0, buffersBytes, true);

    auto *ring = (volatile __le32 *)fRxRingMemory->getBytesNoCopy();
    memset((void *)ring, 0, ringBytes);
    for (u32 i = 0; i < HTT_RX_RING_FILL_LEVEL; ++i) {
        u32 paddr = (u32)(fRxBuffersPaddr + (u64)i * HTT_RX_BUFFER_SIZE);
        fRxBufPaddrs[i] = paddr;
        fRxRingIds[i] = (u16)i;
        ring[i] = cpu_to_le32(paddr);
    }
    fPci->syncDmaBuffer(fRxRingCmd, 0, ringBytes, true);

    auto *index = (__le32 *)fRxIndexMemory->getBytesNoCopy();
    *index = cpu_to_le32(HTT_RX_RING_FILL_LEVEL);
    fPci->syncDmaBuffer(fRxIndexCmd, 0, sizeof(__le32), true);

    fRxReadIndex = 0;
    fRxFillIndex = HTT_RX_RING_FILL_LEVEL;

    htt_rx_ring_command32 command = {};
    command.messageType = 2; /* HTT_H2T_MSG_TYPE_RX_RING_CFG */
    command.setup.ringCount = 1;
    command.setup.ring.fwIndexAddress = cpu_to_le32((u32)fRxIndexPaddr);
    command.setup.ring.ringAddress = cpu_to_le32((u32)fRxRingPaddr);
    command.setup.ring.ringLength = cpu_to_le16(HTT_RX_RING_SIZE);
    command.setup.ring.bufferSize = cpu_to_le16(HTT_RX_BUFFER_SIZE);
    command.setup.ring.flags = cpu_to_le16(HTT_RX_RING_FLAGS);
    command.setup.ring.initialIndex = cpu_to_le16((u16)fRxFillIndex);
    command.setup.ring.offsets.mac80211Header = cpu_to_le16(59);
    command.setup.ring.offsets.msduPayload = cpu_to_le16(75);
    command.setup.ring.offsets.ppduStart = cpu_to_le16(21);
    command.setup.ring.offsets.ppduEnd = cpu_to_le16(31);
    command.setup.ring.offsets.mpduStart = cpu_to_le16(3);
    command.setup.ring.offsets.mpduEnd = cpu_to_le16(20);
    command.setup.ring.offsets.msduStart = cpu_to_le16(6);
    command.setup.ring.offsets.msduEnd = cpu_to_le16(10);
    command.setup.ring.offsets.attention = cpu_to_le16(1);
    command.setup.ring.offsets.fragInfo = cpu_to_le16(2);
    OSSynchronizeIO();
    if (htc->send(ATH10K_HTC_EP_2, &command, sizeof(command)) != 0) {
        qca_err("Unable to configure QCA9377 HTT RX ring");
        return false;
    }

    u8 aggrCfg[3] = { 5 /* HTT_H2T_MSG_TYPE_AGGR_CFG */, 64, 3 };
    htc->send(ATH10K_HTC_EP_2, aggrCfg, sizeof(aggrCfg));

    qca_info("Configured QCA9377 HTT RX ring: %u entries, %u initially posted",
             HTT_RX_RING_SIZE, HTT_RX_RING_FILL_LEVEL);
    return true;
}

int QCAHTT::transmitBytes(const u8 *data, u32 packetLength, bool raw80211, bool forcePlaintext)
{
    if (!data || !fLock) return kIOReturnBadArgument;
    QCACopyEngine *ce = fPci->getCopyEngine();
    if (!ce) return kIOReturnNotReady;
    if (!packetLength || packetLength > 65535) return kIOReturnMessageTooLarge;

    const u32 prefetch = raw80211
        ? (packetLength < 50 ? packetLength : 50)
        : (packetLength < 50 ? packetLength : 50);
    const u32 paddedPrefetch = (prefetch + 3u) & ~3u;
    const u32 dmaLength = (u32)sizeof(htt_tx_buffer) + packetLength;
    IOBufferMemoryDescriptor *dma = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, kIODirectionInOut | kIOMemoryHostPhysicallyContiguous,
        dmaLength, 0x00000000FFFFFFFFULL);
    if (!dma || dma->prepare() != kIOReturnSuccess) {
        if (dma) dma->release();
        return kIOReturnNoMemory;
    }
    auto *tx = (htt_tx_buffer *)dma->getBytesNoCopy();
    IODMACommand *txCmd = nullptr;
    u64 baseAddress = 0;
    if (!tx || !fPci->mapDmaBuffer(dma, &txCmd, &baseAddress)) {
        dma->complete(); dma->release();
        return kIOReturnNoResources;
    }
    memset(tx, 0, sizeof(*tx));
    memcpy(tx->packet, data, packetLength);

    IOLockLock(fLock);
    u32 attempts = 0;
    u16 msduId = fNextMsduId;
    while (fPending[msduId] && attempts++ < 256) msduId = (u16)((msduId + 1) & 0xff);
    if (attempts >= 256) {
        IOLockUnlock(fLock);
        fPci->unmapDmaBuffer(&txCmd);
        dma->complete(); dma->release();
        return kIOReturnNoResources;
    }
    fNextMsduId = (u16)((msduId + 1) & 0xff);
    fPending[msduId] = dma;
    fPendingCmds[msduId] = txCmd;
    IOLockUnlock(fLock);

    tx->fragments[0].address = cpu_to_le32((u32)(baseAddress + sizeof(*tx)));
    tx->fragments[0].length = cpu_to_le32(packetLength);
    tx->htc.eid = ATH10K_HTC_EP_2;
    tx->htc.flags = 0;
    tx->htc.len = cpu_to_le16((u16)(sizeof(tx->commandType) + sizeof(tx->descriptor) + paddedPrefetch));
    tx->commandType = HTT_H2T_TX_FRAME;

    if (raw80211) {
        tx->descriptor.flags0 = 0x65; /* MGMT: pkt_type=3 (0x60) | MAC_HDR_PRESENT(1) | NO_ENCRYPT(4) */
        tx->descriptor.flags1 = cpu_to_le16((u16)(((HTT_TX_EXT_TID_MGMT & 0x1fU) << 6) | HTT_DESC_POSTPONED));
        tx->descriptor.fragmentsAddress = cpu_to_le32((u32)(baseAddress + sizeof(*tx)));
    } else {
        const bool encrypt = fSecure && fPortAuthorized && !forcePlaintext;
        tx->descriptor.flags0 = encrypt ? 0x42 : 0x46; /* ETHERNET (2<<5) | HW/SW flags */
        tx->descriptor.flags1 = cpu_to_le16((u16)(((HTT_TX_EXT_TID_NON_QOS & 0x1fU) << 6) | HTT_DESC_POSTPONED));
        tx->descriptor.fragmentsAddress = cpu_to_le32((u32)baseAddress);
    }

    tx->descriptor.length = cpu_to_le16((u16)packetLength);
    tx->descriptor.msduId = cpu_to_le16(msduId);
    tx->descriptor.peerId = cpu_to_le32(HTT_TX_PEER_INVALID);
    fPci->syncDmaBuffer(txCmd, 0, dmaLength, true);

    /* Wait: sizeof(htt_tx_buffer) == 40 holds tx->packet[0] right at offset 40,
       where tx->packet ALREADY has the first prefetch bytes copied at line 213! */
    const u32 ceLength = (u32)(sizeof(tx->htc) + sizeof(tx->commandType) + sizeof(tx->descriptor) + paddedPrefetch);
    int result = ce->send(4, &tx->htc, ceLength, (u16)(ATH10K_HTC_EP_2 << 2));
    if (result != 0) {
        IOLockLock(fLock);
        if (fPending[msduId] == dma) {
            fPending[msduId] = nullptr;
            fPendingCmds[msduId] = nullptr;
        }
        IOLockUnlock(fLock);
        fPci->unmapDmaBuffer(&txCmd);
        dma->complete(); dma->release();
        return kIOReturnOutputDropped;
    }
    return kIOReturnOutputSuccess;
}

int QCAHTT::transmit(mbuf_t m, bool raw80211)
{
    if (!m || mbuf_type(m) == MBUF_TYPE_FREE) return kIOReturnOutputDropped;
    const u32 packetLength = (mbuf_flags(m) & MBUF_PKTHDR) ? (u32)mbuf_pkthdr_len(m) : (u32)mbuf_len(m);
    if (!packetLength || packetLength > 2048) return kIOReturnMessageTooLarge;
    u8 *linear = static_cast<u8 *>(IOMalloc(packetLength));
    if (!linear) return kIOReturnNoMemory;
    if (mbuf_copydata(m, 0, packetLength, linear) != 0) {
        IOFree(linear, packetLength);
        return kIOReturnOutputDropped;
    }
    const bool isEapol = !raw80211 && packetLength >= 14 && linear[12] == 0x88 && linear[13] == 0x8e;
    int res = transmitBytes(linear, packetLength, raw80211, isEapol && !fPortAuthorized);
    IOFree(linear, packetLength);
    if (res == kIOReturnOutputSuccess) fPci->freePacket(m);
    return res;
}

UInt32 QCAHTT::transmitPacket(mbuf_t m)
{
    return static_cast<UInt32>(transmit(m, false));
}

int QCAHTT::transmitRaw80211(mbuf_t m)
{
    return transmit(m, true);
}

int QCAHTT::transmitRaw80211Bytes(const u8 *frame, u32 len)
{
    return transmitBytes(frame, len, true, true);
}

int QCAHTT::transmitEthernetBytes(const u8 *frame, u32 len, bool forcePlaintext)
{
    return transmitBytes(frame, len, false, forcePlaintext);
}

void QCAHTT::completeMsdu(u16 msduId)
{
    if (msduId >= 256 || !fLock) return;
    IOLockLock(fLock);
    IOBufferMemoryDescriptor *dma = fPending[msduId];
    IODMACommand *txCmd = fPendingCmds[msduId];
    fPending[msduId] = nullptr;
    fPendingCmds[msduId] = nullptr;
    IOLockUnlock(fLock);
    fPci->unmapDmaBuffer(&txCmd);
    if (dma) {
        dma->complete();
        dma->release();
    }
}

void QCAHTT::handleHttMessage(const u8 *p, u32 length)
{
    if (!p || length < 4) return;
    const u8 type = p[0];

    if (type == HTT_T2H_TX_COMPLETE) {
        const u32 numMsdu = p[2];
        if (numMsdu <= 255 && length >= 4 + numMsdu * sizeof(__le16)) {
            for (u32 i = 0; i < numMsdu; ++i) {
                completeMsdu(httLe16(p + 4 + i * 2));
            }
        }
        return;
    }

    if (type == HTT_T2H_MGMT_TX_COMP) {
        if (length >= 16) {
            u16 descId = httLe16(p + 4);
            completeMsdu(descId);
        }
        return;
    }

    if (type == HTT_T2H_PEER_MAP) {
        if (length >= 16) {
            const u16 peerId = httLe16(p + 2);
            const u8 vdevId = p[4];
            u8 mac[6];
            memcpy(mac, p + 6, 6);
            fPci->handlePeerMap(peerId, vdevId, mac, true);
        }
        return;
    }

    if (type == HTT_T2H_PEER_UNMAP) {
        if (length >= 4) {
            const u16 peerId = httLe16(p + 2);
            fPci->handlePeerMap(peerId, 0, nullptr, false);
        }
        return;
    }

    if (type == HTT_T2H_SEC_IND) {
        if (length >= 12) {
            const u16 peerId = httLe16(p + 2);
            const u8 secType = p[1] & 0x7f;
            fPci->handleSecInd(peerId, secType);
        }
        return;
    }

    if (type == HTT_T2H_RX_IND) {
        /* Note: HTC payload strips the 8-byte HTC header, so offsets are -8 vs Ath10kRxSetup. */
        if (length < 48 || fRxMode == 2) return;
        fRxMode = 1;
        const u16 peerId = httLe16(p + 2);
        const u32 ranges = httLe32(p + 4) >> 24;
        const u32 fwBytes = httLe16(p + 44);
        const u32 offset = 48 + ((fwBytes + 3u) & ~3u);
        if (offset > length || ranges > (length - offset) / 4) return;
        for (u32 i = 0; i < ranges; ++i) {
            const u32 mpduCount = p[offset + 4 * i];
            const u8 mpduStatus = p[offset + 4 * i + 1];
            for (u32 m = 0; m < mpduCount && fMetaCount < HTT_RX_RING_SIZE; ++m) {
                RxMetaEntry &e = fMetaQueue[fMetaWrite];
                e.status = mpduStatus;
                e.fragment = false;
                e.hasPaddrId = false;
                e.peerId = peerId;
                e.bufId = 0;
                e.len = 0;
                fMetaWrite = (fMetaWrite + 1) & (HTT_RX_RING_SIZE - 1);
                ++fMetaCount;
            }
        }
        return;
    }

    if (type == HTT_T2H_RX_FRAG_IND) {
        if (length < 12 || fRxMode == 2) return;
        fRxMode = 1;
        const u16 peerId = httLe16(p + 2);
        if (fMetaCount < HTT_RX_RING_SIZE) {
            RxMetaEntry &e = fMetaQueue[fMetaWrite];
            e.status = (p[12] & 1) ? 8 : 1;
            e.fragment = true;
            e.hasPaddrId = false;
            e.peerId = peerId;
            e.bufId = 0;
            e.len = 0;
            fMetaWrite = (fMetaWrite + 1) & (HTT_RX_RING_SIZE - 1);
            ++fMetaCount;
        }
        return;
    }

    if (type == HTT_T2H_RX_IN_ORD_PADDR_IND) {
        if (length < 8 || fRxMode == 1) return;
        fRxMode = 2;
        if (p[1] & 0x20) return; /* offload format not used */
        const u16 peerId = httLe16(p + 2);
        const u16 msduCount = httLe16(p + 6);
        if (msduCount > 256 || length < 8 + (u32)msduCount * 8) return;
        for (u32 i = 0; i < msduCount && fMetaCount < HTT_RX_RING_SIZE; ++i) {
            const u32 paddr = httLe32(p + 8 + i * 8);
            const u16 msduLen = httLe16(p + 12 + i * 8);
            const u8 discard = p[14 + i * 8] & 1;
            u16 foundId = 0xffffu;
            for (u32 k = 0; k < HTT_RX_RING_FILL_LEVEL; ++k) {
                if (fRxBufPaddrs[k] == paddr) { foundId = (u16)k; break; }
            }
            if (foundId == 0xffffu) continue;
            RxMetaEntry &e = fMetaQueue[fMetaWrite];
            e.status = discard ? 8 : 1;
            e.fragment = (p[1] & 0x40) != 0;
            e.hasPaddrId = true;
            e.peerId = peerId;
            e.bufId = foundId;
            e.len = msduLen;
            fMetaWrite = (fMetaWrite + 1) & (HTT_RX_RING_SIZE - 1);
            ++fMetaCount;
        }
        return;
    }

    if (type == HTT_T2H_RX_ADDBA || type == HTT_T2H_RX_DELBA || type == HTT_T2H_RX_FLUSH) {
        return;
    }
}

void QCAHTT::processSingleRxMsdu(const u8 *d, u32 availLen, u8 mpduStatus, u16 peerId, u16 indicatedLen)
{
    if (!d || availLen < 300 || mpduStatus != 1 || !fRxEthOut) return;
    const u32 attention = httLe32(d + 4);
    const u32 bad = (1u << 3) | (1u << 4) | (1u << 7) | (1u << 8) | (1u << 9) | (1u << 13) |
                    (1u << 16) | (1u << 17) | (1u << 24) | (1u << 27) | (1u << 28) | (1u << 29) | (1u << 30);
    if (!(attention & 0x80000000u) || (attention & bad)) return;

    const u32 length = indicatedLen ? indicatedLen : (httLe32(d + 24) & 0x3fffu);
    const u32 mode = (httLe32(d + 32) >> 8) & 3u;
    const u32 info = httLe32(d + 12);
    const bool encrypted = (info & (1u << 13)) != 0;
    const u8 *p = d + 300;
    if (length > availLen - 300 || length < 14) return;

    auto emitAmsdu = [&](const u8 *basePtr, u32 totalLen) {
        u32 pos = 0;
        while (pos + 14 <= totalLen) {
            const u8 *h = basePtr + pos;
            const u32 subLen = httBe16(h + 12);
            if (subLen < 8 || subLen > 1520 || 14 + subLen > totalLen - pos) break;
            const u8 *pay = h + 14;
            u32 ethLen = 0;
            if (pay[0] == 0xaa && pay[1] == 0xaa && pay[2] == 3 &&
                pay[3] == 0 && pay[4] == 0 && (pay[5] == 0 || pay[5] == 0xf8)) {
                ethLen = 14 + subLen - 8;
                if (ethLen <= HTT_RX_ETH_OUT_BYTES) {
                    memcpy(fRxEthOut, h, 12);
                    fRxEthOut[12] = pay[6];
                    fRxEthOut[13] = pay[7];
                    memcpy(fRxEthOut + 14, pay + 8, subLen - 8);
                    fPci->deliverEthRx(fRxEthOut, ethLen, encrypted, peerId);
                }
            } else if (subLen >= 2 && httBe16(pay) > 0x05dcu) {
                ethLen = 14 + subLen - 2;
                if (ethLen <= HTT_RX_ETH_OUT_BYTES) {
                    memcpy(fRxEthOut, h, 12);
                    fRxEthOut[12] = pay[0];
                    fRxEthOut[13] = pay[1];
                    memcpy(fRxEthOut + 14, pay + 2, subLen - 2);
                    fPci->deliverEthRx(fRxEthOut, ethLen, encrypted, peerId);
                }
            }
            const u32 padded = (14 + subLen + 3u) & ~3u;
            if (pos + 14 + subLen >= totalLen) break;
            pos += padded;
        }
    };

    if (mode == 3) {
        emitAmsdu(p, length);
        return;
    }

    if (mode == 2) {
        if (httBe16(p + 12) <= 0x05dcu) {
            emitAmsdu(p, length);
            return;
        }
        if (length <= HTT_RX_ETH_OUT_BYTES) {
            memcpy(fRxEthOut, p, length);
            fPci->deliverEthRx(fRxEthOut, length, encrypted, peerId);
        }
        return;
    }

    if (mode != 1 || length < 32) return;
    const u16 fc = httLe16(p);
    const bool qos = (fc & 0x80) != 0;
    const u32 headerLen = (qos && !(p[24] == 0xaa && p[25] == 0xaa && p[26] == 3)) ? 26 : 24;
    if ((fc & 0x037cu) != 0x0208 || length < headerLen + 8) return;
    if (qos && headerLen == 26 && (p[24] & 0x80)) {
        emitAmsdu(p + headerLen, length - headerLen);
        return;
    }
    const u8 *llc = p + headerLen;
    if (llc[0] != 0xaa || llc[1] != 0xaa || llc[2] != 3 || llc[3] || llc[4] ||
        (llc[5] != 0 && llc[5] != 0xf8))
        return;
    const u32 ethLen = length - headerLen - 8 + 14;
    if (ethLen <= HTT_RX_ETH_OUT_BYTES) {
        memcpy(fRxEthOut, p + 4, 6);
        memcpy(fRxEthOut + 6, p + 16, 6);
        fRxEthOut[12] = llc[6];
        fRxEthOut[13] = llc[7];
        memcpy(fRxEthOut + 14, p + headerLen + 8, length - headerLen - 8);
        fPci->deliverEthRx(fRxEthOut, ethLen, encrypted, peerId);
    }
}

void QCAHTT::serviceRxRing()
{
    if (!fRxBufferMemory || !fRxRingMemory || !fRxIndexMemory || !fMetaCount) return;
    u8 *poolBase = static_cast<u8 *>(fRxBufferMemory->getBytesNoCopy());
    auto *ring = (volatile __le32 *)fRxRingMemory->getBytesNoCopy();

    u32 budget = 64;
    while (fMetaCount > 0 && budget-- > 0) {
        const RxMetaEntry &head = fMetaQueue[fMetaRead];
        const u16 bufId = head.hasPaddrId ? head.bufId : fRxRingIds[fRxReadIndex];
        if (bufId >= HTT_RX_RING_FILL_LEVEL) {
            fMetaRead = (fMetaRead + 1) & (HTT_RX_RING_SIZE - 1);
            --fMetaCount;
            continue;
        }
        const u64 bufOff = (u64)bufId * HTT_RX_BUFFER_SIZE;
        fPci->syncDmaBuffer(fRxBufferCmd, bufOff, HTT_RX_BUFFER_SIZE, false);
        const u8 *first = poolBase + bufOff;
        if (!(httLe32(first + 4) & 0x80000000u)) {
            break; /* DMA completion not visible yet */
        }

        const u32 chain = first[10];
        const u32 frags = 1u + chain;
        if (head.hasPaddrId && frags > fMetaCount) {
            break; /* wait for full chain metadata */
        }

        u16 consumedIds[16];
        u32 consumed = 0;
        const u8 status = head.status;
        const u16 peerId = head.peerId;
        const u16 indLen = head.len;

        if (frags <= 16) {
            for (u32 k = 0; k < frags; ++k) {
                u16 partId;
                if (head.hasPaddrId) {
                    const RxMetaEntry &me = fMetaQueue[fMetaRead];
                    partId = me.bufId;
                    fMetaRead = (fMetaRead + 1) & (HTT_RX_RING_SIZE - 1);
                    --fMetaCount;
                } else {
                    partId = fRxRingIds[(fRxReadIndex + k) & (HTT_RX_RING_SIZE - 1)];
                }
                consumedIds[consumed++] = partId;
            }
            if (!head.hasPaddrId) {
                fRxReadIndex = (fRxReadIndex + frags) & (HTT_RX_RING_SIZE - 1);
                fMetaRead = (fMetaRead + 1) & (HTT_RX_RING_SIZE - 1);
                --fMetaCount;
            }

            if (frags == 1) {
                processSingleRxMsdu(first, HTT_RX_BUFFER_SIZE, status, peerId, indLen);
            } else if (frags * HTT_RX_BUFFER_SIZE <= HTT_RX_ASSEMBLY_BYTES) {
                for (u32 k = 0; k < frags; ++k) {
                    const u64 pOff = (u64)consumedIds[k] * HTT_RX_BUFFER_SIZE;
                    if (k > 0) fPci->syncDmaBuffer(fRxBufferCmd, pOff, HTT_RX_BUFFER_SIZE, false);
                    memcpy(fRxAssembly + k * HTT_RX_BUFFER_SIZE, poolBase + pOff, HTT_RX_BUFFER_SIZE);
                }
                processSingleRxMsdu(fRxAssembly, frags * HTT_RX_BUFFER_SIZE, status, peerId, indLen);
            }
        } else {
            /* Oversized chain: consume and recycle safely */
            for (u32 k = 0; k < frags; ++k) {
                u16 partId;
                if (head.hasPaddrId) {
                    partId = fMetaQueue[fMetaRead].bufId;
                    fMetaRead = (fMetaRead + 1) & (HTT_RX_RING_SIZE - 1);
                    --fMetaCount;
                } else {
                    partId = fRxRingIds[fRxReadIndex];
                    fRxReadIndex = (fRxReadIndex + 1) & (HTT_RX_RING_SIZE - 1);
                }
                if (partId < HTT_RX_RING_FILL_LEVEL) {
                    const u64 rOff = (u64)partId * HTT_RX_BUFFER_SIZE;
                    memset(poolBase + rOff, 0, HTT_RX_BUFFER_SIZE);
                    OSSynchronizeIO();
                    fRxRingIds[fRxFillIndex] = partId;
                    ring[fRxFillIndex] = cpu_to_le32(fRxBufPaddrs[partId]);
                    fRxFillIndex = (fRxFillIndex + 1) & (HTT_RX_RING_SIZE - 1);
                }
            }
            if (!head.hasPaddrId) {
                fMetaRead = (fMetaRead + 1) & (HTT_RX_RING_SIZE - 1);
                --fMetaCount;
            }
            continue;
        }

        for (u32 k = 0; k < consumed; ++k) {
            u16 id = consumedIds[k];
            if (id < HTT_RX_RING_FILL_LEVEL) {
                const u64 rOff = (u64)id * HTT_RX_BUFFER_SIZE;
                memset(poolBase + rOff, 0, HTT_RX_BUFFER_SIZE);
                OSSynchronizeIO();
                fRxRingIds[fRxFillIndex] = id;
                ring[fRxFillIndex] = cpu_to_le32(fRxBufPaddrs[id]);
                fRxFillIndex = (fRxFillIndex + 1) & (HTT_RX_RING_SIZE - 1);
            }
        }
    }

    fPci->syncDmaBuffer(fRxRingCmd, 0, HTT_RX_RING_SIZE * sizeof(__le32), true);
    auto *index = (__le32 *)fRxIndexMemory->getBytesNoCopy();
    *index = cpu_to_le32(fRxFillIndex);
    fPci->syncDmaBuffer(fRxIndexCmd, 0, sizeof(__le32), true);
    OSSynchronizeIO();
}

void QCAHTT::receivePackets()
{
    QCAHTC *htc = fPci->getHTC();
    if (!htc || !fRxMsgScratch) return;
    for (u32 count = 0; count < 64; ++count) {
        u32 payloadLength = HTT_RX_MSG_SCRATCH_BYTES;
        if (htc->recv(ATH10K_HTC_EP_2, fRxMsgScratch, &payloadLength) != 0) break;
        handleHttMessage(fRxMsgScratch, payloadLength);
    }
    serviceRxRing();
}
