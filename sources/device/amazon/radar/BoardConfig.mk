#
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#
# The Echo (2nd gen) uses the Echo Dot (2nd gen)'s board settings, kernel
# configuration included. DEVICE_PATH stays the Dot's tree, which holds every
# file these settings name.
#

include device/amazon/biscuit/BoardConfig.mk

TARGET_BOOTLOADER_BOARD_NAME := radar

# The Dot's Bluetooth settings with the name phones see changed to the Echo's.
BOARD_BLUETOOTH_BDROID_BUILDCFG_INCLUDE_DIR := device/amazon/radar/bluetooth
