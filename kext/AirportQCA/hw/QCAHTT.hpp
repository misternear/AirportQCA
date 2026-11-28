//
//  QCAHTT.hpp
//  AirportQCA - Qualcomm Atheros QCA9377 Native macOS Driver
//
//  Host-Target Transport (HTT) data & RX ring plane for QCA9377.
//

#ifndef _QCA_HTT_HPP_
#define _QCA_HTT_HPP_

#include "../include/qca_compat.h"
#include "../include/qca_hw.h"
#include <sys/kpi_mbuf.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>

class QCAPCIDevice;

struct htt_tx_fragment32 { __le32 address; __le32 length; } __attribute__((packed));
struct htt_tx_descriptor {
    u8 flags0;
    __le16 flags1;
    __le16 length;
    __le16 msduId;
    __le32 fragmentsAddress;
    __le32 peerId;
} __attribute__((packed));
struct htt_tx_buffer {
    htt_tx_fragment32 fragments[2];
    ath10k_htc_hdr htc;
    u8 commandType;
    htt_tx_descriptor descriptor;
    u8 packet[0];
} __attribute__((packed, aligned(4)));

class QCAHTT {
public:
    QCAHTT(QCAPCIDevice *pci);
    ~QCAHTT();

    void resetForReboot();
    void teardown();
    bool init();
    UInt32 transmitPacket(mbuf_t m);
    int transmitRaw80211(mbuf_t m);
    int transmitRaw80211Bytes(const u8 *frame, u32 len);
    int transmitEthernetBytes(const u8 *frame, u32 len, bool forcePlaintext = false);
    void receivePackets();

    void setSecurityState(bool secure, bool portAuthorized) {
        fSecure = secure;
        fPortAuthorized = portAuthorized;
    }
    void clearPendingState();

private:
    struct RxMetaEntry {
        u8 status;
        bool fragment;
        bool hasPaddrId;
        u16 peerId;
        u16 bufId;
        u16 len;
    };

    int transmitBytes(const u8 *data, u32 packetLength, bool raw80211, bool forcePlaintext);
    int transmit(mbuf_t m, bool raw80211);
    void completeMsdu(u16 msduId);
    void handleHttMessage(const u8 *payload, u32 length);
    void serviceRxRing();
    void processSingleRxMsdu(const u8 *buf, u32 availLen, u8 mpduStatus, u16 peerId, u16 indicatedLen);

    QCAPCIDevice *fPci;
    u16 fNextMsduId;
    IOLock *fLock;
    IOBufferMemoryDescriptor *fPending[256];
    IODMACommand *fPendingCmds[256];

    IOBufferMemoryDescriptor *fRxRingMemory;
    IOBufferMemoryDescriptor *fRxBufferMemory;
    IOBufferMemoryDescriptor *fRxIndexMemory;
    IODMACommand *fRxRingCmd;
    IODMACommand *fRxBufferCmd;
    IODMACommand *fRxIndexCmd;

    u64 fRxRingPaddr;
    u64 fRxBuffersPaddr;
    u64 fRxIndexPaddr;

    u32 fRxReadIndex;
    u32 fRxFillIndex;
    u32 fRxMode; /* 0=unset, 1=RX_IND, 2=IN_ORD_PADDR_IND */
    u16 *fRxRingIds;
    u32 *fRxBufPaddrs;

    RxMetaEntry *fMetaQueue;
    u32 fMetaRead;
    u32 fMetaWrite;
    u32 fMetaCount;

    u8 *fRxMsgScratch;
    u8 *fRxAssembly;
    u8 *fRxEthOut;

    bool fSecure;
    bool fPortAuthorized;
};

#endif /* _QCA_HTT_HPP_ */
