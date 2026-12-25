#
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#
# What only the Echo Dot (5th gen) gets on top of its own device tree in
# sources/device/amazon/cannoli and the layer the Echo Dots share
# (vendor/kiosk-satellite/config/dot.mk). stage-tree.sh copies device/cannoli/
# to device/kiosk-satellite/cannoli in the tree.
#

$(call inherit-product, vendor/kiosk-satellite/config/dot.mk)

LOCAL_PATH := device/kiosk-satellite/cannoli

# The speaker output never goes to standby, as on the Echo Dot (2nd gen)
# (issue #21). Every standby closes the playback PCM, shutting down GASRC2,
# ETDM2_OUT and the TAS2764 or MAX98396 amplifier, so the next sound after 3
# seconds of silence crackled and distorted while the converter and amplifier
# started back up. Bluetooth outputs still idle after the usual 3 seconds
# (patches/cannoli/frameworks/av).
PRODUCT_PROPERTY_OVERRIDES += \
    ro.audio.flinger_standbytime_ms=4294967295

# System updates download to a RAM staging folder (/mnt/vendor/biscuit-ota,
# empty at rest) while keeping status files on /cache/biscuit-ota. Slot B holds
# TWRP and system_b is merged into the single-slot UBI pool, so updates flash
# slot A directly from RAM without touching slot B.
PRODUCT_PROPERTY_OVERRIDES += \
    ro.biscuit.ota.dir=/mnt/vendor/biscuit-ota \
    ro.biscuit.ota.state_dir=/cache/biscuit-ota \
    ro.biscuit.ota.in_ram=1 \
    ro.biscuit.ota.single_slot=1 \
    ro.storage.compressed_userdata=1
