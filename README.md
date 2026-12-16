# AirportQCA

A basic native macOS Wi-Fi kernel extension (`AirportQCA.kext`) for the Qualcomm Atheros **QCA9377** (`168C:0042`) PCIe 802.11ac adapter. Forked from [Xtuber14/AirportQCA](https://github.com/Xtuber14/AirportQCA).

> [!WARNING]
> **AI-generated ("vibecoded") kernel extension.** This driver was developed with heavy use of an AI assistant, not written by an experienced macOS kernel developer. It runs in kernel space, so bugs can cause kernel panics, PCIe/Wi-Fi hangs or system instability. Use at your own risk, and keep a working backup EFI and a bootable recovery USB at hand.

**Tested on:** macOS Sequoia 15.x (`x86_64`), built with `IO80211_TARGET=__MAC_15_2`, on an Acer Aspire E5-575 with a Lite-On QCA9377 (`168C:0042`) card. Other macOS versions, machines and cards are untested.

This fork is **Wi-Fi only**. The original repository also contained a Bluetooth firmware loader, which has been removed.

---

## Status

### Working

- Native Wi-Fi integration through `IO80211Controller` / `IO80211InfraProtocol` (Skywalk/WCL): menu bar and System Settings.
- QCA9377 (`hw1.0`) firmware boot (`firmware-6.bin` + `board.bin`) over BMI, Copy Engine, HTC and WMI-TLV.
- Scanning, association and data transfer over HTT, using persistent `IODMACommand` pools.
- Open networks and **WPA2-PSK**: a kernel-space 4-way handshake (`QCAWPA2.hpp`) with AES-CCMP keys installed in firmware.
- Wi-Fi off/on and sleep/wake recovery.
- PCIe ASPM L1 is disabled during firmware boot and restored afterwards, so deep CPU package C-states stay available.

### Not implemented

- Apple ecosystem features: AirDrop, Handoff, Universal Clipboard, Apple Watch Unlock, Instant Hotspot, AWDL and P2P.
- WPA3 / SAE and WPA2/WPA3 Enterprise (802.1X).
- Monitor mode and virtual interfaces.
- Any chip other than the QCA9377 (`168C:0042`).

This is not a complete AirPort replacement.

---

## Supported hardware

| Component | Bus | PCI ID | Notes |
|---|---|---|---|
| Qualcomm Atheros QCA9377 (`hw1.0`) | PCIe x1 | `168C:0042` | 1x1 802.11ac. Tested on macOS Sequoia 15.x only. |

Board calibration data (`board.bin`) is specific to a card design. A different OEM card with the same chip ID may need its own board data.

---

## Building from source

### Requirements

- Xcode Command Line Tools: `xcode-select --install`
- A macOS SDK (`xcrun --show-sdk-path`) and `xxd`
- The [laobamac/itlwm](https://github.com/laobamac/itlwm) fork, which provides the `AirportItlwm/WCL` headers. It is not included in this repository.

### Get the itlwm headers

From the repository root:

```sh
mkdir -p source
git clone https://github.com/laobamac/itlwm.git source/itlwm
git -C source/itlwm checkout 83c423ec5e9791d4f0a5a42cc97e98133642230a
```

Use the commit this driver was last built against, `83c423ec5e9791d4f0a5a42cc97e98133642230a`. Other revisions may not compile. These headers are not part of this repository, and the WCL files carry no license grant of their own, so check compatibility before redistributing compiled kexts.

### Build

```sh
cd kext
make clean all
```

The output is `build/AirportQCA.kext` at the repository root (i.e. `../build/AirportQCA.kext` relative to `kext/`), checked automatically by `make verify`.

| Variable | Default | Description |
|---|---|---|
| `IO80211_TARGET` | `__MAC_15_2` | Target macOS Skywalk/WCL ABI. Use `__MAC_15_2` for Sequoia and `__MAC_26_0` for Tahoe. Only Sequoia has been tested. |
| `SDKROOT` | auto-detected | macOS SDK path. |
| `ARCH` | `x86_64` | Target architecture. |
| `BUILD_DIR` | `../build` | Output directory. |

---

## Installation (OpenCore)

1. Build `AirportQCA.kext` as described above.
2. Copy it to `EFI/OC/Kexts/AirportQCA.kext`.
3. Add it to `config.plist` under `Kernel > Add`:

   ```xml
   <dict>
       <key>Arch</key>
       <string>x86_64</string>
       <key>BundlePath</key>
       <string>AirportQCA.kext</string>
       <key>Enabled</key>
       <true/>
       <key>ExecutablePath</key>
       <string>Contents/MacOS/AirportQCA</string>
       <key>MaxKernel</key>
       <string></string>
       <key>MinKernel</key>
       <string></string>
       <key>PlistPath</key>
       <string>Contents/Info.plist</string>
   </dict>
   ```

4. Reboot and check that the kext loaded:

   ```sh
   kextstat | grep AirportQCA
   ```

---

## Diagnostics

Check the link and the loaded kext:

```sh
kextstat | grep AirportQCA
ifconfig en0
```

The driver records its bring-up and ASPM state in the IORegistry:

```sh
ioreg -r -n PXSX -w0 | grep -E "QCAStartStage|QCAWmiStage|QCAASPM|QCALinkCtl|QCAPostLinkCtl"
```

A healthy driver shows `QCAStartStage = "fw-ok"` and `QCAWmiStage = "ok"`. When ASPM L1 is active on the port, `QCAASPM` reads `restored-l1`. After a failed boot, the last `QCAStartStage` value shows how far initialisation got.

---

## Credits

- [Xtuber14/AirportQCA](https://github.com/Xtuber14/AirportQCA): the original repository this fork is based on.
- [laobamac/itlwm](https://github.com/laobamac/itlwm): the `AirportItlwm/WCL` layer used for Skywalk/WCL integration.
- [OpenIntelWireless/itlwm](https://github.com/OpenIntelWireless/itlwm): reference for `AirportItlwm` and Skywalk integration.
- [jonasw8/Ath10kMac](https://github.com/jonasw8/Ath10kMac): reference for QCA9377 BSS/IE parsing, WPA2-PSK handshake logic, HTT RX/DMA handling and sleep/wake recovery.
- [Linux ath10k driver](https://git.kernel.org/pub/scm/linux/kernel/git/kvalo/ath.git/): reference for BMI, Copy Engine, HTC, WMI-TLV, HTT and PCIe ASPM behaviour.
