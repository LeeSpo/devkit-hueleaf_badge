# HueLeaf photo album firmware

**For the original OSPTEK HueLeaf Base · ESP32-C5 · 3.7-inch six-color display (480 × 720)**

[Download firmware and desktop tools](https://github.com/LeeSpo/devkit-hueleaf_badge/releases) · [Installer guide in Chinese](tools/hueleaf-workspace/README.md) · [简体中文](README.md)

Transfer photos over USB, unplug the frame and browse with the buttons or start a timed slideshow. Everyday viewing works offline without a phone. This is a community project independent of OSPTEK.

<p align="center"><img src="docs/images/device_photo.jpg" alt="Original HueLeaf Base with a six-color display" width="380"></p>

| Task | What you need |
| --- | --- |
| Store photos, browse and play a slideshow | Original Base and a FAT32 microSD / TF card |
| Install firmware, manage photos or set the clock | Windows, macOS or Linux, a USB data cable and Python **3.12.x** |
| Control the gallery from a phone | v2 firmware, the Android client and Bluetooth. Initial setup uses a computer |
| Display one photo over USB without a card | Development feature requiring compatible firmware and tools. Use a card with v2.0.0 |

> **Check your board before installing.** A matching chip or display size alone does not establish compatibility. Moving from stock firmware or v1 to v2 replaces the factory application area. Keep this unit’s full flash backup and matching `.sha256` file to restore its original layout.

## Download and install

1. Open [Releases](https://github.com/LeeSpo/devkit-hueleaf_badge/releases) and choose a **HueLeaf v2.x** firmware release without the **Pre-release** badge. Initial setup needs internet access for Python packages. You can skip the source archives, Git and ESP-IDF.
2. Download and extract **`hueleaf-installer.zip`**. It includes the desktop photo tool. The installer can download firmware by version. For manual selection, also download **`hueleaf-firmware-VERSION.bin`** from the same release.
3. Back up important photos. With the frame off, insert the FAT32 card. Check for a leftover `/update/firmware.bin` and remove it from the update directory before startup. Connect the frame using the data cable.

| System | Start the installer from the extracted directory |
| --- | --- |
| Windows | Double-click `install.bat` |
| macOS | Double-click `install.command` or run `bash hueleaf.sh` |
| Linux | Run `bash hueleaf.sh` |

4. Choose **安装固件** (Install firmware), select a version or enter the local installation BIN path, then check the serial port. The tool backs up the full 4 MiB of flash first. Note the backup location and review the migration warning before confirming. Leave the device connected until installation finishes.
5. **Already on v2?** Follow the same process. Updates within the same layout preserve the Bluetooth pairing partition. Update the desktop tool as well.

**Three different files use the BIN extension.** Give the release BIN to the USB installer. Photo frames go in `/img/`. Card updates require a standalone application image matching the installed layout. Never rename a release BIN for a card update or write it as a whole-flash backup.

With the older installer shipped in v2.0.0, prefer selecting a release by version. It also accepts arbitrary BIN files, so verify the name and source before choosing a local file.

## Display your first photo

1. Select **打开传图 GUI** in the installer. On first use it installs image conversion packages and opens a local page in your browser.
2. Select the serial port, drop a photo into **传图片**, then crop or rotate it and check the six-color preview.
3. Click **发送到相框** (Send). Send more photos if needed. Click **结束传图** (Finish transfer) to release the buttons.
4. Go to **图库与轮播** (Gallery and slideshow) and click **显示** (Display) next to the photo. Sending saves the file and leaves the current picture on screen.

See the [desktop guide](tools/hueleaf-push/README.md) for batch uploads, ordering and CLI commands.

## Buttons and slideshow

Wait for startup, refresh or upload to finish before pressing a button.

| Action | Viewing a photo | In the monochrome picker |
| --- | --- | --- |
| Press BOOT | Previous photo | Move down |
| Hold BOOT for about a second | Open picker | Display selection |
| Press Power | Next photo | Next page, or move up with tap navigation on |
| Double-tap with `tap_next=1` | Next photo | Next page |

- **Slideshow** — Select photos and set the interval in **图库与轮播**, then click **保存更改** (Save changes). USB data connections pause the timer. Unplug to start it. The frame sleeps between updates. Holding Power shuts it down and stops the slideshow.
- **Display** — Hide the time, battery level and photo number under **相框显示** (Display settings). These values update on refresh.
- **Android remote** — [Client source and build instructions](android/hueleaf-remote/README.md) are available. The v2.0.0 release contains no APK and no separate APK has been published yet. If you have built the client, set a four-digit Bluetooth PIN over USB in **相框显示**, restart the frame and scan with the same PIN in the app. Use USB to transfer photos.

<details>
<summary>Card layout, settings and command line</summary>

| Card path | Purpose |
| --- | --- |
| `/img/*.bin` | Six-color frames, 172800 bytes each, converted by the desktop tool |
| `/img/index.txt` | Optional ordering, one filename per line. Defaults to filename order |
| `/img/slideshow.txt` | Optional slideshow selection |
| `/img/.labels/` | Picker labels generated by the desktop tool |
| `/hueleaf.cfg` | One `key=value` per line. Comments start with `#` |

Set `slideshow_enabled=1` to enable playback and `slideshow_interval_min=60` to change the interval in minutes (1–10080). `tap_wake=1` enables double-tap wake in ordinary slideshow mode. Bluetooth mode manages wake separately. `tap_next=1` enables tap navigation and `mono_fast=0` disables monochrome fast refresh. The last two settings persist. Explicitly set `tap_next=0` or `mono_fast=1` and restart to reset them.

From the extracted directory, run `bash hueleaf.sh gui` or `install.bat gui` on Windows. From a source checkout, run `./tools/hueleaf-workspace/hueleaf.sh gui`. With dependencies installed you can also run `python3 hueleaf_gui.py` under `tools/hueleaf-push/`.

</details>

## Troubleshooting and recovery

**Missing port?** Check the cable supports data and close other programs using the port. To enter download mode, hold BOOT, press and release RST, then release BOOT. Select the port again.

**Screen flashing or taking a while?** A full six-color refresh can take tens of seconds. MonoFast menus may flash on first use or periodic cleanup. Wait until the display settles.

**Returning to stock?** Locate the full backup made on this device before the first migration. Check its identity and checksum using the [recovery guide](firmware/hueleaf-gallery/docs/flash-layout.md). For routine firmware upgrades, simply use the installer.

## Development and references

[Releases](https://github.com/LeeSpo/devkit-hueleaf_badge/releases) lists published builds. The `dev` branch includes unreleased features. The v1 line that retained the factory app is archived.

- [Firmware](firmware/hueleaf-gallery/README.md) · [Branches and archives](firmware/hueleaf-gallery/docs/branches.md) · [Release history](firmware/hueleaf-gallery/docs/release-notes.md)
- [BLE protocol](firmware/hueleaf-gallery/docs/ble-protocol.md) · [Remote and sleep](firmware/hueleaf-gallery/docs/remote-control.md) · [Software test records](firmware/hueleaf-gallery/docs/remote-validation.md)
- [OSPTEK upstream](https://github.com/osptek/devkit-hueleaf_base) · [Original schematic](hardware/HueLeaf_Base_Schematic_V1.0.pdf) · [Placement](hardware/HueLeaf_Base_Placement.pdf) · [Upstream examples](examples/)

## License and credits

This project uses [GPL-3.0](LICENSE). The [MonoFast waveform driver](firmware/hueleaf-gallery/main/screen_driver/mono_fast.c) is ported from kirmisaki’s [FrameFilm](https://github.com/kirmisaki/FrameFilm) (GPL-3.0-or-later). Upstream examples retain [Apache-2.0](LICENSE-APACHE-2.0). Hardware files and documentation in `hardware/` and `docs/` use [CC BY-NC-SA 4.0](LICENSE-CC-BY-NC-SA-4.0). Other third-party components retain their own licenses.
