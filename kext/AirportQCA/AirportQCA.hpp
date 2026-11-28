//
//  AirportQCA.hpp
//  AirportQCA - Qualcomm Atheros QCA9377 Native macOS Driver
//
//  Main IO80211Controller driver class for Qualcomm Atheros QCA9377.
//

#ifndef _AIRPORT_QCA_HPP_
#define _AIRPORT_QCA_HPP_

#include "Apple80211/Apple80211.h"
#ifdef IO80211FAMILY_V2
#if __IO80211_TARGET == __MAC_15_2
#include "Apple80211/macOS15/FaultReporter.h"
#else
#include "Apple80211/macOS26/FaultReporter.h"
#endif
#endif
#include "include/qca_compat.h"
#include "include/qca_hw.h"
#include "include/qca_regs.h"
#include "WCL/WCL.hpp"

#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOFilterInterruptEventSource.h>
#include <libkern/c++/OSString.h>
#include <kern/thread_call.h>

class AirportQCAInterface;
class AirportQCAEthernetInterface;
class QCAPCIDevice;
class QCAPCIProvider;

enum {
    kQCAPowerStateOff = 0,
    kQCAPowerStateOn  = 1,
    kQCAPowerStateCount
};

class AirportQCA : public IO80211Controller {
    OSDeclareDefaultStructors(AirportQCA)

public:
    virtual bool init(OSDictionary *properties = nullptr) APPLE_KEXT_OVERRIDE;
    virtual void free() APPLE_KEXT_OVERRIDE;

    virtual IOService* probe(IOService *provider, SInt32 *score) APPLE_KEXT_OVERRIDE;
    virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual void stop(IOService *provider) APPLE_KEXT_OVERRIDE;

#ifdef IO80211FAMILY_V2
    virtual void _RESERVEDIONetworkController2() __asm__("__ZN19IONetworkController11outputStartEP18IONetworkInterfacej") APPLE_KEXT_OVERRIDE;
    virtual void _RESERVEDIONetworkController3() __asm__("__ZN19IONetworkController27setInputPacketPollingEnableEP18IONetworkInterfaceb") APPLE_KEXT_OVERRIDE;
    virtual void _RESERVEDIONetworkController4() __asm__("__ZN19IONetworkController16pollInputPacketsEP18IONetworkInterfacejP11IOMbufQueuePv") APPLE_KEXT_OVERRIDE;
    virtual void _RESERVEDIONetworkController5() __asm__("__ZN19IONetworkController28networkInterfaceNotificationEP18IONetworkInterfacejPv") APPLE_KEXT_OVERRIDE;
    virtual IOReturn enable(IONetworkInterface *netif) APPLE_KEXT_OVERRIDE;
    virtual IOReturn disable(IONetworkInterface *netif) APPLE_KEXT_OVERRIDE;
#else
    virtual IOReturn enable(IONetworkInterface *netif) APPLE_KEXT_OVERRIDE;
    virtual IOReturn disable(IONetworkInterface *netif) APPLE_KEXT_OVERRIDE;
#endif

    virtual IOReturn getHardwareAddress(IOEthernetAddress *addrP) APPLE_KEXT_OVERRIDE;
#ifndef IO80211FAMILY_V2
    virtual IOReturn setHardwareAddress(const IOEthernetAddress *addrP) APPLE_KEXT_OVERRIDE;
#else
    virtual IOReturn setHardwareAddress(const void *addr, UInt32 addrBytes) APPLE_KEXT_OVERRIDE;
#endif

    virtual UInt32 outputPacket(mbuf_t m, void *param) APPLE_KEXT_OVERRIDE;
    SInt32 dispatchApple80211Request(unsigned int requestType, int requestNumber, void *data,
                                     UInt32 requestedChannel = 0);
#ifndef IO80211FAMILY_V2
    virtual int outputRaw80211Packet(IO80211Interface *interface, mbuf_t m) APPLE_KEXT_OVERRIDE;
    virtual bool useAppleRSNSupplicant(IO80211Interface *interface) APPLE_KEXT_OVERRIDE;
    virtual SInt32 apple80211Request(unsigned int request_type, int request_number,
                                    IO80211Interface *interface, void *data) APPLE_KEXT_OVERRIDE;
#endif

