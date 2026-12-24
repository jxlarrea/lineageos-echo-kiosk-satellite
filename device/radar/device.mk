#
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#
# What only the Echo (2nd gen) gets on top of the Echo Dot (2nd gen)'s device
# tree, which it builds from, and the layer the Echos without a screen share
# (vendor/kiosk-satellite/config/dot.mk). stage-tree.sh copies device/radar/
# to device/kiosk-satellite/radar in the tree.
#

$(call inherit-product, vendor/kiosk-satellite/config/dot.mk)

LOCAL_PATH := device/kiosk-satellite/radar

# Two speaker drivers: the tweeter on the codec's left output and the woofer
# on the right. The audio HAL, which the Echo shares with the Echo Dot (2nd
# gen), then plays both channels and splits the signal between them with a
# crossover (audio_hw.c in device/amazon/biscuit).
PRODUCT_PROPERTY_OVERRIDES += \
    ro.biscuit.spk_two_way=1

# The network name: echo-gen-2-ks and the end of the serial
# (biscuit-hostname.sh in device/amazon/biscuit).
PRODUCT_PROPERTY_OVERRIDES += \
    ro.biscuit.hostname=echo-gen-2-ks

# Media volume 11 of 15 on a fresh install, which Kiosk Satellite shows as
# 75%, as on the Echo Dot (2nd gen).
PRODUCT_PROPERTY_OVERRIDES += \
    ro.config.media_vol_default=11

# The speaker output never goes to standby, as on the Echo Dot (2nd gen)
# (issue #21): every standby switches the amplifier off, and a wake chime
# after a few seconds of silence popped when it came back on.
PRODUCT_PROPERTY_OVERRIDES += \
    ro.audio.flinger_standbytime_ms=4294967295

# Always on mains: mt8163-common then keeps all four cores online.
PRODUCT_PROPERTY_OVERRIDES += \
    ro.vendor.power.wall_powered=true

# Shared storage on sdcardfs instead of FUSE, as on the Echo Dot (2nd gen).
PRODUCT_SYSTEM_DEFAULT_PROPERTIES += \
    persist.sys.fuse=false \
    persist.sys.fflag.override.settings_fuse=false
