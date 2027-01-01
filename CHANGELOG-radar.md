# Echo (2nd gen) changelog

All notable changes to the Echo (2nd gen) (`radar`) image are documented here. The [Echo Dot (2nd gen)](CHANGELOG-biscuit.md), [Echo Dot (3rd gen)](CHANGELOG-donut.md), [Echo Show 5 (1st gen)](CHANGELOG-checkers.md), [Echo Show 5 (2nd gen)](CHANGELOG-cronos.md), [Echo Show 8 (1st gen)](CHANGELOG-crown.md) and [Echo Show 8 (2nd gen)](CHANGELOG-athena.md) have their own.

## Unreleased

### Added
- **Hidden Wi-Fi networks** ([#121](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/121)). `biscuit_service wifi connect --hidden '<ssid>' '<password>'` joins a network that does not broadcast its name. Before, the command saved the network but Android never found it.

### Fixed
- **The light level no longer drops to 0 lx every 5 minutes** ([#124](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/124)). The Echo shares the Echo Dot (2nd gen)'s kernel, which supports two light sensors. The driver of one of them, the TSL2584, recalibrates it every 311 seconds and reported 0 lx for the 0.7 seconds the next reading takes. Home Assistant showed the 0 for about 2 seconds, which restarted any automation that waits for the light to stay above a level. The driver now keeps the last reading until the next one is ready.

## 2026.12.3 - 2026-12-29

### Fixed
- **Bluetooth LE iBeacon broadcasting and offloaded BLE scan filtering.** The Bluetooth stack was built with Android 11's `BLE_VND_INCLUDED` flag off, so `HCI_BLE_VENDOR_CAP` (`0xFD53`) was never queried and `isMultipleAdvertisementSupported()` always returned `false`. `BLE_VND_INCLUDED` and Bluetooth 5 advertising set count reporting are now enabled, exposing the controller's multi-advertising slots for iBeacon broadcasting in Kiosk Satellite as well as offloaded BLE scan filters and RPA offloading for the Bluetooth proxy.

## 2026.12.2 - 2026-12-25

### Added
- **360-degree 7-microphone beamforming compatible with software echo cancellation.** `audio.primary.biscuit` now reads all seven microphones directly at 16 kHz, trims them with the factory `/proc/idme/miccal.0..6` calibration and runs a stateful `7 x 64`-tap superdirective MVDR beamformer. Automatic voice tracking (`persist.biscuit.beamforming=1`, default) rests on a phase-aligned 360-degree omnidirectional beam (averaging all seven capsules below 1.4 kHz and blending into center microphone 6 above 2.8 kHz), probes eight horizontal beams spaced every 45 degrees with ARM NEON at constant CPU timing and crossfades over 10 ms to the clearest voice beam. Steering freezes during active speaker output and the echo-canceller tail so short wake chimes hold the talker's beam and sustained playback locks onto the 360-degree omnidirectional beam for Kiosk Satellite's echo canceller. Fixed superdirective (`2`), delay-and-sum (`3`), omnidirectional (`4`) and single raw microphone (`0` via `persist.biscuit.mic`) modes remain selectable with `persist.biscuit.beam_angle`. See [Voice](docs/echo-2nd-gen.md#voice).

### Fixed
- **pryond loads Pryon libraries with extra dependencies** ([kiosk-satellite#2146](https://github.com/jxlarrea/kiosk-satellite/issues/2146)). pryond loaded a fixed list of 14 helper libraries before `libpryon.so`, so a Pryon dump from a newer Fire OS build that also linked `libace_common.so` and `libacenna_client.so` reported `"available":true` in `pryond status` and then failed to load. pryond now reads each library's `DT_NEEDED` dependencies directly, reports any missing dependency in `pryond status`, loads every non-system dependency from `/data/pryon/lib` in order and writes load errors to logcat under `pryond`.

## 2026.12.1 - 2026-12-24

### Added
- **The Echo (2nd gen) image** ([#14](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/14)). The Echo (2nd gen) is the Echo Dot (2nd gen)'s board in a bigger case with a woofer and a tweeter, so its image builds from the Dot's device tree and kernel and carries the same Kiosk Satellite Edition layer.
- **Both speaker drivers play.** The Echo Dot (2nd gen) image left the tweeter silent on an Echo, which made it sound muffled. The audio HAL now sends the high frequencies to the tweeter and the rest to the woofer, with a crossover at 3.3 kHz.
- **Speaker correction.** Filters ahead of the crossover even out the speaker: a cut at 2.2 kHz, a broad lift at 3.7 kHz and a cut at 8.9 kHz, fitted to sweeps recorded 30 cm and 1 m from the Echo. Three more were set by ear: a low shelf with 4 dB of bass at 100 Hz, 1 dB at 300 Hz and 2 dB at 3 kHz. The bass shelf follows the level: quiet bass gets all of it and loud bass none, because at full volume a fixed lift only added distortion. `persist.biscuit.spk_bass_limit_db` sets where it fades out. `persist.biscuit.spk_correction` replaces these filters with a list of its own and `0` turns them off. `persist.biscuit.spk_xover_hz`, `persist.biscuit.spk_tweeter_db` and `persist.biscuit.spk_tweeter_invert` change the crossover. A new value applies within a second, also while music plays.
- **Its own network name.** A fresh install names the Echo `echo-gen-2-ks-` and the end of its serial. An Echo that ran the Echo Dot (2nd gen) image gets the new name too, unless its name was changed by hand.
- **Its own Bluetooth name.** Phones see a freshly installed Echo as **Echo (2nd gen)**.
- **The Wi-Fi country can be set.** `biscuit_service wifi country` works as on the Echo Dot (2nd gen).
