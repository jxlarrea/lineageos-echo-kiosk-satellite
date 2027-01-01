# Echo Dot (2nd gen)

A LineageOS 18.1 (Android 11) image for the 2nd generation Echo Dot (`biscuit`), tuned to run [Kiosk Satellite](https://github.com/jxlarrea/kiosk-satellite) as a voice satellite, intercom and speaker for Home Assistant. The Dot has no screen, so the image leaves out everything that draws one and runs Kiosk Satellite headless.

> [!NOTE]
> The [Echo (2nd gen)](echo-2nd-gen.md) has an image of its own. This one starts on an Echo too, but it leaves the Echo's tweeter silent.

> [!IMPORTANT]
> Power the Dot from its own power adapter, plugged into a wall outlet. Do not run it from a USB hub, a computer or the USB ports of a power strip. They may not give the Dot enough power once Wi-Fi and the speaker are busy, so it can restart or misbehave. On a USB hub, system updates fail too.

## What the image does

- **360-degree 7-microphone beamforming compatible with software echo cancellation.** The audio HAL calibrates all seven microphones from `/proc/idme/miccal` and tracks voices around the Dot across eight superdirective MVDR beams spaced every 45 degrees. While the speaker plays audio, beam steering freezes so Kiosk Satellite's echo canceller tracks a fixed speaker-to-microphone path. See [Voice](#voice) and [Volume](#volume) for the levels that work best.
- **A louder microphone and speaker.** The microphone preamp is 36 dB instead of Fire OS's 20, so voices and intercom calls come through at a normal level. The image drives the speaker 3 dB louder than the Fire OS drivers alone, without distortion at full volume.
- **Kiosk Satellite on first boot.** Once the Dot is on Wi-Fi, the latest Kiosk Satellite release is downloaded, installed, given every permission it needs and made the device owner, so its updates install without a confirmation. No adb grants needed.
- **System updates.** BiscuitService finds, downloads and installs new releases of this image. Kiosk Satellite shows them in its remote admin and as a **Firmware** update in Home Assistant.
- **Functional buttons.** BiscuitService sends Action button presses to Kiosk Satellite as a broadcast, even while the Dot is asleep, with no accessibility service. Kiosk Satellite can take over the volume buttons for a Music Assistant group or a player it follows.
- **Functional light ring.** The image plays Kiosk Satellite's animations on the light ring without flickering and returns to them after the volume overlay.
- **Functional line out jack.** With something plugged in, the image plays audio through the jack at full level and keeps the Dot's speaker off. When you unplug it, the image switches audio back to the speaker.
- **Bluetooth both ways.** Phones can play to the Dot as a Bluetooth speaker. The Dot's audio can also go to Bluetooth headphones and speakers. See [Bluetooth](#bluetooth).
- **Steady Wi-Fi.** Android keeps the access point it joined instead of moving between mesh nodes or scanning while connected. It picks one by signal strength, preferring 5 GHz. DFS channels 52 to 144 included, with Wi-Fi power saving off. See [Network](#network).
- **WPA2/WPA3 networks.** The image connects to a network in WPA2/WPA3 transition mode with WPA2, including one that also offers WPA2 with SHA256. On stock LineageOS 18.1, Android tries WPA3 or WPA2 with SHA256 there, which the Dot's Wi-Fi cannot do, so the connection never succeeds.
- **More free memory.** With Kiosk Satellite connected and listening for its wake word, about 250 MB of the Dot's 480 MB stays available.

## Before you start

- **An unlocked Dot with TWRP.** The image needs amonet v2 and its TWRP 3.7.0_9-0. Follow [Unlocking the Echo Dot](unlocking.md#echo-dot-2nd-gen), then [Getting into TWRP](twrp.md).
- **adb** on your computer and a micro USB cable that carries data.
- **The Dot's own power adapter.** The Dot runs from your computer's USB port during the installation. Move it to the adapter when you are done. On a USB hub, the bootloader can start Android instead of TWRP, so system updates fail. See [Updating](#updating).
- **Your Wi-Fi name and password.**

## Installing

1. Download the `.zip` file of the newest [Echo Dot release](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/releases?q=biscuit), the release titled **Echo Dot (2nd gen)** with the highest version.
2. Start TWRP:

   ```sh
   adb reboot recovery
   ```

   Run `adb devices -l` until it lists the Dot as `recovery`, which takes about half a minute. Then check the TWRP version:

   ```sh
   adb shell getprop ro.twrp.version
   ```

   It must print `3.7.0_9-0`. If it prints anything else, stop here and see [Getting into TWRP](twrp.md#checking-the-version).

   Then check the active slot:

   ```sh
   adb shell bcbtool get_active
   ```

   It must print `a`, because the bootloader always starts slot A's kernel and the first copy of the image has to bring it. If it prints `b`, run `adb shell bcbtool set_active a` and `adb reboot recovery`, then check again.

3. Erase the Dot and install the image. Replace `<image>.zip` with the file you downloaded:

   ```sh
   adb shell twrp wipe cache
   adb shell twrp wipe data
   adb push <image>.zip /sdcard/update.zip
   adb shell twrp install /sdcard/update.zip
   ```

   If the install prints an error or `assert failed`, stop here and do not reboot. TWRP is still running, so nothing is lost yet. Otherwise reboot:

   ```sh
   adb reboot
   ```

4. Check that it boots. The first boot takes about a minute. On the way, its USB connection to your computer drops and comes back a few times, so leave it plugged in for at least three minutes before deciding something is wrong. It has booted once this prints `1`:

   ```sh
   adb shell getprop sys.boot_completed
   ```

   If it keeps restarting, stop here and see [If the Dot keeps restarting](twrp.md#if-the-dot-keeps-restarting).

5. Install the image into the Dot's other slot too, so both slots hold a copy that boots. Start TWRP:

   ```sh
   adb reboot recovery
   ```

   Run `adb devices -l` until it lists the Dot as `recovery`. Switch to the other slot:

   ```sh
   adb shell bcbtool get_active
   adb shell bcbtool set_active b
   adb reboot recovery
   ```

   If `get_active` printed `b`, use `set_active a` instead. Run `adb devices -l` until it lists the Dot as `recovery` again. Check that the switch took, then install. Leave out `twrp wipe data` this time, so Kiosk Satellite and its settings stay:

   ```sh
   adb shell bcbtool get_active
   adb shell twrp install /sdcard/update.zip
   ```

   `get_active` must print the slot you switched to. If it does not or the install prints an error or `assert failed`, do not reboot. Run `adb shell bcbtool set_active` with the slot you started from to go back to the copy that boots, then reboot. Otherwise finish:

   ```sh
   adb shell rm /sdcard/update.zip
   adb reboot
   ```

6. Check that this slot boots too, the same way as in step 4. If it keeps restarting, unplug the Dot, hold the **+** button and plug it back in to start TWRP. Then run `adb shell bcbtool set_active` with the slot you started from and `adb reboot`. That boots the copy that worked.

## After installing

Move the Dot from the computer to its own power adapter once Wi-Fi works. adb also works over Wi-Fi, so it no longer needs the computer.

1. **Join Wi-Fi.** The second command shows the Dot's IP address:

   ```sh
   adb shell "biscuit_service wifi connect '<ssid>' '<password>'"
   adb shell ip -4 addr show wlan0
   ```

   Keep the double quotes around the whole command. Without them, `adb shell` splits a Wi-Fi name or password with spaces into separate words before it reaches the Dot.

   If the name or password has a `!`, a `$`, a single quote, a backslash or other characters your computer's shell treats specially, run the command from a shell on the Dot instead. Inside the double quotes, bash and zsh read a `!` as a history command and a `$` as a variable, so a name like `FRITZ!Box 7590` fails with `event not found` before it reaches the Dot. On the Dot, only the single quotes around each value matter:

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

   If your router offers separate 2.4 GHz and 5 GHz networks, join the 5 GHz one. On 2.4 GHz, Bluetooth takes airtime from Wi-Fi and can slow voice audio a lot. See [Bluetooth](#bluetooth).

2. **Wait for Kiosk Satellite.** Once the Dot is on Wi-Fi, Kiosk Satellite is downloaded and installed automatically. Follow the progress with:

   ```sh
   adb logcat -s ks-install
   ```

   It prints `downloading`, `installed Kiosk Satellite` and `Kiosk Satellite is the device owner`. This takes a couple of minutes.

3. **Set up Kiosk Satellite.** Open `http://<dot ip>:2324` in a browser. In the setup wizard, set an admin password, your Home Assistant connection and the wake word. Then add the Dot in Home Assistant under **Settings > Devices & services**, where Home Assistant lists it as discovered. The [Echo Dot guide](https://github.com/jxlarrea/kiosk-satellite/blob/main/docs/echo-dot.md) covers the buttons, the light ring and the other Kiosk Satellite features on the Dot.

BiscuitService names the Dot `echo-dot-ks` and the last three characters of its serial, `echo-dot-ks-he4` for example, so your router lists it under its own name. Android reports it as an **Amzn Echo Dot (KS)**.

## Updating

BiscuitService installs new releases of this image. Home Assistant shows a new release on the Dot's **Firmware** update entity. Kiosk Satellite shows it under **About > System** in its remote admin and on the Overview. Install it from either place.

BiscuitService downloads the release and checks it against GitHub's checksum and the release signature. Then it has TWRP install it into slot A and, once slot A boots, into slot B. Each install restarts the Dot and takes it offline for about a minute. Kiosk Satellite and its settings stay.

BiscuitService checks for a new release a minute after every boot. Kiosk Satellite asks it to check again twice a day. [Updates from your own server](offline-updates.md) covers a Dot on a network without Internet access. [Device commands](#device-commands) covers the same from adb.

If an update fails with `TWRP did not run the update`, check the Dot's power first. On a USB hub, the bootloader started Android instead of TWRP every time, so TWRP never installed the update. Plug the Dot into its own power adapter. Then install the update again. `adb shell svc power reboot recovery` shows whether the restart into TWRP works: on a good supply the Dot stays in TWRP and drops off the network. Unplug it and plug it back in to start Android again.

## Settings

### Volume

Keep the Dot's master volume at 100% and Kiosk Satellite's assistant and intercom volumes at 100%, with its media player volume at 85%. These levels are for Kiosk Satellite's equalizer, which is on by default on the Dot. Kiosk Satellite sets these levels on a fresh install. Turn music down in Kiosk Satellite or Music Assistant rather than with the Dot's master volume.

```sh
adb shell biscuit_service volume set 15
```

### Voice

Microphone capture combines all seven microphones at 16 kHz (six spaced around the top rim and microphone 6 in the center) using the factory sensitivity calibration stored in `/proc/idme/miccal.0` through `/proc/idme/miccal.6`.

In automatic mode (`persist.biscuit.beamforming` unset or `1`), capture rests on a phase-aligned 360-degree omnidirectional beam that averages all seven microphones below 1.4 kHz and blends smoothly into the center microphone above 2.8 kHz so voices arrive with a flat frequency response from every side. When a voice starts in the room, the HAL compares eight superdirective MVDR beams spaced every 45 degrees around the Dot against the background noise floor in each direction and crossfades over 10 ms to the beam with the clearest voice signal while rejecting off-axis noise. Whenever the Dot's own speaker plays audio and throughout Kiosk Satellite's echo-canceller tail, beam switching and noise-floor updates freeze. A short wake chime keeps the talker's directional beam locked across the chime and voice command, while sustained music or media playback locks onto the 360-degree omnidirectional beam so Kiosk Satellite's software echo canceller holds a steady echo model and wake words register from any angle.

`persist.biscuit.beamforming` picks the array mode: `1` for automatic 360-degree voice tracking (used when unset), `2` for fixed-angle superdirective MVDR, `3` for fixed-angle delay-and-sum, `4` for a fixed omnidirectional beam and `0` to turn beamforming off and record a single raw microphone from `0` to `6` set by `persist.biscuit.mic`. In fixed-angle modes (`2` and `3`), `persist.biscuit.beam_angle` sets the horizontal look direction in degrees (`0` front opposite the power and line-out ports, `90` left when facing the front of the Dot, `-90` right and `180` back toward the power port):

```sh
adb shell setprop persist.biscuit.beamforming 2
adb shell setprop persist.biscuit.beam_angle 90
adb shell setprop persist.biscuit.beamforming 0
adb shell setprop persist.biscuit.mic 6
adb shell setprop persist.biscuit.beamforming 1
```

Changes apply within a second while microphone capture is running and stay across restarts and updates.

If Kiosk Satellite barely hears the wake word, one of the Dot's microphones may be weak. To check each one:

1. Turn off **Enable Voice Satellite** in Kiosk Satellite's Voice Satellite settings, since Kiosk Satellite holds the microphones while it listens.
2. The test needs `adb root` to open the microphones. Allow it and print the level of each one over 4 seconds:

   ```sh
   adb shell biscuit_service adb root on
   adb root
   adb shell biscuit_mic_test 4
   ```

3. Turn **Enable Voice Satellite** back on and switch root off again:

   ```sh
   adb unroot
   adb shell biscuit_service adb root off
   ```

Channels 0 to 6 are the microphones and should read within a few dB of each other. Channels 7 and 8 are the speaker and read 0 when nothing plays. If one microphone reads far below the rest and you prefer a single healthy capsule over the array, turn beamforming off and pick a healthy microphone (such as center microphone `6`), which applies within a second without a restart:

```sh
adb shell setprop persist.biscuit.beamforming 0
adb shell setprop persist.biscuit.mic 6
```

### Mute timeout

To keep the microphones muted unless someone just pressed the **mute** button, set a timeout. Once the microphones have been unmuted for that many seconds, BiscuitService mutes them again, however they were unmuted. This one mutes them again after 2 minutes:

```sh
adb shell biscuit_service mute timeout 120
```

`biscuit_service status` shows how long until the next mute. `biscuit_service mute timeout off` stops it. The timeout stays across restarts and updates. Its countdown starts again at every boot. The countdown does not wait for the assistant, so it can cut off a conversation that runs past it.

### Speaker

The image drives the speaker 3 dB above the Fire OS drivers. To change it, set a gain in dB from -6 to 29. It applies within a second, with no restart:

```sh
adb shell setprop persist.biscuit.spk_gain_db 3
```

At 6 dB the speaker distorted at full volume.

The image also has a high-pass filter and a limiter for the speaker, both off. Over loud music the wake word did slightly worse with them on and high notes sounded harsher. To try them, set a cutoff in Hz or turn on the limiter and restart the Dot:

```sh
adb shell setprop persist.biscuit.spk_hpf_hz 150
adb shell setprop persist.biscuit.spk_limiter 1
```

### Bluetooth

Bluetooth is on. Android 11 can either take audio from phones or play to headphones and speakers, not both at once, so BiscuitService sets the Dot up for one or the other. The last choice stays across reboots. A fresh Dot starts out as a speaker.

- **As a Bluetooth speaker.** Put the Dot in pairing mode for five minutes, then pair your phone with **Echo Dot**. BiscuitService confirms the pairing on the Dot's side:

  ```sh
  adb shell biscuit_service bt pair
  ```

- **With Bluetooth headphones or a speaker.** Put them in pairing mode, then run the command below. BiscuitService pairs the Dot with the first ones it finds or with the first whose name has the text you give. Then the Dot's audio plays through them. With a name, ones paired before reconnect without pairing mode:

  ```sh
  adb shell biscuit_service bt connect
  adb shell biscuit_service bt connect '<name>'
  ```

  Without a name, BiscuitService takes any headphones or speaker nearby that is in pairing mode, so give a name where neighbors have Bluetooth audio.

Switching between the two restarts Bluetooth, which drops what was connected. `adb logcat -s BiscuitService` shows how a `bt connect` went.

To turn Bluetooth off and back on:

```sh
adb shell biscuit_service bt off
adb shell biscuit_service bt on
```

Bluetooth stays off across reboots. `bt on` keeps the Dot set up as it was and does not start pairing mode. Kiosk Satellite's Bluetooth proxy for Home Assistant needs Bluetooth on.

> [!WARNING]
> Bluetooth and 2.4 GHz Wi-Fi share one radio on the Dot. With Bluetooth on, Wi-Fi gets less airtime even with nothing paired. On a 2.4 GHz network, pings to the Dot can take hundreds of milliseconds and voice audio can reach Home Assistant slower than real time, so speech to text answers late or times out. Join a 5 GHz network or turn Bluetooth off if you do not use the Dot as a speaker, with headphones or as a Bluetooth proxy.

### Time

- **Network time.** Android sets the clock over NTP from `time.android.com` at every boot and once a day after that. To use another NTP server, such as your router or a time server on your network, set its name or IP address:

  ```sh
  adb shell settings put global ntp_server 192.168.1.1
  ```

  Wait a few seconds, then restart the Dot with `adb reboot`. Android saves the setting a moment after it changes, so a restart right away can lose it. Android reads the setting the next time it syncs, so the new server takes over at the restart. Android does not use an NTP server your router hands out over DHCP. To go back to `time.android.com`, run:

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

- **Wi-Fi power saving is off.** With it on, some messages between kiosks got lost or delayed. Kiosks use those messages to decide which one answers a wake word. The Dot is always plugged in, so it costs little. To turn it back on, run this and restart the Dot:

  ```sh
  adb shell setprop persist.biscuit.wifi_powersave 1
  ```

- **5 GHz.** The image connects to networks on every 5 GHz channel the US allows, the DFS channels 52 to 144 included, since a Dot has no SIM to learn its country from. It uses the 20 MHz primary channel of a wider network.
- **Wi-Fi country.** The Dot follows the Wi-Fi rules of the US unless you set another country. Those rules end at 2.4 GHz channel 11, so the Dot does not find a network on channel 12 or 13, which routers outside North America may use ([#80](https://github.com/jxlarrea/lineageos-echo-kiosk-satellite/issues/80)). If your network is on one of them, run the first command with your country's two-letter code. The second command shows the country and the third goes back to the US:

  ```sh
  adb shell biscuit_service wifi country DE
  adb shell biscuit_service wifi country
  adb shell biscuit_service wifi country default
  ```

  If Wi-Fi is connected, the country takes effect after a restart. If it is not, Android uses it at once for the next scan. The country stays through restarts and updates. It also decides the 5 GHz channels. Most of Europe has no channels 149 to 165, for example, so a Dot set to `DE` no longer finds a network there. While the Dot is connected to an access point that announces a country of its own, the kernel follows that one.

- **WPA2/WPA3.** The image connects to a network in WPA2/WPA3 transition mode with WPA2. Its Wi-Fi cannot do WPA3, so it cannot join a network that only offers WPA3. Use WPA2 or WPA2/WPA3 for the Dot's network.
- **Protected management frames.** The Dot's Wi-Fi cannot do protected management frames (PMF, 802.11w), so it cannot join a network that requires them. Set PMF to optional or off for the Dot's network. Most routers keep it optional in WPA2/WPA3 transition mode.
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

- **adb works over Wi-Fi** on port 5555 without a password, so a Dot without a screen can always be reached. Anyone on your network can control the Dot this way, so keep it on a network you trust. Once the Dot is set up, you can turn adb over Wi-Fi off and keep adb on USB. Check that `adb devices` lists the Dot over its micro USB port first, since USB is then the only way to turn it back on. The first command turns it off and the second turns it back on:

  ```sh
  adb shell biscuit_service adb wifi off
  adb shell biscuit_service adb wifi on
  ```

  The setting stays across restarts and updates. `biscuit_service adb` shows whether adb is on over USB and Wi-Fi.
- **adb root is off,** as LineageOS 18.1 ships it. Nothing in this guide needs it: `biscuit_service` and the other commands run from a normal `adb shell`. To use `adb root`, allow it first. LineageOS keeps this switch in Developer options, which the Dot has no screen for, so `biscuit_service` sets it:

  ```sh
  adb shell biscuit_service adb root on
  adb root
  ```

  `adb unroot` goes back to a normal shell. `biscuit_service adb root off` stops `adb root` from working again. A root shell can change anything on the Dot, so turn it off when you are done.

### Amazon's wake word engine

The image does not include Amazon's wake word engine (Pryon) or its wake word models. If you have them, put them in `/data/pryon` on the Dot. pryond, a service in the image, then runs them for Kiosk Satellite, and Kiosk Satellite 2026.11.14 or newer offers **Amazon** as a wake word engine with the wake words and locales you installed. pryond reads this layout:

```
/data/pryon/lib/              Pryon's libraries
/data/pryon/models/<model>/   one model per folder, with its pryon.manifest
/data/pryon/locales.txt       one line per locale: the locale, then its models
```

A line in `locales.txt` looks like `en-US alexa-en-US echo-en-US`. Kiosk Satellite does not offer a model that `locales.txt` leaves out. Some models load `libtvm_modelops_ww_v5_cnet.so` from `/system/lib`. The image links that path to `/data/pryon/lib`, so put that library there with the others.

Amazon's models count "stop" only right after the wake word. So that saying "stop" by itself ends a ringing timer or a reply, pryond loads each model from its own copy in `/data/pryond`. In that copy the stop word counts without the wake word and needs a lower score. pryond never changes your files in `/data/pryon`.

Copying files to `/data/pryon` needs `adb root` (see [Network](#network)). pryond runs as the `nobody` user, so make the files readable to every user:

```sh
adb shell chmod -R a+rX /data/pryon
```

Then check what pryond found:

```sh
adb shell pryond status
```

It prints one line. `"available":true` means Kiosk Satellite can listen with the engine. `missing` names the libraries pryond could not read and `skipped` names the models it cannot use, with the reason. Restart the Dot afterward so Kiosk Satellite sees the change. System updates keep `/data/pryon`. `twrp wipe data` erases it.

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
adb shell biscuit_service bt pair
adb shell biscuit_service bt connect '<name>'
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

`update install` downloads the newest release to `/cache` and checks it against GitHub's checksum and the release signature. Then it restarts the Dot into TWRP, which installs the release into slot A and starts Android again. Two minutes after Android boots from slot A, BiscuitService does the same for slot B and makes slot A active again. Each slot takes the Dot offline for about a minute. Kiosk Satellite and its settings stay.

If an install fails, `update status` says why. TWRP's side of each install is in `/cache/biscuit-ota/twrp.log`.

## What the image leaves out

A speaker with no screen does not need most of Android. Leaving it out frees memory and storage for Kiosk Satellite:

- **Everything that draws on a screen:** the status bar, lock screen, wallpapers, boot animation and screen color tuning.
- **The web browser engine (WebView).** You cannot sign in to a Wi-Fi network that needs a login page.
- **Phone features.** The Dot cannot act as a Bluetooth headset for calls.
- **Apps a speaker does not use:** calendar, contacts, email, gallery, browsers, camera, music, keyboard, file manager, recorder, the LineageOS updater, weather, text to speech, printing and backup.
