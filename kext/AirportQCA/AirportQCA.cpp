//
//  AirportQCA.cpp
//  AirportQCA - Qualcomm Atheros QCA9377 Native macOS Driver
//

#include "AirportQCA.hpp"
#include "QCAPCIProvider.hpp"
#include <IOKit/network/IOOutputQueue.h>
#include <IOKit/network/IOGatedOutputQueue.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <net/if_var.h>
#include "AirportQCAInterface.hpp"
#include "AirportQCAEthernetInterface.hpp"
#include "hw/QCAPCIDevice.hpp"
#include "WCL/WCL.hpp"

#define super IO80211Controller
OSDefineMetaClassAndStructors(AirportQCA, IO80211Controller)

#define kWatchDogPeriodMs 200
#define kFastPollPeriodMs 15
#define kWclBssInfoBytes 0x800
#define kWclBeaconInfoBytes 0x804

static IOReturn qcaPrepareBSDInterface(OSObject *owner, void *arg0, void *, void *, void *)
{
    AirportQCA *driver = OSDynamicCast(AirportQCA, owner);
    return driver && driver->getSkywalkInterface()
        ? driver->getSkywalkInterface()->prepareBSDInterface((ifnet_t)arg0, 0)
        : kIOReturnNotReady;
}

static void qcaSetStartStage(IORegistryEntry *entry, const char *stage)
{
    /* Start-stage breadcrumb on the persistent provider node: driver
       IOLog output only reaches the boot console, never the unified
       log, so after a failed boot the last QCAStartStage visible in
       ioreg marks the exact step that failed. */
    if (entry) {
        entry->setProperty("QCAStartStage", stage);
    }
}

bool AirportQCA::init(OSDictionary *properties)
{
    if (!super::init(properties)) {
        return false;
    }

    fPciNub = nullptr;
    fNetIf = nullptr;
    fBSDInterface = nullptr;
    fWorkLoop = nullptr;
    fWorkQueue = nullptr;
    fCommandGate = nullptr;
    fInterruptSource = nullptr;
    fWatchdogTimer = nullptr;
    fHalDevice = nullptr;

    fPowerState = kQCAPowerStateOff;
    fPmPowerState = kQCAPowerStateOn;
    fUserPowerEnabled = true;
    fSystemAsleep = false;
    fPolicyMaker = nullptr;
    fPowerOffThreadCall = nullptr;
    fPowerOnThreadCall = nullptr;
    fLinkActive = false;
    fDriverReadyPosted = false;
    fJoinPending = false;
    fAssocNotified = false;
    fFirstBeaconNotified = false;
    fWclLinkIndicated = false;
    fVoluntaryDisassoc = false;
    fWclBssValid = false;
    fUseVht = false;
    fUseHt = false;
    fSecure = false;
    fChannel = 1;
    fWidthMhz = 20;
    fRssi = -50;
    fNoise = -95;
    fAuthLower = APPLE80211_AUTHTYPE_OPEN;
    fAuthUpper = APPLE80211_AUTHTYPE_NONE;
    fDeauthReason = 0;
    fTickCounter = 0;
    fAssocBeacons = 0;
    fTxCount = 0;
    fRxCount = 0;
    memset(fAssocBssid, 0, sizeof(fAssocBssid));
    memset(fAssocSsid, 0, sizeof(fAssocSsid));
    fAssocSsidLen = 0;
    memset(fAssocRates, 0, sizeof(fAssocRates));
    fAssocRateCount = 0;
    memset(fAssocRsn, 0, sizeof(fAssocRsn));
    fAssocRsnLen = 0;
    fWclBssInfo = static_cast<uint8_t *>(IOMalloc(kWclBssInfoBytes));
    fWclBeaconInfo = static_cast<uint8_t *>(IOMalloc(kWclBeaconInfoBytes));
    if (fWclBssInfo) bzero(fWclBssInfo, kWclBssInfoBytes);
    if (fWclBeaconInfo) bzero(fWclBeaconInfo, kWclBeaconInfoBytes);

#ifdef IO80211FAMILY_V2
    fDriverLogPipe = nullptr;
    fDriverDataPathPipe = nullptr;
    fDriverSnapshotsPipe = nullptr;
    fDriverLogger = nullptr;
    fDriverFaultStream = nullptr;
    fDriverCoreFaultReporter = nullptr;
    fDriverFaultReporter = nullptr;
#endif

    /* Default fallback MAC address (overridden by hardware BDF / OTP during boot) */
    fMacAddress.bytes[0] = 0x00;
    fMacAddress.bytes[1] = 0x03;
    fMacAddress.bytes[2] = 0x7F;
    fMacAddress.bytes[3] = 0x11;
    fMacAddress.bytes[4] = 0x22;
    fMacAddress.bytes[5] = 0x33;

    qca_info("AirportQCA initializing");
    return true;
}

void AirportQCA::free()
{
    unregistPM();
#ifdef IO80211FAMILY_V2
    releaseCCLogs();
#endif
    if (fHalDevice) {
        delete static_cast<QCAPCIDevice*>(fHalDevice);
        fHalDevice = nullptr;
    }
    if (fWclBssInfo) {
        IOFree(fWclBssInfo, kWclBssInfoBytes);
        fWclBssInfo = nullptr;
    }
    if (fWclBeaconInfo) {
        IOFree(fWclBeaconInfo, kWclBeaconInfoBytes);
        fWclBeaconInfo = nullptr;
    }
    if (fWorkLoop) {
        fWorkLoop->release();
        fWorkLoop = nullptr;
    }
    if (fWorkQueue) {
        fWorkQueue->release();
        fWorkQueue = nullptr;
    }
    super::free();
}

IOService* AirportQCA::probe(IOService *provider, SInt32 *score)
{
    if (!super::probe(provider, score)) {
        return nullptr;
    }

    QCAPCIProvider *pciProvider = OSDynamicCast(QCAPCIProvider, provider);
    if (!pciProvider || !pciProvider->pciNub) {
        return nullptr;
    }

    UInt16 vendorId = pciProvider->pciNub->configRead16(kIOPCIConfigVendorID);
    UInt16 deviceId = pciProvider->pciNub->configRead16(kIOPCIConfigDeviceID);

    if (vendorId == QCA9377_PCI_VENDOR_ID && deviceId == QCA9377_1_0_DEVICE_ID) {
        qca_info("probe: matched Qualcomm Atheros QCA9377 (%04x:%04x)", vendorId, deviceId);
        pciProvider->setProperty("QCAStartStage", "controller-matched");
        *score += 2000;
        return this;
    }

    return nullptr;
}

bool AirportQCA::createWorkLoop()
{
    if (!fWorkLoop) {
        if (fWorkQueue) {
            /* Alias the shared WCL work queue as the controller work loop;
               the extra retain keeps stop()/free()'s two releases balanced. */
            fWorkQueue->retain();
            fWorkLoop = fWorkQueue;
        } else {
            fWorkLoop = IOWorkLoop::workLoop();
        }
    }
    return (fWorkLoop != nullptr);
}

#ifdef IO80211FAMILY_V2
bool AirportQCA::createWorkQueue()
{
    /* The QCAPCIProvider creates the shared IO80211WorkQueue at its early
       start and AirportQCA::start shares it; only create one here if the
       provider's queue was not available, so the single release in
       stop()/free() stays balanced. It must never replace fWorkLoop
       directly — createWorkLoop() aliases it with a retain. */
    if (!fWorkQueue) {
        fWorkQueue = IO80211WorkQueue::workQueue();
    }
    return (fWorkQueue != nullptr);
}

IO80211WorkQueue* AirportQCA::getWorkQueue() const
{
    return fWorkQueue;
}
#endif

IOWorkLoop* AirportQCA::getWorkLoop() const
{
    return fWorkLoop;
}

