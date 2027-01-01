# Echo Show 5 (2nd gen) changelog

All notable changes to the Echo Show 5 (2nd gen) (`cronos`) image are documented here. The [Echo Dot (2nd gen)](CHANGELOG-biscuit.md), [Echo Show 5 (1st gen)](CHANGELOG-checkers.md) and [Echo Show 8 (1st gen)](CHANGELOG-crown.md) have their own.

## Unreleased

### Added
- **Hidden Wi-Fi networks** ([#121](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/121)). `echo_service wifi connect --hidden '<ssid>' '<password>'` joins a network that does not broadcast its name. Before, the command saved the network but Android never found it.

## 2026.12.8 - 2026-12-29

### Fixed
- **Bluetooth LE iBeacon broadcasting and offloaded BLE scan filtering.** The Bluetooth stack was built with Android 11's `BLE_VND_INCLUDED` flag off, so `HCI_BLE_VENDOR_CAP` (`0xFD53`) was never queried and `isMultipleAdvertisementSupported()` always returned `false`. `BLE_VND_INCLUDED` and Bluetooth 5 advertising set count reporting are now enabled, exposing the controller's multi-advertising slots for iBeacon broadcasting in Kiosk Satellite as well as offloaded BLE scan filters and RPA offloading for the Bluetooth proxy.

## 2026.12.7 - 2026-12-25

### Fixed
- **pryond loads Pryon libraries with extra dependencies** ([kiosk-satellite#2146](https://github.com/jxlarrea/kiosk-satellite/issues/2146)). pryond loaded a fixed list of 14 helper libraries before `libpryon.so`, so a Pryon dump from a newer Fire OS build that also linked `libace_common.so` and `libacenna_client.so` reported `"available":true` in `pryond status` and then failed to load. pryond now reads each library's `DT_NEEDED` dependencies directly, reports any missing dependency in `pryond status`, loads every non-system dependency from `/data/pryon/lib` in order and writes load errors to logcat under `pryond`.

## 2026.12.6 - 2026-12-23

### Fixed
- **The Show never goes to sleep** ([kiosk-satellite#2108](https://github.com/jxlarrea/kiosk-satellite/issues/2108)). If Android put the Show to sleep with its screen off, the microphones delivered no audio afterward until the Show restarted. The image now holds a wake lock from boot, so Android can no longer put the Show to sleep. The screen still turns off as before.

## 2026.12.5 - 2026-12-20

### Fixed
- **The camera HAL no longer leaks memory each time the camera opens** ([#101](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/101)). Every time an app opens the camera, `cameraserver` requests a default capture template from MediaTek's camera HAL. The HAL allocates a 2.5 kB metadata block for the reply and never frees it, so `camerahalserver` grew on every camera open, such as each time the screensaver started with motion detection on. The same leak occurred when `cameraserver` queried the camera's static characteristics. The shim `camerahalserver` preloads now marks both metadata blocks as owned by their HIDL buffers so they are freed once the reply is sent.

## 2026.12.4 - 2026-12-17

### Added
- **Kiosk Satellite can hear another microphone** ([#98](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/98)). Kiosk Satellite always heard microphone 0, so a Show with a weak or broken microphone 0 heard poorly. `echo_service mic 1` switches it to microphone 1. `echo_service mic` shows which one it hears. The Show has microphones 0 and 1. The audio stays raw, only the microphone changes. The switch applies within a second without a restart and stays across restarts and updates.

## 2026.12.3 - 2026-12-06

### Added
- **`.local` names resolve over mDNS** ([#79](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/79)). Android 11 sent every lookup to the DNS servers, so `homeassistant.local` only resolved with a DNS record for it and Kiosk Satellite could not reach `http://homeassistant.local:8123`. The image now carries the mDNS lookup Android 13 added: Android asks the devices on the local network for a name that ends in `.local` and waits up to 2 seconds for an answer. If none comes, the lookup goes to the DNS servers as before. [Network](docs/echo-show-5.md#network) has the details and how to turn it off.

## 2026.12.2 - 2026-12-05

### Fixed
- **The Show no longer restarts with a kernel panic in the SPI driver** ([#78](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/78)). The microphones reach Android over SPI at about 290 interrupts a second. When a transfer timed out and its interrupt arrived late, the kernel's SPI driver read a message that was already gone and the Show restarted with the boot reason `kernel_panic`. It was reported on an Echo Show 8 (1st gen), which uses the same driver. The driver now ignores an interrupt that no transfer waits for and cleans up after a timed out transfer.
- **The microphones keep working after a failed SPI transfer.** The audio driver stopped reading the microphones at the first failed transfer and only started again when the stream was reopened. It now tries again and loses only that one frame.

## 2026.12.1 - 2026-12-03

### Fixed
- **A wake word no longer goes silent after many detections** ([#77](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/77)). Amazon's wake word engine stops a model's decoder when it reports too many detections and near misses in a short time, 12 in about half a minute. pryond ignored that, so the model heard nothing more until Voice Satellite was turned off and on, while the other models kept working. pryond now starts the decoder again within a fraction of a second. It also writes the engine's errors and every such restart to logcat under the `pryond` tag, where they were lost before.

## 2026.11.8 - 2026-11-30

### Fixed
- **No notification sound after a Kiosk Satellite update** ([#70](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/70)). Kiosk Satellite is the device owner and updates itself. After each update, Android posted an "App updated by your admin" notification on a high importance channel, which played the notification sound. Android no longer posts this notification when the device owner installs, updates or uninstalls an app.

### Changed
- **No charging sound.** The Show has no battery, so Android's charging sound is now off. A fresh install has it off, and EchoService turns it off once on a Show that is already set up. Settings > Sound turns it back on.

## 2026.11.7 - 2026-11-29

### Fixed
- **The nightly storage trim runs once a night** ([#69](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/69)). Since the trim was turned on, it ran every 10 seconds from 3 AM to 4 AM, about 360 times a night. After a trim, Android schedules the next one 10 seconds later during that hour and counts on the device no longer being idle to end the loop. The image had removed that condition so the trim could run at all. Android now schedules the next trim for 3 AM the following day. The repeated trims freed nothing and wrote nothing, so they did no harm to the storage.

### Changed
- **The guide explains Android's Private DNS** ([#63](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/63)). Android keeps Private DNS on Automatic. When the router hands out a public DNS server such as 8.8.8.8 next to the local one, Android sends every lookup to the public server. A Home Assistant name that only the local DNS server knows then resolves to its public address, where a login page or a proxy can keep voice answers from playing. The Network section now shows how to check which servers Android picked and how to turn Private DNS off.

## 2026.11.6 - 2026-11-27

### Changed
- **The unlocking guide no longer says to update Fire OS** ([#53](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/53)). A newer Fire OS build or bootloader can have the exploit patched and Fire OS cannot go back to an older version. The guide now says to keep the Show off Wi-Fi until it is unlocked and to check the XDA thread for the Fire OS versions the package supports.
- **The voice capture sources record the raw microphone** ([kiosk-satellite #1622](https://github.com/jxlarrea/kiosk-satellite/discussions/1622)). An app that recorded on Android's voice communication or voice recognition source got Amazon's VoIP or ASR pipeline instead of microphone 0. Kiosk Satellite could move to these sources while the privacy button was on and keep them after privacy turned off, so it heard Amazon's processed audio until its capture restarted. Android now opens both sources as a plain microphone capture, the raw microphone 0 that Kiosk Satellite records on.

## 2026.11.5 - 2026-11-13

### Changed
- **The nightly storage trim runs.** Android's storage maintenance, which trims `/data` and `/cache`, waited for the device to be idle and charging. An Echo is never idle that way and most report no charging battery, so the trim never ran. It now runs once a day at 3 AM. Regular trims tell the eMMC which blocks are free, which helps it spread wear.
- **No more error report every 30 minutes.** The kernel has no per-app network statistics, so Android's statistics poll failed every 30 minutes and on every network change and wrote an error report to storage each time. Android now reports empty statistics there. Data usage numbers were already empty on this kernel.
- **No lock sound.** With the lock screen off, Android still played its lock sound at every boot and each time the screen turned off. A fresh install now has the lock and unlock sounds off, and EchoService turns them off once on a Show that is already set up. Settings > Sound turns them back on.
- **The microphone dump and read-gap log work with processing off.** `persist.vendor.amznaec.dump` and `persist.vendor.amznaec.log` only worked while the image's echo canceller processed the microphones. With it off, as on a fresh install, the dump now gets the microphones as captured and the log reports the longest gap between the audio HAL's reads every 5 seconds. Neither changes what Kiosk Satellite hears.
- **The guide links the Echo Show 5 (1st gen).** [docs/echo-show-5.md](docs/echo-show-5.md) now says it is for the Echo Show 5 from 2021 and links the [Echo Show 5 (1st gen) guide](docs/echo-show-5-1st-gen.md).

## 2026.11.4 - 2026-11-09

### Added
- **pryond runs Amazon's wake word engine from files you install.** The image still includes none of Amazon's wake word files. If you put Pryon's libraries and models in `/data/pryon` yourself, pryond, a new service, runs them for Kiosk Satellite and reports whether the engine is available and which locales and models it has. Kiosk Satellite 2026.11.14 or newer then offers **Amazon** as a wake word engine again. `adb shell pryond status` prints what pryond found. Some models load a library from `/system/lib`, so the image links that path to `/data/pryon/lib`. pryond lets you say "stop" without the wake word by loading each model from its own copy of the keyword files in `/data/pryond`. Your files in `/data/pryon` stay as they are. See [Amazon's wake word engine](docs/echo-show-5.md#amazons-wake-word-engine).

## 2026.11.3 - 2026-11-07

### Removed
- **Amazon's wake word engine.** The image no longer includes Amazon's wake word engine (Pryon), its libraries or its models for Alexa, Echo, Computer, Amazon and Ziggy, to avoid potential issues with Amazon. Kiosk Satellite no longer offers **Amazon** as a wake word engine. If the Show listened with it, Kiosk Satellite listens with vsWakeWord after the update. Alexa stays, since vsWakeWord has it too. A wake word vsWakeWord does not have, such as Echo or Computer, changes to one it has, and Kiosk Satellite updates its wake word selects in Home Assistant to match.

### Changed
- **The guide warns that Bluetooth slows 2.4 GHz Wi-Fi** ([#42](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/42)). Bluetooth and 2.4 GHz Wi-Fi share one radio on the Show, so with Bluetooth on, Wi-Fi gets less airtime even with nothing paired. On 2.4 GHz that can slow voice audio to Home Assistant below real time. The Bluetooth section now says to join a 5 GHz network or turn Bluetooth off when it is not used. Joining Wi-Fi now recommends the 5 GHz network.

## 2026.11.2 - 2026-11-06

### Fixed
- **The 2.4 GHz check after a boot could miss the 5 GHz radio** ([#35](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/35)). A scan while connected can take more than 8 seconds, which was as long as EchoService waited for it. EchoService then lost the results of that scan and could leave the Show on 2.4 GHz. It now waits up to 15 seconds for each scan.
- **Wi-Fi almost stopped working near a Hotspot 2.0 network** ([#38](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/38)). After a scan, Android asked every nearby Hotspot 2.0 network for details, such as `xfinitywifi`, even with no Passpoint profile saved. That query takes the Wi-Fi radio off its channel and the Show's Wi-Fi driver then lost most traffic until Wi-Fi reconnected. The scan after a boot added in 2026.11.1 made this happen on Shows connected at 2.4 GHz. Android now sends the query only when a Passpoint profile is saved.

## 2026.11.1 - 2026-11-05

### Changed
- **The guide shows how to turn Bluetooth off and back on.** `echo_service bt off` and `bt on` were only in the list of device commands. The Bluetooth section now has them and says Kiosk Satellite's Bluetooth proxy for Home Assistant needs Bluetooth on.

### Fixed
- **The Show stayed on 2.4 GHz after a boot** ([#35](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/35)). Android's first scan after a boot can miss a radio, and Android does not look again while connected, so when Android joined the 2.4 GHz radio of a network with 5 GHz, the Show stayed there until the next disconnect. About 30 seconds after the first connection of a boot, EchoService now scans once and reconnects if Android would pick the network's 5 GHz radio.
- **Joining a WPA3-only network with `echo_service`** ([#36](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/36)). `echo_service wifi connect` saved every network with a password as WPA2, so it could not join a network that only offers WPA3, and running it on a network saved as WPA3 turned that network into WPA2. It now scans for the network first and saves it as WPA3 when it only offers WPA3. A network in WPA2/WPA3 transition mode stays on WPA2. The Echo Dot's Wi-Fi cannot do WPA3, so `biscuit_service` does not change.

## 2026.10.7 - 2026-10-31

### Added
- **Privacy timeout** ([#30](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/30)). `echo_service privacy on` turns privacy on from adb. `echo_service privacy timeout <seconds>` has EchoService turn privacy back on once the microphones have been on that long, so the microphones stay off unless someone just pressed the button. The privacy chip's driver only lets software turn privacy on, so only the button turns the microphones back on.

### Changed
- **Updating from amonet 1 installs the amonet package from TWRP** ([#29](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/29)). Unlocking said to run `fastbrick` again on a Show unlocked with amonet 1, but `fastbrick` does not run on a Show that is already unlocked. It now says to install R0rt1z2's amonet package from TWRP, as the XDA thread does. When `fastbrick` says the bootloader is already unlocked, Unlocking now says to check the TWRP version instead of taking the Show as on amonet 2. The links to the XDA thread now point at R0rt1z2's unlock thread for the Echo Show 5 (2nd gen), which has the amonet package, instead of the LineageOS thread.
- **Unlocking shows each device in its own collapsible section.** Each section opens from the device's name, so the page shows only the steps for your device.
- **Updates from your own server** ([kiosk-satellite#1229](https://github.com/jxlarrea/kiosk-satellite/discussions/1229)). A new guide covers updating an Echo on a network without Internet access from a folder on your own web server, such as a NAS. It has a script that mirrors the newest releases and the adb command that points the Echo at the folder.
- **The kernel version names the release.** It said `4.9.337-g3e46726afcbe-dirty`, with a build number that counted every kernel build on the build machine. It now says `4.9.337-kiosksatellite-cronos-<release>`, such as `4.9.337-kiosksatellite-cronos-2026.10.7`, with build `#1`.
- **Android's build string names the release.** Its build number was `eng.<user>.<date>`, as in `lineage_cronos-userdebug 11 RQ3A.211001.001 eng.builde.20261030.161037 test-keys`. It is now the release, as in `lineage_cronos-userdebug 11 RQ3A.211001.001 2026.10.7 test-keys`. The build fingerprint has the release too.
- **Joining a Wi-Fi network with a `!` in its name or password.** The guide's `wifi connect` command failed with `event not found` for a name like `FRITZ!Box 7590`, since bash and zsh read a `!` inside double quotes as a history command before the command reaches the Show. The guide now names `!` and `$` among the characters to type in a shell on the Show instead.

### Fixed
- **Kiosk Satellite gets a raw microphone.** The image ran its own echo canceller and pattern removal on the microphones with 20 dB of gain, and Android's noise suppression setting started on, which sends every MIC recording through Amazon's VoIP pipeline. Each of them changes the echo as it adapts, so Kiosk Satellite's own echo canceller, which needs a fixed echo path, never settled. Kiosk Satellite now gets microphone 0 as captured. `persist.vendor.amznaec.enable 1` brings the image's echo canceller back.

## 2026.10.6 - 2026-10-30

### Fixed
- **The Echo stopped rejoining a Wi-Fi network without Internet access** ([kiosk-satellite#1009](https://github.com/jxlarrea/kiosk-satellite/discussions/1009)). When a network the Echo was connected to by hand failed Android's Internet check, Android turned auto-join off for that network for good, while the Echo stayed connected. After the next restart or Wi-Fi drop the Echo never rejoined, which hit Echos on a VLAN that only reaches Home Assistant. Android now keeps auto-join on for such a network. A network a previous release disabled this way is enabled again when the update starts. This fix applies to every Echo.

### Changed
- **What to do when the first-boot download of Kiosk Satellite fails** ([#28](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/28)). The Echo Show 5 guide now says to restart the Show or to install the APK from the computer and restart.

## 2026.10.5 - 2026-10-30

### Added
- **Double tap to wake** ([#25](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/25)). Android offered a Double tap to wake setting, but it did nothing. The touch chip kept scanning while the screen was off, but the touch driver dropped the first touch and then stopped listening until the screen came back on. The driver now turns the screen on when two touches start within 400 ms of each other. No other touch reaches Android while the screen is off. Android's Double tap to wake setting turns it on and off. It is on by default.

### Fixed
- **GApps and Magisk survived an install of this image** ([#27](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/27)). LineageOS runs its backup tool in every zip it builds for testing, which the Echo images are. It saves what `/system/addon.d` lists before the zip writes the system partition and puts it back after. Moving from another image with GApps or Magisk, such as R0rt1z2's, kept them, even with the data wiped. An account GApps added could then keep Kiosk Satellite from becoming the device owner. EchoService only takes an update from the device owner. The zip no longer runs the backup tool, so an install writes exactly this image. `make check` fails a zip that runs it. This fix applies to every Echo. The Echo Show 5 guide says what carries over from R0rt1z2's image and how to check that Kiosk Satellite is the device owner when an update does nothing.
- **Apps crashed when a filled-in text field became visible** ([#24](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/24)). The image leaves out Android's autofill service to save memory, but Android's autofill code still called it when a text field that already had text and no focus came into view. The app crashed with a NullPointerException, for example YouTube Morphe on saving its settings to a file. Android now skips autofill when the service is not there. This fix applies to every Echo.
- **The device in a release zip's `release.prop`.** It read `ro.product.device=None` on every Echo Show release. Android 11 keeps `ro.product.device` out of the system `build.prop`, which the release step read it from. It now reads `ro.product.system.device`. Nothing used the line, since EchoService checks the device in the zip's metadata, so updates were never affected. `make check` now fails a release zip that names another device.

### Changed
- **One changelog for each device.** `CHANGELOG.md` is now `CHANGELOG-biscuit.md`, `CHANGELOG-cronos.md` and `CHANGELOG-crown.md`, with release headings such as `## 2026.10.15 - 2026-10-29`. A build takes its release from its own device's changelog, so an Unreleased section for one Echo never touches another's builds.
- **Setting the time server.** The Echo Show 5 guide has a new Time section. It covers using your own NTP server instead of `time.android.com` and changing the time zone later with `echo_service time zone`. Android 11 ignores an NTP server the router hands out over DHCP ([#25](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/25)).
- **Builds leave the rest of the host usable.** A build used to take every CPU and stall the whole host until it finished. The build container now gets half the CPUs at the lowest priority and half the memory without swap, with one job for every 5 GB. metalava, which takes several GB a run, runs at most two at a time with 20 GB. `BUILD_CPUS`, `BUILD_MEMORY`, `BUILD_JOBS` and `BUILD_HIGHMEM_JOBS` change the limits. [Building](docs/building.md) covers them.

## 2026.10.4 - 2026-10-29

### Fixed
- **The camera HAL ran the Show 5 out of memory when the camera stayed open** ([kiosk-satellite#1209](https://github.com/jxlarrea/kiosk-satellite/issues/1209)). MediaTek's camera HAL was built for Android 9. For every frame it creates two objects that Android 11 no longer frees completely, so `camerahalserver` grew by about 35 bytes a frame and logged six lines a frame while the camera was open. With Kiosk Satellite's motion detection on, that came to up to 3 MB an hour. After about 10 days the swap filled and the low memory killer started closing apps, Kiosk Satellite included. The shim the camera HAL loads now frees those objects as Android 9 did, and its memory stays flat.
- **Music could sound tinny and warble while Kiosk Satellite listened** ([#20](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/20)). Amazon's audio driver moves playback onto its call path whenever a microphone capture starts. That path is made for calls: it filters out the bass and turns playback down while it hears the microphones. The audio HAL only took playback back off it for the microphone captures it reroutes itself. With Capture mode set to Voice communication in Kiosk Satellite, or after Kiosk Satellite fell back to that source by itself, music stayed on the call path for as long as the microphones were open. Playback now leaves the call path at the start of every capture unless Android is in a call.

## 2026.10.3 - 2026-10-27

### Fixed
- **A system update from TWRP 3.2.3 could leave the Show in a boot loop** ([#13](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/13)). The image needs amonet 2 and its TWRP 3.7.0_9-0, but an update runs in whatever TWRP the Show has. On a Show still on amonet 1 and its TWRP 3.2.3, the update left the system half written. The update step in TWRP now checks the TWRP version first. With anything other than 3.7.0_9-0 it writes nothing and starts Android again, and EchoService reports why in Home Assistant and Kiosk Satellite. This applies to updates from this release on.
- **Camera streams and videos in High profile H.264 fell back to software decoding** ([#15](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/15)). MediaTek's hardware decoder told Android it handles High profile only at its lowest level, although it decodes High up to level 4.1 at 1080p at about 150 frames a second. Its size limit also read as at most 1088 pixels high, which ruled out portrait video. Kiosk Satellite's WebView and players such as ExoPlayer then used Android's software decoder, which is about four times slower on the Show and stalled camera streams. Android now lists High profile up to the same level as Main for this decoder and accepts portrait video up to 1080x1920, so these streams play on the hardware decoder.

## 2026.10.2 - 2026-10-27

### Fixed
- **Streaming stalled on Wi-Fi networks with several access points.** Android 11 looks for a better access point after every scan while a connection carries little traffic. The Echos' Wi-Fi drivers report no traffic at all. On a mesh network Android moved an Echo Show 8 between access points every 20 seconds, even in the middle of a voice conversation. Each move stalled audio and dropped Home Assistant. Android also ranked access points by a throughput estimate that these drivers get wrong, so it picked a weak mesh node over the router next to it. Android now keeps the access point it connected to and picks one by signal strength, preferring a 5 GHz network down to -50 dBm. This applies to every Echo. On the Echo Show 5, a scan while connected stalled the link in bursts of up to half a second, and the Echo Show 5 guide now describes the fix.

### Changed
- **The Kiosk Satellite boot animation and a plain wallpaper.** The Kiosk Satellite mark is the boot animation instead of LineageOS's. Its four bars bounce while Android boots, then settle and the house fades in around them. `scripts/make-bootanimation.py` makes it from the mark for each Show's screen. A fresh install gets a plain #444444 wallpaper. A Show still on the default wallpaper gets it with the update.
- **`echo_service button press`** sets the Echo Show 8's button layout: a short press turns the screen on and off and Android does nothing on a hold.
- **`echo_service status` reads the CPU's temperature sensor.** It read the first thermal zone, which is a virtual one that reads below zero on the Echo Show 8.

## 2026.10.1 - 2026-10-26

### Added
- **Echo Show 5 (2nd gen) on LineageOS 18.1.** The repository builds R0rt1z2's amazon-oss `cronos` tree with the Kiosk Satellite Edition layer on top. The screen, camera and Bluetooth work as they do in amazon-oss. The model reads Echo Show 5 2nd Gen (KS), and the Show names itself `echo-show-5-ks` and the end of its serial on the network.
- **Shared storage for Kiosk Satellite.** The Shows keep shared storage on sdcardfs instead of FUSE to save memory. Android 11 only lets an app into shared storage there with the legacy storage permission, which apps that target Android 11 or later never get. An app with all files access, as ks-install gives Kiosk Satellite, now sees all of shared storage, so its File Manager works (`patches/common/frameworks/base`).
- **EchoService on the Echo Shows.** `echo_service` sets a Show up from adb: Wi-Fi, Bluetooth, the time and time zone from the computer it runs on, adb over Wi-Fi, adb root, the lock screen, the language, the screen, the volumes, the network name, Kiosk Satellite, system updates and a log bundle to attach to an issue. It takes the place of BiscuitService, which stays on the Echo Dot. Kiosk Satellite reaches its system updates through the same calls.
- **Nothing to tap through on a fresh Show.** There is no setup wizard and no lock screen. adb works over USB from the first boot, so a computer only has to be allowed on the screen once. Allowed computers do not expire. Android's full screen tip is marked as seen. Once the Show is online, ks-install installs Kiosk Satellite as on the Dot and gives it device owner and every permission it needs before anything starts it. Kiosk Satellite 2026.10.41 and later then make themselves the home screen on its first run, so the kiosk is what comes back when anything else takes the screen. Android 11 takes the microphone from an app that is not in front, so Voice Satellite needs this. The launcher stays as Kiosk Satellite's fallback.
- **The real Wi-Fi MAC address in Home Assistant.** The image keeps per-network MAC randomization off, so the Echo Shows join every network with their factory address. Kiosk Satellite 2026.10.41 and later turn on Use real Wi-Fi MAC address on a fresh install, so its ESPHome device links with the one Home Assistant's network integrations already track.
- **System updates on the Echo Shows.** EchoService installs a release through TWRP as BiscuitService does on the Dot, in the Show's one slot. A Show's zip is larger than its cache partition, so it downloads to `/data`. If an install fails while it writes system, the Show stays in TWRP instead of starting a system that may not boot.
- **Leaner Echo Shows.** The image leaves out what a kiosk never uses: telephony, LineageOS's updater, AudioFX, print, backup, the secure element, the wallet and the apps for calendar, contacts, the clock, music, the gallery, the calculator, the browser, the camera and the recorder. SystemUI, WebView, Settings, the keyboard, the launcher and the file picker stay. The kernel's emergency reserve is 8 MB instead of 16 MB, which leaves a 1 GB Show about 30 MB more available. As on the Echo Dot, Android keeps one idle app in memory instead of up to 32, shared storage runs on sdcardfs instead of FUSE, Java heaps keep less free space and the metrics, incident, storage statistics and credential services, the notification assistant, autofill, backup and system tracing are left out.
- **The button keeps the screen and privacy apart.** The Echo Shows' power button is also their privacy button: the privacy chip turns privacy on and off on any press shorter than about 3 seconds, whatever Android does, so turning the screen off or on with it also turned privacy on or off. Now a short press only does privacy and holding the button for 3 seconds turns the screen on and off, as on Fire OS. `echo_service button menu` brings back Android's short press and power menu, and `echo_service privacy` says whether privacy is on.
- **Bluetooth both ways.** `echo_service bt pair` lets phones play to a Show as a Bluetooth speaker. `echo_service bt connect [name]` plays the Show's audio through Bluetooth headphones or a speaker instead. Android 11 runs one A2DP role at a time, so EchoService switches between them as BiscuitService does on the Echo Dot and keeps the last one across reboots. Kiosk Satellite's Bluetooth proxy keeps scanning in both.
- **Settings opens a paired phone's details.** A phone that asked for phone book or message access made Settings crash on its Bluetooth details, since the Shows leave those profiles out, so it could not be forgotten either. Settings now skips the profiles the image does not have (`patches/common/packages/apps/Settings`).
- **No Bluetooth error at boot.** The Shows leave out the contacts and telephony providers, which Bluetooth's phone book profile needed, so Bluetooth crashed at every boot and Android said it stopped responding. The image now turns off the Bluetooth profiles a kiosk has nothing for: phone book and message access, file transfer, tethering and acting as a keyboard. Audio both ways, AVRCP, the Bluetooth proxy's GATT and Bluetooth keyboards and remotes stay.
- **No Trust notifications.** LineageOS's Trust posted "Discover Trust" at every boot until someone opened its screen. Dismissing it did not count. After that it warned that SELinux is not enforcing and that the build is signed with public keys, which is true of every Echo image. A fresh Show now starts with Trust's introduction seen and its warnings off, from defaults the image sets in LineageOS's settings provider (`patches/common/lineage-sdk`). EchoService does the same on a Show set up before. Settings > Trust turns the warnings back on.
- **No clock on a sleeping screen.** LineageOS's ambient display showed a clock while the screen was off. A sleeping Show's screen now stays dark. `echo_service screen ambient on` brings the clock back.
- **The wake word over music on the Echo Show 5.** The microphones' FPGA also sends a copy of the speaker signal, which nothing used. The audio HAL now cleans the microphone with it before Android gets it: Speex's linear echo canceller below 1 kHz, and above it the Echo Dot's speaker removal across the two microphones, which also takes out the speaker's distortion a linear canceller cannot model, followed by 20 dB of gain. Amazon's own front end, which normalized the voice for Amazon's wake word engine and fought this canceller, is passed through. With music at 55%, vsWakeWord heard the wake word 10 times out of 10, against 3 with the stock audio path, and 9 times out of 10 at 75%. A fresh Show starts at 70% media volume (10 of 15), with Kiosk Satellite's media player and assistant volumes at their default 100. The canceller started from the one written for the Echo Show 8 in lineageos-echo-show and now reads the Echo Show 5's four channel stream too.
- **Amazon's wake words on the Echo Shows.** The image includes Amazon's wake word engine with the same models for Alexa, Echo, Computer, Amazon and Ziggy as the Echo Dot image. `biscuit-pryond` and the files from the Echo Dot's Fire OS 6.5.7.4 and DAVS now go to every Echo, since they all share the MT8163's 32-bit userspace. The Echo Shows set `ro.echo.pryon`. Kiosk Satellite 2026.10.41 and later offer it on a Show. `make check` fails an image without the engine.
- **`echo_mic_test`** prints the level of each channel of the microphone stream and can save it, to find a weak microphone.
- **The screen stays on.** The screen timeout defaults to never, so only Kiosk Satellite decides when the screen dims or sleeps. `echo_service screen timeout` changes it.

### Changed
- **Clean release builds.** `CLEAN=1 make <device>` empties the device's output folder before the build, since the build never deletes what an image stopped installing and the zip packs the whole folder. Release builds use it.
- **One layer for every Echo and one for the Echo Shows.** `common/config/common.mk` holds what every Echo gets and `common/config/show.mk` what only the Echo Shows get.
- **An Unreleased heading for one device.** A `## <device> Unreleased` heading marks only that device's builds as `-dev`, so work on one Echo no longer changes another Echo's release version.
