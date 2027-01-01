# Echo Dot (2nd gen) changelog

All notable changes to the Echo Dot (2nd gen) (`biscuit`) image are documented here. The [Echo Show 5 (1st gen)](CHANGELOG-checkers.md), [Echo Show 5 (2nd gen)](CHANGELOG-cronos.md) and [Echo Show 8 (1st gen)](CHANGELOG-crown.md) have their own.

## Unreleased

### Added
- **Hidden Wi-Fi networks** ([#121](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/121)). `biscuit_service wifi connect --hidden '<ssid>' '<password>'` joins a network that does not broadcast its name. Before, the command saved the network but Android never found it.

### Fixed
- **The light level no longer drops to 0 lx every 5 minutes** ([#124](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/124)). The Dot comes with one of two light sensors. The driver of one of them, the TSL2584, recalibrates it every 311 seconds and reported 0 lx for the 0.7 seconds the next reading takes. Home Assistant showed the 0 for about 2 seconds, which restarted any automation that waits for the light to stay above a level. The driver now keeps the last reading until the next one is ready.

## 2026.12.7 - 2026-12-29

### Fixed
- **Bluetooth LE iBeacon broadcasting and offloaded BLE scan filtering.** The Bluetooth stack was built with Android 11's `BLE_VND_INCLUDED` flag off, so `HCI_BLE_VENDOR_CAP` (`0xFD53`) was never queried and `isMultipleAdvertisementSupported()` always returned `false`. `BLE_VND_INCLUDED` and Bluetooth 5 advertising set count reporting are now enabled, exposing the controller's multi-advertising slots for iBeacon broadcasting in Kiosk Satellite as well as offloaded BLE scan filters and RPA offloading for the Bluetooth proxy.

## 2026.12.6 - 2026-12-25

### Added
- **360-degree 7-microphone beamforming compatible with software echo cancellation.** `audio.primary.biscuit` now reads all seven microphones directly at 16 kHz, trims them with the factory `/proc/idme/miccal.0..6` calibration and runs a stateful `7 x 64`-tap superdirective MVDR beamformer. Automatic voice tracking (`persist.biscuit.beamforming=1`, default) rests on a phase-aligned 360-degree omnidirectional beam (averaging all seven capsules below 1.4 kHz and blending into center microphone 6 above 2.8 kHz), probes eight horizontal beams spaced every 45 degrees with ARM NEON at constant CPU timing and crossfades over 10 ms to the clearest voice beam. Steering freezes during active speaker output and the echo-canceller tail so short wake chimes hold the talker's beam and sustained playback locks onto the 360-degree omnidirectional beam for Kiosk Satellite's echo canceller. Fixed superdirective (`2`), delay-and-sum (`3`), omnidirectional (`4`) and single raw microphone (`0` via `persist.biscuit.mic`) modes remain selectable with `persist.biscuit.beam_angle`. See [Voice](docs/echo-dot.md#voice).

### Fixed
- **pryond loads Pryon libraries with extra dependencies** ([kiosk-satellite#2146](https://github.com/jxlarrea/kiosk-satellite/issues/2146)). pryond loaded a fixed list of 14 helper libraries before `libpryon.so`, so a Pryon dump from a newer Fire OS build that also linked `libace_common.so` and `libacenna_client.so` reported `"available":true` in `pryond status` and then failed to load. pryond now reads each library's `DT_NEEDED` dependencies directly, reports any missing dependency in `pryond status`, loads every non-system dependency from `/data/pryon/lib` in order and writes load errors to logcat under `pryond`.
- **Listing the mixer controls no longer breaks the sound.** Reading every mixer control over adb, as `tinymix` does without arguments, started a headphone calibration in the kernel. It took over the playback buffer while the speaker output was open, and from then on the Dot played a loud buzz until it restarted. The kernel no longer runs that calibration, which measured an output the Dot does not have.

## 2026.12.5 - 2026-12-23

### Fixed
- **The Dot never goes to sleep** ([kiosk-satellite#2108](https://github.com/jxlarrea/kiosk-satellite/issues/2108)). When Android put the Dot to sleep, the microphones lost their clock and delivered about half the audio afterward, so the wake word stopped working until the Dot restarted. The image now holds a wake lock from boot, so Android can no longer put the Dot to sleep.

## 2026.12.4 - 2026-12-17

### Added
- **adb over Wi-Fi can be turned off** ([#97](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/97)). Each boot opened adb on port 5555 with no way to close it. `biscuit_service adb wifi off` closes it and keeps adb on USB. `biscuit_service adb wifi on` opens it again. The setting stays across restarts and updates. `biscuit_service adb` shows whether adb is on over USB and Wi-Fi and whether adb root is allowed.

## 2026.12.3 - 2026-12-06

### Added
- **The Wi-Fi country can be set** ([#80](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/80)). The Dot follows the Wi-Fi rules of the US, which end at 2.4 GHz channel 11, so it never found a network on channel 12 or 13 and stayed offline where that was the only network in reach. `adb shell biscuit_service wifi country DE` now sets another country and `adb shell biscuit_service wifi country default` goes back to the US. The country stays through restarts and updates. Android reads it from the `wifi_country_code` setting, which Android 11 had dropped. [Network](docs/echo-dot.md#network) has the details.
- **`.local` names resolve over mDNS** ([#79](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/79)). Android 11 sent every lookup to the DNS servers, so `homeassistant.local` only resolved with a DNS record for it and Kiosk Satellite could not reach `http://homeassistant.local:8123`. The image now carries the mDNS lookup Android 13 added: Android asks the devices on the local network for a name that ends in `.local` and waits up to 2 seconds for an answer. If none comes, the lookup goes to the DNS servers as before. [Network](docs/echo-dot.md#network) has the details and how to turn it off.

## 2026.12.2 - 2026-12-05

### Fixed
- **The Dot no longer restarts with a kernel panic in the SPI driver** ([#78](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/78)). The microphones reach Android over SPI at about 290 interrupts a second. When a transfer timed out and its interrupt arrived late, the kernel's SPI driver read a message that was already gone and the Dot restarted with the boot reason `kernel_panic`. It was reported on an Echo Show 8 (1st gen), which uses the same driver. The driver now ignores an interrupt that no transfer waits for and cleans up after a timed out transfer.
- **The microphones keep working after a failed SPI transfer.** The audio driver stopped reading the microphones at the first failed transfer and only started again when the stream was reopened. It now tries again and loses only that one frame.

## 2026.12.1 - 2026-12-03

### Fixed
- **A wake word no longer goes silent after many detections** ([#77](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/77)). Amazon's wake word engine stops a model's decoder when it reports too many detections and near misses in a short time, 12 in about half a minute. pryond ignored that, so the model heard nothing more until Voice Satellite was turned off and on, while the other models kept working. pryond now starts the decoder again within a fraction of a second. It also writes the engine's errors and every such restart to logcat under the `pryond` tag, where they were lost before.

## 2026.11.7 - 2026-11-30

### Fixed
- **No notification sound after a Kiosk Satellite update** ([#70](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/70)). Kiosk Satellite is the device owner and updates itself. After each update, Android posted an "App updated by your admin" notification on a high importance channel, which played the notification sound. Android no longer posts this notification when the device owner installs, updates or uninstalls an app.

### Changed
- **No charging sound.** The Dot has no battery, so Android's charging sound is now off. A fresh install has it off, and BiscuitService turns it off once on a Dot that is already set up. `adb shell settings put secure charging_sounds_enabled 1` turns it back on.

## 2026.11.6 - 2026-11-29

### Fixed
- **The nightly storage trim runs once a night** ([#69](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/69)). Since the trim was turned on, it ran every 10 seconds from 3 AM to 4 AM, about 360 times a night. After a trim, Android schedules the next one 10 seconds later during that hour and counts on the device no longer being idle to end the loop. The image had removed that condition so the trim could run at all. Android now schedules the next trim for 3 AM the following day. The repeated trims freed nothing and wrote nothing, so they did no harm to the storage.

### Changed
- **The guide explains Android's Private DNS** ([#63](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/63)). Android keeps Private DNS on Automatic. When the router hands out a public DNS server such as 8.8.8.8 next to the local one, Android sends every lookup to the public server. A Home Assistant name that only the local DNS server knows then resolves to its public address, where a login page or a proxy can keep voice answers from playing. The Network section now shows how to check which servers Android picked and how to turn Private DNS off.

## 2026.11.5 - 2026-11-27

### Changed
- **The voice capture sources record the raw microphone** ([kiosk-satellite #1622](https://github.com/jxlarrea/kiosk-satellite/discussions/1622)). Android now opens a voice communication or voice recognition capture as a plain microphone capture, the path Kiosk Satellite records on. On the Echo Show 8 (2nd gen), Amazon's processing on those sources broke the wake word and silenced playback after a privacy cycle. Every Echo image gets the same change. Nothing changes for a microphone capture.

## 2026.11.4 - 2026-11-13

### Changed
- **The nightly storage trim runs.** Android's storage maintenance, which trims `/data` and `/cache`, waited for the device to be idle and charging. An Echo is never idle that way and most report no charging battery, so the trim never ran. It now runs once a day at 3 AM. Regular trims tell the eMMC which blocks are free, which helps it spread wear.
- **No more error report every 30 minutes.** The kernel has no per-app network statistics, so Android's statistics poll failed every 30 minutes and on every network change and wrote an error report to storage each time. Android now reports empty statistics there. Data usage numbers were already empty on this kernel.
- **New recommended volumes in the guide.** With Kiosk Satellite's equalizer, which is on by default on the Dot, the guide recommends master volume 100%, Kiosk Satellite's assistant and intercom volumes at 100% and its media player volume at 85%. It recommended master volume 75% before. Kiosk Satellite sets the new levels on a fresh install and moves a Dot that is already set up to them.
- **The ring daemon moved to the shared layer.** `biscuit-ledd`, `biscuit-ledctl` and the animations are now in `common/leds`, where the Echo Dot (3rd gen) uses them too. Nothing changes on the Dot.
- **The Dot's Kiosk Satellite Edition layer moved to the shared layer.** BiscuitService, the empty launcher, `ks-install`, the stopped services and the defaults are now in `common/dot` behind `common/config/dot.mk`, which both Echo Dots inherit. `device/biscuit` keeps what only this Dot has: system updates, the volume default, the speaker standby setting and sdcardfs storage. Nothing changes on the Dot.
- **`ks-install` sets only the app ops Kiosk Satellite does not have yet.** It set all of them on every boot. Nothing changes on the Dot. On the Echo Dot (3rd gen) setting them again took Kiosk Satellite down after each boot.
- **BiscuitService looks for releases under the Dot's own codename**, read from `ro.product.device`, since the Echo Dot (3rd gen) runs the same service. Nothing changes on the Dot.
- **The light sensor HAL moved to the shared layer** (`common/sensors`), where it also reads the Echo Dot (3rd gen)'s sensor. Nothing changes on the Dot.
- **The updater moved to the shared layer** (`common/dot/ota`, `common/dot/releasetools`), where the Echo Dot (3rd gen) uses it too. The TWRP script works from the folder it was copied to and BiscuitService can download to another folder than `/cache/biscuit-ota` (`ro.biscuit.ota.dir`). Nothing changes on the Dot.
- **Staging removes the other devices' layers from the tree.** `stage-tree.sh` left every device's layer it had ever staged in the build tree, which its own comment said it did not.

## 2026.11.3 - 2026-11-09

### Added
- **pryond runs Amazon's wake word engine from files you install.** The image still includes none of Amazon's wake word files. If you put Pryon's libraries and models in `/data/pryon` yourself, pryond, a new service, runs them for Kiosk Satellite and reports whether the engine is available and which locales and models it has. Kiosk Satellite 2026.11.14 or newer then offers **Amazon** as a wake word engine again. `adb shell pryond status` prints what pryond found. Some models load a library from `/system/lib`, so the image links that path to `/data/pryon/lib`. pryond lets you say "stop" without the wake word by loading each model from its own copy of the keyword files in `/data/pryond`. Your files in `/data/pryon` stay as they are. See [Amazon's wake word engine](docs/echo-dot.md#amazons-wake-word-engine).

## 2026.11.2 - 2026-11-07

### Removed
- **Amazon's wake word engine.** The image no longer includes Amazon's wake word engine (Pryon), its libraries or its models for Alexa, Echo, Computer, Amazon and Ziggy, to avoid potential issues with Amazon. Kiosk Satellite no longer offers **Amazon** as a wake word engine. If the Dot listened with it, Kiosk Satellite listens with vsWakeWord after the update. Alexa stays, since vsWakeWord has it too. A wake word vsWakeWord does not have, such as Echo or Computer, changes to one it has, and Kiosk Satellite updates its wake word selects in Home Assistant to match.

### Changed
- **The guide warns that Bluetooth slows 2.4 GHz Wi-Fi** ([#42](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/42)). Bluetooth and 2.4 GHz Wi-Fi share one radio on the Dot, so with Bluetooth on, Wi-Fi gets less airtime even with nothing paired. On 2.4 GHz that can slow voice audio to Home Assistant below real time. The Bluetooth section now says to join a 5 GHz network or turn Bluetooth off when it is not used. Joining Wi-Fi now recommends the 5 GHz network.
- **Android asks Hotspot 2.0 networks for details only when a Passpoint profile is saved** ([#38](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/38)). The Dot was not affected by the Echo Show bug behind this change. The change is in the Wi-Fi code that all the Echos share.

## 2026.11.1 - 2026-11-03

### Changed
- **`biscuit_service bt on` turns Bluetooth on without pairing mode.** It was another name for `bt pair`, which also set the Dot up to take audio from phones and made it discoverable for five minutes. It now turns Bluetooth back on with the Dot set up as it was, such as for Kiosk Satellite's Bluetooth proxy for Home Assistant. The guide now shows how to turn Bluetooth off and back on.

## 2026.10.18 - 2026-10-31

### Added
- **Mute timeout** ([#30](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/30)). `biscuit_service mute timeout <seconds>` has BiscuitService mute the microphones again once they have been unmuted that long, so they stay muted unless someone just pressed the mute button.

### Changed
- **Unlocking shows each device in its own collapsible section.** Each section opens from the device's name, so the page shows only the steps for your device.
- **Updates from your own server** ([kiosk-satellite#1229](https://github.com/jxlarrea/kiosk-satellite/discussions/1229)). A new guide covers updating an Echo on a network without Internet access from a folder on your own web server, such as a NAS. It has a script that mirrors the newest releases and the adb command that points the Echo at the folder.
- **The kernel version names the release.** It said `4.9.337-g3e46726afcbe-dirty`, with a build number that counted every kernel build on the build machine. It now says `4.9.337-kiosksatellite-biscuit-<release>`, such as `4.9.337-kiosksatellite-biscuit-2026.10.18`, with build `#1`.
- **Android's build string names the release.** Its build number was `eng.<user>.<date>`, as in `lineage_biscuit-userdebug 11 RQ3A.211001.001 eng.builde.20261030.161037 test-keys`. It is now the release, as in `lineage_biscuit-userdebug 11 RQ3A.211001.001 2026.10.18 test-keys`. The build fingerprint has the release too.
- **Joining a Wi-Fi network with a `!` in its name or password.** The guide's `wifi connect` command failed with `event not found` for a name like `FRITZ!Box 7590`, since bash and zsh read a `!` inside double quotes as a history command before the command reaches the Dot. The guide now names `!` and `$` among the characters to type in a shell on the Dot instead.

### Fixed
- **Kiosk Satellite gets a raw microphone.** The image removed the speaker's sound across the seven microphones, fading the removal in while the speaker played and out after it stopped. That moved the echo under Kiosk Satellite's own echo canceller, which needs a fixed echo path, so it never settled. Kiosk Satellite now gets microphone 0 as captured. `persist.biscuit.mic_beam 1` brings the speaker removal back.

## 2026.10.17 - 2026-10-30

### Fixed
- **The Echo stopped rejoining a Wi-Fi network without Internet access** ([kiosk-satellite#1009](https://github.com/jxlarrea/kiosk-satellite/discussions/1009)). When a network the Echo was connected to by hand failed Android's Internet check, Android turned auto-join off for that network for good, while the Echo stayed connected. After the next restart or Wi-Fi drop the Echo never rejoined, which hit Echos on a VLAN that only reaches Home Assistant. Android now keeps auto-join on for such a network. A network a previous release disabled this way is enabled again when the update starts. This fix applies to every Echo.

## 2026.10.16 - 2026-10-30

### Fixed
- **GApps and Magisk survived an install of this image** ([#27](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/27)). LineageOS runs its backup tool in every zip it builds for testing, which the Echo images are. It saves what `/system/addon.d` lists before the zip writes the system partition and puts it back after. Moving from another image with GApps or Magisk, such as R0rt1z2's, kept them, even with the data wiped. An account GApps added could then keep Kiosk Satellite from becoming the device owner. The Echo Shows' EchoService only takes an update from the device owner. The zip no longer runs the backup tool, so an install writes exactly this image. `make check` fails a zip that runs it. This fix applies to every Echo.
- **Apps crashed when a filled-in text field became visible** ([#24](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/24)). The image leaves out Android's autofill service to save memory, but Android's autofill code still called it when a text field that already had text and no focus came into view. The app crashed with a NullPointerException, for example YouTube Morphe on saving its settings to a file. Android now skips autofill when the service is not there. This fix applies to every Echo.

### Changed
- **What to check when an update fails with "TWRP did not run the update"** ([#26](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/26)). On a USB hub, a Dot's bootloader started Android instead of TWRP at every restart into recovery, so no update installed. The Echo Dot guide now asks for the Dot's own power adapter and says what to do when an update fails this way.
- **The docs no longer cover moving from the CM14.1 image.** The README section, the Echo Dot guide's Moving from the CM14.1 image section and the notes about Dots on 2026.10.5 are gone. The CM14.1 image's last release came out before this image. Dots still on it can install this image by hand with the steps in Installing.
- **The README lists the Echos in progress.** The devices table now lists the Echo Dot (3rd gen) as `donut`, the Echo Show 5 (1st gen) as `checkers` and the Echo Show 8 (2nd gen) as `athena`, all as work in progress.
- **One changelog for each device.** `CHANGELOG.md` is now `CHANGELOG-biscuit.md`, `CHANGELOG-cronos.md` and `CHANGELOG-crown.md`, with release headings such as `## 2026.10.15 - 2026-10-29`. A build takes its release from its own device's changelog, so an Unreleased section for one Echo never touches another's builds.
- **Setting the time server and the time zone.** The Echo Dot guide has a new Time section. It covers using your own NTP server instead of `time.android.com` and setting the time zone from adb, since the Dot starts on GMT. Android 11 ignores an NTP server the router hands out over DHCP ([#25](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/25)).
- **Builds leave the rest of the host usable.** A build used to take every CPU and stall the whole host until it finished. The build container now gets half the CPUs at the lowest priority and half the memory without swap, with one job for every 5 GB. metalava, which takes several GB a run, runs at most two at a time with 20 GB. `BUILD_CPUS`, `BUILD_MEMORY`, `BUILD_JOBS` and `BUILD_HIGHMEM_JOBS` change the limits. [Building](docs/building.md) covers them.

## 2026.10.15 - 2026-10-29

### Fixed
- **The speaker popped when a sound played after a few seconds of silence** ([#21](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/21)). Android put the speaker output into standby after 3 seconds without sound, and every standby switched the amplifier off. The next sound, such as the wake chime or the answer after a long thinking phase, popped when the amplifier came back on. The speaker output now stays on, so the amplifier is never switched off between sounds. Bluetooth headphones and speakers still go idle 3 seconds after the last sound.
- **The Dot rebooted if it ever suspended.** The image keeps the Dot awake on power and Kiosk Satellite holds it awake too, so it does not suspend in normal use. If it did, the kernel crashed and the Dot rebooted: the sleep code reads registers of the MT8163's MD32 processor, and the Dot's device tree left MD32 off, so they were never mapped. MD32 is now on, as on the Echo Shows, and a forced suspend completes and resumes. Thanks to meiser79 for pointing it out.

## 2026.10.14 - 2026-10-27

### Fixed
- **A system update only installs from TWRP 3.7.0_9-0** ([#13](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/13)). The image needs amonet v2 and its TWRP 3.7.0_9-0, but an update runs in whatever TWRP the Dot has. On an Echo Show still on amonet 1 and its TWRP 3.2.3, an update left the system half written. The update step in TWRP now checks the TWRP version first. With anything else, such as amonet v1's 3.2.3 or 3.7.0_9-bboe2, it writes nothing to either slot and Android starts again, and BiscuitService reports why in Home Assistant and Kiosk Satellite. This applies to updates from this release on.

## 2026.10.13 - 2026-10-27

### Fixed
- **Streaming stalled on Wi-Fi networks with several access points.** Android 11 looks for a better access point after every scan while a connection carries little traffic. The Echos' Wi-Fi drivers report no traffic at all. On a mesh network Android moved an Echo Show 8 between access points every 20 seconds, even in the middle of a voice conversation. Each move stalled audio and dropped Home Assistant. Android also ranked access points by a throughput estimate that these drivers get wrong, so it picked a weak mesh node over the router next to it. Android now keeps the access point it connected to and picks one by signal strength, preferring a 5 GHz network down to -50 dBm. This applies to every Echo. On the Dot, a scan while connected stalled the link for up to half a second at a time, and the Echo Dot guide now describes the fix.
- **`biscuit_service bt connect` said "found none" for headphones that had connected.** Headphones paired before reconnect by themselves once Bluetooth restarts in the headphones role, which could beat the connection BiscuitService asked for. BiscuitService then searched for headphones in pairing mode and missed that these had connected. It now counts any connection to the headphones it looks for.
- **The microphone check in the Echo Dot guide** ([#6](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/6)). It stopped Kiosk Satellite with `am force-stop` and ran `biscuit_mic_test` from a normal `adb shell`, as on CM14.1. Neither works on Android 11. A device owner cannot be force-stopped and `adb shell` cannot open the microphones. The guide now turns off Voice Satellite in Kiosk Satellite and runs the test with `adb root`. The Echo Show 5 guide does the same with `echo_mic_test`.

## 2026.10.12 - 2026-10-26

### Fixed
- **Kiosk Satellite's File Manager could not open shared storage.** It said "Cannot read folder: Permission denied". The Dot keeps shared storage on sdcardfs instead of FUSE to save memory. Without FUSE, Android 11 only lets an app into shared storage with the legacy storage permission, which apps that target Android 11 or later never get. All files access only counts under FUSE, so Kiosk Satellite got an empty view although ks-install had given it all files access. An app with all files access now sees all of shared storage, as a legacy app with write access does (`patches/common/frameworks/base`). This fix applies to every Echo.

### Changed
- **75% media volume on a fresh Dot.** A fresh install starts at media volume 11 of 15, which Kiosk Satellite shows as 75%, with Kiosk Satellite's media player and assistant volumes at their default 100. The Echo Dot guide recommends these levels. A Dot that is already set up keeps its volume.
- **Amazon's wake word engine is shared with the Echo Shows.** `biscuit-pryond`, Pryon and its models moved from the Dot's device tree to the layer every Echo gets, with the same files, the same service and the same `ro.biscuit.pryon`. `scripts/extract-biscuit-blobs.sh` writes Pryon to `pryon-vendor.mk` and the Dot's other Fire OS files to `biscuit-vendor.mk`. `make check` fails a Dot image without the engine.

## 2026.10.11 - 2026-10-25

### Fixed
- **Wi-Fi networks that offer WPA2 with SHA256** ([#5](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/5)). Android 11 adds WPA2's SHA256 key management (PSK-SHA256) to every saved WPA2 network, and picks it when the access point offers it too, as many WPA2/WPA3 networks do. The Dot's Wi-Fi driver cannot do it, so the Dot never joined such a network and logged "Association request to the driver failed". It now connects with plain WPA2, as the CM14 image did. This fix applies to every Echo. A network that requires protected management frames (PMF) still cannot be joined. The Echo Dot guide says so.

### Changed
- **The real Wi-Fi MAC address in Home Assistant.** ks-install now makes Kiosk Satellite the device owner before anything starts it, so on a fresh install its first run can read the Dot's real Wi-Fi MAC address. From its release after 2026.10.40, Kiosk Satellite then turns on Use real Wi-Fi MAC address by itself, so its ESPHome device links with the one Home Assistant's network integrations already track. An existing install keeps its setting, since changing it creates a new ESPHome device in Home Assistant. Per-network MAC randomization was already off on every Echo, and the image now keeps it off for good. This applies to every Echo.

## 2026.10.10 - 2026-10-25

### Fixed
- **Kiosk Satellite installed twice on a fresh Dot** ([#3](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/3)). Since 2026.10.7 the Dot also got the Echo Shows' layer: their ks-install, which ran next to the Dot's own at every boot, and EchoService, a second service and updater the Dot does not use. In 2026.10.9 the Shows' 8 MB kernel reserve also replaced the Dot's 4 MB one, which left about 20 MB less memory available. The Dot now only gets what every Echo shares, the Wi-Fi overlay.
- **`biscuit_service adb root` printed its usage after it worked.** It set the switch, then went on to the usage text and exited with an error.

### Changed
- **Release images are checked before they go out.** `make check DEVICE=<device>` fails if an image misses one of its own device's parts, carries another device's or reports a release other than the one in this file, and `make test` fails if the Dot's layer ever inherits the Echo Shows'. A clean release build refuses to start with uncommitted changes.

## 2026.10.9 - 2026-10-25

### Added
- **adb root on the Dot.** LineageOS 18.1 only allows `adb root` after Rooted debugging is turned on in Developer options, which the Dot has no screen for. `biscuit_service adb root on` turns it on and `off` turns it off again. It stays off by default. The Echo Dot guide explains it.

## 2026.10.8 - 2026-10-25

### Fixed
- **Wi-Fi passwords with a quote or a backslash** ([#2](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/2)). `biscuit_service wifi connect` put a backslash before every `"` and `\` in the network name and password, as Android 7 needed. Android 11 hands them to Wi-Fi as they are, so those backslashes became part of the password and the Dot never connected, without an error. They now go as typed. When Android turns a network down, such as for a password shorter than 8 characters, BiscuitService now logs it.

## 2026.10.7 - 2026-10-25

### Fixed
- **Wi-Fi networks in WPA2/WPA3 transition mode** ([#1](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/1)). Android 11 upgrades a saved WPA2 network to WPA3 (SAE) when the access point offers both, but the Echos' Wi-Fi drivers cannot do SAE, so the Dot never joined such a network. It now connects with WPA2, as the CM14 image did. This fix applies to every Echo. A network that only offers WPA3 still cannot be joined. The Echo Dot guide says so.
- **Kiosk Satellite could not restart itself.** ks-install granted all files access, but not the other permissions Android 11 only gives through their own Settings screens. Restarting needs Display over other apps, so Kiosk Satellite tried to open a Settings screen the Dot cannot show. ks-install now also allows Kiosk Satellite to display over other apps, change system settings, read app usage and install its own updates, on every boot.

## 2026.10.6 - 2026-10-25

### Changed
- **The Echo Show 5 (2nd gen) instead of the 1st gen.** The second Echo Show this repository plans for is the Echo Show 5 (2nd gen), `cronos`, in place of the Echo Show 5 (1st gen), `checkers`. The manifest syncs its amazon-oss device and vendor trees.

### Fixed
- **Stale adb connections over Wi-Fi.** A computer that went to sleep or lost its connection to the Echo without closing adb used to stay connected in adbd for as long as the Echo ran. adbd now checks idle connections every 30 seconds and drops one whose host is gone within about 5 minutes. This fix applies to every Echo.
- **System update checks from Kiosk Satellite got stuck.** BiscuitService runs in system_server, so a check or install Kiosk Satellite asked for ran with Kiosk Satellite's identity. Android refused the status broadcast and the update stayed at "checking" until a reboot. BiscuitService now makes those calls as itself, as it does for the microphone mute, and a failed status broadcast can no longer leave an update stuck.
- **Media provider restart loop on the Dot.** The media provider waits for the DRM server when it starts, which the Dot had left out, so Android killed and restarted it every 80 seconds and shared storage never mounted.
- **mediaserver crash in `dumpsys`.** Without the OMX service there is no codec list to show. `dumpsys media.player` crashed mediaserver.
- **Audio froze after one slow call.** amazon-oss stops Android from restarting audioserver when an audio call takes over 5 seconds, but the expired call then timed out again and again while holding a lock every audio call needs, so audio stayed down. It now gives up on the call once and lets the others go on. This fix applies to every Echo.
- **Slow audio start on the Dot.** The Fire OS audio libraries waited about 4 seconds at boot for a Fire OS service that does not exist on LineageOS. They now go on without it at once.
- **Phones could not play to the Dot.** The Bluetooth stack was built without the A2DP sink's service record, so phones paired but never found a speaker to play to. The pairing confirmation also went to a Settings dialog a Dot has no screen to show. BiscuitService now accepts the pairing while pairing mode lasts. The Dot presents itself as a loudspeaker with no input or output, so phones list it with speakers and pair without a code to compare. On its first boot the Dot starts out taking audio from phones.

### Added
- **One build for several Echo models.** The repository syncs LineageOS 18.1 with R0rt1z2's amazon-oss MT8163 projects, stages a shared Kiosk Satellite Edition layer and per-device patches into one tree and builds in Docker. The Echo Dot (2nd gen) comes first.
- **Echo Dot (2nd gen) on LineageOS 18.1.** The Dot boots LineageOS 18.1 on amazon-oss's 4.9 kernel with our own Biscuit kernel support: the device tree, the mic array FPGA and status frame, the IS31FL3236 LED ring, board thermistors and a `biscuit_defconfig`. Our own device tree brings up Wi-Fi, Wi-Fi adb, Bluetooth as a speaker, the light sensor and a headless display that SurfaceFlinger never draws to. Builds install from TWRP on amonet v2 into slot A only.
- **Debloated Dot build.** The Dot drops the apps, services, overlays, fonts and HALs a headless speaker never uses, as CM14 did. KSM is on and Wi-Fi power save stays off. Logs stay in memory instead of being written to the Dot's flash.
- **235 MB of free RAM on the Dot.** With Kiosk Satellite connected and Amazon's wake word engine listening, the Dot has 235 MB available, up from 190 MB without it. The kernel's emergency reserve is 4 MB instead of the 16 MB mt8163-common sets for Echos with twice the Dot's RAM, close to the kernel's own 2.8 MB that Fire OS and CM14 used, which is worth about 39 MB. Java heaps keep less free space after each collection. Only system_server, Kiosk Satellite and Bluetooth run as apps: the empty launcher runs inside system_server, Android keeps no idle processes around and the Dot declares none of the features whose services it never uses, such as autofill, backup, print and Wi-Fi Direct. Shared storage runs on sdcardfs instead of FUSE. A backported upstream kernel change halves the kernel's page map, which gives Android 19 MB more RAM.
- **Audio on the Dot.** The speaker plays and the microphones listen through the Fire OS 6 audio HAL behind our own Android 11 wrapper, with CM14's speaker removal across all seven microphones: about 18 to 20 dB less music. The wake word works with music at 100%. The speaker plays at +3 dB. `adb shell setprop persist.biscuit.spk_gain_db` with a value from -6 to 29 changes it within a second. Amazon's audio processor stays off, as on CM14.
- **Bluetooth headphones and speakers on the Dot.** `biscuit_service bt connect` pairs with the first headphones or speaker in pairing mode or with the first whose name has the given text in it. Then it plays to them. With a name, ones paired before reconnect without pairing mode. Android 11 cannot play to headphones and take audio from phones at the same time, so the Dot switches between the two: `bt connect` plays to headphones and `bt pair` takes phones again. The Dot keeps the last choice across reboots.
- **5 GHz DFS Wi-Fi on the Dot.** The Dot now sees and joins networks on channels 52 to 144. The kernel builds in the wireless regulatory database and the Wi-Fi driver's DFS channels. The Dot defaults to US rules.
- **The Dot's line out jack.** Audio plays through the line out when something is plugged in, with the Dot's speaker off. It moves back to the speaker when it is unplugged. The jack keeps its own volume and plays at full level, without Android's headphone volume limit, which waits for a warning the Dot cannot show.
- **The Dot's LED ring, buttons and light sensor.** `biscuit-ledd` takes the ring over from the kernel's boot animation and drives it for Kiosk Satellite: frames, animations, the volume overlay and timer countdowns. The volume, microphone and Action buttons work. BiscuitService gives Kiosk Satellite the same interface as on CM14, from the ring and volume to microphone mute, Bluetooth pairing and Wi-Fi. Kiosk Satellite hears the Action and volume buttons as BiscuitService's broadcasts, once for each press and release, without an accessibility service. The ambient light sensor reads on Dots with either light sensor chip.
- **The Dot's name on the network.** The Dot asks the router for its address as echo-dot-ks and the end of its serial instead of as localhost. Android names it Amzn Echo Dot (KS), so Home Assistant and the router show that it runs this image. A Dot moved from CM14 gets the new name too.
- **Kiosk Satellite on first boot.** A freshly installed Dot downloads the latest Kiosk Satellite from GitHub once it is online and makes it the device owner, as on CM14. On every boot it gets the microphone, location, storage, all files access and the battery exemption, since nothing on a Dot can answer a permission prompt. `adb shell setprop persist.biscuit.ks_install 0` turns this off.
- **Amazon's wake words on the Dot.** `biscuit-pryond` runs Fire OS's Pryon engine for Kiosk Satellite with the Alexa, Echo and Computer models of every locale. It loads nothing until Kiosk Satellite asks it to listen.
- **System updates on the Dot.** Kiosk Satellite and `adb shell biscuit_service update check` and `update install` find a newer release of this image on GitHub, check its checksum and signature and install it through TWRP, into slot A and then slot B, as on CM14.
- **Faster Dot boot.** system_server and the system apps are compiled ahead of time, which cuts boot from 39 to 27 seconds. The system image is 517 MB.
- **Documentation for each device.** The README lists the devices and links each one's guide. [The Echo Dot guide](docs/echo-dot.md) covers installing, moving from the CM14.1 image with Kiosk Satellite's settings kept, updating, settings and device commands. [Unlocking](docs/unlocking.md) and [Getting into TWRP](docs/twrp.md) are shared, with a section for each device. [Building](docs/building.md) covers the build and releases.
- **Releases for each device.** Each Echo has releases of its own, tagged with its codename, such as `biscuit-2026.10.6` for the Echo Dot. The Dot's updater only looks at its own. Each device's guide links its releases.
- **Credits.** [docs/credits.md](docs/credits.md) credits R0rt1z2's amazon-oss base, hkfuertes' CM14.1 port that BiscuitService, the light ring and the light sensor HAL came from. It also records the components [meiser79's port](https://github.com/meiser79/android_device_amazon_biscuit) guided.