bool AirportQCA::start(IOService *provider)
{
    /* The controller personality is gated on IOResourceMatch=IOBSD and
       matches the QCAPCIProvider instance, the way AirportItlwm matches
       its IOPCIEDeviceWrapper. The provider owns the PCI nub and the
       IO80211WorkQueue created at its early start. */
    QCAPCIProvider *pciProvider = OSDynamicCast(QCAPCIProvider, provider);
    if (!pciProvider || !pciProvider->pciNub) {
        qca_err("start: provider is not a QCAPCIProvider with a PCI nub");
        return false;
    }
    fPciNub = pciProvider->pciNub;
    qcaSetStartStage(pciProvider, "start-entered");

#ifdef IO80211FAMILY_V2
    /* Share the provider's IO80211WorkQueue: it becomes the controller
       work loop and runs the WCL fault reporter. Each pointer carries
       exactly one retain (share + alias), released once in stop()/free(). */
    if (!fWorkQueue && pciProvider->workQueue) {
        fWorkQueue = pciProvider->workQueue;
        fWorkQueue->retain();
    }
    if (!createWorkLoop()) {
        qca_err("Failed to create workloop");
        return false;
    }

    qcaSetStartStage(pciProvider, "wcl-init");
    UInt8 builtIn = 0;
    if (OSData *builtInData = OSData::withBytes(&builtIn, sizeof(builtIn))) {
        setProperty("built-in", builtInData);
        builtInData->release();
    }
    setProperty("DriverKitDriver", kOSBooleanFalse);
    /* Full WCL init runs at this late stage — the IOResourceMatch=IOBSD
       gate means the WCL/Skywalk environment exists here, the same stage
       AirportItlwm runs its initCCLogs(). The parent's createIOReporters
       consumes getLogger()/getLogPipes() during IO80211Controller::start,
       so everything must be ready before super::start. */
    if (!initCCLogs()) {
        releaseCCLogs();
        return false;
    }
#endif

    qcaSetStartStage(pciProvider, "command-gate");
    fCommandGate = IOCommandGate::commandGate(this);
    if (!fCommandGate) {
        qca_err("Failed to create command gate");
#ifdef IO80211FAMILY_V2
        releaseCCLogs();
#endif
        return false;
    }
    fWorkLoop->addEventSource(fCommandGate);

    qcaSetStartStage(pciProvider, "super-start");
    if (!super::start(provider)) {
        if (fWorkLoop && fCommandGate) fWorkLoop->removeEventSource(fCommandGate);
        OSSafeReleaseNULL(fCommandGate);
#ifdef IO80211FAMILY_V2
        releaseCCLogs();
#endif
        return false;
    }

    /* Enable Bus Master, Memory, and IO decoding */
    fPciNub->setBusMasterEnable(true);
    fPciNub->setMemoryEnable(true);
    fPciNub->setIOEnable(true);
    fPciNub->configWrite8(0x41, 0);

    qcaSetStartStage(pciProvider, "pm");
    initPCIPowerManagement(fPciNub);

    qcaSetStartStage(pciProvider, "mediums");
    const IONetworkMedium *primaryMedium = nullptr;
    if (!createMediumTables(&primaryMedium) ||
        !setCurrentMedium(primaryMedium) ||
        !setSelectedMedium(primaryMedium)) {
        qca_err("Failed to setup network mediums");
        stop(provider);
        return false;
    }

    qcaSetStartStage(pciProvider, "hal-init");
    /* Initialize hardware layer */
    auto *hal = new QCAPCIDevice();
    if (!hal || !hal->init(fPciNub, this)) {
        qca_err("Failed to initialize QCAPCIDevice HAL");
        if (hal) delete hal;
        stop(provider);
        return false;
    }
    fHalDevice = hal;
    qcaSetStartStage(pciProvider, "hal-done");

    /* Keep the valid fallback until the HAL can read a provisioned address. */
    uint8_t hardwareAddress[sizeof(fMacAddress.bytes)] = {};
    hal->getMacAddress(hardwareAddress);
    uint8_t macBits = 0;
    for (unsigned i = 0; i < sizeof(hardwareAddress); ++i) macBits |= hardwareAddress[i];
    if (macBits && !(hardwareAddress[0] & 1))
        memcpy(fMacAddress.bytes, hardwareAddress, sizeof(hardwareAddress));

    qcaSetStartStage(pciProvider, "netif-init");
    /* Register the Tahoe Skywalk protocol and its BSD-facing Ethernet interface. */
    fNetIf = new AirportQCAInterface;
    if (!fNetIf || !fNetIf->initWithDriver(this)) {
        qca_err("Failed to initialize Tahoe infrastructure interface");
        OSSafeReleaseNULL(fNetIf);
        stop(provider);
        return false;
    }
    fNetIf->setInterfaceRole(1);
    fNetIf->setInterfaceId(1);
    if (!fNetIf->attach(this) || !attachInterface(fNetIf, this) ||
        !IONetworkController::attachInterface((IONetworkInterface **)&fBSDInterface, false)) {
        qca_err("Failed to attach Tahoe Skywalk/BSD interfaces");
        stop(provider);
        return false;
    }
    IOSkywalkEthernetInterface::RegistrationInfo registrationInfo = {};
    if (!fNetIf->initRegistrationInfo(&registrationInfo, 1, sizeof(registrationInfo))) {
        qca_err("Failed to initialize Tahoe Skywalk registration info");
        stop(provider);
        return false;
    }
    fNetIf->mExpansionData->fRegistrationInfo =
        (IOSkywalkNetworkInterface::RegistrationInfo *)IOMalloc(sizeof(IOSkywalkNetworkInterface::RegistrationInfo));
    fNetIf->mExpansionData2->fRegistrationInfo =
        (IOSkywalkEthernetInterface::RegistrationInfo *)IOMalloc(sizeof(IOSkywalkEthernetInterface::RegistrationInfo));
    if (!fNetIf->mExpansionData->fRegistrationInfo || !fNetIf->mExpansionData2->fRegistrationInfo) {
        qca_err("Failed to allocate Tahoe Skywalk registration info");
        stop(provider);
        return false;
    }
    memcpy(fNetIf->mExpansionData->fRegistrationInfo, &registrationInfo, sizeof(registrationInfo));
    memcpy(fNetIf->mExpansionData2->fRegistrationInfo, &registrationInfo, sizeof(registrationInfo));
    fNetIf->deferBSDAttach(true);
    qcaSetStartStage(pciProvider, "netif-start");
    if (!fNetIf->start(this)) {
        qca_err("Failed to start Tahoe Skywalk interface");
        stop(provider);
        return false;
    }

    qcaSetStartStage(pciProvider, "watchdog");
    /* Setup Watchdog / Poll Timer */
    fWatchdogTimer = IOTimerEventSource::timerEventSource(
        this,
        OSMemberFunctionCast(IOTimerEventSource::Action, this, &AirportQCA::watchdogAction)
    );
    if (fWatchdogTimer) {
        fWorkLoop->addEventSource(fWatchdogTimer);
        fWatchdogTimer->setTimeoutMS(kWatchDogPeriodMs);
    }

    setLinkStatus(kIONetworkLinkValid);
    registerService();
    if (fBSDInterface) fBSDInterface->registerService();
    qcaSetStartStage(pciProvider, "registered");

    fPowerState = kQCAPowerStateOn;
    hal->start();

    qca_info("AirportQCA started successfully with native AirPort interface");
    return true;
}

void AirportQCA::stop(IOService *provider)
{
    unregistPM();
    if (fWatchdogTimer) {
        fWatchdogTimer->cancelTimeout();
        if (fWorkLoop) fWorkLoop->removeEventSource(fWatchdogTimer);
        fWatchdogTimer->release();
        fWatchdogTimer = nullptr;
    }

    if (fCommandGate) {
        if (fWorkLoop) fWorkLoop->removeEventSource(fCommandGate);
        fCommandGate->release();
        fCommandGate = nullptr;
    }

    if (fInterruptSource) {
        fInterruptSource->disable();
        if (fWorkLoop) fWorkLoop->removeEventSource(fInterruptSource);
        fInterruptSource->release();
        fInterruptSource = nullptr;
    }

    if (fBSDInterface) {
        IONetworkController::detachInterface(fBSDInterface, true);
        fBSDInterface->release();
        fBSDInterface = nullptr;
    }
    if (fNetIf) {
        fNetIf->stop(this);
        if (fNetIf->mExpansionData && fNetIf->mExpansionData->fRegistrationInfo) {
            IOFree(fNetIf->mExpansionData->fRegistrationInfo, sizeof(IOSkywalkNetworkInterface::RegistrationInfo));
            fNetIf->mExpansionData->fRegistrationInfo = nullptr;
        }
        if (fNetIf->mExpansionData2 && fNetIf->mExpansionData2->fRegistrationInfo) {
            IOFree(fNetIf->mExpansionData2->fRegistrationInfo, sizeof(IOSkywalkEthernetInterface::RegistrationInfo));
            fNetIf->mExpansionData2->fRegistrationInfo = nullptr;
        }
        detachInterface(fNetIf, true);
        fNetIf->release();
        fNetIf = nullptr;
    }

    if (fHalDevice) {
        auto *hal = static_cast<QCAPCIDevice*>(fHalDevice);
        hal->stop();
        delete hal;
        fHalDevice = nullptr;
    }

#ifdef IO80211FAMILY_V2
    releaseCCLogs();
#endif

    /* Each pointer carries one retain: fWorkLoop aliases the shared queue
       (retain in createWorkLoop) and fWorkQueue is the shared queue
       (retain in start). Release both. */
    if (fWorkLoop) {
        fWorkLoop->release();
        fWorkLoop = nullptr;
    }
    if (fWorkQueue) {
        fWorkQueue->release();
        fWorkQueue = nullptr;
    }

    super::stop(provider);
}

IONetworkInterface* AirportQCA::createInterface()
{
    AirportQCAEthernetInterface *netif = new AirportQCAEthernetInterface;
    if (!netif || !netif->initWithSkywalkInterface(this, fNetIf)) {
        OSSafeReleaseNULL(netif);
        return nullptr;
    }
    fBSDInterface = netif;
    return netif;
}

bool AirportQCA::configureInterface(IONetworkInterface *netif)
{
    if (!super::configureInterface(netif)) {
        return false;
    }
    return true;
}

IOOutputQueue* AirportQCA::createOutputQueue()
{
    return IOGatedOutputQueue::withTarget(this, getWorkLoop(), 256);
}

IOReturn AirportQCA::enable(IONetworkInterface *netif)
{
    (void)netif;
    qca_info("enable adapter interface");
    fUserPowerEnabled = true;
    if (fSystemAsleep) {
        fPowerState = kQCAPowerStateOn;
        return kIOReturnSuccess;
    }
    fPowerState = kQCAPowerStateOn;
    if (fHalDevice) {
        auto *hal = static_cast<QCAPCIDevice*>(fHalDevice);
        hal->start();
        if (!hal->isFirmwareRunning()) {
            fPowerState = kQCAPowerStateOff;
            return kIOReturnIOError;
        }
    }
    if (getOutputQueue()) {
        getOutputQueue()->setCapacity(256);
        getOutputQueue()->start();
    }
    setLinkStatus(kIONetworkLinkValid);
    fLinkActive = false;
    if (fWatchdogTimer) {
        fWatchdogTimer->enable();
        fWatchdogTimer->setTimeoutMS(kWatchDogPeriodMs);
    }
    postDriverReady();
    return kIOReturnSuccess;
}

IOReturn AirportQCA::disable(IONetworkInterface *netif)
{
    (void)netif;
    qca_info("disable adapter interface");
    fUserPowerEnabled = false;
    if (fPowerState == kQCAPowerStateOff && !fSystemAsleep) {
        return kIOReturnSuccess;
    }
    fPowerState = kQCAPowerStateOff;
    if (fWatchdogTimer) {
        fWatchdogTimer->cancelTimeout();
        fWatchdogTimer->disable();
    }
    if (getOutputQueue()) {
        getOutputQueue()->stop();
    }
    fVoluntaryDisassoc = true;
    fJoinPending = false;
    fAssocNotified = false;
    fFirstBeaconNotified = false;
    fWclBssValid = false;
    fAssocBeacons = 0;
    if (fWclLinkIndicated && fNetIf) {
        AirportWCL::LinkStatusEvent link = {};
        memcpy(link.bssid, fAssocBssid, 6);
        link.up = 0;
        link.reason = 255;
        fWclLinkIndicated = false;
        postMessage(fNetIf, AirportWCL::LinkStatus, &link, sizeof(link), true);
    }
    if (fHalDevice && !fSystemAsleep) {
        static_cast<QCAPCIDevice*>(fHalDevice)->stopInterface();
    }
    setLinkStatus(kIONetworkLinkValid);
    fLinkActive = false;
    postDriverStopped();
    return kIOReturnSuccess;
}

IOReturn AirportQCA::getHardwareAddress(IOEthernetAddress *addrP)
{
    if (!addrP) return kIOReturnBadArgument;
    memcpy(addrP->bytes, fMacAddress.bytes, sizeof(fMacAddress.bytes));
    return kIOReturnSuccess;
}

