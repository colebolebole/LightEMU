# LightEMU

Runs the firmware of the Samsung Galaxy Light (SGH-T399, T-Mobile, Android 4.2.2) on a Windows PC or an Android phone.
No Samsung firmware and no Android system files are included; you add those yourself. Inspired by [Droidmony](https://github.com/NarYuki/Droidmony).

Not connected with Samsung, T-Mobile or Google. Their names are only used to say what this is for.

## Install

From the [latest release](https://github.com/colebolebole/LightEMU/releases/latest):

- **Windows 10 or 11, 64 bit:** unpack `LightEMU-1.1.0-windows.zip` and follow `READ ME FIRST.txt` in it. Two packages from Google go into its
  `engine` folder ([below](#the-engine-folder)).
- **Android 10 or later, 64-bit ARM:** install `LightEMU-1.1.0-android.apk`. The app asks for the firmware and offers to fetch what it needs from Google.
  It needs a fast phone: it has been tried on one only, with a Snapdragon SM8850.

Both need the firmware package of the SGH-T399 (about 0.9 GB) and about 4 GB of space. Neither program is signed by a known publisher, so Windows and
Android warn about them.

## Use on Windows

1. Put the firmware package (`.zip` or `.tar.md5`) in `firmware/`. Tested with `T399UVUAQE1`.
2. Start `lightemu.exe` and import it.
3. Turn the phone on. The first start prepares every app and takes longer (70 s on the PC it was made on); later ones take 11 to 16 s.

The phone has its own window. Keys: Home = Home, Esc = Back, F2 = Menu, F7 = Power; right click = Back. Hold Ctrl and drag to zoom
with two fingers. Hold the power key to turn the phone off. Letters are typed on the phone's own on-screen keyboard.

Fake calls, fake texts, importing files into the phone's Download folder, installing apps and screenshots are buttons in LightEMU's window.

From a terminal: `lightemu import <file>`, `lightemu run [--headless] [--put <file>] [--shot <png>] [--seconds <n>]`, `lightemu reset`.

## What works, and what does not

Works: setup, lock screen, TouchWiz, stock apps, touch, GPU graphics at up to 60 frames a second, sound (on Android also behind other apps, for music), internet through an emulated
4G connection, internal storage, installing APKs that support 32-bit ARM and Android 4.2.

Does not: real calls and texts (outgoing calls only ring, texts are refused), Wi-Fi,
Bluetooth, NFC, the real camera (Android's test pattern stands in), TrustZone and DRM.
The clock in the status bar can lag for a few minutes after a start.
Carrier IQ and S Voice only crash here, so they are turned off on the first start.

Installing an app can take a minute: the phone first asks a Google checking service that no longer answers it.
Many of today's websites and online services refuse software this old.

The phone gets no security updates since 2017 and `adb` on it is open to programs on this PC. Do not
keep anything important on it.

## How it works

Droidmony can run its firmware straight on the phone's CPU. The T399's is 32-bit ARM, so here the CPU is
emulated, by QEMU 11.2 with a board of our own. Samsung's kernel needs the real Exynos 3470 board; Google's
emulator kernel takes its place, and everything above it is Samsung's.

| Part | What it does |
|---|---|
| `core/src/firmware.rs` | Reads the package, checks its MD5, unpacks the sparse `system.img` |
| `core/src/ext4.rs` | Reads the system image. Two text files in our copy are replaced: `egl.cfg` (graphics driver) and `audio_policy.conf` |
| `core/src/kernel.rs` | Patches the emulator kernel in 13 instructions so that NEON code runs, and in 4 to remove a hang of Linux 3.10.0 |
| `core/src/ramdisk.rs` | Samsung's startup ramdisk without the services for missing hardware, plus Google's emulator drivers |
| `core/src/mkfs.rs` | Makes the empty data partition |
| `src/phone.rs`, `src/gui.rs` | Starts and controls the engine; the app's window |
| `android/qemu/`, `android/gl/` | The engine for both platforms: board, modem, sound, graphics |
| `windows/` | The engine's Windows part; see [docs/windows.md](docs/windows.md) |
| `guest/` | Startup script and three small ARM helpers: `lelogd` stands in for the missing Android log device (read `/dev/lelog`), `settime` sets the clock, `receive` takes files from the Android app |

Two things cost time and are worth knowing: the emulated CPU must be a Cortex-A15, because Samsung's libraries
use hardware division that the emulator's default Cortex-A8 gets wrong without a word; and Samsung's `sdcard`
service needs a kernel file system that is not there, so Google's is used.

## The engine folder

From <https://dl.google.com/android/repository/>, under Google's SDK licence:

| File | Goes to |
|---|---|
| `platform-tools_r37.0.4-win.zip` | `engine/platform-tools` |
| `sys-img/android/armeabi-v7a-17_r06.zip` | `engine/system-images/android-17/default/armeabi-v7a` |

`engine/lightemu` is our own engine, built by `windows/build-engine.sh` ([docs/windows.md](docs/windows.md)).

The Android app is in `android/`; see [docs/android.md](docs/android.md).

## Build

`cargo build --release`. The ARM helpers are checked in built; `guest/build.sh` rebuilds them with devkitARM.

`release/build.sh` makes the files of a release.

## Licence

LightEMU is under the [MIT License](LICENSE), except:

- `android/qemu/` and `windows/engine/` become part of QEMU and are under GPL-2.0-or-later, as their files say.
- `android/gl/` is under Apache-2.0; its `gen/` and `shims/` come from Google's `android-emugl`.
- `android/support/slirp.patch` is under libslirp's BSD licence, `windows/zlib/` under zlib's.

The built engine contains QEMU and so is under the GPL, version 2, as a whole. Its sources are this repository and `engine-sources.tar` of the same release.
`THIRD-PARTY.txt` in the packages has the licences of everything built in.
