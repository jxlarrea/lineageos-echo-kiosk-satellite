#!/usr/bin/env bash
# The Echo Dot and the Echo Shows share common/config/common.mk. Only the
# Shows inherit common/config/show.mk, and what is in the shared layer must
# not be one kind's parts. 2026.10.7 to 2026.10.9 shipped the Shows' layer on
# the Dot because the Dot inherited what had become the Shows' layer.
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$REPO_ROOT"
fail() { echo "FAIL $*" >&2; exit 1; }

inherits() {
  grep -h '^+\$(call inherit-product' patches/"$1"/device/amazon/"$1"/*.patch
}

inherits biscuit | grep -q 'vendor/kiosk-satellite/config/common.mk' || fail "biscuit does not inherit common.mk"
! inherits biscuit | grep -q 'vendor/kiosk-satellite/config/show.mk' || fail "biscuit inherits the Echo Shows' show.mk"
! grep -rq 'kiosk-satellite/config/show.mk' device/biscuit device/donut device/cannoli device/radar common/dot common/config/dot.mk \
    sources/device/amazon/biscuit sources/device/amazon/donut sources/device/amazon/cannoli sources/device/amazon/radar || fail "a Dot's layer pulls in show.mk"

# The Echo Dots inherit dot.mk through their own device layer, and no Echo
# Show does. The Echo Dot (3rd gen) and Echo Dot (5th gen) have device trees
# of their own in sources/.
DONUT_MK=sources/device/amazon/donut/lineage_donut.mk
grep -q 'vendor/kiosk-satellite/config/common.mk' "$DONUT_MK" || fail "donut does not inherit common.mk"
grep -q 'device/kiosk-satellite/donut/device.mk' "$DONUT_MK" || fail "donut does not inherit its device layer"
! grep -q -E 'kiosk-satellite/(config/show.mk|biscuit|cannoli|athena|crown|cronos|checkers)' "$DONUT_MK" || fail "donut inherits another Echo's layer"
CANNOLI_MK=sources/device/amazon/cannoli/lineage_cannoli.mk
grep -q 'vendor/kiosk-satellite/config/common.mk' "$CANNOLI_MK" || fail "cannoli does not inherit common.mk"
grep -q 'device/kiosk-satellite/cannoli/device.mk' "$CANNOLI_MK" || fail "cannoli does not inherit its device layer"
! grep -q -E 'kiosk-satellite/(config/show.mk|biscuit|donut|radar|athena|crown|cronos|checkers)' "$CANNOLI_MK" || fail "cannoli inherits another Echo's layer"
# The Echo (2nd gen) builds from the Echo Dot (2nd gen)'s device tree with a
# product makefile of its own, which inherits the layers itself.
RADAR_MK=sources/device/amazon/radar/lineage_radar.mk
grep -q 'device/amazon/biscuit/device.mk' "$RADAR_MK" || fail "radar does not build from the biscuit tree"
grep -q 'vendor/kiosk-satellite/config/common.mk' "$RADAR_MK" || fail "radar does not inherit common.mk"
grep -q 'device/kiosk-satellite/radar/device.mk' "$RADAR_MK" || fail "radar does not inherit its device layer"
! grep -q -E 'kiosk-satellite/(config/show.mk|biscuit|donut|cannoli|athena|crown|cronos|checkers)' "$RADAR_MK" || fail "radar inherits another Echo's layer"
for dot in biscuit donut cannoli radar; do
  grep -q 'vendor/kiosk-satellite/config/dot.mk' "device/$dot/device.mk" || fail "$dot does not inherit dot.mk"
done
! grep -rq 'kiosk-satellite/config/dot.mk' device/crown device/cronos device/checkers device/athena \
    common/config/common.mk common/config/show.mk sources/device/amazon/athena || fail "an Echo Show pulls in dot.mk"
# One Dot's settings are not in the layer both share.
for part in ro.biscuit.ota.dir media_vol_default flinger_standbytime wall_powered persist.sys.fuse; do
  ! grep -Fq "$part" common/config/dot.mk || fail "dot.mk has $part, which each Dot sets"
done
for show in crown cronos checkers; do
  inherits "$show" | grep -q 'vendor/kiosk-satellite/config/common.mk' || fail "$show does not inherit common.mk"
  inherits "$show" | grep -q 'vendor/kiosk-satellite/config/show.mk' || fail "$show does not inherit show.mk"
done

# Each Echo Show gets its own device layer and not the other's.
inherits crown | grep -q 'device/kiosk-satellite/crown/device.mk' || fail "crown does not inherit its device layer"
inherits cronos | grep -q 'device/kiosk-satellite/cronos/device.mk' || fail "cronos does not inherit its device layer"
! inherits crown | grep -q 'kiosk-satellite/cronos' || fail "crown inherits the Echo Show 5's layer"
! inherits cronos | grep -q 'kiosk-satellite/crown' || fail "cronos inherits the Echo Show 8's layer"
inherits checkers | grep -q 'device/kiosk-satellite/checkers/device.mk' || fail "checkers does not inherit its device layer"
! inherits checkers | grep -q -E 'kiosk-satellite/(crown|cronos)' || fail "checkers inherits another Echo Show's layer"
! inherits crown | grep -q 'kiosk-satellite/checkers' || fail "crown inherits the checkers layer"
! inherits cronos | grep -q 'kiosk-satellite/checkers' || fail "cronos inherits the checkers layer"

# The Echo Show 8 (2nd gen) has a device tree of its own in sources/, which
# inherits the layers itself instead of through a patch.
ATHENA_MK=sources/device/amazon/athena/lineage_athena.mk
grep -q 'vendor/kiosk-satellite/config/common.mk' "$ATHENA_MK" || fail "athena does not inherit common.mk"
grep -q 'vendor/kiosk-satellite/config/show.mk' "$ATHENA_MK" || fail "athena does not inherit show.mk"
grep -q 'device/kiosk-satellite/athena/device.mk' "$ATHENA_MK" || fail "athena does not inherit its device layer"
! grep -q -E 'kiosk-satellite/(biscuit|crown|cronos|checkers)' "$ATHENA_MK" || fail "athena inherits another Echo's layer"
for other in biscuit crown cronos checkers; do
  ! inherits "$other" | grep -q 'kiosk-satellite/athena' || fail "$other inherits the athena layer"
done
# Only athena's vendor image is a prebuilt one, so only it moves the Wi-Fi
# overlay to product and leaves out the echo canceller for Amazon's MT8163
# audio HAL. Both switches are set before the layers are inherited.
for switch in 'ECHO_WIFI_OVERLAY_IN_PRODUCT := true' 'ECHO_SHOW_AMZNAEC := false'; do
  grep -Fq "$switch" "$ATHENA_MK" || fail "athena does not set $switch"
  [[ "$(grep -n -F "$switch" "$ATHENA_MK" | cut -d: -f1)" -lt \
     "$(grep -n 'vendor/kiosk-satellite/config/common.mk' "$ATHENA_MK" | cut -d: -f1)" ]] ||
    fail "athena sets $switch after it inherits the layers"
  ! grep -rFq "$switch" patches device common || fail "$switch is set outside athena's device tree"
done

# One Show's settings in neither shared layer.
for part in ro.echo.hostname= asr_capture ro.vendor.amznaec.engine= ro.vendor.amznaec.enable= \
    media_vol_default noise_suppression privacy_hold; do
  for layer in common/config/common.mk common/config/show.mk; do
    ! grep -Fq "$part" "$layer" || fail "$layer has $part, which each device sets"
  done
done

# Neither kind's parts in the shared layer.
for part in EchoService echo_service echo-ks-install init.kiosk-satellite.rc ro.echo. \
    BiscuitService biscuit_service ks-install ro.biscuit.; do
  ! grep -Fq "$part" common/config/common.mk || fail "common.mk has $part, which is not for every Echo"
done

echo "PASS device layers"
