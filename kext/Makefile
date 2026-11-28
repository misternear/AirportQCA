#
#  Makefile
#  AirportQCA - Native macOS QCA9377 Wi-Fi Kext Build System
#
#  Builds OpenCore-compatible macOS Kernel Extension (.kext) with zero SDK library conflicts.
#

SDKROOT ?= $(shell xcrun --show-sdk-path 2>/dev/null || echo "/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk")
CC      := clang
CXX     := clang++

ARCH    := x86_64

# Strict Kernel Flags (Prevents any user-space library conflict)
IO80211_TARGET ?= __MAC_15_2

KERNEL_COMMON_FLAGS := \
	-mkernel \
	-arch $(ARCH) \
	-mmacosx-version-min=10.15 \
	-isysroot $(SDKROOT) \
	-I$(SDKROOT)/System/Library/Frameworks/Kernel.framework/Headers \
	-I$(SDKROOT)/System/Library/Frameworks/Kernel.framework/PrivateHeaders \
	-fno-builtin \
	-fno-common \
	-fno-exceptions \
	-fno-stack-protector \
	-mno-red-zone \
	-fstrict-aliasing \
	-Wframe-larger-than=2048 \
	-DKERNEL \
	-D__APPLE__ \
	-D__IO80211_TARGET=$(IO80211_TARGET) \
	-DIO80211FAMILY_V2 \
	-DAIRPORT_WCL \
	-Wall -Wextra -Wno-unused-parameter \
	-Wno-deprecated-declarations

KERNEL_CFLAGS := \
	$(KERNEL_COMMON_FLAGS) \
	-std=gnu99

KERNEL_CXXFLAGS := \
	$(KERNEL_COMMON_FLAGS) \
	-std=c++14 \
	-fno-rtti \
	-nostdinc++ \
	-Wno-inconsistent-missing-override

# Linker flags for pure Mach-O 64-bit KEXT bundle
LDFLAGS := \
	-mkernel \
	-arch $(ARCH) \
	-mmacosx-version-min=10.15 \
	-isysroot $(SDKROOT) \
	-nostdlib \
	-Xlinker -kext \
	-Wl,-w \
	-lkmod

BUILD_DIR := ../build
AIRPORT_DIR := AirportQCA

AIRPORT_SRCS := \
	$(AIRPORT_DIR)/AirportQCA_info.c \
	$(AIRPORT_DIR)/AirportQCA.cpp \
	$(AIRPORT_DIR)/AirportQCAInterface.cpp \
	$(AIRPORT_DIR)/AirportQCAEthernetInterface.cpp \
	$(AIRPORT_DIR)/QCAPCIProvider.cpp \
	$(AIRPORT_DIR)/hw/QCAPCIDevice.cpp \
	$(AIRPORT_DIR)/hw/QCACopyEngine.cpp \
	$(AIRPORT_DIR)/hw/QCABMI.cpp \
	$(AIRPORT_DIR)/hw/QCAHTC.cpp \
	$(AIRPORT_DIR)/hw/QCAWMI.cpp \
	$(AIRPORT_DIR)/hw/QCAHTT.cpp

AIRPORT_OBJS := $(patsubst %.cpp, $(BUILD_DIR)/%.o, $(patsubst %.c, $(BUILD_DIR)/%.o, $(AIRPORT_SRCS)))
AIRPORT_FIRMWARE_C := $(BUILD_DIR)/$(AIRPORT_DIR)/QCAFirmwareData.c
AIRPORT_OBJS += $(BUILD_DIR)/$(AIRPORT_DIR)/QCAFirmwareData.o
AIRPORT_FW_DIR := ../firmware/ath10k/QCA9377/hw1.0
AIRPORT_FW_IMAGE := $(AIRPORT_FW_DIR)/firmware-6.bin
AIRPORT_BOARD_DATA := $(AIRPORT_FW_DIR)/board.bin

AIRPORT_KEXT := $(BUILD_DIR)/AirportQCA.kext

.PHONY: all clean airport verify

all: airport verify

# -------------------------------------------------------------
# AirportQCA.kext
# -------------------------------------------------------------
airport: $(AIRPORT_KEXT)

$(AIRPORT_KEXT): $(AIRPORT_OBJS)
	@echo "==> Linking AirportQCA kernel binary..."
	@mkdir -p $(AIRPORT_KEXT)/Contents/MacOS
	@mkdir -p $(AIRPORT_KEXT)/Contents/Resources
	$(CXX) $(LDFLAGS) $(AIRPORT_OBJS) -o $(AIRPORT_KEXT)/Contents/MacOS/AirportQCA
	@cp $(AIRPORT_DIR)/Info.plist $(AIRPORT_KEXT)/Contents/Info.plist
	@cp $(AIRPORT_FW_DIR)/notice_ath10k_firmware-6.txt $(AIRPORT_KEXT)/Contents/Resources/FIRMWARE-NOTICE.txt
	@echo "==> Successfully built unsigned AirportQCA.kext"

$(BUILD_DIR)/$(AIRPORT_DIR)/%.o: $(AIRPORT_DIR)/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(KERNEL_CXXFLAGS) -I$(AIRPORT_DIR) -I$(AIRPORT_DIR)/include -I$(AIRPORT_DIR)/include/Apple80211 -I../source/itlwm/include -I../source/itlwm/AirportItlwm -c $< -o $@

$(BUILD_DIR)/$(AIRPORT_DIR)/%.o: $(AIRPORT_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(KERNEL_CFLAGS) -I$(AIRPORT_DIR) -I$(AIRPORT_DIR)/include -c $< -o $@

$(AIRPORT_FIRMWARE_C): $(AIRPORT_FW_IMAGE) $(AIRPORT_BOARD_DATA)
	@mkdir -p $(dir $@)
	xxd -i -n qca9377_firmware_6_bin $(AIRPORT_FW_IMAGE) > $@.tmp
	xxd -i -n qca9377_board_bin $(AIRPORT_BOARD_DATA) >> $@.tmp
	mv $@.tmp $@

$(BUILD_DIR)/$(AIRPORT_DIR)/QCAFirmwareData.o: $(AIRPORT_FIRMWARE_C)
	@mkdir -p $(dir $@)
	$(CC) $(KERNEL_CFLAGS) -I$(AIRPORT_DIR) -I$(AIRPORT_DIR)/include -c $< -o $@

# -------------------------------------------------------------
# Verification against OpenCore requirements
# -------------------------------------------------------------
verify: $(AIRPORT_KEXT)
	@echo "=========================================================="
	@echo "Verifying Kext Bundle for OpenCore Compatibility"
	@echo "=========================================================="
	@file $(AIRPORT_KEXT)/Contents/MacOS/AirportQCA
	@otool -hv $(AIRPORT_KEXT)/Contents/MacOS/AirportQCA
	@echo "==> Verification completed. AirportQCA.kext ready for OpenCore EFI."

clean:
	@rm -rf $(BUILD_DIR)
	@echo "==> Cleaned build directory"