    virtual IONetworkInterface* createInterface() APPLE_KEXT_OVERRIDE;
    virtual bool configureInterface(IONetworkInterface *netif) APPLE_KEXT_OVERRIDE;
    virtual IOOutputQueue* createOutputQueue() APPLE_KEXT_OVERRIDE;

    virtual const OSString* newVendorString() const APPLE_KEXT_OVERRIDE;
    virtual const OSString* newModelString() const APPLE_KEXT_OVERRIDE;

    virtual IOWorkLoop* getWorkLoop() const APPLE_KEXT_OVERRIDE;
    virtual bool createWorkLoop() APPLE_KEXT_OVERRIDE;
#ifdef IO80211FAMILY_V2
    virtual bool createWorkQueue() APPLE_KEXT_OVERRIDE;
    virtual IO80211WorkQueue* getWorkQueue() const APPLE_KEXT_OVERRIDE;
#endif

    virtual bool setLinkStatus(
        UInt32 status,
        const IONetworkMedium *activeMedium = 0,
        UInt64 speed = 0,
        OSData *data = 0) APPLE_KEXT_OVERRIDE;

    virtual IOReturn registerWithPolicyMaker(IOService *policyMaker) APPLE_KEXT_OVERRIDE;
    virtual IOReturn setPowerState(unsigned long powerStateOrdinal, IOService *whatDevice) APPLE_KEXT_OVERRIDE;

#ifdef IO80211FAMILY_V2
    virtual bool isCommandProhibited(int command) APPLE_KEXT_OVERRIDE;
    virtual SInt32 handleCardSpecific(IO80211SkywalkInterface *interface, unsigned long request,
                                     void *data, bool set) APPLE_KEXT_OVERRIDE;
    virtual IOReturn getDRIVER_VERSION(IO80211SkywalkInterface *, apple80211_version_data *) APPLE_KEXT_OVERRIDE;
    virtual IOReturn getHARDWARE_VERSION(IO80211SkywalkInterface *, apple80211_version_data *) APPLE_KEXT_OVERRIDE;
    virtual IOReturn getCARD_CAPABILITIES(IO80211SkywalkInterface *, apple80211_capability_data *) APPLE_KEXT_OVERRIDE;
    virtual IOReturn getPOWER(IO80211SkywalkInterface *, apple80211_power_data *) APPLE_KEXT_OVERRIDE;
    virtual IOReturn setPOWER(IO80211SkywalkInterface *, apple80211_power_data *) APPLE_KEXT_OVERRIDE;
    virtual IOReturn getCOUNTRY_CODE(IO80211SkywalkInterface *, apple80211_country_code_data *) APPLE_KEXT_OVERRIDE;
    virtual IOReturn setCOUNTRY_CODE(IO80211SkywalkInterface *, apple80211_country_code_data *) APPLE_KEXT_OVERRIDE;
    virtual IOReturn setGET_DEBUG_INFO(IO80211SkywalkInterface *, apple80211_debug_command *) APPLE_KEXT_OVERRIDE;
    virtual CCLogStream *getLogger() const APPLE_KEXT_OVERRIDE;
    virtual CommonFaultReporter *getFaultReporterFromDriver() APPLE_KEXT_OVERRIDE;
    virtual bool getLogPipes(CCPipe **logPipe, CCPipe **eventPipe,
                             CCPipe **snapshotsPipe) APPLE_KEXT_OVERRIDE;
    virtual UInt32 hardwareOutputQueueDepth() APPLE_KEXT_OVERRIDE;
    virtual SInt32 performCountryCodeOperation(IO80211CountryCodeOp) APPLE_KEXT_OVERRIDE;
    virtual SInt32 monitorModeSetEnabled(bool enabled, unsigned int channel) APPLE_KEXT_OVERRIDE;
#else
    /* Legacy IO80211Controller hooks retained for non-Tahoe builds. */
    virtual SInt32 stopDMA() APPLE_KEXT_OVERRIDE;
    virtual UInt32 hardwareOutputQueueDepth(IO80211Interface *interface) APPLE_KEXT_OVERRIDE;
    virtual SInt32 performCountryCodeOperation(IO80211Interface *interface, IO80211CountryCodeOp op) APPLE_KEXT_OVERRIDE;

