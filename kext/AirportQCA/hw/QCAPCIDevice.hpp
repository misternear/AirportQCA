//
//  QCAPCIDevice.hpp
//  AirportQCA - Qualcomm Atheros QCA9377 Native macOS Driver
//
//  Hardware abstraction layer for QCA9377 PCI Express endpoint.
//

#ifndef _QCA_PCI_DEVICE_HPP_
#define _QCA_PCI_DEVICE_HPP_

#include "../include/qca_compat.h"
#include "../include/qca_hw.h"
#include "../include/qca_regs.h"
#include "../include/QCABSS.hpp"
#include "../include/QCAWPA2.hpp"
#include "../include/Apple80211/Apple80211.h"

#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/IOMemoryDescriptor.h>

#include <IOKit/IODMACommand.h>
#include <IOKit/IOMapper.h>

class AirportQCA;
class QCACopyEngine;
class QCABMI;
class QCAHTC;
class QCAWMI;
class QCAHTT;

class QCAPCIDevice {
public:
    QCAPCIDevice();
    ~QCAPCIDevice();

    bool init(IOPCIDevice *pciNub, AirportQCA *driver);
    void start();
    void stopInterface();
    void suspend();
    bool resume(bool bringVdevUp);
    void stop();
    bool isFirmwareRunning() const { return fFwRunning; }
    bool isVdevCreated() const { return fVdevCreated; }

    /* MMIO Register Access.
       The QCA9377 SoC sleeps on its own (ath10k pci_ps = true): while
       asleep its register file is unpowered and reads return zero. Every
       access must therefore wake the SoC first and wait for the RTC
       state to report ON. */
    inline u32 read32Raw(u32 offset) {
        if (!fMmioBase) return 0xFFFFFFFF;
        return OSReadLittleInt32(fMmioBase, offset);
    }

    inline void write32Raw(u32 offset, u32 val) {
        if (!fMmioBase) return;
        OSWriteLittleInt32(fMmioBase, offset, val);
    }

    inline u32 read32(u32 offset) {
        wakeTarget();
        return read32Raw(offset);
    }

    inline void write32(u32 offset, u32 val) {
        wakeTarget();
        write32Raw(offset, val);
    }

    bool forceWake();
    bool wakeTarget();
    void markTargetAsleep();
    void dumpRegisterFingerprint(const char *tag);
    void snapshotRegisters(const char *tag);
    /* Store the recorded firmware indicator sequence in the registry. */
    void recordIndicatorSequence(const u32 *values, const u32 *times, unsigned count);

    /* PCIe link/config diagnostics. The target ROM is sensitive to the
       PCIe state, so the link policy and the configuration space are
       recorded at every stage of the bring-up and the link is kept out
       of the low-power substates while the ROM boots. */
    void applyLinkPowerPolicy();
    void restoreLinkAspm();
    void dumpPcieState(const char *tag);
    void dumpPcieConfig(const char *tag);
    void captureCrashState(int elapsedMs);

    /* PCIe Advanced Error Reporting capability: the error status and the
       header log identify the transaction that upset the target ROM. */
    UInt32 findAerCapability();
    void dumpAerState(const char *tag);

    /* Registry breadcrumbs. The driver's IOLog output never reaches the
       unified log, so every bring-up value is mirrored into ioreg. */
    void setDiagProp(const char *key, u32 value);
    void setDiagStr(const char *key, const char *value);

    bool mapDmaBuffer(IOBufferMemoryDescriptor *mem, IODMACommand **outCmd, u64 *outDmaAddr);
    void unmapDmaBuffer(IODMACommand **cmd);
    bool syncDmaBuffer(IODMACommand *cmd, u64 offset, u64 length, bool toDevice);

    /* Diagnostic properties carry a short experiment tag so that several
       reset experiments can run inside one boot without overwriting
       each other's results. The tag is inserted right behind the "QCA"
       prefix, e.g. "QCAFwIndNow" becomes "QCAE1FwIndNow". */
    void setDiagTag(const char *tag);

    /* Hardware Resets */
    int warmReset();
    int chipReset();
    int waitForTargetInit(int timeoutMs = 3000);
    bool targetInitialized();

    /* Target bring-up helpers */
    int enablePllClock();
    int configureTarget();

    /* Interrupt plumbing. The endpoint raises the firmware and Copy
       Engine interrupts through the SoC core interrupt enable register
       (ath10k_pci_init_irq_intx) and asserts the CPU interrupt through
       CORE_CTRL. */
    void enablePcieInterrupts();
    void setCoreCtrlIntr(bool assert);
    void clearDisableIntx();

    /* Walk the standard capability list for a capability id. */
    UInt8 findStandardCapability(UInt8 capabilityId);

    /* The target's own view of the PCIe setup (struct pcie_state). */
    void dumpTargetPcieState(const char *tag);

    /* Convert a target CPU address into the address space the Copy
       Engine understands (ath10k_pci_qca6174_targ_cpu_to_ce_addr). */
    u32 targCpuToCeAddr(u32 addr);

