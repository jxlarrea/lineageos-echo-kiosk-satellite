# Echo Show 5 (1st gen) changelog

All notable changes to the Echo Show 5 (1st gen) (`checkers`) image are documented here. The [Echo Dot (2nd gen)](CHANGELOG-biscuit.md), [Echo Show 5 (2nd gen)](CHANGELOG-cronos.md) and [Echo Show 8 (1st gen)](CHANGELOG-crown.md) have their own.

## Unreleased

### Added
- **Hidden Wi-Fi networks** ([#121](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/121)). `echo_service wifi connect --hidden '<ssid>' '<password>'` joins a network that does not broadcast its name. Before, the command saved the network but Android never found it.

## 2026.12.9 - 2026-12-29

### Fixed
- **Bluetooth LE iBeacon broadcasting and offloaded BLE scan filtering.** The Bluetooth stack was built with Android 11's `BLE_VND_INCLUDED` flag off, so `HCI_BLE_VENDOR_CAP` (`0xFD53`) was never queried and `isMultipleAdvertisementSupported()` always returned `false`. `BLE_VND_INCLUDED` and Bluetooth 5 advertising set count reporting are now enabled, exposing the controller's multi-advertising slots for iBeacon broadcasting in Kiosk Satellite as well as offloaded BLE scan filters and RPA offloading for the Bluetooth proxy.

## 2026.12.8 - 2026-12-25

### Fixed
- **pryond loads Pryon libraries with extra dependencies** ([kiosk-satellite#2146](https://github.com/jxlarrea/kiosk-satellite/issues/2146)). pryond loaded a fixed list of 14 helper libraries before `libpryon.so`, so a Pryon dump from a newer Fire OS build that also linked `libace_common.so` and `libacenna_client.so` reported `"available":true` in `pryond status` and then failed to load. pryond now reads each library's `DT_NEEDED` dependencies directly, reports any missing dependency in `pryond status`, loads every non-system dependency from `/data/pryon/lib` in order and writes load errors to logcat under `pryond`.

## 2026.12.7 - 2026-12-23

### Fixed
- **The Show never goes to sleep** ([kiosk-satellite#2108](https://github.com/jxlarrea/kiosk-satellite/issues/2108)). If Android put the Show to sleep with its screen off, the microphones delivered no audio afterward until the Show restarted. The image now holds a wake lock from boot, so Android can no longer put the Show to sleep. The screen still turns off as before.

## 2026.12.6 - 2026-12-22

### Fixed
- **The Show starts with a cable in the 3.5 mm jack** ([#102](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/102)). With something plugged into the jack at power on, the Show stayed on the boot logo until it was unplugged and restarted. The kernel's jack driver turned its interrupt on before it was ready to handle one. A plugged in cable raised that interrupt at once and it repeated forever, so the kernel never finished starting. The driver now finishes its setup first.

## 2026.12.5 - 2026-12-20

### Fixed
- **The camera HAL no longer leaks memory each time the camera opens** ([#101](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/101)). Every time an app opens the camera, `cameraserver` requests a default capture template from MediaTek's camera HAL. The HAL allocates a 2.5 kB metadata block for the reply and never frees it, so `camerahalserver` grew on every camera open, such as each time the screensaver started with motion detection on. The same leak occurred when `cameraserver` queried the camera's static characteristics. The shim `camerahalserver` preloads now marks both metadata blocks as owned by their HIDL buffers so they are freed once the reply is sent.

## 2026.12.4 - 2026-12-17

### Added
- **Kiosk Satellite can hear another microphone** ([#98](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/98)). Kiosk Satellite always heard microphone 0, so a Show with a weak or broken microphone 0 heard poorly. `echo_service mic 1` switches it to microphone 1. `echo_service mic` shows which one it hears. The Show has microphones 0 and 1. The audio stays raw, only the microphone changes. The switch applies within a second without a restart and stays across restarts and updates.

## 2026.12.3 - 2026-12-06

### Added
- **`.local` names resolve over mDNS** ([#79](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/79)). Android 11 sent every lookup to the DNS servers, so `homeassistant.local` only resolved with a DNS record for it and Kiosk Satellite could not reach `http://homeassistant.local:8123`. The image now carries the mDNS lookup Android 13 added: Android asks the devices on the local network for a name that ends in `.local` and waits up to 2 seconds for an answer. If none comes, the lookup goes to the DNS servers as before. [Network](docs/echo-show-5-1st-gen.md#network) has the details and how to turn it off.

## 2026.12.2 - 2026-12-05

### Fixed
- **The Show no longer restarts with a kernel panic in the SPI driver** ([#78](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/78)). The microphones reach Android over SPI at about 290 interrupts a second. When a transfer timed out and its interrupt arrived late, the kernel's SPI driver read a message that was already gone and the Show restarted with the boot reason `kernel_panic`. It was reported on an Echo Show 8 (1st gen), which uses the same driver. The driver now ignores an interrupt that no transfer waits for and cleans up after a timed out transfer.
- **The microphones keep working after a failed SPI transfer.** The audio driver stopped reading the microphones at the first failed transfer and only started again when the stream was reopened. It now tries again and loses only that one frame.

## 2026.12.1 - 2026-12-03

### Fixed
- **A wake word no longer goes silent after many detections** ([#77](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/77)). Amazon's wake word engine stops a model's decoder when it reports too many detections and near misses in a short time, 12 in about half a minute. pryond ignored that, so the model heard nothing more until Voice Satellite was turned off and on, while the other models kept working. pryond now starts the decoder again within a fraction of a second. It also writes the engine's errors and every such restart to logcat under the `pryond` tag, where they were lost before.

## 2026.11.5 - 2026-11-30

### Fixed
- **No notification sound after a Kiosk Satellite update** ([#70](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/70)). Kiosk Satellite is the device owner and updates itself. After each update, Android posted an "App updated by your admin" notification on a high importance channel, which played the notification sound. Android no longer posts this notification when the device owner installs, updates or uninstalls an app.

### Changed
- **No charging sound.** The Show has no battery, so Android's charging sound is now off. A fresh install has it off, and EchoService turns it off once on a Show that is already set up. Settings > Sound turns it back on.

## 2026.11.4 - 2026-11-29

### Fixed
- **The nightly storage trim runs once a night** ([#69](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/69)). Since the trim was turned on, it ran every 10 seconds from 3 AM to 4 AM, about 360 times a night. After a trim, Android schedules the next one 10 seconds later during that hour and counts on the device no longer being idle to end the loop. The image had removed that condition so the trim could run at all. Android now schedules the next trim for 3 AM the following day. The repeated trims freed nothing and wrote nothing, so they did no harm to the storage.

### Changed
- **The guide explains Android's Private DNS** ([#63](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/63)). Android keeps Private DNS on Automatic. When the router hands out a public DNS server such as 8.8.8.8 next to the local one, Android sends every lookup to the public server. A Home Assistant name that only the local DNS server knows then resolves to its public address, where a login page or a proxy can keep voice answers from playing. The Network section now shows how to check which servers Android picked and how to turn Private DNS off.

## 2026.11.3 - 2026-11-27

### Changed
- **The unlocking guide no longer says to update Fire OS** ([#53](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/53)). A newer Fire OS build or bootloader can have the exploit patched and Fire OS cannot go back to an older version. The Echo Show 5 (1st gen) section told a Show on the 2019 bootloader to install every update. It now says not to and points at the XDA thread for the bootloaders `fastbrick` supports and the test point inside the case.
- **The voice capture sources record the raw microphone** ([kiosk-satellite #1622](https://github.com/jxlarrea/kiosk-satellite/discussions/1622)). An app that recorded on Android's voice communication or voice recognition source got Amazon's VoIP or ASR pipeline instead of microphone 0. Kiosk Satellite could move to these sources while the privacy button was on and keep them after privacy turned off, so it heard Amazon's processed audio until its capture restarted. Android now opens both sources as a plain microphone capture, the raw microphone 0 that Kiosk Satellite records on.

## 2026.11.2 - 2026-11-13

### Changed
- **The nightly storage trim runs.** Android's storage maintenance, which trims `/data` and `/cache`, waited for the device to be idle and charging. An Echo is never idle that way and most report no charging battery, so the trim never ran. It now runs once a day at 3 AM. Regular trims tell the eMMC which blocks are free, which helps it spread wear.
- **No more error report every 30 minutes.** The kernel has no per-app network statistics, so Android's statistics poll failed every 30 minutes and on every network change and wrote an error report to storage each time. Android now reports empty statistics there. Data usage numbers were already empty on this kernel.
- **No lock sound.** With the lock screen off, Android still played its lock sound at every boot and each time the screen turned off. A fresh install now has the lock and unlock sounds off, and EchoService turns them off once on a Show that is already set up. Settings > Sound turns them back on.

## 2026.11.1 - 2026-11-09

### Added
- **Echo Show 5 (1st gen) on LineageOS 18.1.** The repository builds the amazon-oss `checkers` tree by R0rt1z2 and bengris32 with the Kiosk Satellite Edition layer the other Echo Shows have: EchoService, Kiosk Satellite on first boot, the raw microphone for Kiosk Satellite, pryond for Amazon's wake word engine from files you install, Bluetooth both ways, system updates, the Kiosk Satellite boot animation and the same debloat. The model reads Echo Show 5 1st Gen (KS). EchoService names the Show `echo-show-5-g1-ks` and the end of its serial on the network.
- **A raw microphone for Kiosk Satellite.** Kiosk Satellite hears microphone 0 as captured, at Amazon's microphone gain. The image's echo canceller stays loaded and passes the microphones through, so Kiosk Satellite's own echo canceller sees the speaker's echo at a fixed delay. The raw level matches the Echo Show 5 (2nd gen)'s, and Kiosk Satellite 2026.11.14 or newer adds the same 20 dB base gain for it.
- **Privacy and the screen on separate presses.** The privacy chip works as the Echo Show 8's: it turns privacy on at the release of a hold of about a second and a half, and any press turns it off. A short press turns the screen on and off. Android does nothing on a hold. While privacy is on, Android leaves the press to the chip.
- **Double tap to wake.** The touch driver ignored every tap while the screen was off. A double tap now turns the screen back on, and a single tap leaves it off.
- **70% master volume on a fresh install.** A fresh install starts at master volume 10 of 15, which Kiosk Satellite shows as 70%, the Echo Show 5 (2nd gen)'s level, since both have the same speaker.
- **The Echo Show 5 (1st gen) guide.** [docs/echo-show-5-1st-gen.md](docs/echo-show-5-1st-gen.md) covers installing, setting up and updating the Show, its button, volume, Bluetooth and device commands. Unlocking and Getting into TWRP have sections for it: unlocking with `amonet-checkers-v2.0.2.zip`, including the bootloader check before `fastbrick`.
- **Release checks for the Echo Show 5 (1st gen).** `make check` checks its hostname, button, audio settings, volume and boot animation. `make test` fails if it inherits another Show's device layer or another Show inherits its own.

### Fixed
- **The microphones read zeros after privacy ended with a short press.** The privacy circuit lets the microphones back on at any press of the button, but the kernel driver only reported presses of half a second or more. After a short press the sound driver kept the microphones off, so every recording read zeros until a reboot. The driver now reports the microphones back as a long press does, as on the Echo Show 8.