    /* IO80211Controller virtual overrides (non-pure, but needed for concrete instantiation) */
    virtual int bpfOutputPacket(OSObject *obj, UInt type, mbuf_t m) APPLE_KEXT_OVERRIDE;
    virtual IOReturn getHardwareAddressForInterface(IO80211Interface *interface, IOEthernetAddress *addr) APPLE_KEXT_OVERRIDE;
    virtual SInt32 monitorModeSetEnabled(IO80211Interface *interface, bool enabled, UInt channel) APPLE_KEXT_OVERRIDE;
    virtual void requestPacketTx(void *data, UInt length) APPLE_KEXT_OVERRIDE;
    virtual SInt32 enableVirtualInterface(IO80211VirtualInterface *vif) APPLE_KEXT_OVERRIDE;
    virtual SInt32 disableVirtualInterface(IO80211VirtualInterface *vif) APPLE_KEXT_OVERRIDE;
    virtual IO80211VirtualInterface* createVirtualInterface(ether_addr *addr, UInt role) APPLE_KEXT_OVERRIDE;
    virtual SInt32 apple80211VirtualRequest(UInt request_type, int request_number, IO80211VirtualInterface *vif, void *data) APPLE_KEXT_OVERRIDE;
#endif
    virtual SInt32 enableFeature(IO80211FeatureCode code, void *data) APPLE_KEXT_OVERRIDE;

    /* Hardware & interrupt handling */
    static bool interruptFilter(OSObject *owner, IOFilterInterruptEventSource *src);
    static void interruptAction(OSObject *owner, IOInterruptEventSource *src, int count);
    void handleHardwareInterrupt();

    /* Watchdog & Periodic Timers */
    void watchdogAction(IOTimerEventSource *timer);
    void notifyScanComplete();
    void reportScanBeacon(const u8 *frame, u32 frameLength, u32 channel, u32 snr);
    void notifyAssocComplete(u16 status, const u8 bssid[6], u32 channel, u8 widthMhz,
                             bool useVht, bool useHt, bool secure,
                             const u8 *rates, u8 rateCount, const u8 *rsn, u16 rsnLen);
    void notifyFirstBeacon(const u8 *frame, u32 frameLength, const u8 bssid[6], u32 channel, u32 snr);
    void updateAssociatedBeacon(const u8 *frame, u32 frameLength, u32 channel, u32 snr);
    void notifyConnectComplete(u16 status, u16 reason, IOReturn driverStatus, const u8 bssid[6]);
    void notifyDeauth(u16 reason, const u8 bssid[6]);
    void notifyJoinAbortComplete();
    void stopScan();
    void deliverRxPacket(const u8 *frame, u32 length);

    IOReturn copyWclBssInfo(apple80211_beacon_msg *data);
    IOReturn copyWclBeaconInfo(apple80211_beacon_info_t *data);
    IOReturn copyWclExtendedBssInfo(apple80211_extended_bss_info *data);
    IOReturn copyWclTrafficCounters(apple80211_wcl_traffic_counters *data);
    IOReturn copyRateSet(apple80211_rate_set_data *data);
    IOReturn copyMcsIndexSet(apple80211_mcs_index_set_data *data);
    IOReturn copyVhtMcsIndexSet(apple80211_vht_mcs_index_set_data *data);
    IOReturn copyMcsVht(apple80211_mcs_vht_data *data);
    IOReturn copyRsnIe(apple80211_rsn_ie_data *data);
    IOReturn setRsnIe(apple80211_rsn_ie_data *data);
    IOReturn setAuthType(apple80211_authtype_data *data);
    IOReturn getAuthType(apple80211_authtype_data *data);
    IOReturn getDeauthData(apple80211_deauth_data *data);
    IOReturn getLinkChangedData(apple80211_link_changed_event_data *data);
    bool isLinkActive() const { return fLinkActive; }
    uint32_t getCurrentChannel() const { return fChannel; }
    int32_t getCurrentRssi() const { return fRssi; }
    uint8_t getWidthMhz() const { return fWidthMhz; }

