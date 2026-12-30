<p align="center"><img src="docs/images/banner.svg" alt="LightEMU" width="100%"></p>

<p align="center">
  <a href="https://github.com/colebolebole/LightEMU/releases/latest"><img alt="Latest release" src="https://img.shields.io/github/v/release/colebolebole/LightEMU?style=for-the-badge&color=1ea7e8"></a>
  <a href="https://github.com/colebolebole/LightEMU/releases"><img alt="Downloads" src="https://img.shields.io/github/downloads/colebolebole/LightEMU/total?style=for-the-badge&color=2ea44f"></a>
  <a href="LICENSE"><img alt="MIT License" src="https://img.shields.io/github/license/colebolebole/LightEMU?style=for-the-badge&color=f0b429"></a>
  <a href="https://github.com/colebolebole/LightEMU"><img alt="Stars" src="https://img.shields.io/github/stars/colebolebole/LightEMU?style=for-the-badge&color=8957e5"></a>
</p>
<p align="center">
  <a href="#-install"><img alt="Windows 10 and 11" src="https://img.shields.io/badge/Windows-10%20%7C%2011-0078D4?style=flat-square"></a>
  <a href="#-install"><img alt="Android 10 or later" src="https://img.shields.io/badge/Android-10%2B-3DDC84?style=flat-square&logo=android&logoColor=white"></a>
  <a href="#-what-works"><img alt="Runs Android 4.2.2" src="https://img.shields.io/badge/runs-Android%204.2.2-A4C639?style=flat-square&logo=android&logoColor=white"></a>
  <a href="#-what-works"><img alt="Up to 60 fps" src="https://img.shields.io/badge/up%20to-60%20fps-ff6b35?style=flat-square"></a>
  <a href="#-how-it-works"><img alt="QEMU 11.2" src="https://img.shields.io/badge/QEMU-11.2-FF6600?style=flat-square&logo=qemu&logoColor=white"></a>
  <a href="#-build"><img alt="Rust" src="https://img.shields.io/badge/Rust-2024-b7410e?style=flat-square&logo=rust&logoColor=white"></a>
  <a href="https://github.com/colebolebole/LightEMU/commits/main"><img alt="Last commit" src="https://img.shields.io/github/last-commit/colebolebole/LightEMU?style=flat-square"></a>
</p>

<p align="center">
  <b>Runs the original firmware of the Samsung Galaxy Light (SGH-T399, T-Mobile, 2013) on a Windows PC or an Android phone.</b><br>
  <a href="#-install">Install</a> · <a href="#-use-it">Use it</a> · <a href="#-what-works">What works</a> · <a href="#-how-it-works">How it works</a> · <a href="#-build">Build</a>
</p>

<p align="center"><img src="docs/images/screens.png" alt="The T399's first start, its home screen and its calculator, running in LightEMU" width="85%"></p>

## ✨ Features

| | |
|---|---|
| 🚀 **Fast** | Drawn by your own graphics chip, at up to 60 frames a second |
| 🔊 **Sound** | On Android, music plays on behind other apps and with the screen off |
| 📞 **Fake calls and texts** | Let the T399 ring, or receive a text from anyone you like |
| 💬 **Numbers that answer** (Android) | Call a number and hear your own sound, or text it and get your own automatic reply |
| 📁 **File import** | Music, photos and videos go straight into its Download folder |
| 🤏 **Touch and zoom** | Up to ten fingers on Android, Ctrl + drag on Windows |
| 🌐 **Internet** | Through an emulated 4G connection |
| 📦 **Apps** | Runs APKs for Android 4.2 on 32-bit ARM. The Windows version has a button to install them |

> [!NOTE]
> **You bring the firmware.** No Samsung firmware and no Android system files are included.
> LightEMU is not connected with Samsung, T-Mobile or Google. Their names only say what it is for.

## 📥 Install

You need the SGH-T399's firmware package (`.zip` or `.tar.md5`, about 0.9 GB, tested with `T399UVUAQE1`) and about 5 GB of space.

