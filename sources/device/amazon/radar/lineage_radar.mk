#
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#
# The Echo (2nd gen) is the Echo Dot (2nd gen)'s board in a bigger case with a
# woofer and a tweeter: the same chip, microphones, light ring, buttons and
# partitions. So it builds from the Dot's device tree (device/amazon/biscuit)
# and only names itself here. What differs at run time, the two speaker
# drivers, the Dot's audio HAL handles when ro.product.device is radar.
#

# Nothing on the Echo can accept the adb key prompt.
WITH_ADB_INSECURE := true

# Inherit from those products. Most specific first.
$(call inherit-product, $(SRC_TARGET_DIR)/product/generic_no_telephony.mk)

# The Echo Dot (2nd gen)'s device tree.
$(call inherit-product, device/amazon/biscuit/device.mk)

# Inherit some common LineageOS stuff.
$(call inherit-product, vendor/lineage/config/common_mini_tablet_wifionly.mk)

# Inherit the Kiosk Satellite Edition layer.
$(call inherit-product, vendor/kiosk-satellite/config/common.mk)
$(call inherit-product, device/kiosk-satellite/radar/device.mk)

PRODUCT_NAME := lineage_radar
PRODUCT_DEVICE := radar
PRODUCT_MANUFACTURER := Amzn
PRODUCT_BRAND := google
# (KS) marks the Kiosk Satellite Edition image wherever Android shows the
# manufacturer and model, such as in Home Assistant.
PRODUCT_MODEL := Echo 2nd Gen (KS)
PRODUCT_CHARACTERISTICS := tablet,nosdcard

# One locale keeps every APK's resources small: system is 768 MiB.
PRODUCT_LOCALES := en_US