#ifdef IO80211FAMILY_V2
IOReturn AirportQCA::setHardwareAddress(const void *addr, UInt32 addrBytes)
{
    if (!addr || addrBytes != sizeof(fMacAddress.bytes)) return kIOReturnBadArgument;
    const uint8_t *bytes = static_cast<const uint8_t *>(addr);
    uint8_t bits = 0;
    for (unsigned i = 0; i < addrBytes; ++i) bits |= bytes[i];
    if (!bits || (bytes[0] & 1)) return kIOReturnBadArgument;
    memcpy(fMacAddress.bytes, bytes, sizeof(fMacAddress.bytes));
    if (fHalDevice) {
        static_cast<QCAPCIDevice*>(fHalDevice)->updateMacAddress(bytes);
    }
    if (fBSDInterface && fBSDInterface->getIfnet()) {
        ifnet_set_lladdr(fBSDInterface->getIfnet(), bytes, addrBytes);
    }
    return kIOReturnSuccess;
}
#endif

#ifndef IO80211FAMILY_V2
IOReturn AirportQCA::setHardwareAddress(const IOEthernetAddress *addrP)
{
    if (!addrP) return kIOReturnBadArgument;
    memcpy(fMacAddress.bytes, addrP->bytes, sizeof(fMacAddress.bytes));
    return kIOReturnSuccess;
}

#endif

UInt32 AirportQCA::outputPacket(mbuf_t m, void *param)
{
    if (!m) return 0;
    if (fHalDevice && fLinkActive) {
        UInt32 result = static_cast<QCAPCIDevice*>(fHalDevice)->transmitPacket(m);
        if (result == kIOReturnOutputSuccess) {
            ++fTxCount;
            return result;
        }
        freePacket(m);
        return kIOReturnOutputDropped;
    }
    freePacket(m);
    return 0;
}

#ifndef IO80211FAMILY_V2
int AirportQCA::outputRaw80211Packet(IO80211Interface *interface, mbuf_t m)
{
    if (!m) return 0;
    if (fHalDevice) {
        return static_cast<QCAPCIDevice*>(fHalDevice)->transmitRaw80211(m);
    }
    freePacket(m);
    return 0;
}

bool AirportQCA::useAppleRSNSupplicant(IO80211Interface *interface)
{
    /* Delegate 802.1X / WPA2-PSK 4-way handshake to macOS native corewland */
    return true;
}
#endif

