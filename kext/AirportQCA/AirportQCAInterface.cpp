// macOS 15 IO80211Family V2 (WCL) interface implementation.
#include "AirportQCAInterface.hpp"
#include "AirportQCA.hpp"
#include "WCL/WCL.hpp"

#define super IO80211InfraProtocol
OSDefineMetaClassAndStructors(AirportQCAInterface, IO80211InfraProtocol)

static const uint8_t kSupportedChannels[] = {
    1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13,
    36, 40, 44, 48, 52, 56, 60, 64, 100, 104, 108, 112,
    116, 120, 124, 128, 132, 136, 140, 144, 149, 153, 157, 161, 165
};

bool AirportQCAInterface::init()
{
    if (!super::init()) return false;
    fDriver = nullptr;
    return true;
}

bool AirportQCAInterface::initWithDriver(AirportQCA *driver)
{
    if (!driver || !super::init()) return false;
    fDriver = driver;
    IOEthernetAddress address = {};
    if (fDriver->getHardwareAddress(&address) != kIOReturnSuccess) return false;
    if (!IO80211SkywalkInterface::init(driver, reinterpret_cast<ether_addr *>(&address))) {
        return false;
    }
    return true;
}

void AirportQCAInterface::free()
{
    fDriver = nullptr;
    super::free();
}

#if __IO80211_TARGET == __MAC_15_2
IOReturn AirportQCAInterface::setMacAddress(ether_addr &address)
{
    return fDriver ? fDriver->setHardwareAddress(&address, sizeof(ether_addr)) : kIOReturnNotReady;
}

IOReturn AirportQCAInterface::setWCL_LINK_STATE_UPDATE(apple80211_wcl_update_link_state *data)
{
    if (!data) return kIOReturnBadArgument;
    const auto *bytes = reinterpret_cast<const uint8_t *>(data);
    if (bytes[6]) {
        if (bytes[8]) setCurrentApAddress(reinterpret_cast<ether_addr *>(data));
        if (bytes[7]) setLinkState(kIO80211NetworkLinkUp, 0, false, 0);
    } else {
        uint32_t debounce = AirportWCL::read32(bytes + 12);
        setCurrentApAddress(nullptr);
        setLinkState(kIO80211NetworkLinkDown, 0, debounce != 0, debounce);
    }
    return kIOReturnSuccess;
}
#else
IOReturn AirportQCAInterface::setMacAddress(mloAddrArray &addresses)
{
    return fDriver ? fDriver->setHardwareAddress(&addresses, sizeof(ether_addr)) : kIOReturnNotReady;
}
#endif

IOReturn AirportQCAInterface::getHW_ADDR(apple80211_hw_mac_address *data)
{
    if (!data) return kIOReturnBadArgument;
    if (!fDriver) return kIOReturnNotReady;
    IOEthernetAddress address = {};
    if (fDriver->getHardwareAddress(&address) != kIOReturnSuccess) return kIOReturnNotReady;
    AirportWCL::HardwareAddress value;
    if (!AirportWCL::copyHardwareAddress(address.bytes, value)) return kIOReturnNotReady;
    memcpy(data, &value, sizeof(value));
    return kIOReturnSuccess;
}

IOReturn AirportQCAInterface::getWCL_CHANNELS_INFO(apple80211ChannelInfo *data)
{
    if (!data) return kIOReturnBadArgument;
    auto *info = reinterpret_cast<AirportWCL::ChannelInfo *>(data);
    bzero(info, sizeof(*info));
    for (unsigned i = 0; i < sizeof(kSupportedChannels) && info->count < 400; ++i) {
        uint8_t ch = kSupportedChannels[i];
        auto &entry = info->channels[info->count++];
        entry.channel = ch;
        entry.channelSpec = (uint16_t)(ch | (ch > 14 ? 0xd000 : 0x1000));
    }
    info->country[0] = 'U';
    info->country[1] = 'S';
    return kIOReturnSuccess;
}

IOReturn AirportQCAInterface::getCHANNELS_INFO(apple80211_channels_info *data)
{
    if (!data) return kIOReturnBadArgument;
    auto *info = reinterpret_cast<AirportWCL::NativeChannelInfo *>(data);
    bzero(info, sizeof(*info));
    for (unsigned i = 0; i < sizeof(kSupportedChannels); ++i) {
        uint8_t ch = kSupportedChannels[i];
        bool five = ch > 14;
        AirportWCL::appendChannel(*info, ch, five, false, false, true, five);
    }
    info->country[0] = 'U';
    info->country[1] = 'S';
    return kIOReturnSuccess;
}

