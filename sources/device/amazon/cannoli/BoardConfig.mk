#
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

DEVICE_PATH := device/amazon/cannoli

# The MT8519 runs a 32-bit ARMv8-A kernel and userspace with the 64-bit
# Android Binder protocol.
TARGET_ARCH := arm
TARGET_ARCH_VARIANT := armv8-a
TARGET_CPU_ABI := armeabi-v7a
TARGET_CPU_ABI2 := armeabi
TARGET_CPU_VARIANT := cortex-a53
TARGET_USES_64_BIT_BINDER := true

# Bluetooth (MT7663, libbt-vendor from hardware/mediatek/mt76xx)
BOARD_HAVE_BLUETOOTH := true
BOARD_BLUETOOTH_BDROID_BUILDCFG_INCLUDE_DIR := $(DEVICE_PATH)/bluetooth

TARGET_NO_BOOTLOADER := true
TARGET_BOOTLOADER_BOARD_NAME := cannoli
TARGET_BOARD_PLATFORM := mt8519
MALLOC_SVELTE := true

# Kernel: Amazon's Fire OS 6.5.7.1 source release (Linux 5.4.86), filled with
# the missing upstream files and Android 11 requirements.
TARGET_KERNEL_ARCH := arm
TARGET_KERNEL_SOURCE := kernel/amazon/mt8519
TARGET_KERNEL_CONFIG := lineage_cannoli_defconfig
TARGET_KERNEL_CLANG_COMPILE := false
TARGET_KERNEL_CROSS_COMPILE_PREFIX := $(shell pwd)/prebuilts/gcc/linux-x86/arm/arm-linux-androideabi-4.9/bin/arm-linux-androidkernel-
BOARD_KERNEL_IMAGE_NAME := zImage

# The MT7663 Wi-Fi and Bluetooth drivers are kernel modules built in
# drivers/amazon and loaded by init.mt8519.rc.
NEED_KERNEL_MODULE_SYSTEM := true

# Boot image: U-Boot expects a Flattened Image Tree (FIT) with the five board
# device trees and signed configuration nodes. bootimg.mk packs the built
# zImage into the stock FIT envelope.
BOARD_CUSTOM_BOOTIMG := true
BOARD_CUSTOM_BOOTIMG_MK := $(DEVICE_PATH)/bootimg.mk
BOARD_BOOTIMAGE_PARTITION_SIZE := 13668352
BOARD_RECOVERYIMAGE_PARTITION_SIZE := 13668352

# Storage: 512 MB raw SLC NAND managed as dynamic volumes inside ubi0.
# Slot A's system volume is a read-only XZ SquashFS mounted directly as /
# (/dev/ubiblock0_9), while userdata, cache and persist are UBIFS volumes.
BOARD_BUILD_SYSTEM_ROOT_IMAGE := true
BOARD_FLASH_BLOCK_SIZE := 262144
BOARD_CACHEIMAGE_PARTITION_SIZE := 5160960
BOARD_CACHEIMAGE_FILE_SYSTEM_TYPE := ext4
BOARD_ROOT_EXTRA_FOLDERS := persist
BOARD_SYSTEMIMAGE_PARTITION_SIZE := 189665280
BOARD_SYSTEMIMAGE_FILE_SYSTEM_TYPE := squashfs
BOARD_SYSTEMIMAGE_SQUASHFS_COMPRESSOR := xz
BOARD_SYSTEMIMAGE_SQUASHFS_BLOCK_SIZE := 262144
BOARD_SYSTEMIMAGE_SQUASHFS_DISABLE_4K_ALIGN := true
TARGET_USERIMAGES_SPARSE_EXT_DISABLED := true
TARGET_USERIMAGES_SPARSE_SQUASHFS_DISABLED := true
TARGET_COPY_OUT_VENDOR := system/vendor

# Recovery: slot B keeps the headless TWRP 3.7.0_9-0 installed during unlock.
TARGET_RECOVERY_FSTAB := $(DEVICE_PATH)/configs/recovery.fstab
TARGET_RECOVERY_PIXEL_FORMAT := RGBX_8888

# Releasetools: UBI update zip packaging for slot A.
TARGET_RELEASETOOLS_EXTENSIONS := $(DEVICE_PATH)/releasetools

# Properties. Without a separate vendor partition they all go in system/build.prop.
TARGET_SYSTEM_PROP += $(DEVICE_PATH)/system.prop $(DEVICE_PATH)/vendor.prop

# Wi-Fi (MT7663, HAL from hardware/mediatek/mt76xx)
BOARD_WLAN_DEVICE := MediaTek
BOARD_MEDIATEK_COMBO_CHIP := mt76xx
WPA_SUPPLICANT_VERSION := VER_0_8_X
BOARD_WPA_SUPPLICANT_DRIVER := NL80211
BOARD_HOSTAPD_DRIVER := NL80211
BOARD_WPA_SUPPLICANT_PRIVATE_LIB := lib_driver_cmd_mtk
BOARD_HOSTAPD_PRIVATE_LIB := lib_driver_cmd_mtk
WIFI_HIDL_UNIFIED_SUPPLICANT_SERVICE_RC_ENTRY := true

# HIDL
DEVICE_MANIFEST_FILE += $(DEVICE_PATH)/manifest.xml
PRODUCT_ENFORCE_VINTF_MANIFEST_OVERRIDE := true

# SELinux: mark UBIFS as an xattr-labeled filesystem for app data directories.
BOARD_PLAT_PRIVATE_SEPOLICY_DIR += $(DEVICE_PATH)/sepolicy

include vendor/kiosk-satellite/config/BoardConfig.mk