    IOReturn prepareSkywalkBSDInterface(ifnet_t interface);
    AirportQCAInterface *getSkywalkInterface() const { return fNetIf; }
    IOCommandGate *getCommandGate() const { return fCommandGate; }
    void setPowerStateOff();
    void setPowerStateOn();

private:
    bool createMediumTables(const IONetworkMedium **primary);
    bool initPCIPowerManagement(IOPCIDevice *pci);
#ifdef IO80211FAMILY_V2
    bool initCCLogs();
    void releaseCCLogs();
#endif
    void interfaceSetChannel(UInt32 channel);
    void interfaceSetPower(bool enabled);
    void unregistPM();
    void postDriverReady();
    void postDriverStopped();
    void updateWclBeaconCache(const u8 *frame, u32 frameLength, u32 channel, u32 snr);

    IOPCIDevice               *fPciNub;
    AirportQCAInterface       *fNetIf;
    AirportQCAEthernetInterface *fBSDInterface;
    IOWorkLoop                *fWorkLoop;
    IO80211WorkQueue          *fWorkQueue;
    IOCommandGate             *fCommandGate;
    IOFilterInterruptEventSource *fInterruptSource;
    IOTimerEventSource        *fWatchdogTimer;

    IOEthernetAddress          fMacAddress;
    uint32_t                   fPowerState;
    uint32_t                   fPmPowerState;
    bool                       fUserPowerEnabled;
    bool                       fSystemAsleep;
    IOService                 *fPolicyMaker;
    thread_call_t              fPowerOffThreadCall;
    thread_call_t              fPowerOnThreadCall;
    bool                       fLinkActive;
    bool                       fDriverReadyPosted;
    bool                       fJoinPending;
    bool                       fAssocNotified;
    bool                       fFirstBeaconNotified;
    bool                       fWclLinkIndicated;
    bool                       fVoluntaryDisassoc;
    bool                       fWclBssValid;
    bool                       fUseVht;
    bool                       fUseHt;
    bool                       fSecure;
    uint32_t                   fChannel;
    uint8_t                    fWidthMhz;
    int32_t                    fRssi;
    int32_t                    fNoise;
    uint32_t                   fAuthLower;
    uint32_t                   fAuthUpper;
    uint16_t                   fDeauthReason;
    uint32_t                   fTickCounter;
    uint32_t                   fAssocBeacons;
    uint64_t                   fTxCount;
    uint64_t                   fRxCount;

    uint8_t                    fAssocBssid[6];
    uint8_t                    fAssocSsid[32];
    uint8_t                    fAssocSsidLen;
    uint8_t                    fAssocRates[32];
    uint8_t                    fAssocRateCount;
    uint8_t                    fAssocRsn[257];
    uint16_t                   fAssocRsnLen;

    uint8_t                   *fWclBssInfo;
    uint8_t                   *fWclBeaconInfo;

    /* QCA Hardware state */
    void                      *fHalDevice;

#ifdef IO80211FAMILY_V2
    /* Tahoe WCL logging and fault-reporting hooks */
    CCPipe                    *fDriverLogPipe;
    CCPipe                    *fDriverDataPathPipe;
    CCPipe                    *fDriverSnapshotsPipe;
    CCLogStream               *fDriverLogger;
    CCStream                  *fDriverFaultStream;
    CCFaultReporter           *fDriverCoreFaultReporter;
    IO80211FaultReporter      *fDriverFaultReporter;
#endif
};

#endif /* _AIRPORT_QCA_HPP_ */