#define QCA_GET(name, type, cmd) \
IOReturn AirportQCAInterface::name(type *data) \
{ return fDriver ? fDriver->dispatchApple80211Request(SIOCGA80211, cmd, data) : kIOReturnNotReady; }
#define QCA_SET(name, type, cmd) \
IOReturn AirportQCAInterface::name(type *data) \
{ return fDriver ? fDriver->dispatchApple80211Request(SIOCSA80211, cmd, data) : kIOReturnNotReady; }

QCA_GET(getCHANNEL, apple80211_channel_data, APPLE80211_IOC_CHANNEL)
QCA_GET(getPOWERSAVE, apple80211_powersave_data, APPLE80211_IOC_POWERSAVE)
QCA_GET(getTXPOWER, apple80211_txpower_data, APPLE80211_IOC_TXPOWER)
QCA_GET(getRATE, apple80211_rate_data, APPLE80211_IOC_RATE)
QCA_GET(getOP_MODE, apple80211_opmode_data, APPLE80211_IOC_OP_MODE)
QCA_GET(getRSSI, apple80211_rssi_data, APPLE80211_IOC_RSSI)
QCA_GET(getSUPPORTED_CHANNELS, apple80211_sup_channel_data, APPLE80211_IOC_SUPPORTED_CHANNELS)
QCA_GET(getHW_SUPPORTED_CHANNELS, apple80211_sup_channel_data, APPLE80211_IOC_SUPPORTED_CHANNELS)
QCA_SET(setCIPHER_KEY, apple80211_key, APPLE80211_IOC_CIPHER_KEY)
QCA_SET(setCHANNEL, apple80211_channel_data, APPLE80211_IOC_CHANNEL)

IOReturn AirportQCAInterface::getMCS(apple80211_mcs_data *d)
{
    if (!d) return kIOReturnBadArgument;
    if (!fDriver || !fDriver->isLinkActive()) return kIOReturnNotReady;
    d->version = APPLE80211_VERSION;
    d->index = fDriver->getCurrentChannel() > 14 ? 9 : 7;
    return kIOReturnSuccess;
}

IOReturn AirportQCAInterface::getMCS_VHT(apple80211_mcs_vht_data *d)
{
    if (!d) return kIOReturnBadArgument;
    if (!fDriver || !fDriver->isLinkActive() || fDriver->getCurrentChannel() <= 14) return kIOReturnError;
    memset(d, 0, sizeof(*d));
    d->version = APPLE80211_VERSION;
    d->guard_interval = APPLE80211_GI_SHORT;
    d->index = 9;
    d->nss = 1;
    d->bw = fDriver->getWidthMhz();
    return kIOReturnSuccess;
}

IOReturn AirportQCAInterface::getNSS(apple80211_nss_data *d)
{
    if (!d) return kIOReturnBadArgument;
    d->version = APPLE80211_VERSION;
    d->nss = 1;
    return kIOReturnSuccess;
}

IOReturn AirportQCAInterface::getBEACON_INFO(apple80211_beacon_info_t *d)
{
    return fDriver ? fDriver->copyWclBeaconInfo(d) : kIOReturnNotReady;
}

IOReturn AirportQCAInterface::getWCL_LOW_LATENCY_INFO(apple80211_low_latency_info *d)
{
    if (!d) return kIOReturnBadArgument;
    bzero(d, 4);
    return kIOReturnSuccess;
}

IOReturn AirportQCAInterface::getWCL_BSS_INFO(apple80211_beacon_msg *d)
{
    return fDriver ? fDriver->copyWclBssInfo(d) : kIOReturnNotReady;
}

IOReturn AirportQCAInterface::getWCL_EXTENDED_BSS_INFO(apple80211_extended_bss_info *d)
{
    return fDriver ? fDriver->copyWclExtendedBssInfo(d) : kIOReturnNotReady;
}

IOReturn AirportQCAInterface::getWCL_TRAFFIC_COUNTERS(apple80211_wcl_traffic_counters *d)
{
    return fDriver ? fDriver->copyWclTrafficCounters(d) : kIOReturnNotReady;
}

IOReturn AirportQCAInterface::setWCL_UPDATE_FAST_LANE(apple80211_fastlane *d)
{
    return d ? kIOReturnSuccess : kIOReturnBadArgument;
}

IOReturn AirportQCAInterface::setWCL_SCAN_REQ(apple80211ScanRequest *request)
{
    auto *decoded = static_cast<AirportWCL::ScanRequest *>(IOMalloc(sizeof(AirportWCL::ScanRequest)));
    if (!decoded) return kIOReturnNoMemory;
    bool ok = AirportWCL::decodeScan(request, 0x1550, *decoded);
    IOFree(decoded, sizeof(AirportWCL::ScanRequest));
    if (!ok) return kIOReturnBadArgument;
    return fDriver ? fDriver->dispatchApple80211Request(SIOCSA80211, APPLE80211_IOC_SCAN_REQ, nullptr) : kIOReturnNotReady;
}