| | Get it | Then |
|---|---|---|
| 🪟 **Windows** 10 or 11, 64 bit | `LightEMU-…-windows.zip` from the [latest release](https://github.com/colebolebole/LightEMU/releases/latest) | Unpack it, start `lightemu.exe` and press **Download and set up**. It finds the firmware in your Downloads and fetches [the rest from Google](#what-comes-from-google) |
| 🤖 **Android** 10 or later, 64-bit ARM | `LightEMU-…-android.apk` from the [latest release](https://github.com/colebolebole/LightEMU/releases/latest) | Open it. The app asks for the firmware and offers to fetch the rest from Google |

Neither is signed by a known publisher, so Windows and Android warn about them. The Android version needs a fast phone; so far it has been tried on one, with a Snapdragon SM8850.

## 🎮 Use it

**On Android**, tap **Turn on**. The three dots at the bottom right have fake calls, fake texts, numbers that answer, file import and **Turn off**.

**On Windows**, start `lightemu.exe` and press **Turn on**. The T399 gets a window of its own.

<p align="center"><img src="docs/images/window.png" alt="LightEMU's window on Windows, with its buttons" width="430"></p>

| Key | Does | | Key | Does |
|---|---|---|---|---|
| <kbd>Home</kbd> | Home | | <kbd>F7</kbd> | Power; hold it to turn off |
| <kbd>Esc</kbd> or right click | Back | | <kbd>Ctrl</kbd> + drag | Zoom with two fingers |
| <kbd>F2</kbd> | Menu | | | |

The very first start prepares every app and takes over a minute. Later ones take 11 to 16 seconds on the PC and phone it was made on.

<details>
<summary><b>From a terminal</b></summary>

```text
lightemu import <file> [--download]   --download: fetch the rest from Google and agree to its licence
lightemu run [--headless] [--put <file>] [--shot <png>] [--seconds <n>]
lightemu reset
```

</details>

## ✅ What works

| Works | Does not |
|---|---|
| Setup, lock screen, TouchWiz, stock apps | Real calls and texts, **emergency calls included** |
| Touch, graphics, sound | Wi-Fi, Bluetooth, NFC |
| Internet, storage, installing apps | The real camera: a test pattern stands in |
| Fake calls, fake texts, file import | TrustZone and DRM |

<details>
<summary><b>Known quirks</b></summary>

- The clock in the status bar can lag for a few minutes after a start.
- Installing an app can take a minute: the T399 first asks a Google checking service that no longer answers it.
- Many of today's websites and online services refuse software this old.
- Carrier IQ and S Voice only crash here, so they are turned off on the first start.

</details>

> [!WARNING]
> This firmware has had no security updates since 2017, and on Windows `adb` on it is open to programs on your PC. Do not keep anything important on it.

## 🔧 How it works

Droidmony, which inspired this, can run its firmware straight on the phone's CPU. The T399's is 32-bit ARM, so here the CPU is
emulated, by QEMU 11.2 with a board of our own. Samsung's kernel needs the real Exynos 3470 board; Google's
emulator kernel takes its place, and everything above it is Samsung's.

<details>
<summary><b>Which part does what</b></summary>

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

</details>

More: [the Android version](docs/android.md) · [the Windows version](docs/windows.md)

### What comes from Google

LightEMU downloads two packages when you set it up, checks their SHA-256 and keeps them. Both are under Google's [Android SDK licence](https://developer.android.com/studio/terms).

| File | What for |
|---|---|
| [`armeabi-v7a-17_r06.zip`](https://dl.google.com/android/repository/sys-img/android/armeabi-v7a-17_r06.zip) | A kernel and drivers for the emulated board |
| [`platform-tools_r37.0.4-win.zip`](https://dl.google.com/android/repository/platform-tools_r37.0.4-win.zip) | Only on Windows: adb, for installing apps and for screenshots |

On a PC without internet, put both files next to `lightemu.exe` as they are.

## 🛠 Build

| | |
|---|---|
| The Windows program | `cargo build --release` |
| The engines | `android/build-engine.sh`, `android/build-gl.sh`, `windows/build-engine.sh` |
| The Android app | `android/build-app.sh` |
| The ARM helpers in `guest/` | Checked in built; `guest/build.sh` rebuilds them |
| A release | `release/build.sh` |

What each needs is in [docs/android.md](docs/android.md) and [docs/windows.md](docs/windows.md).

## 📄 Licence

LightEMU is under the [MIT License](LICENSE), except:

- `android/qemu/` and `windows/engine/` become part of QEMU and are under GPL-2.0-or-later, as their files say.
- `android/gl/` is under Apache-2.0; its `gen/` and `shims/` come from Google's `android-emugl`.
- `android/support/slirp.patch` is under libslirp's BSD licence, `windows/zlib/` under zlib's.

The built engine contains QEMU and so is under the GPL, version 2, as a whole. Its sources are this repository and `engine-sources.tar` of the same release.
`THIRD-PARTY.txt` in the packages has the licences of everything built in.

## 🙏 Thanks

To [Droidmony](https://github.com/NarYuki/Droidmony) for the idea, and to [QEMU](https://www.qemu.org), [ANGLE](https://chromium.googlesource.com/angle/angle) and the Android emulator, on which this is built.