SInt32 AirportQCA::dispatchApple80211Request(unsigned int request_type, int request_number,
                                             void *data, UInt32 requestedChannel)
{
    if (request_type != SIOCGA80211 && request_type != SIOCSA80211) {
        return kIOReturnError;
    }

    switch (request_number) {
        case APPLE80211_IOC_CARD_CAPABILITIES: {
            if (data) {
                auto *cap = (apple80211_capability_data*)data;
                memset(cap, 0, sizeof(*cap));
                cap->version = APPLE80211_VERSION;
                /* Bit-index capabilities: byte[n] sets bit (cap_index - 8*n) */
                cap->capabilities[0] =
                    (1 << APPLE80211_CAP_WEP) |       /* 0 */
                    (1 << APPLE80211_CAP_TKIP) |      /* 1 */
                    (1 << APPLE80211_CAP_AES_CCM) |   /* 3 */
                    (1 << APPLE80211_CAP_IBSS) |      /* 5 */
                    (1 << APPLE80211_CAP_PMGT);       /* 6 */
                cap->capabilities[1] =
                    (1 << (APPLE80211_CAP_TXPMGT - 8)) |       /* 8 */
                    (1 << (APPLE80211_CAP_SHSLOT - 8)) |       /* 9 */
                    (1 << (APPLE80211_CAP_SHPREAMBLE - 8)) |   /* 10 */
                    (1 << (APPLE80211_CAP_MONITOR - 8)) |      /* 11 */
                    (1 << (APPLE80211_CAP_TKIPMIC - 8)) |      /* 12 */
                    (1 << (APPLE80211_CAP_WPA1 - 8)) |         /* 13 */
                    (1 << (APPLE80211_CAP_WPA2 - 8)) |         /* 14 */
                    (1 << (APPLE80211_CAP_WPA - 8));           /* 15 */
                cap->capabilities[2] =
                    (1 << (APPLE80211_CAP_BURST - 8*2)) |          /* 16 */
                    (1 << (APPLE80211_CAP_WME - 8*2)) |            /* 17 */
                    (1 << (APPLE80211_CAP_SHORT_GI_40MHZ - 8*2)) | /* 18 */
                    (1 << (APPLE80211_CAP_SHORT_GI_20MHZ - 8*2));  /* 19 */
            }
            return kIOReturnSuccess;
        }

        case APPLE80211_IOC_PHY_MODE: {
            if (data && request_type == SIOCGA80211) {
                auto *phy = (apple80211_phymode_data*)data;
                phy->version = APPLE80211_VERSION;
                phy->phy_mode = APPLE80211_MODE_11A | APPLE80211_MODE_11B |
                                APPLE80211_MODE_11G | APPLE80211_MODE_11N |
                                APPLE80211_MODE_11AC;
                phy->active_phy_mode = APPLE80211_MODE_11AC;
            }
            return kIOReturnSuccess;
        }

        case APPLE80211_IOC_STATE: {
            if (data && request_type == SIOCGA80211) {
                auto *state = (apple80211_state_data*)data;
                state->version = APPLE80211_VERSION;
                state->state = fLinkActive ? APPLE80211_S_RUN : APPLE80211_S_INIT;
            }
            return kIOReturnSuccess;
        }

        case APPLE80211_IOC_RSSI: {
            if (data && request_type == SIOCGA80211) {
                auto *rssi = (apple80211_rssi_data*)data;
                memset(rssi, 0, sizeof(*rssi));
                rssi->version = APPLE80211_VERSION;
                rssi->num_radios = 1;
                rssi->rssi_unit = APPLE80211_UNIT_DBM;
                int32_t curRssi = fHalDevice ? static_cast<QCAPCIDevice*>(fHalDevice)->getCurrentRssi() : fRssi;
                rssi->rssi[0] = curRssi;
                rssi->aggregate_rssi = curRssi;
            }
            return kIOReturnSuccess;
        }

        case APPLE80211_IOC_NOISE: {
            if (data && request_type == SIOCGA80211) {
                auto *noise = (apple80211_noise_data*)data;
                memset(noise, 0, sizeof(*noise));
                noise->version = APPLE80211_VERSION;
                noise->num_radios = 1;
                noise->noise_unit = APPLE80211_UNIT_DBM;
                noise->noise[0] = fNoise;
                noise->aggregate_noise = fNoise;
            }
            return kIOReturnSuccess;
        }

        case APPLE80211_IOC_CHANNEL: {
            if (data) {
                auto *chan = (apple80211_channel_data*)data;
                if (request_type == SIOCGA80211) {
                    chan->version = APPLE80211_VERSION;
                    chan->channel.version = APPLE80211_VERSION;
                    chan->channel.channel = fChannel;
                    chan->channel.flags = APPLE80211_C_FLAG_20MHZ |
                        ((fChannel > 14) ? APPLE80211_C_FLAG_5GHZ : APPLE80211_C_FLAG_2GHZ);
                } else {
                    if (fSystemAsleep || fPowerState != kQCAPowerStateOn) return kIOReturnNotReady;
                    fChannel = chan->channel.channel;
                    if (fHalDevice) static_cast<QCAPCIDevice*>(fHalDevice)->setChannel(fChannel);
                }
            }
            return kIOReturnSuccess;
        }

        case APPLE80211_IOC_OP_MODE: {
            if (data && request_type == SIOCGA80211) {
                auto *op = (apple80211_opmode_data*)data;
                op->version = APPLE80211_VERSION;
                op->op_mode = APPLE80211_M_STA;
            }
            return kIOReturnSuccess;
        }

        case APPLE80211_IOC_POWER: {
            if (data) {
                auto *pwr = (apple80211_power_data*)data;
                if (request_type == SIOCGA80211) {
                    pwr->version = APPLE80211_VERSION;
                    pwr->num_radios = 1;
                    pwr->power_state[0] = (fPowerState == kQCAPowerStateOn)
                                           ? APPLE80211_POWER_ON : APPLE80211_POWER_OFF;
                }
            }
            return kIOReturnSuccess;
        }

        case APPLE80211_IOC_SSID: {
            if (data && request_type == SIOCGA80211) {
                auto *ssid = (apple80211_ssid_data*)data;
                memset(ssid, 0, sizeof(*ssid));
                ssid->version = APPLE80211_VERSION;
                if (fLinkActive && fAssocSsidLen <= sizeof(ssid->ssid_bytes)) {
                    ssid->ssid_len = fAssocSsidLen;
                    memcpy(ssid->ssid_bytes, fAssocSsid, fAssocSsidLen);
                }
            }
            return kIOReturnSuccess;
        }

        case APPLE80211_IOC_BSSID: {
            if (data && request_type == SIOCGA80211) {
                auto *bssid = (apple80211_bssid_data*)data;
                bssid->version = APPLE80211_VERSION;
                if (fLinkActive) memcpy(&bssid->bssid, fAssocBssid, 6);
                else memset(&bssid->bssid, 0, sizeof(bssid->bssid));
            }
            return kIOReturnSuccess;
        }

        case APPLE80211_IOC_SUPPORTED_CHANNELS: {
            if (data && request_type == SIOCGA80211) {
                auto *sc = (apple80211_sup_channel_data*)data;
                sc->version = APPLE80211_VERSION;
                sc->num_channels = 0;
                /* 2.4 GHz channels 1-11 */
                for (uint32_t i = 1; i <= 11; i++) {
                    sc->supported_channels[sc->num_channels].version = APPLE80211_VERSION;
                    sc->supported_channels[sc->num_channels].channel = i;
                    sc->supported_channels[sc->num_channels].flags =
                        APPLE80211_C_FLAG_2GHZ | APPLE80211_C_FLAG_20MHZ | APPLE80211_C_FLAG_ACTIVE;
                    sc->num_channels++;
                }
                /* 5 GHz channels */
                static const uint32_t chan5g[] = {36,40,44,48, 52,56,60,64, 100,104,108,112,116,
                                                  120,124,128,132,136,140,149,153,157,161,165};
                for (uint32_t j = 0; j < sizeof(chan5g)/sizeof(chan5g[0]); j++) {
                    sc->supported_channels[sc->num_channels].version = APPLE80211_VERSION;
                    sc->supported_channels[sc->num_channels].channel = chan5g[j];
                    sc->supported_channels[sc->num_channels].flags =
                        APPLE80211_C_FLAG_5GHZ | APPLE80211_C_FLAG_20MHZ | APPLE80211_C_FLAG_ACTIVE;
                    sc->num_channels++;
                }
            }
            return kIOReturnSuccess;
        }

        case APPLE80211_IOC_LOCALE: {
            if (data && request_type == SIOCGA80211) {
                auto *loc = (apple80211_locale_data*)data;
                loc->version = APPLE80211_VERSION;
                loc->locale = APPLE80211_LOCALE_FCC;
            }
            return kIOReturnSuccess;
        }

        case APPLE80211_IOC_TXPOWER: {
            if (data && request_type == SIOCGA80211) {
                auto *tp = (apple80211_txpower_data*)data;
                tp->version = APPLE80211_VERSION;
                tp->txpower_unit = APPLE80211_UNIT_DBM;
                tp->txpower = 17; /* 17 dBm typical */
            }
            return kIOReturnSuccess;
        }

        case APPLE80211_IOC_POWERSAVE: {
            if (data && request_type == SIOCGA80211) {
                auto *ps = (apple80211_powersave_data*)data;
                ps->version = APPLE80211_VERSION;
                ps->powersave_level = APPLE80211_POWERSAVE_MODE_DISABLED;
            }
            return kIOReturnSuccess;
        }

        case APPLE80211_IOC_PROTMODE: {
            if (data && request_type == SIOCGA80211) {
                auto *pm = (apple80211_protmode_data*)data;
                pm->version = APPLE80211_VERSION;
                pm->protmode = APPLE80211_PROTMODE_AUTO;
                pm->threshold = 2347;
            }
            return kIOReturnSuccess;
        }

        case APPLE80211_IOC_AUTH_TYPE: {
            if (data && request_type == SIOCGA80211) {
                auto *auth = (apple80211_authtype_data*)data;
                auth->version = APPLE80211_VERSION;
                auth->authtype_lower = APPLE80211_AUTHTYPE_OPEN;
                auth->authtype_upper = APPLE80211_AUTHTYPE_NONE;
            }
            return kIOReturnSuccess;
        }

        case APPLE80211_IOC_ASSOCIATE_RESULT: {
            if (data && request_type == SIOCGA80211) {
                auto *ar = (apple80211_assoc_result_data*)data;
                ar->version = APPLE80211_VERSION;
                ar->result = fLinkActive ? APPLE80211_RESULT_SUCCESS : APPLE80211_RESULT_UNAVAILABLE;
            }
            return kIOReturnSuccess;
        }

        case APPLE80211_IOC_DRIVER_VERSION: {
            if (data && request_type == SIOCGA80211) {
                auto *dv = (apple80211_version_data*)data;
                dv->version = APPLE80211_VERSION;
                dv->string_len = (u_int16_t)snprintf(dv->string, sizeof(dv->string),
                                          "AirportQCA 1.0.0 (QCA9377)");
            }
            return kIOReturnSuccess;
        }

        case APPLE80211_IOC_HARDWARE_VERSION: {
            if (data && request_type == SIOCGA80211) {
                auto *hv = (apple80211_version_data*)data;
                hv->version = APPLE80211_VERSION;
                hv->string_len = (u_int16_t)snprintf(hv->string, sizeof(hv->string),
                                          "Qualcomm Atheros QCA9377 Rev 1.0");
            }
            return kIOReturnSuccess;
        }

        case APPLE80211_IOC_RATE: {
            if (data && request_type == SIOCGA80211) {
                auto *rate = (apple80211_rate_data*)data;
                rate->version = APPLE80211_VERSION;
                rate->num_radios = 1;
                rate->rate[0] = (fChannel > 14 && fUseVht) ? (fWidthMhz >= 80 ? 433 : 200)
                                                            : (fWidthMhz >= 40 ? 150 : 72);
            }
            return kIOReturnSuccess;
        }

        case APPLE80211_IOC_MCS_INDEX_SET:
        case APPLE80211_IOC_ROAM_THRESH:
        case APPLE80211_IOC_INT_MIT: {
            return kIOReturnSuccess;
        }

        case APPLE80211_IOC_SCAN_REQ: {
            qca_info("apple80211Request: SCAN_REQ");
            if (!fHalDevice || fSystemAsleep || fPowerState != kQCAPowerStateOn) return kIOReturnNotReady;
            if (fWatchdogTimer) fWatchdogTimer->setTimeoutMS(kFastPollPeriodMs);
            return static_cast<QCAPCIDevice*>(fHalDevice)->startScan() == 0
                ? kIOReturnSuccess : kIOReturnIOError;
        }

        case APPLE80211_IOC_ASSOCIATE: {
            qca_info("apple80211Request: ASSOCIATE");
            if (!data || !fHalDevice || fSystemAsleep || fPowerState != kQCAPowerStateOn) return kIOReturnNotReady;
            auto *assoc = (apple80211_assoc_data *)data;
            fJoinPending = true;
            fAssocNotified = false;
            fFirstBeaconNotified = false;
            fWclBssValid = false;
            fAssocBeacons = 0;
            fVoluntaryDisassoc = false;
            fAssocSsidLen = (uint8_t)(assoc->ad_ssid_len > 32 ? 32 : assoc->ad_ssid_len);
            if (fAssocSsidLen) memcpy(fAssocSsid, assoc->ad_ssid, fAssocSsidLen);
            memcpy(fAssocBssid, assoc->ad_bssid.octet, 6);
            if (requestedChannel) fChannel = requestedChannel;
            if (fWatchdogTimer) fWatchdogTimer->setTimeoutMS(kFastPollPeriodMs);
            int res = static_cast<QCAPCIDevice*>(fHalDevice)->associate(
                assoc, requestedChannel ? requestedChannel : fChannel);
            if (res != 0) {
                fJoinPending = false;
                notifyConnectComplete(1, 0, res, assoc->ad_bssid.octet);
                return res;
            }
            return kIOReturnSuccess;
        }

        case APPLE80211_IOC_DISASSOCIATE: {
            qca_info("apple80211Request: DISASSOCIATE");
            fVoluntaryDisassoc = true;
            fJoinPending = false;
            fAssocNotified = false;
            fFirstBeaconNotified = false;
            fWclBssValid = false;
            fAssocBeacons = 0;
            if (fHalDevice) {
                static_cast<QCAPCIDevice*>(fHalDevice)->disassociate();
            }
            if (fWclLinkIndicated && fNetIf) {
                AirportWCL::LinkStatusEvent link = {};
                memcpy(link.bssid, fAssocBssid, 6);
                link.up = 0;
                link.reason = 255;
                fWclLinkIndicated = false;
                postMessage(fNetIf, AirportWCL::LinkStatus, &link, sizeof(link), true);
            }
            setLinkStatus(kIONetworkLinkValid);
            fLinkActive = false;
            return kIOReturnSuccess;
        }

        case APPLE80211_IOC_CIPHER_KEY: {
            qca_info("apple80211Request: CIPHER_KEY (installing AES/TKIP key)");
            if (fSystemAsleep || fPowerState != kQCAPowerStateOn) return kIOReturnNotReady;
            if (data && fHalDevice) {
                auto *key = (apple80211_key*)data;
                static_cast<QCAPCIDevice*>(fHalDevice)->installKey(key);
            }
            return kIOReturnSuccess;
        }

        case APPLE80211_IOC_COUNTRY_CODE: {
            if (data && request_type == SIOCSA80211) {
                auto *cc = (apple80211_country_code_data*)data;
                qca_info("apple80211Request: setting country code %c%c", cc->cc[0], cc->cc[1]);
            }
            return kIOReturnSuccess;
        }

        default:
            break;
    }

    return kIOReturnSuccess;
}

#ifndef IO80211FAMILY_V2
SInt32 AirportQCA::apple80211Request(unsigned int type, int number, IO80211Interface *, void *data)
{
    return dispatchApple80211Request(type, number, data);
}
#endif


const OSString* AirportQCA::newVendorString() const
{
    return OSString::withCString("Qualcomm Atheros");
}

const OSString* AirportQCA::newModelString() const
{
    return OSString::withCString("QCA9377 802.11ac Wireless Network Adapter");
}

bool AirportQCA::createMediumTables(const IONetworkMedium **primary)
{
    OSDictionary *mediumDict = OSDictionary::withCapacity(2);
    if (!mediumDict) return false;

    IONetworkMedium *medium = IONetworkMedium::medium(kIOMediumIEEE80211, 54000000ULL);
    IONetworkMedium::addMedium(mediumDict, medium);
    if (primary) *primary = medium;
    medium->release();

    medium = IONetworkMedium::medium(kIOMediumIEEE80211None, 0);
    IONetworkMedium::addMedium(mediumDict, medium);
    medium->release();

    bool result = publishMediumDictionary(mediumDict);
    mediumDict->release();
    return result;
}

bool AirportQCA::setLinkStatus(UInt32 status, const IONetworkMedium *activeMedium, UInt64 speed, OSData *data)
{
    bool result = super::setLinkStatus(status, activeMedium, speed, data);
    const bool active = (status & kIONetworkLinkActive) != 0;
    if (fBSDInterface) {
        fBSDInterface->setLinkState(active ? kIO80211NetworkLinkUp : kIO80211NetworkLinkDown);
    }
    if (fNetIf) {
        const int quality = active ? (fRssi >= -70 ? 100 : (fRssi >= -85 ? 50 : 20)) : -2;
        fNetIf->setLQM(static_cast<unsigned long long>(static_cast<long long>(quality)));
    }
    return result;
}

void AirportQCA::watchdogAction(IOTimerEventSource *timer)
{
    (void)timer;
    if (fSystemAsleep || fPowerState != kQCAPowerStateOn) return;
    auto *hal = static_cast<QCAPCIDevice *>(fHalDevice);
    if (hal) {
        hal->fastTick();
        ++fTickCounter;
        if (hal->isActive()) {
            if ((fTickCounter % 64) == 0) hal->watchdogCheck();
        } else {
            hal->watchdogCheck();
        }
    }
    if (fWatchdogTimer) {
        const uint32_t nextMs = (hal && hal->isActive()) ? kFastPollPeriodMs : kWatchDogPeriodMs;
        fWatchdogTimer->setTimeoutMS(nextMs);
    }
}