IOReturn AirportQCAInterface::setWCL_SCAN_ABORT(void *)
{
    if (!fDriver) return kIOReturnNotReady;
    fDriver->stopScan();
    return kIOReturnSuccess;
}

IOReturn AirportQCAInterface::setWCL_LEAVE_NETWORK(apple80211_leave_network *)
{
    return fDriver ? fDriver->dispatchApple80211Request(SIOCSA80211, APPLE80211_IOC_DISASSOCIATE, nullptr) : kIOReturnNotReady;
}

#if __IO80211_TARGET == __MAC_15_2
IOReturn AirportQCAInterface::setWCL_JOIN_ABORT(void *)
{
    if (!fDriver) return kIOReturnNotReady;
    fDriver->dispatchApple80211Request(SIOCSA80211, APPLE80211_IOC_DISASSOCIATE, nullptr);
    fDriver->notifyJoinAbortComplete();
    return kIOReturnSuccess;
}
#endif

IOReturn AirportQCAInterface::setWCL_ASSOCIATE(apple80211AssocCandidates *request)
{
    if (!fDriver) return kIOReturnNotReady;
    auto *decoded = static_cast<AirportWCL::JoinRequest *>(IOMalloc(sizeof(AirportWCL::JoinRequest)));
    if (!decoded) return kIOReturnNoMemory;
    if (!AirportWCL::decodeJoin(request, 0x2cc, *decoded)) {
        IOFree(decoded, sizeof(AirportWCL::JoinRequest));
        return kIOReturnBadArgument;
    }
    if (AirportWCL::classifyLegacyAuth(*decoded) == AirportWCL::LegacyAuth::Invalid) {
        bzero(decoded, sizeof(*decoded));
        IOFree(decoded, sizeof(AirportWCL::JoinRequest));
        return kIOReturnUnsupported;
    }

    const UInt32 candidateChannel = decoded->channelSpec & 0x00ff;
    const UInt16 band = decoded->channelSpec & 0xf000;
    if (candidateChannel &&
        ((band != 0x1000 && band != 0xd000) ||
         (band == 0x1000 && candidateChannel > 14) ||
         (band == 0xd000 && (candidateChannel <= 14 || candidateChannel > 196)))) {
        bzero(decoded, sizeof(*decoded));
        IOFree(decoded, sizeof(AirportWCL::JoinRequest));
        return kIOReturnBadArgument;
    }

    auto *assoc = static_cast<apple80211_assoc_data *>(IOMalloc(sizeof(apple80211_assoc_data)));
    if (!assoc) {
        bzero(decoded, sizeof(*decoded));
        IOFree(decoded, sizeof(AirportWCL::JoinRequest));
        return kIOReturnNoMemory;
    }
    bzero(assoc, sizeof(*assoc));
    assoc->version = APPLE80211_VERSION;
    assoc->ad_mode = APPLE80211_M_STA;
    assoc->ad_auth_lower = static_cast<uint16_t>(decoded->lowerAuth);
    assoc->ad_auth_upper = static_cast<uint16_t>(decoded->upperAuth);
    assoc->ad_ssid_len = decoded->ssidLength;
    memcpy(assoc->ad_ssid, decoded->ssid, decoded->ssidLength);
    memcpy(assoc->ad_bssid.octet, decoded->bssid, sizeof(decoded->bssid));
    assoc->ad_key.version = APPLE80211_VERSION;
    assoc->ad_key.key_len = decoded->keyLength;
    assoc->ad_key.key_cipher_type = decoded->keyCipher;
    assoc->ad_key.key_index = decoded->keyIndex;
    memcpy(assoc->ad_key.key, decoded->key, decoded->keyLength);
    assoc->ad_rsn_ie_len = decoded->rsnLength;
    memcpy(assoc->ad_rsn_ie, decoded->rsn, decoded->rsnLength);

    bzero(decoded, sizeof(*decoded));
    IOFree(decoded, sizeof(AirportWCL::JoinRequest));

    IOReturn ret = fDriver->dispatchApple80211Request(SIOCSA80211, APPLE80211_IOC_ASSOCIATE,
                                                      assoc, candidateChannel);
    bzero(assoc, sizeof(*assoc));
    IOFree(assoc, sizeof(apple80211_assoc_data));
    return ret;
}
