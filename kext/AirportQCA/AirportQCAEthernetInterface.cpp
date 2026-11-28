#include "AirportQCAEthernetInterface.hpp"
#include "AirportQCA.hpp"
#include <net/if_var.h>
#define super IOEthernetInterface
OSDefineMetaClassAndStructors(AirportQCAEthernetInterface, IOEthernetInterface)

extern "C" bool qca_IONetworkInterface_setInterfaceSubType(IONetworkInterface *self, UInt32 subType)
    __asm__("__ZN18IONetworkInterface19setInterfaceSubTypeEj");

bool AirportQCAEthernetInterface::initWithSkywalkInterface(IOEthernetController *controller, IO80211SkywalkInterface *interface)
{
    if (!super::init(controller)) return false;
    fSkywalkInterface = interface;
    fAttachedToSkywalk = false;
    return true;
}

IOReturn AirportQCAEthernetInterface::attachToDataLinkLayer(IOOptionBits options, void *parameter)
{
    if (!qca_IONetworkInterface_setInterfaceSubType(this, 3)) {
        return kIOReturnNotReady;
    }
    IOReturn result = super::attachToDataLinkLayer(options, parameter);
    if (result != kIOReturnSuccess || !fSkywalkInterface || !getIfnet()) return result;

    char infName[IFNAMSIZ];
    UInt8 builtIn = 0;
    IOEthernetAddress addr = {};
    OSData *builtInData = OSData::withBytes(&builtIn, sizeof(builtIn));
    if (builtInData) {
        fSkywalkInterface->setProperty("built-in", builtInData);
        builtInData->release();
    }
    snprintf(infName, sizeof(infName), "%s%u", ifnet_name(getIfnet()), ifnet_unit(getIfnet()));
    fSkywalkInterface->setProperty("IOInterfaceName", infName);
    fSkywalkInterface->setProperty(kIOInterfaceUnit, (unsigned long long)ifnet_unit(getIfnet()), 8);
    fSkywalkInterface->setProperty(kIOInterfaceNamePrefix, ifnet_name(getIfnet()));
    IOEthernetController *ctl = OSDynamicCast(IOEthernetController, getController());
    if (ctl && ctl->getHardwareAddress(&addr) == kIOReturnSuccess) {
        setProperty(kIOMACAddress, (void *)&addr, kIOEthernetAddressSize);
    }

    AirportQCA *driver = OSDynamicCast(AirportQCA, getController());
    result = driver ? driver->prepareSkywalkBSDInterface(getIfnet()) : kIOReturnNotReady;
    if (result == kIOReturnSuccess) {
        fAttachedToSkywalk = true;
        fSkywalkInterface->registerService();
    } else {
        super::detachFromDataLinkLayer(options, parameter);
        fAttachedToSkywalk = false;
    }
    return result;
}

bool AirportQCAEthernetInterface::setLinkState(IO80211LinkState state)
{
    if (!getIfnet()) return false;
    if (state == kIO80211NetworkLinkUp) {
        ifnet_set_flags(getIfnet(), IFF_UP | IFF_RUNNING, IFF_UP | IFF_RUNNING);
    }
    return true;
}

void AirportQCAEthernetInterface::detachFromDataLinkLayer(IOOptionBits options, void *parameter)
{
    fAttachedToSkywalk = false;
    super::detachFromDataLinkLayer(options, parameter);
}

IOService *AirportQCAEthernetInterface::getProvider() const
{
    return fAttachedToSkywalk && fSkywalkInterface ? fSkywalkInterface : super::getProvider();
}