void AirportQCA::postDriverStopped()
{
    if (!fNetIf) return;
    if (fJoinPending) {
        fJoinPending = false;
        AirportWCL::ConnectionEvent conn = {};
        conn.status = 1;
        conn.reason = 0;
        memcpy(conn.peers[0].bssid, fAssocBssid, 6);
        conn.peers[0].driverStatus = kIOReturnOffline;
        postMessage(fNetIf, AirportWCL::ConnectComplete, &conn, sizeof(conn), true);
    }
    if (fDriverReadyPosted) {
        fDriverReadyPosted = false;
        AirportWCL::DriverAvailability avail = {};
        avail.version = 3;
        avail.available = 0;
        avail.reason = 0xe0821804;
        postMessage(fNetIf, AirportWCL::DriverAvailable, &avail, sizeof(avail), true);
    }
}

void AirportQCA::postDriverReady()
{
    if (fDriverReadyPosted || !fNetIf) return;
    fDriverReadyPosted = true;
    uint32_t reset = 1;
    postMessage(fNetIf, AirportWCL::ResetInterface, &reset, sizeof(reset), true);
    AirportWCL::DriverAvailability avail = {};
    avail.version = 3;
    avail.available = 1;
    avail.reason = 0xe0821803;
    postMessage(fNetIf, AirportWCL::DriverAvailable, &avail, sizeof(avail), true);
}

void AirportQCA::notifyScanComplete()
{
    if (!fNetIf) return;
    IOReturn status = kIOReturnSuccess;
    postMessage(fNetIf, AirportWCL::ScanDone, &status, sizeof(status), true);
}

void AirportQCA::updateWclBeaconCache(const u8 *frame, u32 frameLength, u32 channel, u32 snr)
{
    if (!fWclBeaconInfo || !fWclBssInfo || !frame || frameLength < 36 || frameLength > 0x800) return;
    uint32_t len32 = frameLength;
    bzero(fWclBeaconInfo, kWclBeaconInfoBytes);
    memcpy(fWclBeaconInfo, &len32, sizeof(len32));
    memcpy(fWclBeaconInfo + 4, frame, frameLength);
    ++fAssocBeacons;

    const u8 *ies = frame + 36;
    const u32 ieLength = frameLength - 36;
    if (AirportWCL::validIEs(ies, ieLength) && sizeof(AirportWCL::BeaconMetadata) + ieLength <= kWclBssInfoBytes) {
        auto *metadata = reinterpret_cast<AirportWCL::BeaconMetadata *>(fWclBssInfo);
        bzero(fWclBssInfo, kWclBssInfoBytes);
        metadata->ieLength = ieLength;
        metadata->channel = (u8)channel;
        metadata->channelSpec = (u16)(channel | (channel > 14 ? 0xd000 : 0x1000));
        memcpy(metadata->bssid, frame + 16, 6);
        metadata->interval = (u16)((u16)frame[32] | ((u16)frame[33] << 8));
        metadata->capability = (u16)((u16)frame[34] | ((u16)frame[35] << 8));
        metadata->noise = -95;
        metadata->snr = (int16_t)(snr > 255 ? 255 : snr);
        metadata->rssi = metadata->snr + metadata->noise;
        if (metadata->rssi > 0) metadata->rssi = 0;
        fRssi = metadata->rssi;
        metadata->flags = AirportWCL::RSSIValid;
        for (u32 offset = 0; offset + 2 <= ieLength; ) {
            const u32 size = (u32)ies[offset + 1] + 2;
            if (size > ieLength - offset) break;
            if (ies[offset] == 0) {
                metadata->ssidLength = (u8)(ies[offset + 1] > 32 ? 32 : ies[offset + 1]);
                memcpy(metadata->ssid, ies + offset + 2, metadata->ssidLength);
                metadata->flags |= AirportWCL::SSIDPresent;
                break;
            }
            offset += size;
        }
        memcpy(metadata + 1, ies, ieLength);
        metadata->ieLength = (u32)AirportWCL::selectWPA2TransitionMode(
            reinterpret_cast<u8 *>(metadata + 1), ieLength);
        fWclBssValid = true;
    }
}

void AirportQCA::reportScanBeacon(const u8 *frame, u32 frameLength, u32 channel, u32 snr)
{
    static const u32 kBeaconHeaderLength = 24 + 12;
    if (!fNetIf || !frame || frameLength < kBeaconHeaderLength ||
        frameLength > 2048 || channel < 1 || channel > 196 ||
        (channel > 14 && channel < 36))
        return;

    const u16 frameControl = (u16)((u16)frame[0] | ((u16)frame[1] << 8));
    const u16 subtype = frameControl & 0x00f0;
    if ((frameControl & 0x000c) != 0 || (subtype != 0x0080 && subtype != 0x0050))
        return;

    const u8 *bssid = frame + 16;
    if ((bssid[0] & 1) != 0) return;
    const u8 *ies = frame + kBeaconHeaderLength;
    const u32 ieLength = frameLength - kBeaconHeaderLength;
    if (!AirportWCL::validIEs(ies, ieLength)) return;

    AirportWCL::BeaconMetadata *metadata = static_cast<AirportWCL::BeaconMetadata *>(
        IOMalloc(sizeof(AirportWCL::BeaconMetadata) + ieLength));
    if (!metadata) return;
    *metadata = {};
    metadata->ieLength = ieLength;
    metadata->channel = (u8)channel;
    metadata->channelSpec = (u16)(channel | (channel > 14 ? 0xd000 : 0x1000));
    memcpy(metadata->bssid, bssid, sizeof(metadata->bssid));
    metadata->interval = (u16)((u16)frame[32] | ((u16)frame[33] << 8));
    metadata->capability = (u16)((u16)frame[34] | ((u16)frame[35] << 8));
    metadata->noise = -95;
    metadata->snr = (int16_t)(snr > 255 ? 255 : snr);
    metadata->rssi = metadata->snr + metadata->noise;
    if (metadata->rssi > 0) metadata->rssi = 0;
    metadata->flags = AirportWCL::RSSIValid;

    for (u32 offset = 0; offset + 2 <= ieLength; ) {
        const u32 size = (u32)ies[offset + 1] + 2;
        if (size > ieLength - offset) break;
        if (ies[offset] == 0) {
            metadata->ssidLength = (u8)(ies[offset + 1] > sizeof(metadata->ssid)
                ? sizeof(metadata->ssid) : ies[offset + 1]);
            memcpy(metadata->ssid, ies + offset + 2, metadata->ssidLength);
            metadata->flags |= AirportWCL::SSIDPresent;
            break;
        }
        offset += size;
    }

    memcpy(metadata + 1, ies, ieLength);
    metadata->ieLength = (u32)AirportWCL::selectWPA2TransitionMode(
        reinterpret_cast<u8 *>(metadata + 1), ieLength);
    const size_t messageLength = sizeof(*metadata) + metadata->ieLength;
    postMessage(fNetIf, AirportWCL::ScanResult, metadata, messageLength, true);
    IOFree(metadata, sizeof(*metadata) + ieLength);
}

void AirportQCA::notifyAssocComplete(u16 status, const u8 bssid[6], u32 channel, u8 widthMhz,
                                     bool useVht, bool useHt, bool secure,
                                     const u8 *rates, u8 rateCount, const u8 *rsn, u16 rsnLen)
{
    if (!fNetIf) return;
    fChannel = channel;
    fWidthMhz = widthMhz ? widthMhz : 20;
    fUseVht = useVht;
    fUseHt = useHt;
    fSecure = secure;
    memcpy(fAssocBssid, bssid, 6);
    fAssocRateCount = rateCount > 32 ? 32 : rateCount;
    if (rates && fAssocRateCount) memcpy(fAssocRates, rates, fAssocRateCount);
    fAssocRsnLen = rsnLen > 257 ? 257 : rsnLen;
    if (rsn && fAssocRsnLen) memcpy(fAssocRsn, rsn, fAssocRsnLen);

    AirportWCL::AssociationEvent event = {};
    event.status = status;
    memcpy(event.bssid, bssid, 6);
    event.driverStatus = status ? kIOReturnError : kIOReturnSuccess;
    fAssocNotified = (status == 0);
    postMessage(fNetIf, AirportWCL::AssocComplete, &event, sizeof(event), true);
}

void AirportQCA::notifyFirstBeacon(const u8 *frame, u32 frameLength, const u8 bssid[6], u32 channel, u32 snr)
{
    if (!fNetIf || fFirstBeaconNotified) return;
    updateWclBeaconCache(frame, frameLength, channel, snr);
    if (!fWclBssValid) return;

    fFirstBeaconNotified = true;
    AirportWCL::LinkStatusEvent link = {};
    memcpy(link.bssid, bssid, 6);
    link.up = 1;
    link.reason = 255;
    fWclLinkIndicated = true;
    postMessage(fNetIf, AirportWCL::LinkStatus, &link, sizeof(link), true);

    AirportWCL::FirstBeaconEvent fb = {};
    memcpy(fb.peer.bssid, bssid, 6);
    postMessage(fNetIf, AirportWCL::FirstBeacon, &fb, sizeof(fb), true);
}

void AirportQCA::updateAssociatedBeacon(const u8 *frame, u32 frameLength, u32 channel, u32 snr)
{
    updateWclBeaconCache(frame, frameLength, channel, snr);
    if (fNetIf && fLinkActive && (fAssocBeacons % 8) == 0) {
        AirportWCL::SequoiaLqmUpdate lqm = {};
        lqm.rssiValid = 1;
        lqm.rssi = fRssi;
        postMessage(fNetIf, AirportWCL::LqmUpdate, &lqm, sizeof(lqm), true);
    }
}

void AirportQCA::notifyConnectComplete(u16 status, u16 reason, IOReturn driverStatus, const u8 bssid[6])
{
    if (!fNetIf) return;
    if (status == 0) {
        fLinkActive = true;
        const UInt64 mbps = (fChannel > 14 && fUseVht) ? (fWidthMhz >= 80 ? 433ULL : 200ULL)
                                                       : (fWidthMhz >= 40 ? 150ULL : 72ULL);
        setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, getCurrentMedium(), mbps * 1000000ULL);
    } else {
        fLinkActive = false;
        setLinkStatus(kIONetworkLinkValid, getCurrentMedium());
    }

    if (fJoinPending) {
        fJoinPending = false;
        AirportWCL::ConnectionEvent event = {};
        event.status = status;
        event.reason = reason;
        memcpy(event.peers[0].bssid, bssid, 6);
        event.peers[0].driverStatus = driverStatus;
        postMessage(fNetIf, AirportWCL::ConnectComplete, &event, sizeof(event), true);
    }
}

