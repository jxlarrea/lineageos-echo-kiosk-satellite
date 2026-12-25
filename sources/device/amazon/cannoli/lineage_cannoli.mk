#
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

# adb comes up without a key prompt: the Dot has no screen to answer one on.
WITH_ADB_INSECURE := true
TARGET_EXCLUDE_SYSTEM_SOUNDS := true

$(call inherit-product, $(SRC_TARGET_DIR)/product/generic_no_telephony.mk)
$(call inherit-product, device/amazon/cannoli/device.mk)
$(call inherit-product, vendor/lineage/config/common_mini_tablet_wifionly.mk)

# The Kiosk Satellite Edition layer every Echo inherits: the Wi-Fi overlay
# and pryond.
$(call inherit-product, vendor/kiosk-satellite/config/common.mk)
$(call inherit-product, device/kiosk-satellite/cannoli/device.mk)

PRODUCT_NAME := lineage_cannoli
PRODUCT_DEVICE := cannoli
PRODUCT_MANUFACTURER := Amzn
PRODUCT_BRAND := google
PRODUCT_MODEL := Echo Dot 5th Gen (KS)
PRODUCT_CHARACTERISTICS := tablet,nosdcard
PRODUCT_LOCALES := en_US
