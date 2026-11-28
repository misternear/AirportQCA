//
//  QCAWMI.hpp
//  AirportQCA - Qualcomm Atheros QCA9377 Native macOS Driver
//
//  WMI-TLV control plane engine for QCA9377.
//

#ifndef _QCA_WMI_HPP_
#define _QCA_WMI_HPP_

#include "../include/qca_compat.h"
#include "../include/qca_hw.h"
#include "../include/QCABSS.hpp"
#include "../include/Apple80211/Apple80211.h"
#include <IOKit/IOBufferMemoryDescriptor.h>

class QCAPCIDevice;

/* WMI Command IDs */
enum wmi_cmd_id {
    WMI_INIT_CMDID                      = 0x0001,
    WMI_START_SCAN_CMDID                = 0x3001,
    WMI_STOP_SCAN_CMDID                 = 0x3002,
    WMI_SCAN_CHAN_LIST_CMDID            = 0x3003,
    WMI_PDEV_SET_REGDOMAIN_CMDID        = 0x4001,
    WMI_PDEV_SET_PARAM_CMDID            = 0x4003,
    WMI_PDEV_SET_WMM_PARAMS_CMDID       = 0x4006,
    WMI_VDEV_CREATE_CMDID               = 0x5001,
    WMI_VDEV_DELETE_CMDID               = 0x5002,
    WMI_VDEV_START_REQUEST_CMDID        = 0x5003,
    WMI_VDEV_RESTART_REQUEST_CMDID      = 0x5004,
    WMI_VDEV_UP_CMDID                   = 0x5005,
    WMI_VDEV_STOP_CMDID                 = 0x5006,
    WMI_VDEV_DOWN_CMDID                 = 0x5007,
    WMI_VDEV_SET_PARAM_CMDID            = 0x5008,
    WMI_VDEV_INSTALL_KEY_CMDID          = 0x5009,
    WMI_PEER_CREATE_CMDID               = 0x6001,
    WMI_PEER_DELETE_CMDID               = 0x6002,
    WMI_PEER_SET_PARAM_CMDID            = 0x6004,
    WMI_PEER_ASSOC_CMDID                = 0x6005,
    WMI_ECHO_CMDID                      = 0x1d001,
};

struct wmi_tlv {
    __le16 len;
    __le16 tag;
} __attribute__((packed));

class QCAWMI {
public:
    QCAWMI(QCAPCIDevice *pci);
    ~QCAWMI();

    void reset();
    bool init();

    int sendInitCmd();
    int waitServiceReady();
    int waitReady(u8 mac[6]);
    void pollEvents();

    int setPdevParam(u32 paramId, u32 value);
    int setScanChannelList();
    int createVdev(u32 vdevId, const u8 *mac);
    int deleteVdev(u32 vdevId);
    int startVdevAsync(u32 vdevId, u32 channel, u32 centerChannel, u32 widthMhz,
                       bool useHt, bool useVht, u16 beaconInterval, u8 dtimPeriod,
                       const u8 *ssid, u32 ssidLength);
    int stopVdev(u32 vdevId);
    int downVdev(u32 vdevId);
    int startScan(u32 scanType);
    int stopScan();
    int createPeer(u32 vdevId, const u8 *peerMac);
    int deletePeer(u32 vdevId, const u8 *peerMac);
    int setPeerParam(u32 vdevId, const u8 *peerMac, u32 paramId, u32 value);
    int setWmmParams(const u8 wmmParams[16]);
    int associatePeer(u32 vdevId, const u8 *peerMac, u16 aid,
                      const QCABss::Entry *bss, bool secure, bool wpaPresent,
                      bool useHt, bool useVht, u16 peerHtCaps, u32 peerVhtCaps,
                      u16 vhtRxMap, u16 vhtTxMap, u8 widthMhz, bool fiveGhz);
    int upVdev(u32 vdevId, u16 aid, const u8 *peerMac);
    int installKey(u32 vdevId, const u8 *peerMac, u32 keyIndex, bool pairwise,
                   u32 cipher, const u8 *keyBytes, u32 keyLength, const u8 *rsc6);

    QCABss::Cache *getBssCache() const { return fBssCache; }
    QCABss::Entry *findBss(const u8 bssid[6]) const {
        return fBssCache ? QCABss::find(fBssCache, bssid) : nullptr;
    }

private:
    int sendWmiCmd(u32 cmdId, const void *payload, u32 len);
    int receiveEvent(u32 expectedEvent, void *payload, u32 *length);
    int receiveEventLocked(u32 expectedEvent, void *payload, u32 *length);

    QCAPCIDevice *fPci;
    IOBufferMemoryDescriptor *fMemChunks[16];
    IODMACommand *fMemChunkCmds[16];
    u64 fMemChunkAddrs[16];
    u32 fMemReqIds[16];
    u32 fMemChunkCount;
    IOLock *fEventLock;
    IOLock *fTxLock;
    u32 fPendingScanCompletions;

    u8 *fTxScratch;
    u8 *fRxScratch;
    u8 *fPollScratch;
    u8 *fCmdScratch;
    QCABss::Cache *fBssCache;
};

#endif /* _QCA_WMI_HPP_ */