void AirportQCA::notifyDeauth(u16 reason, const u8 bssid[6])
{
    fDeauthReason = reason;
    fLinkActive = false;
    setLinkStatus(kIONetworkLinkValid);
    if (!fNetIf) return;

    if (fWclLinkIndicated) {
        AirportWCL::LinkStatusEvent link = {};
        memcpy(link.bssid, bssid, 6);
        link.up = 0;
        link.reason = 255;
        fWclLinkIndicated = false;
        postMessage(fNetIf, AirportWCL::LinkStatus, &link, sizeof(link), true);
    }

    AirportWCL::DeauthEvent event = {};
    event.reason = reason;
    memcpy(event.bssid, bssid, 6);
    postMessage(fNetIf, AirportWCL::Deauth, &event, sizeof(event), true);

    if (fJoinPending) {
        fJoinPending = false;
        AirportWCL::ConnectionEvent conn = {};
        conn.status = 1;
        conn.reason = reason;
        memcpy(conn.peers[0].bssid, bssid, 6);
        conn.peers[0].driverStatus = kIOReturnOffline;
        postMessage(fNetIf, AirportWCL::ConnectComplete, &conn, sizeof(conn), true);
    }
}

void AirportQCA::notifyJoinAbortComplete()
{
    fJoinPending = false;
    fLinkActive = false;
    setLinkStatus(kIONetworkLinkValid);
    if (fNetIf) {
        postMessage(fNetIf, AirportWCL::JoinAbortComplete, nullptr, 0, true);
    }
}

void AirportQCA::stopScan()
{
    if (fHalDevice) static_cast<QCAPCIDevice*>(fHalDevice)->stopScan();
    notifyScanComplete();
}

void AirportQCA::deliverRxPacket(const u8 *frame, u32 length)
{
    if (!fBSDInterface || !frame || length < 14 || length > 2048 || !fLinkActive) return;
    mbuf_t m = allocatePacket(length);
    if (!m) return;
    if (mbuf_copyback(m, 0, length, frame, MBUF_DONTWAIT) != 0) {
        freePacket(m);
        return;
    }
    ++fRxCount;
    fBSDInterface->inputPacket(m, length, 0, nullptr);
}

IOReturn AirportQCA::copyWclBssInfo(apple80211_beacon_msg *data)
{
    if (!data) return kIOReturnBadArgument;
    if (!fWclBssInfo || !fWclBssValid) return kIOReturnNotReady;
    memcpy(data, fWclBssInfo, kWclBssInfoBytes);
    return kIOReturnSuccess;
}

IOReturn AirportQCA::copyWclBeaconInfo(apple80211_beacon_info_t *data)
{
    if (!data) return kIOReturnBadArgument;
    if (!fWclBeaconInfo || !fWclBssValid || !fAssocBeacons) return kIOReturnNotReady;
    memcpy(data, fWclBeaconInfo, kWclBeaconInfoBytes);
    return kIOReturnSuccess;
}

IOReturn AirportQCA::copyWclExtendedBssInfo(apple80211_extended_bss_info *data)
{
    if (!data) return kIOReturnBadArgument;
    if (!fAssocNotified && !fLinkActive) return kIOReturnNotReady;

    auto *bytes = reinterpret_cast<uint8_t *>(data);
    bzero(bytes, 0x1e0);

    apple80211_rate_set_data rateSet = {};
    copyRateSet(&rateSet);
    memcpy(bytes, &rateSet, sizeof(rateSet));

    apple80211_mcs_index_set_data mcsSet = {};
    copyMcsIndexSet(&mcsSet);
    memcpy(bytes + 0xbc, &mcsSet, sizeof(mcsSet));

    apple80211_vht_mcs_index_set_data vhtSet = {};
    copyVhtMcsIndexSet(&vhtSet);
    memcpy(bytes + 0xcc, &vhtSet, sizeof(vhtSet));

    uint32_t heVersion = APPLE80211_VERSION;
    uint16_t heMap = 0xffff;
    memcpy(bytes + 0xd4, &heVersion, sizeof(heVersion));
    memcpy(bytes + 0xd8, &heMap, sizeof(heMap));

    if (fSecure && fAssocRsnLen > 0 && fAssocRsnLen <= 257) {
        memcpy(bytes + 0xdd, fAssocRsn, fAssocRsnLen);
    }
    return kIOReturnSuccess;
}

IOReturn AirportQCA::copyWclTrafficCounters(apple80211_wcl_traffic_counters *data)
{
    if (!data) return kIOReturnBadArgument;
    uint64_t ts = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ts);
    uint64_t tx[4] = { fTxCount, 0, 0, 0 };
    uint64_t rx[4] = { fRxCount, 0, 0, 0 };
    const auto counters = AirportWCL::makeTrafficCounters(tx, rx, ts);
    memcpy(data, &counters, sizeof(counters));
    return kIOReturnSuccess;
}

IOReturn AirportQCA::copyRateSet(apple80211_rate_set_data *data)
{
    if (!data) return kIOReturnBadArgument;
    bzero(data, sizeof(*data));
    data->version = APPLE80211_VERSION;
    if (fAssocRateCount > 0) {
        uint8_t n = fAssocRateCount > 20 ? 20 : fAssocRateCount;
        data->num_rates = n;
        for (uint8_t i = 0; i < n; ++i) {
            data->rates[i].version = APPLE80211_VERSION;
            data->rates[i].rate = fAssocRates[i];
            data->rates[i].flags = 0;
        }
    }
    return kIOReturnSuccess;
}

IOReturn AirportQCA::copyMcsIndexSet(apple80211_mcs_index_set_data *data)
{
    if (!data) return kIOReturnBadArgument;
    bzero(data, sizeof(*data));
    data->version = APPLE80211_VERSION;
    if (fUseHt) data->mcs_set_map[0] = 0xff;
    return kIOReturnSuccess;
}

IOReturn AirportQCA::copyVhtMcsIndexSet(apple80211_vht_mcs_index_set_data *data)
{
    if (!data) return kIOReturnBadArgument;
    bzero(data, sizeof(*data));
    data->version = APPLE80211_VERSION;
    data->mcs_map = (fUseVht && fChannel > 14) ? (fWidthMhz == 20 ? 0xfffd : 0xfffe) : 0xffff;
    return kIOReturnSuccess;
}

IOReturn AirportQCA::copyMcsVht(apple80211_mcs_vht_data *data)
{
    if (!data) return kIOReturnBadArgument;
    bzero(data, sizeof(*data));
    data->version = APPLE80211_VERSION;
    data->guard_interval = APPLE80211_GI_SHORT;
    data->index = 9;
    data->nss = 1;
    data->bw = fWidthMhz;
    return kIOReturnSuccess;
}

IOReturn AirportQCA::copyRsnIe(apple80211_rsn_ie_data *data)
{
    if (!data) return kIOReturnBadArgument;
    if (!fAssocRsnLen || fAssocRsnLen > sizeof(data->ie)) return kIOReturnNotReady;
    bzero(data, sizeof(*data));
    data->version = APPLE80211_VERSION;
    data->len = fAssocRsnLen;
    memcpy(data->ie, fAssocRsn, fAssocRsnLen);
    return kIOReturnSuccess;
}

IOReturn AirportQCA::setRsnIe(apple80211_rsn_ie_data *data)
{
    return data ? kIOReturnSuccess : kIOReturnBadArgument;
}

IOReturn AirportQCA::setAuthType(apple80211_authtype_data *data)
{
    if (!data) return kIOReturnBadArgument;
    fAuthLower = data->authtype_lower;
    fAuthUpper = data->authtype_upper;
    return kIOReturnSuccess;
}

IOReturn AirportQCA::getAuthType(apple80211_authtype_data *data)
{
    if (!data) return kIOReturnBadArgument;
    data->version = APPLE80211_VERSION;
    data->authtype_lower = fAuthLower;
    data->authtype_upper = fAuthUpper;
    return kIOReturnSuccess;
}

IOReturn AirportQCA::getDeauthData(apple80211_deauth_data *data)
{
    if (!data) return kIOReturnBadArgument;
    data->version = APPLE80211_VERSION;
    data->deauth_reason = fDeauthReason;
    return kIOReturnSuccess;
}

IOReturn AirportQCA::getLinkChangedData(apple80211_link_changed_event_data *data)
{
    if (!data) return kIOReturnBadArgument;
    bzero(data, sizeof(*data));
    data->isLinkDown = !fLinkActive;
    if (data->isLinkDown) {
        data->voluntary = fVoluntaryDisassoc;
        data->reason = APPLE80211_LINK_DOWN_REASON_DEAUTH;
    } else {
        data->rssi = (uint32_t)fRssi;
    }
    return kIOReturnSuccess;
}

static IOPMPowerState kQCAPowerStateArray[kQCAPowerStateCount] = {
    {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0}
};

static void handleSetPowerStateOff(thread_call_param_t param0, thread_call_param_t param1)
{
    AirportQCA *self = static_cast<AirportQCA *>(param0);
    if (!self) return;
    if (param1 == 0) {
        IOCommandGate *gate = self->getCommandGate();
        if (gate) {
            gate->runAction(reinterpret_cast<IOCommandGate::Action>(handleSetPowerStateOff),
                            reinterpret_cast<void *>(1));
        } else {
            self->setPowerStateOff();
            self->release();
        }
    } else {
        self->setPowerStateOff();
        self->release();
    }
}

static void handleSetPowerStateOn(thread_call_param_t param0, thread_call_param_t param1)
{
    AirportQCA *self = static_cast<AirportQCA *>(param0);
    if (!self) return;
    if (param1 == 0) {
        IOCommandGate *gate = self->getCommandGate();
        if (gate) {
            gate->runAction(reinterpret_cast<IOCommandGate::Action>(handleSetPowerStateOn),
                            reinterpret_cast<void *>(1));
        } else {
            self->setPowerStateOn();
            self->release();
        }
    } else {
        self->setPowerStateOn();
        self->release();
    }
}

