#!/system/bin/sh
#
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#
# Downloads (when queued in /cache/biscuit-ota/download.prop), verifies and
# stages a signed RAM OTA on the Echo Dot (5th gen). Stopping Android userspace
# and zram swap before writing the 214 MB XZ SquashFS zip into tmpfs keeps over
# 200 MB of physical RAM free while wpa_supplicant and netd hold Wi-Fi up.

OTA_DIR=/mnt/vendor/biscuit-ota
STATE_DIR=/cache/biscuit-ota
DOWNLOAD="$STATE_DIR/download.prop"
ZIP="$OTA_DIR/update.zip"
PART="$OTA_DIR/update.zip.part"
SIG="$OTA_DIR/update.zip.sig"
INIT_BIN="$OTA_DIR/cannoli-ota-init"
KEY=/system/etc/biscuit-ota/release-key.pem
CERTS=/system/etc/security/cacerts

setprop sys.biscuit.ota.apply 0
stopped_userspace=false

log() {
    /system/bin/log -t cannoli-ota "$*"
    echo "cannoli-ota: $*" >>"$STATE_DIR/twrp.log"
}

fail() {
    log "ERROR: $*"
    echo "failed a $*" >"$STATE_DIR/result"
    rm -rf "$OTA_DIR"/*
    setprop sys.biscuit.ota.apply 0
    sync
    if $stopped_userspace; then
        setprop sys.powerctl reboot
    fi
    exit 1
}

prop() {
    sed -n "s/^$1=//p" "$DOWNLOAD" | head -n 1
}

free_userspace_ram() {
    stopped_userspace=true
    stop zygote
    stop surfaceflinger
    stop audioserver
    stop mediaserver
    stop media.extractor
    stop media.swcodec
    sleep 1
    swapoff /dev/block/zram0 2>/dev/null
    echo 3 >/proc/sys/vm/drop_caches 2>/dev/null
}

if [ -f "$DOWNLOAD" ]; then
    zip_url=$(prop zip_url)
    sig_url=$(prop sig_url)
    digest=$(prop digest)
    size=$(prop size)
    version=$(prop version)
    device=$(prop device)
    rm -f "$DOWNLOAD"

    [ -n "$zip_url" ] && [ -n "$sig_url" ] && [ -n "$version" ] && [ -n "$device" ] ||
        fail "incomplete OTA download metadata"

    log "stopping Android userspace to download $device-$version into RAM"
    free_userspace_ram
    rm -rf "$OTA_DIR"/*

    curl -sSL --fail --capath "$CERTS" --connect-timeout 20 --max-time 60 \
        -o "$SIG" "$sig_url" || fail "could not download the release signature"

    curl -sSL --fail --capath "$CERTS" --connect-timeout 20 --max-time 600 \
        -o "$PART" "$zip_url" || fail "could not download the release zip"

    if [ -n "$size" ] && [ "$size" -gt 0 ] 2>/dev/null; then
        got=$(stat -c %s "$PART" 2>/dev/null || echo 0)
        [ "$got" = "$size" ] || fail "downloaded $got of $size bytes"
    fi

    err=$(/system/bin/cannoli-ubi verify-ota "$PART" "$SIG" "$KEY" "$device" "$version" "$digest" 2>&1) || {
        reason=$(echo "$err" | sed 's/^cannoli-ubi: //' | tail -n 1)
        fail "${reason:-signature verification failed}"
    }
    rm -f "$SIG"
    mv -f "$PART" "$ZIP" || fail "could not stage update.zip"
    log "verified $device-$version in RAM"
else
    [ -f "$ZIP" ] || fail "update.zip is missing in $OTA_DIR"
    free_userspace_ram
fi

if ! unzip -p "$ZIP" install/bin/cannoli-ubi >"$INIT_BIN" 2>/dev/null || [ ! -s "$INIT_BIN" ]; then
    cp -f /system/bin/cannoli-ubi "$INIT_BIN" || fail "could not stage cannoli-ota-init"
fi
chmod 0755 "$INIT_BIN" || fail "could not mark cannoli-ota-init executable"
sync
setprop sys.powerctl reboot,ota
