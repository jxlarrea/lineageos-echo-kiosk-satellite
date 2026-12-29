# Unlocking

Every image installs from TWRP, which needs an unlocked bootloader. Each Echo has its own way to unlock, with a port of amonet, an exploit of MediaTek's boot chain. This page covers each device this repository has an image for. Once a device is unlocked, [Getting into TWRP](twrp.md) covers starting TWRP. The device's guide covers the installation.

> [!IMPORTANT]
> Do not update Fire OS before you unlock an Echo. Amazon can patch the exploit in a newer Fire OS build or bootloader and Fire OS cannot go back to an older version. Keep the Echo off Wi-Fi until it is unlocked. Check the device's XDA thread for the versions its unlock supports before you start.

<details>
<summary><h2 id="echo-dot-2nd-gen">Echo Dot (2nd gen)</h2></summary>

Use [firebreak](https://github.com/bboe/firebreak) to unlock the Echo Dot (2nd gen) over USB. It installs amonet v2.0.1 and its TWRP 3.7.0_9-0 in the same run, which is what the image needs. The image also installs on amonet v2.0.0.

> [!IMPORTANT]
> Do not set up the Dot in the Alexa app before you unlock it. If it gets on Wi-Fi, it can update to a Fire OS build firebreak does not support.

### What you need

- The Echo Dot (2nd gen), its power adapter and a micro USB cable that carries data.
- A computer with `adb` and `fastboot` from Android's platform-tools and [uv](https://docs.astral.sh/uv/), which runs firebreak.

### Run firebreak

Pick your system and run its commands. They install the tools and start firebreak, which takes the Dot to rooted Fire OS 6 on amonet v2.0.1.

**Linux** (Debian and Ubuntu). Run firebreak without `sudo`:

```sh
sudo apt install adb fastboot curl
curl -LsSf https://astral.sh/uv/install.sh | sh
uvx firebreak@latest unlock
```

**macOS** (with [Homebrew](https://brew.sh)):

```sh
brew install --cask android-platform-tools uv
uvx firebreak@latest unlock
```

**Windows.** First install the fastboot and MediaTek drivers from an administrator PowerShell, as the Windows section of firebreak's [README](https://github.com/bboe/firebreak#windows) shows. Then open a new PowerShell, not as administrator:

```powershell
winget install Google.PlatformTools
winget install astral-sh.uv
uvx --managed-python firebreak@latest unlock
```

firebreak prints what to do with the Dot at each step. The first step is the fastboot gesture: unplug the USB cable, press and hold the Action button (the one with a dot), plug the cable back in and let go when the light ring turns green. If the ring stays solid blue, the USB connection is probably bad. Unplug it and try again or use another port.

The run takes several minutes. Do not unplug the Dot while it works. If it stops, run the same command again and it picks up where it left off. It ends with the Dot on amonet v2.0.1 with TWRP 3.7.0_9-0, running a rooted Fire OS 6. On the way, firebreak downloads amonet's files from the amonet XDA thread. If that fails, it opens your browser so you can download them yourself.

If the Dot shows no light at all, its test point has to be shorted. firebreak's [README](https://github.com/bboe/firebreak#run-it) covers that and how to ask for help if a run fails.

### A Dot on amonet v1

A Dot unlocked earlier with amonet v1 has TWRP 3.2.3 or 3.7.0_9-bboe2, which the image does not support. Use firebreak to update from amonet v1 to amonet v2:

```sh
uvx firebreak@latest unlock
```

The update rewrites the Dot's bootloader, so never unplug the Dot while it runs.

</details>

<details>
<summary><h2 id="echo-dot-3rd-gen">Echo Dot (3rd gen)</h2></summary>

Use [R0rt1z2](https://github.com/R0rt1z2)'s unlock for the Echo Dot (3rd gen). R0rt1z2's [XDA thread](https://xdaforums.com/t/unlock-root-twrp-unbrick-amazon-echo-dot-3rd-gen-2018-donut.4801400/) has the package, the requirements and every step. It installs TWRP 3.7.0_9-0, which is what the image needs.

> [!CAUTION]
> The unlock and the image are only for the Echo Dot (3rd gen) released in 2018, model D9N29T, codename `donut`. Amazon also sold a revised Echo Dot (3rd gen) in 2019 and 2020, model C78MP8, codename `crumpet`. It has different hardware and neither the unlock nor the image works on it. Check the model number on the bottom of the Dot before you open it.

> [!WARNING]
> The Echo Dot (3rd gen) has no USB port. To unlock it, you have to open the Dot and solder a USB cable to test pads on its board. You need a soldering iron and some practice with it.

This page does not repeat the procedure. The thread explains the steps that need care with pictures, so follow the thread itself and ask there if something is unclear.

Leave the cable in place after the unlock. TWRP is only reachable over USB, so installing the image needs it too.

> [!IMPORTANT]
> Do not set up the Dot in the Alexa app before you unlock it. If it gets on Wi-Fi, Fire OS can update to a build the unlock does not support. Check the thread for the supported builds first.

The unlock lives in the bootloader, the preloader and the partitions that hold TWRP. The image never writes them. Do not write them with other tools either.

</details>

<details>
<summary><h2 id="echo-dot-5th-gen">Echo Dot (5th gen)</h2></summary>

Use [Gamer92000](https://github.com/Gamer92000)'s [gamer-firebreak](https://github.com/Gamer92000/gamer-firebreak) fork to unlock the Echo Dot (5th gen). It unlocks the MT8519 bootloader and installs headless TWRP 3.7.0_9-0 into slot B (`boot_b` and `uboot_b`), which is what the image needs.

> [!CAUTION]
> The unlock and the image are only for the Echo Dot (5th gen) without a clock display, model C2N6L4, codename `cannoli`. Check the model number on the bottom of the Dot before you open it.

> [!WARNING]
> The Echo Dot (5th gen) has no USB port on the outside. To unlock it, you have to open the Dot and solder a USB data cable to test pads on its board. Leave the USB data cable connected after the unlock so you can reach TWRP and adb over USB.

> [!IMPORTANT]
> Do not set up the Dot in the Alexa app before you unlock it. If it gets on Wi-Fi, Fire OS can update to a build the unlock does not support.

Follow `gamer-firebreak`'s [Echo Dot (5th gen) guide](https://github.com/Gamer92000/gamer-firebreak/blob/main/docs/cannoli.md) to wire the three USB test pads and set up the host USB permissions (`contrib/73-cannoli.rules` on Linux or the Windows USB drivers in its [README](https://github.com/Gamer92000/gamer-firebreak#windows)). `gamer-firebreak` is not on PyPI, so run it from a git checkout with [uv](https://docs.astral.sh/uv/):

```sh
git clone https://github.com/Gamer92000/gamer-firebreak
cd gamer-firebreak
uv sync
uv run firebreak unlock --device cannoli
```

Follow each prompt it prints. The unlock installs TWRP 3.7.0_9-0 in slot B, writes the rooted bootloader to slot A and keeps backups of the factory partitions on your computer. Once it finishes, unplug the Dot's power, hold the **+** button and plug the power back in to start TWRP in slot B. The image only writes `system_a` and `boot_a` and never writes `uboot_a`, slot B (`boot_b` or `uboot_b`) or the preloader. Do not overwrite slot B with other tools either.

</details>

<details>
<summary><h2 id="echo-2nd-gen">Echo (2nd gen)</h2></summary>

Use [R0rt1z2](https://github.com/R0rt1z2)'s amonet package for the Echo (2nd gen). R0rt1z2's [XDA thread](https://xdaforums.com/t/unlock-root-twrp-unbrick-amazon-echo-2nd-gen-2017-radar.4801290/) has the package, the requirements and every step. It installs TWRP 3.7.0_9-0, which is what the image needs.

> [!CAUTION]
> The unlock and the image are only for the Echo (2nd gen) released in 2017, model XC56PY, codename `radar`. Check the model number on the bottom of the Echo before you start.

> [!IMPORTANT]
> Do not set up the Echo in the Alexa app before you unlock it. If it gets on Wi-Fi, Fire OS can update to a build the unlock does not support. Check the thread for the supported builds first.

This page does not repeat the procedure. Follow the thread itself and ask there if something is unclear.

Keep the USB connection you made for the unlock. TWRP is only reachable over USB, so installing the image needs it too.

The unlock lives in the bootloader, the preloader and the partitions that hold TWRP. The image never writes them. Do not write them with other tools either.

</details>

<details>
<summary><h2 id="echo-show-5-1st-gen">Echo Show 5 (1st gen)</h2></summary>

Use [R0rt1z2](https://github.com/R0rt1z2)'s amonet 2 package for the Echo Show 5 (1st gen), linked from R0rt1z2's [XDA thread](https://xdaforums.com/t/unlock-root-twrp-unbrick-amazon-echo-show-5-1st-gen-2019-checkers.4762900/). Its `fastbrick` script unlocks the Show over USB and writes TWRP 3.7.0_9-0, which is what the image needs.

> [!WARNING]
> Use only the package for the Echo Show 5 (1st gen), `amonet-checkers-v2.0.2.zip`. The packages for the other Shows have the same file names inside, and the wrong one leaves the Show stuck in a boot loop.

### What you need

- The Echo Show 5 (1st gen), its power adapter and a micro USB cable that carries data.
- A computer with Linux or Windows. The package brings its own `fastboot`. On Windows, also install the Amazon Fire or Google USB driver, as the XDA thread shows.

### Check the bootloader first

`fastbrick` does not support every bootloader the Show has shipped with. Check yours before you run it.

1. Put the Show in fastboot mode. Unplug its power, then hold **Volume Down**, **Volume Up** and the **microphone off** button together, plug the power back in and keep holding until `=> FASTBOOT mode...` shows on the screen. Connect the Show to your computer.
2. Read the bootloader version and restart the Show:

   ```sh
   fastboot getvar product
   fastboot getvar lk_build_desc
   fastboot reboot
   ```

   `product` must be `AEOCH`. A Show on the bootloader from 2024, `44072a3-20240709`, is ready as it is. If `lk_build_desc` starts with a 2019 date, such as `cd178e6-20190703`, `fastbrick` cannot unlock it over USB. Do not update Fire OS to get a newer bootloader, since a newer one can have the exploit patched. Check the XDA thread for the bootloaders `fastbrick` supports. The thread also covers the other way, a test point inside the case.

### Run fastbrick

1. Download `amonet-checkers-v2.0.2.zip` from the XDA thread and extract it.
2. Put the Show in fastboot mode again, with its power plugged in and USB connected.
3. From the extracted folder, run `./fastbrick.sh` on Linux. On Windows, run `fastbrick.bat`. Type `YES` when it asks.

`fastbrick` rewrites the Show's bootloader, so never unplug the Show while it runs. It can take up to five minutes, then `fastbrick` restarts the Show into TWRP. After the unlock, hold **Volume Up** while plugging in the power to start TWRP. Hold **Volume Down** to start fastboot.

### Updating an older amonet

A Show unlocked earlier with amonet 1 does not have the TWRP the image needs. `fastbrick` does not run on a Show that is already unlocked. Install the amonet package from TWRP instead:

1. Download `amonet-checkers-v2.0.2.zip` from the XDA thread. Do not extract it.
2. Connect the Show over USB and start TWRP. [Getting into TWRP](twrp.md#echo-show-5-1st-gen) covers it.
3. Copy the zip to the Show and install it:

   ```sh
   adb push amonet-checkers-v2.0.2.zip /sdcard/
   adb shell twrp install /sdcard/amonet-checkers-v2.0.2.zip
   ```

The system that was on the Show does not boot on amonet 2, so install the image right after.

</details>

<details>
<summary><h2 id="echo-show-5-2nd-gen">Echo Show 5 (2nd gen)</h2></summary>

Use [R0rt1z2](https://github.com/R0rt1z2)'s amonet 2 package for the Echo Show 5 (2nd gen), linked from R0rt1z2's [XDA thread](https://xdaforums.com/t/unlock-root-twrp-unbrick-amazon-echo-show-5-2nd-gen-2021-cronos.4772596/). Its `fastbrick` script unlocks the Show over USB and writes TWRP 3.7.0_9-0, which is what the image needs. A Show that runs R0rt1z2's LineageOS 18.1 image v0.5 or later is already on amonet 2 and ready as it is.

### What you need

- The Echo Show 5 (2nd gen), its power adapter and a USB cable that carries data.
- A computer with Linux, macOS or Windows. The package brings its own `fastboot`.
- The Show off Wi-Fi until it is unlocked, so Fire OS cannot update itself first. Check the XDA thread for the Fire OS versions the package supports.

### Run fastbrick

1. Download R0rt1z2's package for the Echo Show 5 (2nd gen) from the XDA thread and extract it.
2. Put the Show in fastboot mode. Unplug its power, then hold **Volume Down**, **Volume Up** and the **privacy button** together, plug the power back in and keep holding until the fastboot screen shows. Connect the Show to your computer.
3. From the extracted folder, run `./fastbrick.sh` on Linux and macOS. On Windows, run `fastbrick.bat`.

`fastbrick` rewrites the Show's bootloader, so never unplug the Show while it runs. If it says the bootloader is already unlocked, the Show was unlocked before. [Check its TWRP version](twrp.md#echo-show-5-2nd-gen). If it prints `3.2.3-0`, the Show is on amonet 1 and needs the update below. On the Echo Show 5 `fastbrick` writes TWRP itself and restarts into it, so the package's `fastboot-step.sh` is not needed. If the Show is in TWRP when `fastbrick` ends, skip that step.

### Updating from amonet 1

A Show unlocked earlier with amonet 1 has TWRP 3.2.3, which the image does not support. `fastbrick` does not run on a Show that is already unlocked. Install the amonet package from TWRP instead to update from amonet 1 to amonet 2. The first post of the [XDA thread](https://xdaforums.com/t/unlock-root-twrp-unbrick-amazon-echo-show-5-2nd-gen-2021-cronos.4772596/) has the full details.

1. Download `amonet-cronos-v2.0.1.zip` from the XDA thread. It is the same package `fastbrick` comes in. Do not extract it.
2. Connect the Show over USB and start TWRP with `adb reboot recovery`. [Getting into TWRP](twrp.md#echo-show-5-2nd-gen) covers a Show that does not boot.
3. Copy the zip to the Show and install it:

   ```sh
   adb push amonet-cronos-v2.0.1.zip /sdcard/
   adb shell twrp install /sdcard/amonet-cronos-v2.0.1.zip
   ```

The system that was on the Show does not boot on amonet 2, so install the image right after.

</details>

<details>
<summary><h2 id="echo-show-8-1st-gen">Echo Show 8 (1st gen)</h2></summary>

Use [R0rt1z2](https://github.com/R0rt1z2)'s amonet 2 package for the Echo Show 8 (1st gen), linked from R0rt1z2's [XDA thread](https://xdaforums.com/t/unlock-root-twrp-unbrick-amazon-echo-show-8-1st-gen-2019-crown.4766687/). It unlocks the Show over USB the same way as on the Echo Show 5 and writes TWRP 3.7.0_9-0, which is what the image needs.

### What you need

- The Echo Show 8 (1st gen), its power adapter and a USB cable that carries data.
- A computer with Linux or Windows. The package brings its own `fastboot`. On macOS it does not run as shipped. [This post](https://xdaforums.com/t/unlock-root-twrp-unbrick-amazon-echo-show-8-1st-gen-2019-crown.4766687/post-90798261) on the XDA thread has a workaround.
- The Show off Wi-Fi until it is unlocked, so Fire OS cannot update itself first. The package is known to work on Fire OS 6.5.7.4 (NS65741). Check the XDA thread for the other versions it supports.

### Run fastbrick

1. Download R0rt1z2's package for the Echo Show 8 (1st gen) from the XDA thread and extract it.
2. Put the Show in fastboot mode. Unplug its power, then hold **Volume Down**, **Volume Up** and the **privacy button** together, plug the power back in and keep holding until the fastboot screen shows. Connect the Show to your computer.
3. From the extracted folder, run `./fastbrick.sh` on Linux. On Windows, run `fastbrick.bat`.

`fastbrick` rewrites the Show's bootloader, so never unplug the Show while it runs. If it says the bootloader is already unlocked, the Show was unlocked before. [Check its TWRP version](twrp.md#echo-show-8-1st-gen). If it prints `3.2.3-0`, the Show is on amonet 1 and needs the update below. If the Show is not in TWRP when `fastbrick` ends, follow the next step in the package's instructions on the XDA thread.

### Updating from amonet 1

A Show unlocked earlier with amonet 1 has TWRP 3.2.3, which the image does not support. `fastbrick` does not run on a Show that is already unlocked. Install the amonet package from TWRP instead to update from amonet 1 to amonet 2. R0rt1z2's [update post](https://xdaforums.com/t/unlock-root-twrp-unbrick-amazon-echo-show-8-1st-gen-2019-crown.4766687/post-90694642) on the XDA thread has the full details.

1. Download `amonet-crown-v2.0.1.zip` from the XDA thread. It is the same package `fastbrick` comes in. Do not extract it.
2. Connect the Show over USB and start TWRP with `adb reboot recovery`. [Getting into TWRP](twrp.md#echo-show-8-1st-gen) covers a Show that does not boot.
3. Copy the zip to the Show and install it:

   ```sh
   adb push amonet-crown-v2.0.1.zip /sdcard/
   adb shell twrp install /sdcard/amonet-crown-v2.0.1.zip
   ```

The system that was on the Show does not boot on amonet 2, so install the image right after.

</details>

<details>
<summary><h2 id="echo-show-8-2nd-gen">Echo Show 8 (2nd gen)</h2></summary>

Use [R0rt1z2](https://github.com/R0rt1z2)'s saiyaku package for the Echo Show 8 (2nd gen), linked from R0rt1z2's [XDA thread](https://xdaforums.com/t/unlock-root-twrp-unbrick-amazon-echo-show-8-2nd-gen-2021-athena.4804958/). It unlocks the Show over USB and writes TWRP 3.7.0_9-0, which is what the image needs. This Show has a different chip from the other Echo Shows, so it is not unlocked with amonet or `fastbrick`.

> [!WARNING]
> saiyaku only works on the Fire OS versions the XDA thread lists. Check the Show's version before you run it. If the version is not listed, it is not supported.

### What you need

- The Echo Show 8 (2nd gen), its power adapter and a micro USB cable that carries data, plugged straight into the computer without a hub.
- A computer with Linux or Windows and Python 3 with `pyserial`. On Windows, also install the USB drivers the XDA thread names.
- `saiyaku-athena-v1.1.1.zip` from the XDA thread.

### Check the Show's Fire OS version

The XDA thread links the [list of supported versions](https://ftvdb.com/echo/firmware/com.amazon.athena.android.os/). The unlock for this guide was run on Fire OS 7575.1 (PS75751/7809).

1. Read the version on the Show under **Settings > Device Options > About**.
2. If it is a listed version, take the Show off Wi-Fi so Fire OS cannot update past the list before you unlock it.
3. If it is not listed, do not run saiyaku. Do not let Fire OS update to reach a listed version either. It installs the newest build, which can have the exploit patched. Fire OS cannot go back to an older version. Ask in the XDA thread first.

### Run saiyaku

Follow the steps in the XDA thread. In short:

1. Extract `saiyaku-athena-v1.1.1.zip` and install its one Python requirement with `pip install -r requirements.txt`.
2. Run `./meta-step.sh` on Linux or `meta-step.bat` on Windows, then connect the Show as the thread describes.
3. saiyaku prints the Fire OS version it finds on the Show. If that is not the version the Show's settings showed or not a listed one, stop and check the XDA thread before you go on.

saiyaku rewrites the Show's bootloader, so never unplug the Show while it runs. When it ends, the Show restarts into TWRP. After the unlock, hold **Volume Up** while plugging in the power to start TWRP. Hold **Volume Down** to start fastboot.

The unlock lives in the bootloader, the preloader and the recovery partition. The image never writes them. Do not write them with other tools either.

</details>

## Next

The device is ready for its image. [Getting into TWRP](twrp.md) covers starting TWRP and checking its version. The installation is in the device's guide, such as the [Echo Dot guide](echo-dot.md#installing).
