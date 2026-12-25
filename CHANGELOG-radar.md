# Echo (2nd gen) changelog

All notable changes to the Echo (2nd gen) (`radar`) image are documented here. The [Echo Dot (2nd gen)](CHANGELOG-biscuit.md), [Echo Dot (3rd gen)](CHANGELOG-donut.md), [Echo Show 5 (1st gen)](CHANGELOG-checkers.md), [Echo Show 5 (2nd gen)](CHANGELOG-cronos.md), [Echo Show 8 (1st gen)](CHANGELOG-crown.md) and [Echo Show 8 (2nd gen)](CHANGELOG-athena.md) have their own.

## Unreleased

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
