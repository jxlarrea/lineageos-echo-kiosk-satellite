# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0

"""OTA packaging hooks for the Echo Dot (5th gen) (cannoli).

Unlike the eMMC Echo Dots, cannoli stores its SquashFS root filesystem and FIT
boot image inside dynamic UBI volumes on raw SLC NAND (ubi0:system_a and
ubi0:boot_a), while slot B (boot_b and uboot_b) holds the headless TWRP
3.7.0_9-0 recovery installed during unlock.

The OTA zip ships:
  - system.img (raw XZ SquashFS stored uncompressed for zero-copy streaming)
  - boot.img (FIT boot image for boot_a)
  - install/bin/cannoli-ubi (static ARM UBI helper and verifier)
  - META-INF/com/google/android/update-binary (shell installer for TWRP)
  - META-INF/com/amazon/biscuit/release.prop (read by BiscuitService)
"""

import os
import zipfile

import common

_RELEASE_PROP = "META-INF/com/amazon/biscuit/release.prop"

_UPDATE_BINARY_SH = """#!/sbin/sh
#
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#
# TWRP installer (META-INF/com/google/android/update-binary) for the Echo Dot
# (5th gen). Flashes system_a and boot_a inside ubi0 using the static
# cannoli-ubi binary packed in the zip, converting dual-slot Fire OS UBI
# volumes to the single-slot layout automatically on first install while
# keeping slot B (boot_b and uboot_b) untouched.

OUTFD="$2"
ZIP="$3"

ui_print() {
    if [ -n "$OUTFD" ]; then
        echo "ui_print $*" >&"$OUTFD"
        echo "ui_print" >&"$OUTFD"
    else
        echo "$*"
    fi
}

abort() {
    ui_print "ERROR: $*"
    exit 1
}

device=$(getprop ro.product.device 2>/dev/null)
[ "$device" = "cannoli" ] || abort "This package is for cannoli, not ${device:-unknown}."

twrp=$(getprop ro.twrp.version 2>/dev/null)
[ "$twrp" = "3.7.0_9-0" ] || abort "TWRP 3.7.0_9-0 is required (found ${twrp:-unknown})."

grep -q 'root=/dev/ram0' /proc/cmdline 2>/dev/null ||
    abort "This installer only runs from slot B TWRP recovery."

[ -f "$ZIP" ] || abort "Package file not found: $ZIP"
mount -o remount,size=320M /tmp 2>/dev/null || true

for mp in /data /cache /persist /system /system_root; do
    umount "$mp" 2>/dev/null || true
done

HELPER=/tmp/cannoli-ubi
RC_FILE=/tmp/cannoli-ubi.rc
rm -f "$HELPER" "$RC_FILE"
unzip -p "$ZIP" install/bin/cannoli-ubi >"$HELPER" && chmod 0755 "$HELPER" ||
    abort "Could not extract install/bin/cannoli-ubi from package."

ui_print "Installing LineageOS 18.1 Kiosk Satellite Edition on cannoli..."
( "$HELPER" flash-zip "$ZIP" 2>&1; echo $? >"$RC_FILE" ) | while IFS= read -r line; do
    ui_print "  $line"
done
rc=$(cat "$RC_FILE" 2>/dev/null)
rm -f "$HELPER" "$RC_FILE"
[ "$rc" = "0" ] || abort "Flashing UBI volumes failed (exit code ${rc:-unknown})."

sync
ui_print "Install complete. Slot B TWRP was left untouched."
exit 0
"""


def _read_target_file(source, relpath):
    if isinstance(source, zipfile.ZipFile):
        return source.read(relpath)
    with open(os.path.join(source, *relpath.split("/")), "rb") as handle:
        return handle.read()


class RawSystemImage(common.BlockDifference):
    """Unsparses IMAGES/system.img into raw SquashFS system.img inside the OTA."""

    def __init__(self, input_tmp):
        self.partition = "system"
        self._input_tmp = input_tmp

    def WriteScript(self, script, output_zip, progress=None, write_verify_script=False):
        sparse_path = os.path.join(self._input_tmp, "IMAGES", "system.img")
        raw_path = common.MakeTempFile(prefix="cannoli-system-", suffix=".img")
        with open(sparse_path, "rb") as check_fd:
            magic = check_fd.read(4)
        if magic == b"\x3a\xff\x26\xed":
            common.RunAndCheckOutput(["simg2img", sparse_path, raw_path])
            src_path = raw_path
        else:
            src_path = sparse_path
        with open(src_path, "rb") as raw_fd:
            raw_magic = raw_fd.read(4)
        if raw_magic != b"hsqs":
            raise ValueError("unsparsed system.img is not SquashFS (magic %r)" % raw_magic)
        output_zip.write(src_path, "system.img", compress_type=zipfile.ZIP_STORED)
        script.Print("Flashing SquashFS system_a and FIT boot_a via cannoli-ubi...")


def FullOTA_Assertions(info):
    if common.OPTIONS.cache_size is None:
        common.OPTIONS.cache_size = 5160960
    for index, line in enumerate(info.script.script):
        if line.startswith('assert(getprop("ro.product.device")'):
            info.script.script[index] = (
                'assert(getprop("ro.product.device") == "cannoli" || '
                'abort("This package is for cannoli (Echo Dot 5th gen) only."););'
            )
            return


def FullOTA_GetBlockDifferences(info):
    return [RawSystemImage(info.input_tmp)]


def FullOTA_InstallEnd(info):
    info.script.script = [
        line
        for line in info.script.script
        if 'package_extract_file("boot.img"' not in line
    ]

    ubi_bin = _read_target_file(info.input_zip, "SYSTEM/bin/cannoli-ubi")
    common.ZipWriteStr(info.output_zip, "install/bin/cannoli-ubi", ubi_bin, perms=0o755)

    ub_tmp = common.MakeTempFile(prefix="cannoli-update-binary-", suffix=".sh")
    with open(ub_tmp, "wb") as handle:
        handle.write(_UPDATE_BINARY_SH.encode("utf-8"))
    os.chmod(ub_tmp, 0o755)
    common.OPTIONS.updater_binary = ub_tmp

    release = info.info_dict["build.prop"].GetProp("ro.biscuit.release")
    if release:
        common.ZipWriteStr(
            info.output_zip,
            _RELEASE_PROP,
            "ro.product.device=cannoli\nro.biscuit.release=%s\n" % release,
        )


def IncrementalOTA_Assertions(info):
    raise ValueError("cannoli only supports full OTA packages")