bool AirportQCA::initPCIPowerManagement(IOPCIDevice *pci)
{
    if (!pci) return false;
    UInt16 reg16 = pci->configRead16(kIOPCIConfigCommand);
    reg16 |= (kIOPCICommandBusMaster |
              kIOPCICommandMemorySpace |
              kIOPCICommandMemWrInvalidate);
    reg16 &= ~kIOPCICommandIOSpace;
    pci->configWrite16(kIOPCIConfigCommand, reg16);

    UInt8 pmPCICapPtr = 0;
    pci->findPCICapability(kIOPCIPowerManagementCapability, &pmPCICapPtr);
    if (pmPCICapPtr) {
        pci->configWrite16(pmPCICapPtr + 4, 0x8000);
        IOSleep(10);
    } else {
        qca_info("No PCI Power Management capability; device assumed D0");
    }
    return true;
}

void AirportQCA::unregistPM()
{
    if (fPowerOffThreadCall) {
        thread_call_cancel_wait(fPowerOffThreadCall);
        thread_call_free(fPowerOffThreadCall);
        fPowerOffThreadCall = nullptr;
    }
    if (fPowerOnThreadCall) {
        thread_call_cancel_wait(fPowerOnThreadCall);
        thread_call_free(fPowerOnThreadCall);
        fPowerOnThreadCall = nullptr;
    }
    fPolicyMaker = nullptr;
}

IOReturn AirportQCA::registerWithPolicyMaker(IOService *policyMaker)
{
    if (!policyMaker) return kIOReturnBadArgument;
    fPmPowerState = kQCAPowerStateOn;
    fPolicyMaker = policyMaker;
    if (!fPowerOffThreadCall) {
        fPowerOffThreadCall = thread_call_allocate(
            reinterpret_cast<thread_call_func_t>(handleSetPowerStateOff),
            reinterpret_cast<thread_call_param_t>(this));
    }
    if (!fPowerOnThreadCall) {
        fPowerOnThreadCall = thread_call_allocate(
            reinterpret_cast<thread_call_func_t>(handleSetPowerStateOn),
            reinterpret_cast<thread_call_param_t>(this));
    }
    return fPolicyMaker->registerPowerDriver(this, kQCAPowerStateArray, kQCAPowerStateCount);
}

IOReturn AirportQCA::setPowerState(unsigned long powerStateOrdinal, IOService *whatDevice)
{
    (void)whatDevice;
    qca_info("setPowerState: state = %lu (current pm=%u)", powerStateOrdinal, fPmPowerState);
    if (fPmPowerState == powerStateOrdinal) {
        return IOPMAckImplied;
    }
    switch (powerStateOrdinal) {
        case kQCAPowerStateOff:
            if (fPowerOffThreadCall) {
                retain();
                if (thread_call_enter(fPowerOffThreadCall)) {
                    release();
                }
                return 10000000;
            }
            break;
        case kQCAPowerStateOn:
            if (fPowerOnThreadCall) {
                retain();
                if (thread_call_enter(fPowerOnThreadCall)) {
                    release();
                }
                return 10000000;
            }
            break;
        default:
            break;
    }
    return IOPMAckImplied;
}

void AirportQCA::setPowerStateOff()
{
    qca_info("setPowerStateOff: suspending QCA9377 for sleep");
    fPmPowerState = kQCAPowerStateOff;
    fSystemAsleep = true;
    if (fWatchdogTimer) {
        fWatchdogTimer->cancelTimeout();
        fWatchdogTimer->disable();
    }
    if (getOutputQueue()) {
        getOutputQueue()->stop();
    }
    fVoluntaryDisassoc = false;
    fAssocNotified = false;
    fFirstBeaconNotified = false;
    fWclBssValid = false;
    fAssocBeacons = 0;
    if (fWclLinkIndicated && fNetIf) {
        AirportWCL::LinkStatusEvent link = {};
        memcpy(link.bssid, fAssocBssid, 6);
        link.up = 0;
        link.reason = 255;
        fWclLinkIndicated = false;
        postMessage(fNetIf, AirportWCL::LinkStatus, &link, sizeof(link), true);
    }
    setLinkStatus(kIONetworkLinkValid);
    fLinkActive = false;
    fPowerState = kQCAPowerStateOff;
    postDriverStopped();
    if (fHalDevice) {
        static_cast<QCAPCIDevice*>(fHalDevice)->suspend();
    }
    if (fPolicyMaker) {
        fPolicyMaker->acknowledgeSetPowerState();
    }
}

void AirportQCA::setPowerStateOn()
{
    qca_info("setPowerStateOn: resuming QCA9377 from sleep (userPower=%d)", fUserPowerEnabled ? 1 : 0);
    fPmPowerState = kQCAPowerStateOn;
    fSystemAsleep = false;
    if (fPciNub) {
        initPCIPowerManagement(fPciNub);
    }
    if (fHalDevice) {
        auto *hal = static_cast<QCAPCIDevice*>(fHalDevice);
        if (hal->resume(fUserPowerEnabled) && fUserPowerEnabled) {
            fPowerState = kQCAPowerStateOn;
            if (getOutputQueue()) {
                getOutputQueue()->setCapacity(256);
                getOutputQueue()->start();
            }
            setLinkStatus(kIONetworkLinkValid);
            fLinkActive = false;
            if (fWatchdogTimer) {
                fWatchdogTimer->enable();
                fWatchdogTimer->setTimeoutMS(kWatchDogPeriodMs);
            }
            postDriverReady();
        } else if (!fUserPowerEnabled) {
            fPowerState = kQCAPowerStateOff;
        }
    }
    if (fPolicyMaker) {
        fPolicyMaker->acknowledgeSetPowerState();
    }
}

void AirportQCA::interfaceSetChannel(UInt32 channel)
{
    if (channel == 0 || channel > 196) return;
    fChannel = channel;
    if (fHalDevice) static_cast<QCAPCIDevice *>(fHalDevice)->setChannel(channel);
}

void AirportQCA::interfaceSetPower(bool enabled)
{
    if (fBSDInterface) {
        if (enabled) enable(fBSDInterface);
        else disable(fBSDInterface);
    }
}

IOReturn AirportQCA::prepareSkywalkBSDInterface(ifnet_t interface)
{
    return fCommandGate && interface
        ? fCommandGate->runAction(qcaPrepareBSDInterface, interface)
        : kIOReturnNotReady;
}

#ifdef IO80211FAMILY_V2
bool AirportQCA::initCCLogs()
{
    if (fDriverLogger) {
        return true;
    }

    /* Runs at the controller's late start stage: the IOResourceMatch=IOBSD
       gate on the AirportQCA personality keeps this out of the early boot
       stage, so the WCL/Skywalk environment exists here — the same stage
       AirportItlwm runs its initCCLogs(). The parent's createIOReporters
       consumes getLogger()/getLogPipes() during IO80211Controller::start,
       so everything must be ready before super::start. */
    if (!createWorkQueue() || !getWorkLoop()) {
        qca_err("WCL work queue unavailable");
        return false;
    }

    CCPipeOptions *logOpts = static_cast<CCPipeOptions *>(IOMalloc(sizeof(CCPipeOptions)));
    CCStreamOptions *streamOpts = static_cast<CCStreamOptions *>(IOMalloc(sizeof(CCStreamOptions)));
    if (!logOpts || !streamOpts) {
        if (logOpts) IOFree(logOpts, sizeof(CCPipeOptions));
        if (streamOpts) IOFree(streamOpts, sizeof(CCStreamOptions));
        return false;
    }

    bzero(logOpts, sizeof(*logOpts));
    logOpts->pipe_type = 0;
    logOpts->log_data_type = 1;
    logOpts->pipe_size = 0x200000;
    logOpts->min_log_size_notify = 0xccccc;
    logOpts->notify_threshold = 1000;
    strlcpy(logOpts->file_name, "AirportQCA_Logs", sizeof(logOpts->file_name));
    snprintf(logOpts->name, sizeof(logOpts->name), "wlan0");
    strlcpy(logOpts->directory_name, "WiFi", sizeof(logOpts->directory_name));
    logOpts->pad9 = 0x1000000;
    logOpts->pad10 = 2;
    fDriverLogPipe = CCPipe::withOwnerNameCapacity(this,
        "com.ath10k.AirportQCA", "DriverLogs", logOpts);
    if (!fDriverLogPipe || !fDriverLogPipe->CCPipe::startPipe()) {
        qca_err("DriverLogs pipe setup failed");
        IOFree(logOpts, sizeof(CCPipeOptions));
        IOFree(streamOpts, sizeof(CCStreamOptions));
        return false;
    }

    bzero(streamOpts, sizeof(*streamOpts));
    CCStream *logger = CCStream::withPipeAndName(fDriverLogPipe,
        "AirportQCA", streamOpts);
    fDriverLogger = OSDynamicCast(CCLogStream, logger);
    if (!fDriverLogger) {
        OSSafeReleaseNULL(logger);
        IOFree(logOpts, sizeof(CCPipeOptions));
        IOFree(streamOpts, sizeof(CCStreamOptions));
        return false;
    }

    bzero(logOpts, sizeof(*logOpts));
    logOpts->pipe_type = 0;
    logOpts->log_data_type = 0;
    logOpts->pipe_size = 0x200000;
    logOpts->min_log_size_notify = 0xccccc;
    logOpts->notify_threshold = 1000;
    strlcpy(logOpts->file_name, "AirportQCA_Datapath",
            sizeof(logOpts->file_name));
    strlcpy(logOpts->directory_name, "WiFi", sizeof(logOpts->directory_name));
    logOpts->pad9 = (uint32_t)(0x202800000 >> 32);
    logOpts->pad10 = (uint32_t)0x202800000;
    fDriverDataPathPipe = CCPipe::withOwnerNameCapacity(this,
        "com.ath10k.AirportQCA", "DatapathEvents", logOpts);
    if (!fDriverDataPathPipe || !fDriverDataPathPipe->CCPipe::startPipe()) {
        qca_err("DatapathEvents pipe setup failed");
        IOFree(logOpts, sizeof(CCPipeOptions));
        IOFree(streamOpts, sizeof(CCStreamOptions));
        return false;
    }

    bzero(logOpts, sizeof(*logOpts));
    logOpts->pipe_type = 0x200000001;
    logOpts->log_data_type = 2;
    logOpts->pipe_size = 128;
    strlcpy(logOpts->file_name, "StateSnapshots", sizeof(logOpts->file_name));
    strlcpy(logOpts->name, "0", sizeof(logOpts->name));
    strlcpy(logOpts->directory_name, "WiFi", sizeof(logOpts->directory_name));
    fDriverSnapshotsPipe = CCPipe::withOwnerNameCapacity(this,
        "com.ath10k.AirportQCA", "StateSnapshots", logOpts);
    IOFree(logOpts, sizeof(CCPipeOptions));
    if (!fDriverSnapshotsPipe || !fDriverSnapshotsPipe->CCPipe::startPipe()) {
        qca_err("StateSnapshots pipe setup failed");
        IOFree(streamOpts, sizeof(CCStreamOptions));
        return false;
    }

    bzero(streamOpts, sizeof(*streamOpts));
    streamOpts->stream_type = 1;
    streamOpts->console_level = 0xFFFFFFFFFFFFFFFF;
    fDriverFaultStream = CCStream::withPipeAndName(fDriverSnapshotsPipe,
        "FaultReporter", streamOpts);
    IOFree(streamOpts, sizeof(CCStreamOptions));
    CCDataStream *dataStream = OSDynamicCast(CCDataStream, fDriverFaultStream);
    if (!dataStream) {
        qca_err("FaultReporter stream creation failed");
        return false;
    }

    fDriverCoreFaultReporter = CCFaultReporter::withStreamWorkloop(
        dataStream, fWorkQueue);
    if (!fDriverCoreFaultReporter) {
        qca_err("CCFaultReporter creation failed");
        return false;
    }

    fDriverFaultReporter = IO80211FaultReporter::allocWithParams(
        fDriverCoreFaultReporter);
    if (!OSDynamicCast(CommonFaultReporter, fDriverFaultReporter)) {
        qca_err("IO80211FaultReporter creation failed");
        return false;
    }

    return fDriverLogPipe && fDriverDataPathPipe && fDriverSnapshotsPipe &&
           fDriverLogger && fDriverFaultReporter;
}

