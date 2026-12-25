#
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#
# Build the Echo Dot (5th gen) FIT boot.img by replacing the kernel and ramdisk
# payloads inside Fire OS 6 (build 8349)'s FIT envelope while preserving the
# five board device trees and signed configuration streams.
#

CANNOLI_MKFIT := device/amazon/cannoli/mkfit.py
CANNOLI_STOCK_BOOT := vendor/amazon/cannoli/stock-boot.img
CANNOLI_EMPTY_RAMDISK := device/amazon/cannoli/prebuilt/empty-ramdisk.gz

$(INSTALLED_BOOTIMAGE_TARGET): $(PRODUCT_OUT)/kernel $(CANNOLI_STOCK_BOOT) $(CANNOLI_EMPTY_RAMDISK) $(CANNOLI_MKFIT)
	$(call pretty,"Target FIT boot image: $@")
	$(hide) python3 $(CANNOLI_MKFIT) \
		--stock $(CANNOLI_STOCK_BOOT) \
		--kernel $(PRODUCT_OUT)/kernel \
		--ramdisk $(CANNOLI_EMPTY_RAMDISK) \
		--max-size $(BOARD_BOOTIMAGE_PARTITION_SIZE) \
		--output $@

.PHONY: bootimage-nodeps
bootimage-nodeps:
	@echo "make $@: ignoring dependencies"
	$(hide) python3 $(CANNOLI_MKFIT) \
		--stock $(CANNOLI_STOCK_BOOT) \
		--kernel $(PRODUCT_OUT)/kernel \
		--ramdisk $(CANNOLI_EMPTY_RAMDISK) \
		--max-size $(BOARD_BOOTIMAGE_PARTITION_SIZE) \
		--output $(INSTALLED_BOOTIMAGE_TARGET)

# Slot B keeps the headless TWRP 3.7.0_9-0 installed during unlock. The build
# produces a placeholder recovery image target only so target-files packaging
# completes. releasetools omits it from the update zip.
$(INSTALLED_RECOVERYIMAGE_TARGET): $(INSTALLED_BOOTIMAGE_TARGET) $(recovery_ramdisk)
	$(call pretty,"Placeholder recovery image target (unused): $@")
	$(hide) cp -f $(INSTALLED_BOOTIMAGE_TARGET) $@
