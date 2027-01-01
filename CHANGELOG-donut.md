# Echo Dot (3rd gen) changelog

All notable changes to the Echo Dot (3rd gen) (`donut`) image are documented here. The [Echo Dot (2nd gen)](CHANGELOG-biscuit.md), [Echo Show 5 (1st gen)](CHANGELOG-checkers.md), [Echo Show 5 (2nd gen)](CHANGELOG-cronos.md), [Echo Show 8 (1st gen)](CHANGELOG-crown.md) and [Echo Show 8 (2nd gen)](CHANGELOG-athena.md) have their own.

## Unreleased

### Added
- **Hidden Wi-Fi networks** ([#121](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/121)). `biscuit_service wifi connect --hidden '<ssid>' '<password>'` joins a network that does not broadcast its name. Before, the command saved the network but Android never found it.

## 2026.12.6 - 2026-12-29

### Fixed
- **Bluetooth LE iBeacon broadcasting and offloaded BLE scan filtering.** The Bluetooth stack was built with Android 11's `BLE_VND_INCLUDED` flag off, so `HCI_BLE_VENDOR_CAP` (`0xFD53`) was never queried and `isMultipleAdvertisementSupported()` always returned `false`. `BLE_VND_INCLUDED` and Bluetooth 5 advertising set count reporting are now enabled, exposing the controller's multi-advertising slots for iBeacon broadcasting in Kiosk Satellite as well as offloaded BLE scan filters and RPA offloading for the Bluetooth proxy.

## 2026.12.5 - 2026-12-25

### Added
- **360-degree 4-microphone beamforming.** `audio.primary.donut` now combines all four top microphones at 16 kHz (`ch0` at 180 degrees rear, `ch1` at -90 degrees right, `ch2` at 0 degrees front and `ch3` at +90 degrees left on a 60 mm-diameter ring) using factory capsule calibration from `/proc/idme/miccal.0` through `/proc/idme/miccal.3`. Automatic mode (`persist.donut.beamforming=1`, default) rests on a phase-aligned 360-degree omnidirectional beam that blends the four-capsule average below 1.4 kHz into the front microphone above 2.8 kHz, probes eight superdirective MVDR beams every 45 degrees at 8 kHz with ARM NEON and crossfades over 10 ms to the clearest voice direction while releasing stationary directional noise back to omnidirectional capture. While the internal speaker is active and across Kiosk Satellite's echo-canceller tail, beam switching and noise-floor updates freeze so short chimes keep the talker's beam and sustained media playback locks onto the 360-degree omnidirectional beam for stationary software echo cancellation. `persist.donut.beamforming` also supports fixed-angle superdirective MVDR (`2`), delay-and-sum (`3`), fixed omnidirectional (`4`) and single-microphone passthrough (`0` via `persist.donut.mic`). [Voice](docs/echo-dot-3rd-gen.md#voice) covers the modes and properties.

### Fixed
- **pryond loads Pryon libraries with extra dependencies** ([kiosk-satellite#2146](https://github.com/jxlarrea/kiosk-satellite/issues/2146)). pryond loaded a fixed list of 14 helper libraries before `libpryon.so`, so a Pryon dump from a newer Fire OS build that also linked `libace_common.so` and `libacenna_client.so` reported `"available":true` in `pryond status` and then failed to load. pryond now reads each library's `DT_NEEDED` dependencies directly, reports any missing dependency in `pryond status`, loads every non-system dependency from `/data/pryon/lib` in order and writes load errors to logcat under `pryond`.

## 2026.12.4 - 2026-12-23

### Changed
- **The image keeps the Dot from going to sleep** ([kiosk-satellite#2108](https://github.com/jxlarrea/kiosk-satellite/issues/2108)). The Dot's kernel already did. The image now holds a wake lock from boot too, as on every other Echo.

## 2026.12.3 - 2026-12-17

### Added
- **adb over Wi-Fi can be turned off** ([#97](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/97)). Each boot opened adb on port 5555 with no way to close it. `biscuit_service adb wifi off` closes it and keeps adb on USB. `biscuit_service adb wifi on` opens it again. The setting stays across restarts and updates. `biscuit_service adb` shows whether adb is on over USB and Wi-Fi and whether adb root is allowed.

## 2026.12.2 - 2026-12-06

### Added
- **`.local` names resolve over mDNS** ([#79](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/79)). Android 11 sent every lookup to the DNS servers, so `homeassistant.local` only resolved with a DNS record for it and Kiosk Satellite could not reach `http://homeassistant.local:8123`. The image now carries the mDNS lookup Android 13 added: Android asks the devices on the local network for a name that ends in `.local` and waits up to 2 seconds for an answer. If none comes, the lookup goes to the DNS servers as before. [Network](docs/echo-dot-3rd-gen.md#network) has the details and how to turn it off.

## 2026.12.1 - 2026-12-03

### Fixed
- **A wake word no longer goes silent after many detections** ([#77](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/77)). Amazon's wake word engine stops a model's decoder when it reports too many detections and near misses in a short time, 12 in about half a minute. pryond ignored that, so the model heard nothing more until Voice Satellite was turned off and on, while the other models kept working. pryond now starts the decoder again within a fraction of a second. It also writes the engine's errors and every such restart to logcat under the `pryond` tag, where they were lost before.

## 2026.11.5 - 2026-11-30

### Fixed
- **No notification sound after a Kiosk Satellite update** ([#70](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/70)). Kiosk Satellite is the device owner and updates itself. After each update, Android posted an "App updated by your admin" notification on a high importance channel, which played the notification sound. Android no longer posts this notification when the device owner installs, updates or uninstalls an app.

### Changed
- **No charging sound.** The Dot has no battery, so Android's charging sound is now off. A fresh install has it off, and BiscuitService turns it off once on a Dot that is already set up. `adb shell settings put secure charging_sounds_enabled 1` turns it back on.

## 2026.11.4 - 2026-11-29

### Fixed
- **The nightly storage trim runs once a night** ([#69](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/69)). Since the trim was turned on, it ran every 10 seconds from 3 AM to 4 AM, about 360 times a night. After a trim, Android schedules the next one 10 seconds later during that hour and counts on the device no longer being idle to end the loop. The image had removed that condition so the trim could run at all. Android now schedules the next trim for 3 AM the following day. The repeated trims freed nothing and wrote nothing, so they did no harm to the storage.

### Changed
- **The guide explains Android's Private DNS** ([#63](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/63)). Android keeps Private DNS on Automatic. When the router hands out a public DNS server such as 8.8.8.8 next to the local one, Android sends every lookup to the public server. A Home Assistant name that only the local DNS server knows then resolves to its public address, where a login page or a proxy can keep voice answers from playing. The Network section now shows how to check which servers Android picked and how to turn Private DNS off.

## 2026.11.3 - 2026-11-27

### Changed
- **The voice capture sources record the raw microphone** ([kiosk-satellite #1622](https://github.com/jxlarrea/kiosk-satellite/discussions/1622)). Android now opens a voice communication or voice recognition capture as a plain microphone capture, the path Kiosk Satellite records on. On the Echo Show 8 (2nd gen), Amazon's processing on those sources broke the wake word and silenced playback after a privacy cycle. Every Echo image gets the same change. Nothing changes for a microphone capture.

## 2026.11.2 - 2026-11-13

### Changed
- **The nightly storage trim runs.** Android's storage maintenance, which trims `/data` and `/cache`, waited for the device to be idle and charging. An Echo is never idle that way and most report no charging battery, so the trim never ran. It now runs once a day at 3 AM. Regular trims tell the eMMC which blocks are free, which helps it spread wear.

## 2026.11.1 - 2026-11-12

### Added
- **A first LineageOS 18.1 port for the Echo Dot (3rd gen).** The repository has its own device tree in `sources/device/amazon/donut`, since amazon-oss has none for the Dot's MT8167 chip. The image boots to adb over USB on the Dot, with no screen and software rendering as on the Echo Dot (2nd gen). 
- **System as the root.** The Dot's bootloader does not run a boot image's ramdisk on a normal boot. It has the kernel mount the booted slot's system partition as the root, so the image is built that way and its boot image carries an empty ramdisk.
- **The kernel, in [android_kernel_amazon_mt8167](https://github.com/jxlarrea/android_kernel_amazon_mt8167), which the manifest pulls in.** It is Amazon's Fire OS 6.5.7.1 source release (Linux 4.4.22) with what Android 11 needs: the binder driver of Amazon's newer 4.4 kernel, the upstream files the release leaves out and `lineage_donut_defconfig`. The root mapping works without a verity key on an unlocked Dot. Android 11's adb no longer panics the kernel on its first transfer. A reboot no longer hangs in the light ring driver while its boot animation plays. The manifest pins the kernel revision that has the memory changes, ext4 ACLs and the microphone clock fix.
- **Wi-Fi and Bluetooth.** The kernel builds Amazon's MT7668 Wi-Fi and Bluetooth drivers from the source release as modules and init loads them from `/system/lib/modules`. Android uses the MediaTek Wi-Fi HAL and Bluetooth vendor library the Echo Shows use. `donut-btmac` gives the Bluetooth HAL the Dot's own address from Amazon's idme data. The firmware and calibration files come from the Dot's Fire OS 6 through `scripts/extract-donut-blobs.sh`, each checked against `blobs/donut`.
- **The shared Wi-Fi and Bluetooth settings.** The Dot inherits the layer every Echo shares, so it has the Wi-Fi overlay (the access point it joined is kept, the real MAC address, WPA2 on WPA2/WPA3 transition networks) and pryond. It also has the Echo Dot (2nd gen)'s Bluetooth profiles (speaker and source audio, no hands-free or phone profiles), Wi-Fi power save off, the DHCP hostname overlay and the Dot's framework patches.
- **The speaker and the microphones, with the Dot's own audio HAL.** `audio.primary.donut` in `sources/device/amazon/donut/audio` drives the kernel's sound card directly and uses none of Fire OS's audio libraries. It sets the mixer routes Fire OS uses, plays 48 kHz stereo to the speaker amplifier and reads the four microphones at 16 kHz. An app gets one microphone untouched, with no beamforming, echo cancellation or gain, since Kiosk Satellite does its own processing. `persist.donut.mic` picks which one (0 to 3, default 0). A stereo capture gets that microphone and the next one. The kernel sets the two microphone converters' clock dividers for the 4.096 MHz bit clock that capture really runs at. Amazon's driver assumed 2.048 MHz, which left the converters near 21 kHz instead of 16 kHz and added false copies of every sound around 5257 Hz, heard as a hiss the echo canceller could not remove.
- **The light ring.** The Dot runs the Echo Dot (2nd gen)'s ring daemon, `biscuit-ledd`, with its animations and `biscuit-ledctl`. Both Dots have the same LED driver interface in their kernels, so the daemon moved to the layer every Echo shares (`common/leds`). It stops the kernel's boot animation once Android is up.
- **The buttons.** Volume up, volume down and the action button reach Android as keys. The privacy button is a hardware switch on this Dot: it cuts the four microphones and lights its own LED without Android, and the kernel sends Android a mute key each time the state changes.
- **The Echo Dot's Kiosk Satellite Edition layer.** The Dot inherits the layer the Echo Dot (2nd gen) has, now shared in `common/config/dot.mk` and `common/dot`: BiscuitService and `biscuit_service`, the empty launcher that leaves out what a speaker without a screen never uses, `ks-install`, the stopped services and the defaults. Shared storage stays on FUSE, since Amazon's kernel release for this Dot has no sdcardfs source.
- **Rooted adb on debuggable builds**, as on the Echo Dot (2nd gen).
- **BiscuitService follows the privacy button.** When the button switches, BiscuitService sets Android's microphone mute to match, so Kiosk Satellite sees the real state. While privacy is on, nothing unmutes the microphones: `biscuit_service mute off` and Kiosk Satellite's unmute leave them muted until the button is pressed again.
- **More free RAM, with the Echo Dot (2nd gen)'s kernel memory changes.** The kernel's page map covers 128 MB sections instead of one 1 GB section that is half empty, which gives Android 8 MB more RAM. KSM is on, so identical pages in different processes are kept once. A fresh install has about 322 MB available after boot, before Kiosk Satellite is installed.
- **Kiosk Satellite installs itself and becomes the device owner.** The Dot declares Android's tablet feature list, as the Echo Dot (2nd gen) does. Without the device admin feature in it, `ks-install` could not make Kiosk Satellite the device owner and Android killed it on every boot.
- **Apps get their shared storage folder.** Android 11 tags each app's folder on shared storage with an ext4 project ID, which this Dot's 4.4 kernel does not have, so no app got its `Android/data` folder. vold now carries on without project IDs on such a kernel (`patches/donut/system/vold`). The kernel also has ext4 ACL support turned on, which vold needs to set up and repair those folders. Without it vold failed with "Failed to set default ACL".
- **Kiosk Satellite stays up after a reboot.** On FUSE shared storage Android kills an app each time its permission to install packages is set, even to the value it already has. `ks-install` set it on every boot, right after Kiosk Satellite had started. It now sets only the app ops that are not allowed yet. When it restores one that was taken away and that stops Kiosk Satellite, it starts Kiosk Satellite again.
- **Kiosk Satellite applies its settings for this Dot.** It only does so on an image that says it takes system updates through BiscuitService (`ro.biscuit.ota=1`), which the image now sets. That gives the Dot Kiosk Satellite's microphone gain for its model. BiscuitService looks for releases under the Dot's own codename.
- **The ambient light sensor.** The Dot runs the Echo Dot (2nd gen)'s sensor HAL, now shared in `common/sensors`, which also reads this Dot's TSL2572. Kiosk Satellite gets the light level in lux.
- **The line out jack.** While something is plugged into the jack, the Dot plays through it and its own speaker is off. The audio HAL follows the kernel's jack detection.
- **System updates through BiscuitService and TWRP, as on the Echo Dot (2nd gen).** The Dot's TWRP is the same version with the same slot tool, so both Dots share one updater (`common/dot/ota`, `common/dot/releasetools`). Slot A gets the update first and slot B once slot A has booted. The release is downloaded to `/data/biscuit-ota`, since the Dot's `/cache` holds 27 MB. The update zip writes only the boot and system partitions of the slot it installs into, and Android's service that could write the recovery partition is off. The Dot's bootloader starts TWRP a second time after a stay in TWRP of more than a few seconds, so the update leaves TWRP a script that reboots for that second start.
- **A guide.** [Echo Dot (3rd gen)](docs/echo-dot-3rd-gen.md) covers installing from stock Fire OS, updating and the settings. [Unlocking](docs/unlocking.md#echo-dot-3rd-gen) links R0rt1z2's XDA thread for the unlock and [Getting into TWRP](docs/twrp.md#echo-dot-3rd-gen) covers the slots and leaving TWRP, which can take two reboots on this Dot. The unlocking page says up front that the Dot has no USB port, so the unlock means soldering a USB cable to test pads on its board. The guide and the unlocking page warn that the image and the unlock are only for the 2018 Dot (D9N29T, `donut`) and not for the 2019 to 2020 revision (C78MP8, `crumpet`). The README's device table lists each Echo's model number and links each name to its guide. The guide recommends master volume 80%, Kiosk Satellite's assistant and intercom volumes at 100% and its media player volume at 85%. The README has a release badge for this Dot.
- **Image checks.** `make check DEVICE=donut` checks the image and its update zip: the Dot's own parts and none of the Echo Shows', no Pryon files, and a zip that writes only the boot and system partitions of the slot TWRP booted on.