void AirportQCA::releaseCCLogs()
{
    if (fDriverSnapshotsPipe && fDriverSnapshotsPipe->getWorkLoop()) {
        fDriverSnapshotsPipe->CCPipe::stopPipe();
    }
    if (fDriverDataPathPipe && fDriverDataPathPipe->getWorkLoop()) {
        fDriverDataPathPipe->CCPipe::stopPipe();
    }
    if (fDriverLogPipe && fDriverLogPipe->getWorkLoop()) {
        fDriverLogPipe->CCPipe::stopPipe();
    }
    OSSafeReleaseNULL(fDriverFaultReporter);
    OSSafeReleaseNULL(fDriverCoreFaultReporter);
    OSSafeReleaseNULL(fDriverFaultStream);
    OSSafeReleaseNULL(fDriverLogger);
    OSSafeReleaseNULL(fDriverLogPipe);
    OSSafeReleaseNULL(fDriverDataPathPipe);
    OSSafeReleaseNULL(fDriverSnapshotsPipe);
}
#endif

#ifdef IO80211FAMILY_V2
bool AirportQCA::isCommandProhibited(int) { return false; }
SInt32 AirportQCA::enableFeature(IO80211FeatureCode code, void *data)
{
    qca_info("enableFeature: code=%d", (int)code);
    return kIOReturnSuccess;
}
SInt32 AirportQCA::handleCardSpecific(IO80211SkywalkInterface *, unsigned long, void *, bool) { return kIOReturnUnsupported; }
IOReturn AirportQCA::getDRIVER_VERSION(IO80211SkywalkInterface *, apple80211_version_data *d) { if (!d) return kIOReturnBadArgument; memset(d, 0, sizeof(*d)); d->version = APPLE80211_VERSION; d->string_len = (u_int16_t)snprintf(d->string, sizeof(d->string), "AirportQCA Tahoe"); return kIOReturnSuccess; }
IOReturn AirportQCA::getHARDWARE_VERSION(IO80211SkywalkInterface *, apple80211_version_data *d) { if (!d) return kIOReturnBadArgument; memset(d, 0, sizeof(*d)); d->version = APPLE80211_VERSION; d->string_len = (u_int16_t)snprintf(d->string, sizeof(d->string), "Qualcomm Atheros QCA9377"); return kIOReturnSuccess; }
IOReturn AirportQCA::getCARD_CAPABILITIES(IO80211SkywalkInterface *, apple80211_capability_data *d)
{
    if (!d) return kIOReturnBadArgument;
    memset(d, 0, sizeof(*d));
    d->version = APPLE80211_VERSION;
    d->capabilities[0] = (1 << APPLE80211_CAP_AES_CCM) | (1 << APPLE80211_CAP_TKIP);
    d->capabilities[1] = (1 << (APPLE80211_CAP_SHSLOT - 8)) | (1 << (APPLE80211_CAP_SHPREAMBLE - 8)) |
        (1 << (APPLE80211_CAP_TKIPMIC - 8)) | (1 << (APPLE80211_CAP_WPA2 - 8)) |
        (1 << (APPLE80211_CAP_WPA - 8));
    d->capabilities[2] = (1 << (APPLE80211_CAP_BURST - 16)) |
        (1 << (APPLE80211_CAP_WME - 16)) | (1 << (APPLE80211_CAP_SHORT_GI_40MHZ - 16)) |
        (1 << (APPLE80211_CAP_SHORT_GI_20MHZ - 16));
    d->capabilities[5] = 0x40;
    return kIOReturnSuccess;
}
IOReturn AirportQCA::getPOWER(IO80211SkywalkInterface *, apple80211_power_data *d) { if (!d) return kIOReturnBadArgument; memset(d, 0, sizeof(*d)); d->version = APPLE80211_VERSION; d->num_radios = 1; d->power_state[0] = fPowerState == kQCAPowerStateOn ? APPLE80211_POWER_ON : APPLE80211_POWER_OFF; return kIOReturnSuccess; }
IOReturn AirportQCA::setPOWER(IO80211SkywalkInterface *, apple80211_power_data *d)
{
    if (!d) return kIOReturnBadArgument;
    const bool wantOn = (d->power_state[0] != APPLE80211_POWER_OFF);
    if (wantOn == (fPowerState == kQCAPowerStateOn) && wantOn == fUserPowerEnabled) {
        return kIOReturnSuccess;
    }
    interfaceSetPower(wantOn);
    return kIOReturnSuccess;
}
IOReturn AirportQCA::getCOUNTRY_CODE(IO80211SkywalkInterface *, apple80211_country_code_data *d) { if (!d) return kIOReturnBadArgument; memset(d, 0, sizeof(*d)); d->version = APPLE80211_VERSION; d->cc[0] = 'U'; d->cc[1] = 'S'; return kIOReturnSuccess; }
IOReturn AirportQCA::setCOUNTRY_CODE(IO80211SkywalkInterface *, apple80211_country_code_data *) { return kIOReturnSuccess; }
IOReturn AirportQCA::setGET_DEBUG_INFO(IO80211SkywalkInterface *, apple80211_debug_command *) { return kIOReturnUnsupported; }
CCLogStream *AirportQCA::getLogger() const { return fDriverLogger; }
CommonFaultReporter *AirportQCA::getFaultReporterFromDriver() { return fDriverFaultReporter; }

bool AirportQCA::getLogPipes(CCPipe **logPipe, CCPipe **eventPipe,
                             CCPipe **snapshotsPipe)
{
    bool found = false;
    if (logPipe) {
        *logPipe = fDriverLogPipe;
        found = true;
    }
    if (eventPipe) {
        *eventPipe = fDriverDataPathPipe;
        found = true;
    }
    if (snapshotsPipe) {
        *snapshotsPipe = fDriverSnapshotsPipe;
        found = true;
    }
    return found;
}
UInt32 AirportQCA::hardwareOutputQueueDepth() { return 64; }
SInt32 AirportQCA::performCountryCodeOperation(IO80211CountryCodeOp) { return kIOReturnSuccess; }
SInt32 AirportQCA::monitorModeSetEnabled(bool, unsigned int) { return kIOReturnUnsupported; }

#else
// -------------------------------------------------------
// IO80211Controller pure virtual overrides
// -------------------------------------------------------

SInt32 AirportQCA::stopDMA()
{
    qca_info("stopDMA");
    if (fHalDevice) {
        static_cast<QCAPCIDevice*>(fHalDevice)->stop();
    }
    return kIOReturnSuccess;
}

UInt32 AirportQCA::hardwareOutputQueueDepth(IO80211Interface *interface)
{
    return 0; /* No internal queue — packets forwarded directly to CE pipes */
}

SInt32 AirportQCA::performCountryCodeOperation(IO80211Interface *interface, IO80211CountryCodeOp op)
{
    qca_info("performCountryCodeOperation: op=%d", (int)op);
    return kIOReturnSuccess;
}

SInt32 AirportQCA::enableFeature(IO80211FeatureCode code, void *data)
{
    qca_info("enableFeature: code=%d", (int)code);
    return kIOReturnSuccess;
}

// -------------------------------------------------------
// IO80211Controller virtual overrides (concrete stubs)
// -------------------------------------------------------

int AirportQCA::bpfOutputPacket(OSObject *obj, UInt type, mbuf_t m)
{
    if (m) freePacket(m);
    return 0;
}

IOReturn AirportQCA::getHardwareAddressForInterface(IO80211Interface *interface, IOEthernetAddress *addr)
{
    return getHardwareAddress(addr);
}

SInt32 AirportQCA::monitorModeSetEnabled(IO80211Interface *interface, bool enabled, UInt channel)
{
    qca_info("monitorModeSetEnabled: enabled=%d ch=%u", enabled, channel);
    return kIOReturnSuccess;
}

void AirportQCA::requestPacketTx(void *data, UInt length)
{
    /* Intentionally empty — packet Tx driven by outputPacket */
}

SInt32 AirportQCA::enableVirtualInterface(IO80211VirtualInterface *vif)
{
    return kIOReturnUnsupported;
}

SInt32 AirportQCA::disableVirtualInterface(IO80211VirtualInterface *vif)
{
    return kIOReturnUnsupported;
}

IO80211VirtualInterface* AirportQCA::createVirtualInterface(ether_addr *addr, UInt role)
{
    return nullptr; /* P2P / AWDL virtual interfaces not supported */
}

SInt32 AirportQCA::apple80211VirtualRequest(UInt request_type, int request_number, IO80211VirtualInterface *vif, void *data)
{
    return kIOReturnUnsupported;
}

#endif
