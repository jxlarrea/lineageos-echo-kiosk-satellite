# Echo Dot (5th gen)

A LineageOS 18.1 (Android 11) image for the 5th generation Echo Dot (`cannoli`), tuned to run [Kiosk Satellite](https://github.com/jxlarrea/kiosk-satellite) as a voice satellite, intercom and speaker for Home Assistant. The Dot has no screen, so the image leaves out everything that draws one and runs Kiosk Satellite headless.

It is [jxlarrea](https://github.com/jxlarrea)'s own port, with its own device tree and a kernel built from Amazon's Fire OS 6.5.7.5 source release (Linux 5.4.86).

> [!CAUTION]
> The image is only for the Echo Dot (5th gen) without a clock display, model C2N6L4, codename `cannoli`. Check the model number on the bottom of the Dot before you open it.

## What the image does

- **360-degree 3-microphone beamforming compatible with software echo cancellation.** The audio HAL calibrates all three top microphones from `/proc/idme/miccal` and tracks voices around the full 360-degree horizontal plane across eight superdirective MVDR beams spaced every 45 degrees before decimating from 96 kHz to 16 kHz. While the speaker plays audio, beam steering freezes so Kiosk Satellite's echo canceller tracks a fixed speaker-to-microphone path. See [Voice](#voice) and [Volume](#volume).
- **Its own audio driver layer, equalized for the speaker.** The image drives the TAS2764 or MAX98396 speaker amplifier and the TLV320ADC5140 or AK5704 microphone converter with an audio HAL written for this Dot. It uses none of Fire OS's audio libraries, decimates the 96 kHz microphone stream to 16 kHz through a steep anti-aliasing filter and shapes the 44 mm speaker's response with linear time-invariant filters so Kiosk Satellite's echo canceller tracks playback cleanly. See [Speaker](#speaker).
- **Single-slot SquashFS and UBIFS storage layout.** The Dot has 512 MB of raw SLC NAND flash. The image compresses `/system` with XZ SquashFS in `system_a`, leaves headless TWRP untouched in slot B (`boot_b` and `uboot_b`) and merges `system_b` into compressed UBIFS `/data` so Kiosk Satellite and its data fit comfortably.
- **Kiosk Satellite on first boot and in-place app updates.** Once the Dot is on Wi-Fi, the latest Kiosk Satellite release is downloaded into RAM, installed, given every permission it needs and made the device owner. Self-updates stage in `/mnt/vendor/ks-updates` in RAM (empty at rest) so update downloads do not compete with `/data` flash space.
- **In-RAM system updates.** BiscuitService finds new releases of this image and hands the download, signature check and flash to a low-RAM updater that stops Android userspace while keeping Wi-Fi connected, verifies the release in `/mnt/vendor/biscuit-ota` and flashes `system_a` and `boot_a` from PID 1 without touching TWRP in slot B. Kiosk Satellite shows updates in its remote admin and as a **Firmware** update in Home Assistant.
- **Functional buttons.** BiscuitService sends Action button presses to Kiosk Satellite as a broadcast, with no accessibility service. Kiosk Satellite can take over the volume buttons for a Music Assistant group or a player it follows.
- **A privacy button that cuts the microphones.** The button is a hardware switch. BiscuitService follows it, so Kiosk Satellite always shows the real state. See [Privacy button](#privacy-button).
- **Functional light ring.** The image plays Kiosk Satellite's animations on the 12-LED LP5036 light ring and returns to them after the volume overlay.
- **A light sensor.** Kiosk Satellite gets the room's light level in lux from the TSL2540 ambient light sensor.
- **Steady Wi-Fi.** Android keeps the access point it joined instead of moving between mesh nodes or scanning while connected, with Wi-Fi power saving off. See [Network](#network).

## Before you start

- **An unlocked Dot with TWRP in slot B.** The image needs the unlock in [Unlocking the Echo Dot (5th gen)](unlocking.md#echo-dot-5th-gen) and its TWRP 3.7.0_9-0 in slot B. [Getting into TWRP](twrp.md#echo-dot-5th-gen) covers starting TWRP.
- **adb** on your computer and a USB connection to the Dot. The Dot has no USB data port on the outside, so this is the connection the unlock leaves you with.
- **Your Wi-Fi name and password.**

## Installing

1. Download the `.zip` file of the newest [Echo Dot (5th gen) release](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/releases?q=cannoli), the release titled **Echo Dot (5th gen)** with the highest version.
2. Start TWRP in slot B. [Getting into TWRP](twrp.md#echo-dot-5th-gen) covers booting slot B from Fire OS or from the unlock tool. Run `adb devices -l` until it lists the Dot as `recovery`, then check the TWRP version:

   ```sh
   adb shell getprop ro.twrp.version
   ```

   It must print `3.7.0_9-0`. If it prints anything else, stop here.

3. Copy the zip to `/tmp` in TWRP and run its installer. TWRP on this Dot does not list `/system_root` in its mount table, so `twrp install` stops before running the zip's `update-binary`. Running `update-binary` directly resizes the UBI volumes, merges `system_b` into `userdata`, writes and verifies `system_a` and `boot_a` and sets slot A active. Replace `<image>.zip` with the file you downloaded:

   ```sh
   adb shell mount -o remount,size=320M /tmp
   adb push <image>.zip /tmp/update.zip
   adb shell "unzip -p /tmp/update.zip META-INF/com/google/android/update-binary >/tmp/update-binary && chmod 755 /tmp/update-binary && /tmp/update-binary 3 1 /tmp/update.zip"
   ```

   Wait until it prints `Done.` with no errors. If it prints an error, stop here and do not reboot. TWRP in slot B is untouched. Otherwise reboot into slot A:

   ```sh
   adb reboot
   ```

4. Check that it boots. The first boot formats `/data`, `/cache` and `/persist` as UBIFS and takes about a minute. It has booted once this prints `1`:

   ```sh
   adb shell getprop sys.boot_completed
   ```

## After installing

1. **Join Wi-Fi.** The second command shows the Dot's IP address:

   ```sh
   adb shell "biscuit_service wifi connect '<ssid>' '<password>'"
   adb shell ip -4 addr show wlan0
   ```

   Keep the double quotes around the whole command. Without them, `adb shell` splits a Wi-Fi name or password with spaces into separate words before it reaches the Dot.

   If the name or password has a `!`, a `$`, a single quote, a backslash or other characters your computer's shell treats specially, run the command from a shell on the Dot instead. On the Dot, only the single quotes around each value matter:

   ```sh
   adb shell
   biscuit_service wifi connect '<ssid>' '<password>'
   exit
   ```

   If the password itself has a single quote, end the quoted part, add `\'` and start it again: `'it'\''s a password'`. If the connection still fails, `adb logcat -d -s BiscuitService wpa_supplicant` shows why.

   If your network does not broadcast its name, add `--hidden` before the name:

   ```sh
   adb shell "biscuit_service wifi connect --hidden '<ssid>' '<password>'"
   ```

2. **Wait for Kiosk Satellite.** Once the Dot is on Wi-Fi, Kiosk Satellite is downloaded into RAM and installed automatically. Follow the progress with:

   ```sh
   adb logcat -s ks-install
   ```

   It prints `downloading`, `installed Kiosk Satellite` and `Kiosk Satellite is the device owner`. This takes a couple of minutes.

3. **Set up Kiosk Satellite.** Open `http://<dot ip>:2324` in a browser. In the setup wizard, set an admin password, your Home Assistant connection and the wake word. Then add the Dot in Home Assistant under **Settings > Devices & services**, where Home Assistant lists it as discovered.

Android reports the Dot as an **Echo Dot 5th Gen (KS)**.

## Updating

BiscuitService installs new releases of this image. Home Assistant shows a new release on the Dot's **Firmware** update entity. Kiosk Satellite shows it under **About > System** in its remote admin and on the Overview. Install it from either place.

When an update starts, `cannoli-ota-apply` stops Android userspace and zram swap while keeping `wpa_supplicant` and `netd` connected, downloads the release into `/mnt/vendor/biscuit-ota` in RAM and checks it against GitHub's checksum and the release signature. Then it reboots into PID 1's RAM flasher, writes and verifies `system_a` and `boot_a` and restarts into Android. The install takes the Dot offline for a couple of minutes. Kiosk Satellite and its settings stay on `/data` while TWRP in slot B is never touched.

BiscuitService checks for a new release a minute after every boot. Kiosk Satellite asks it to check again twice a day. [Updates from your own server](offline-updates.md) covers a Dot on a network without Internet access. [Device commands](#device-commands) covers the same from adb.

> [!IMPORTANT]
> If you installed `2026.12.1`, `2026.12.2` or `2026.12.3` from Fire OS and an update fails with `cannot create /cache/biscuit-ota`, `/cache` failed to format on first boot. Mount a temporary RAM folder on `/cache` over adb, then start the update again from Kiosk Satellite, Home Assistant or `adb shell biscuit_service update install`:
>
> ```sh
> adb shell biscuit_service adb root on
> adb root
> adb shell "mount -t tmpfs -o size=16m,mode=0770,uid=1000,gid=2001 tmpfs /cache"
> adb unroot
> adb shell biscuit_service adb root off
> ```
>
> Installing `2026.12.5` or newer clears and reformats the `cache` volume automatically, so future updates work without adb.

## Settings

### Volume

Leave Kiosk Satellite's equalizer off on the Dot. The image already corrects the speaker and lifts the bass, so an equalizer on top adds to both. See [Speaker](#speaker).

To set the Dot's master volume from adb, from 0 to 15:

```sh
adb shell biscuit_service volume set 15
```

### Speaker

The audio HAL mixes stereo to mono so neither channel is lost on the single speaker, filters out deep sub-bass below 68 Hz that the 44 mm cone cannot radiate and shapes the response with six fixed linear filters fitted to a 30 cm on-axis sweep of the Dot:

| Filter | What it does |
| --- | --- |
| Low shelf at 175 Hz, +5.5 dB | Warmth below 200 Hz where the sealed enclosure rolls off |
| 620 Hz, +4.4 dB | Fills the lower-midrange valley from 400 to 950 Hz |
| 1.62 kHz, -2.8 dB | Smooths the lower shoulder of the upper-midrange rise |
| 3.16 kHz, -12 dB | Takes out the broad cone breakup peak that makes the speaker sound tinny and harsh |
| 5.7 kHz, +4.5 dB | Restores treble softened by the fabric shell |
| 8.72 kHz, -7.7 dB | Cuts the narrow metallic dome breakup peak |

Whatever boost the filters add, the HAL takes out of the digital samples as headroom while keeping the TAS2764 or MAX98396 output stage at Fire OS's 12 V supply ceiling, so full-scale chimes and loud music never clip the amplifier at full volume. Every filter stays strictly linear and time-invariant without per-beat gain modulation, so Kiosk Satellite's echo canceller models the speaker path accurately during bass-heavy music.

To use filters of your own, list up to eight as `frequency:gain:Q`, separated by commas. An `l` or an `h` in front of the frequency makes a filter a low or a high shelf. The gain goes from -12 to 12 dB and Q from 0.3 to 10. The first command sets the image's own filters as a list to start from. The second turns all filters off and the third goes back to the image's own:

```sh
adb shell setprop persist.cannoli.spk_correction "l175:5.5:0.7071,620:4.4:0.7,1620:-2.8:1.3,3160:-12:1.7,5700:4.5:2.1,8720:-7.7:3.9"
adb shell setprop persist.cannoli.spk_correction 0
adb shell "setprop persist.cannoli.spk_correction ''"
```

`persist.cannoli.spk_hpf_hz` changes the sub-bass high-pass corner in Hz from 20 to 400 (68 unless set, `0` turns it off) and `persist.cannoli.spk_gain_db` shifts the hardware amplifier gain from -12 to 4 dB (0 unless set). Positive `persist.cannoli.spk_gain_db` values push the amplifier past its 12 V supply rail on full-scale chimes at maximum volume. Changes apply within a second while audio plays and stay across restarts and updates.

### Voice

Microphone capture combines all three top microphones at 96 kHz using the factory sensitivity calibration stored in `/proc/idme/miccal.0` through `/proc/idme/miccal.2`.

In automatic mode (`persist.cannoli.beamforming` unset or `1`), capture rests on a 3-microphone omnidirectional sum so the first syllable of a wake word has full pickup from every direction. When a voice starts in the room, the HAL compares eight superdirective MVDR beams spaced every 45 degrees around the Dot against the background noise floor in each direction and crossfades over 10 ms to the beam with the clearest voice signal while rejecting off-axis noise. Whenever the Dot's own speaker plays audio and throughout Kiosk Satellite's 1.5-second echo-canceller tail, beam switching and noise-floor updates freeze. A short wake chime keeps the talker's directional beam locked across the chime and voice command, while sustained music or media playback locks onto the 360-degree omnidirectional sum so Kiosk Satellite's software echo canceller holds a steady echo model and wake words still register from any side.

`persist.cannoli.beamforming` picks the array mode: `1` for automatic 360-degree voice tracking (used when unset), `2` for fixed-angle superdirective MVDR, `3` for fixed-angle delay-and-sum, `4` for a fixed omnidirectional 3-microphone sum and `0` to turn beamforming off and record a single raw microphone from `0` to `2` set by `persist.cannoli.mic`. In fixed-angle modes (`2` and `3`), `persist.cannoli.beam_angle` sets the horizontal look direction in degrees (`0` front opposite the power cord, `90` left when facing the front of the Dot, `-90` right and `180` back toward the power cord):

```sh
adb shell setprop persist.cannoli.beamforming 2
adb shell setprop persist.cannoli.beam_angle 90
adb shell setprop persist.cannoli.beamforming 0
adb shell setprop persist.cannoli.mic 1
adb shell setprop persist.cannoli.beamforming 1
```

Changes apply within a second while microphone capture is running and stay across restarts and updates.

### Privacy button

The privacy button is a hardware switch. Pressing it cuts all three microphones and lights the button's own LED, with or without Android. BiscuitService sets Android's microphone mute to match, so Kiosk Satellite and Home Assistant show the real state.

While privacy is on, nothing unmutes the microphones but the button. Kiosk Satellite, Home Assistant and `biscuit_service mute off` can mute them, but they cannot unmute them until you press the button again.

### Mute timeout

To keep the microphones muted unless they were just unmuted, set a timeout. Once the microphones have been unmuted for that many seconds, BiscuitService mutes them again, however they were unmuted. This one mutes them again after 2 minutes:

```sh
adb shell biscuit_service mute timeout 120
```

`biscuit_service status` shows how long until the next mute. `biscuit_service mute timeout off` stops it. The timeout stays across restarts and updates. Its countdown starts again at every boot. The countdown does not wait for the assistant, so it can cut off a conversation that runs past it.

### Time

- **Network time.** Android sets the clock over NTP from `time.android.com` at every boot and once a day after that. To use another NTP server, such as your router or a time server on your network, set its name or IP address:

  ```sh
  adb shell settings put global ntp_server 192.168.1.1
  ```

  Wait a few seconds, then restart the Dot with `adb reboot`. Android saves the setting a moment after it changes, so a restart right away can lose it. To go back to `time.android.com`, run:

  ```sh
  adb shell settings delete global ntp_server
  ```

- **Time zone.** The Dot starts on GMT, since it has no mobile network to learn the time zone from. Kiosk Satellite's clock times, such as its alarms, follow it. Turn off automatic time zone, which has nothing to go by on the Dot. Then set the zone with a name from the [tz database](https://en.wikipedia.org/wiki/List_of_tz_database_time_zones):

  ```sh
  adb shell settings put global auto_time_zone 0
  adb shell service call alarm 3 s16 'America/New_York'
  ```

  It prints `Result: Parcel(00000000    '....')` when the zone is set. `adb shell date` then shows the time in the new zone.

### Network

- **Wi-Fi power saving is off.** With it on, some messages between kiosks got lost or delayed on the Echo Dot (2nd gen). Kiosks use those messages to decide which one answers a wake word. The Dot is always plugged in, so it costs little. To turn it back on, run this and restart the Dot:

  ```sh
  adb shell setprop persist.biscuit.wifi_powersave 1
  ```

- **Private DNS.** Android keeps its Private DNS setting on Automatic, as LineageOS 18.1 ships it. In this mode Android sends DNS lookups over TLS to any DNS server on the network that supports it and stops using the others. If your router hands out a public DNS server such as 8.8.8.8 next to your local one, every lookup goes to the public server. A name your local DNS server points to a local address, such as your Home Assistant address, then resolves to its public address instead. If a login page or a proxy sits in front of that public address, Kiosk Satellite cannot reach Home Assistant through it and voice answers do not play ([#63](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/63)). To see which servers Android picked, run:

  ```sh
  adb shell "dumpsys connectivity | grep -o 'ValidatedPrivateDnsAddresses: [^]]*]'"
  ```

  If it prints nothing, no server on the network supports Private DNS and Android uses them all as they are. If it lists a public server, turn Private DNS off with the first command. The Dot then uses the DNS servers your router hands out. The second command turns it back on:

  ```sh
  adb shell settings put global private_dns_mode off
  adb shell settings put global private_dns_mode opportunistic
  ```

- **`.local` names.** A name that ends in `.local`, such as `homeassistant.local`, resolves over mDNS, so Kiosk Satellite can use `http://homeassistant.local:8123` as the Home Assistant address without a DNS record for it ([#79](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/79)). Android 11 has no such lookup of its own, so the image carries the one Android 13 added. Android asks the devices on the local network for the name and waits up to 2 seconds for an answer. If none comes, the lookup goes to your DNS servers as before, so a `.local` name that only your DNS server knows still resolves, 2 seconds later. Android does not ask over a VPN. To turn the mDNS lookup off, run the first command and restart the Dot. The second command turns it back on, also after a restart:

  ```sh
  adb shell device_config put netd_native mdns_resolution 0
  adb shell device_config put netd_native mdns_resolution 1
  ```

- **adb works over Wi-Fi** on port 5555 without a password, so a Dot without a screen can always be reached. Anyone on your network can control the Dot this way, so keep it on a network you trust. Once the Dot is set up, you can turn adb over Wi-Fi off and keep adb on USB. Check that `adb devices` lists the Dot over the USB cable from the unlock first, since USB is then the only way to turn it back on. The first command turns it off and the second turns it back on:

  ```sh
  adb shell biscuit_service adb wifi off
  adb shell biscuit_service adb wifi on
  ```

  The setting stays across restarts and updates. `biscuit_service adb` shows whether adb is on over USB and Wi-Fi.
- **adb root is off,** as LineageOS 18.1 ships it. Nothing in this guide needs it except copying files into `/data/pryon`: `biscuit_service` and the other commands run from a normal `adb shell`. To use `adb root`, allow it first. LineageOS keeps this switch in Developer options, which the Dot has no screen for, so `biscuit_service` sets it:

  ```sh
  adb shell biscuit_service adb root on
  adb root
  ```

  `adb unroot` goes back to a normal shell. `biscuit_service adb root off` stops `adb root` from working again. A root shell can change anything on the Dot, so turn it off when you are done.

### Amazon's wake word engine

The image does not include Amazon's wake word engine (Pryon) or its wake word models. If you have them, put them in `/data/pryon` on the Dot. `pryond`, a service in the image, runs them for Kiosk Satellite so Kiosk Satellite offers **Amazon** as a wake word engine with the wake words and locales you installed. `pryond` reads this layout:

```
/data/pryon/lib/              Pryon's 32-bit libraries
/data/pryon/models/<model>/   one model per folder, with its pryon.manifest
/data/pryon/locales.txt       one line per locale: the locale, then its models
```

A line in `locales.txt` looks like `en-US alexa-en-US echo-en-US`. Kiosk Satellite only offers models listed in `locales.txt`. Some models load `libtvm_modelops_ww_v5_cnet.so` from `/system/lib`. The image links that path to `/data/pryon/lib`, so put that library there too.

`pryond` accepts both the single `libpryon.so` from the Dot 5's Fire OS 6.5.7.5 backup and the split 32-bit library set from Fire OS 6.5.7.4 on earlier Echo Dots and Echo Shows. If you unlocked the Dot 5 with `gamer-firebreak`, you can extract `libpryon.so`, `libtvm_modelops_ww_v5_cnet.so` and the `en-US` `ALEXA` model straight from the `system_a.bin` backup `gamer-firebreak` saved under `~/.local/share/firebreak-backups/cannoli-<serial>/`:

```sh
unsquashfs -no-xattrs -d fireos-system \
  ~/.local/share/firebreak-backups/cannoli-<serial>/system_a.bin \
  system/lib/libpryon.so \
  system/lib/libtvm_modelops_ww_v5_cnet.so \
  system/local/models/keyword/en-US/ALEXA

mkdir -p pryon/lib pryon/models
cp fireos-system/system/lib/libpryon.so \
   fireos-system/system/lib/libtvm_modelops_ww_v5_cnet.so pryon/lib/
cp -a fireos-system/system/local/models/keyword/en-US/ALEXA pryon/models/alexa-en-US
printf 'en-US alexa-en-US\n' > pryon/locales.txt
```

Install only the wake word models you plan to use. Compressed UBIFS `/data` has about 160 MiB free alongside Kiosk Satellite. An in-place Kiosk Satellite update needs roughly 80 MiB of free space in `/data/app` before Android removes the previous APK, while `lib/` with one or two models uses about 15 to 22 MiB on `/data` and leaves around 140 MiB free for app updates.

Amazon's models count "stop" only right after the wake word. So that saying "stop" by itself ends a ringing timer or a reply, `pryond` links each model's files into `/data/pryond` with patched keyword rules where the stop word counts without the wake word at a lower threshold. That folder uses only a few kilobytes and `pryond` never modifies your files in `/data/pryon`.

Copy the folder to `/data/pryon` with `adb root` (see [Network](#network)) and make the files readable to every user, since `pryond` runs as `nobody`:

```sh
adb shell biscuit_service adb root on
adb root
adb push pryon/. /data/pryon/
adb shell chmod -R a+rX /data/pryon
adb shell pryond status
adb unroot
adb shell biscuit_service adb root off
adb reboot
```

`pryond status` prints one JSON line. `"available":true` means Kiosk Satellite can use the engine. `missing` names any libraries `pryond` could not read and `skipped` names any models it cannot use with the reason. System updates keep `/data/pryon`. Wiping `data` in TWRP erases it.

### Kiosk Satellite installer

On every boot the image makes sure Kiosk Satellite is installed and has its permissions. To run the Dot without Kiosk Satellite, turn that off:

```sh
adb shell setprop persist.biscuit.ks_install 0
```

## Device commands

`biscuit_service` controls the Dot's Wi-Fi, Bluetooth, volume, microphone and light ring from `adb shell`. Kiosk Satellite handles most of this once it runs, so these are mainly for setup and troubleshooting.

```sh
adb shell biscuit_service wifi on
adb shell "biscuit_service wifi connect '<ssid>' '<password>'"
adb shell "biscuit_service wifi connect --hidden '<ssid>' '<password>'"
adb shell biscuit_service wifi off
adb shell biscuit_service bt on|off
adb shell biscuit_service volume up
adb shell biscuit_service volume down
adb shell biscuit_service volume set '<0..15>'
adb shell biscuit_service mute on|off|toggle
adb shell biscuit_service mic mute|unmute|toggle
adb shell biscuit_service mute timeout '<seconds>'|off
adb shell biscuit_service countdown set '<remaining-ms>' '<total-ms>'
adb shell biscuit_service countdown clear
adb shell biscuit_service adb
adb shell biscuit_service adb wifi on|off
adb shell biscuit_service adb root on|off
adb shell biscuit_service status
```

### System updates

```sh
adb shell biscuit_service update status
adb shell biscuit_service update check
adb shell biscuit_service update install
```

`update status` prints the installed release, the newest one and what the update is doing. `update check` asks GitHub for a newer release right away.

`update install` queues the newest release in `/cache/biscuit-ota`, stops Android userspace while keeping Wi-Fi connected, downloads and verifies the signed zip in `/mnt/vendor/biscuit-ota` in RAM and reboots into PID 1's RAM flasher to write `system_a` and `boot_a`. Kiosk Satellite and its settings stay on `/data`.

If an install fails, `update status` says why. The updater log is in `/cache/biscuit-ota/twrp.log`.

## What the image leaves out

A speaker with no screen does not need most of Android. Leaving it out frees memory and storage for Kiosk Satellite:

- **Everything that draws on a screen:** the status bar, lock screen, Settings and StorageManager screens, wallpapers, boot animation, Noto display fonts and screen color tuning.
- **The web browser engine (WebView).** You cannot sign in to a Wi-Fi network that needs a login page.
- **Phone features and ringtones.** The Dot cannot act as a Bluetooth headset for calls and omits phone ringtones, SMS chimes and alarm jingles.
- **Apps a speaker does not use:** calendar, contacts, email, gallery, browsers, camera, music, keyboard, file manager, recorder, the LineageOS updater, weather, text to speech, printing and backup.