    /* Map an HTC service id to the Copy Engine pipes used for the
       uplink (host -> target) and the downlink (target -> host)
       direction. Both the host and the target use the same table, so
       they always agree (ath10k_pci_hif_map_service_to_pipe). */
    bool mapServiceToPipe(u16 serviceId, u8 *ulPipe, u8 *dlPipe) const;

    /* Download the target-side Copy Engine configuration and the
       service-to-CE map, then release the target from its early
       configuration wait (ath10k_pci_init_config). */
    int initConfig();

    /* MAC Address */
    void getMacAddress(uint8_t *mac);
    void updateMacAddress(const uint8_t *mac);

    /* Wi-Fi Control & Data Operations */
    void setChannel(uint32_t channel);
    int startScan();
    int stopScan();
    int associate(apple80211_assoc_data *assoc, u32 channel);
    void disassociate();
    void installKey(apple80211_key *key);
    UInt32 transmitPacket(mbuf_t m);
    int transmitRaw80211(mbuf_t m);
    void watchdogCheck();
    void fastTick();
    bool isActive() const;
    bool isConnected() const { return fConnStage == ConnStage::Connected; }
    int32_t getCurrentRssi() const { return fCurrentRssi; }
    uint32_t getCurrentChannel() const { return fAssocChannel; }
    uint8_t getCurrentWidth() const { return fWidthMhz; }
    const uint8_t *getCurrentBssid() const { return fBssid; }
    const QCABss::Entry *getCurrentBssEntry() const;
    void freePacket(mbuf_t packet);
    void notifyScanComplete();
    void reportScanBeacon(const u8 *frame, u32 frameLength, u32 channel, u32 snr);

    /* Async WMI / HTT event callbacks */
    void handleVdevStartResponse(u32 vdevId, u32 status);
    void handlePeerMap(u16 peerId, u8 vdevId, const u8 *mac, bool mapped);
    void handleSecInd(u16 peerId, u8 secType);
    void handleMgmtRx(const u8 *frame, u32 frameLength, u32 channel, u32 snr);
    void deliverEthRx(const u8 *frame, u32 length, bool encrypted, u16 peerId);

    /* Subsystem access */
    QCACopyEngine* getCopyEngine() const { return fCopyEngine; }
    QCAHTC*        getHTC() const         { return fHtc; }
    QCAWMI*        getWMI() const         { return fWmi; }
    IOPCIDevice*   getPciNub() const     { return fPciNub; }

private:
    enum class ConnStage {
        Idle = 0,
        WaitVdevStart,
        WaitPeerMap,
        AuthSent,
        AssocSent,
        Eapol,
        Connected
    };

    bool restorePciAndLink();
    bool bringUp();
    bool bootFirmware();
    void cleanupConnection();
    void failJoin(u16 reason, IOReturn status);
    void sendAuthFrame();
    void sendAssocReqFrame();
    void handleEapolRx(const u8 *frame, u32 length);

    IOPCIDevice     *fPciNub;
    AirportQCA      *fDriver;
    IOMemoryMap     *fMmioMap;
    volatile void   *fMmioBase;

    QCACopyEngine   *fCopyEngine;
    QCABMI          *fBmi;
    QCAHTC          *fHtc;
    QCAWMI          *fWmi;
    QCAHTT          *fHtt;

    uint8_t          fMacAddr[6];
    bool             fFwRunning;
    bool             fTargetAwake;
    bool             fVdevCreated;
    UInt8            fPcieCap;
    UInt16           fSavedAspm;
    UInt32           fL1PMSubstatesCap;
    char             fDiagTag[8];

    ConnStage        fConnStage;
    bool             fVdevStarted;
    bool             fPeerCreated;
    bool             fPeerMapped;
    bool             fSecure;
    bool             fPortAuthorized;
    bool             fFirstBeaconSent;
    bool             fScanActive;
    bool             fUseHt;
    bool             fUseVht;

    uint8_t          fBssid[6];
    uint8_t          fSsid[32];
    uint8_t          fSsidLen;
    uint8_t          fPmk[32];
    uint8_t          fRsn[257];
    uint16_t         fRsnLen;
    uint8_t          fWmm[16];
    bool             fWmmPresent;
    uint8_t          fGroupCipher;
    uint8_t          fWidthMhz;
    uint32_t         fAssocChannel;
    uint32_t         fCenterChannel;
    uint16_t         fAid;
    uint16_t         fMappedPeerId;
    uint16_t         fMgmtSeq;
    uint16_t         fLocalHtCaps;
    uint16_t         fPeerHtCaps;
    uint32_t         fLocalVhtCaps;
    uint32_t         fPeerVhtCaps;
    uint16_t         fVhtRxMap;
    uint16_t         fVhtTxMap;
    int32_t          fCurrentRssi;
    uint32_t         fRetries;
    uint64_t         fStageStartMs;
    uint64_t         fLastRetryMs;
    QCAWPA2::Supplicant *fSupplicant;
};

#endif /* _QCA_PCI_DEVICE_HPP_ */
