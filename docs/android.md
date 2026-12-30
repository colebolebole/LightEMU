# The Android version

State (2026-12-29): there is an app, and it runs on a real phone (OnePlus, Android 17). It sets the T399 up from the
two packages, shows its screen, plays its sound, passes on touch and the keys Power, Menu, Home and Back, pauses while another app is in
front (but not its music), and turns off cleanly. Not there yet: the microphone, the phone's battery state, keys for the T399's own volume.

In the app on that phone: setting up 8 s; the very first start 108 s; a later start about 15 s to the lock screen; swiping
between home pages 39 and 48 frames a second (as SurfaceFlinger counts them), 2.5 minutes after the very first start. Android
gives an app in front, and a "game" at that, a higher clock (2.7 to 3.1 GHz) than the shell had in the tests below.

**Speed now** (2026-12-29, second round), in the app on that phone, 45 s or more after the start, the finger always moving:

| | Before | Now |
|---|---|---|
| Swiping between home pages | 37 to 42 frames/s, 40 to 60 % late | 62 (all), 0 % late |
| Scrolling Settings | 47 to 52 frames/s, 15 to 30 % late | 61 to 62, 0 to 2 % late |
| A counting loop in the T399's shell | 1.9 to 2.1 s | 1.05 to 1.35 s |
| Android reports it has booted | not measured the same way | 11 to 12 s |
| Opening Gallery, Calendar | 1.2 to 1.3 s, 0.9 s | about the same, 0.7 to 0.8 s |

(SurfaceFlinger counts in whole milliseconds: 62 is 60.) Idle, it uses about 10 % of one core. The first round, below, was measured from the
shell, where phones clock lower.

Speed on a real phone (OnePlus, Snapdragon SM8850, Adreno 840, Android 17), started from `adb shell` from the same
saved disk, phone screen lit, the fast cores held at 1.6 GHz of their 4.6 by the phone's power management:

| | Before | Now, 2 cores | Now, 4 cores |
|---|---|---|---|
| Phone cores allowed (`taskset`) | the 2 fast ones | the 2 fast ones | all |
| Android reports it has booted | 49 s | 28 s | 50 s |
| Home screen usable | about 80 s | 37 s | after 74 s |
| Swiping, 80 s after the start | 4 to 8 frames/s | 23 to 25 | 18 to 21 |
| Swiping, 105 s after the start | 10 to 11 frames/s | 39 to 44 | 16 to 22 |

Two emulated cores on the two fast ones are best there: with four on all, the phone lowers the clock to about 1 GHz. During the
very first start 29 threads of Samsung's package scanner fight over one lock, and more cores do not help that part.
It now takes 195 s with two cores and 280 s with one (before: not measured cleanly).

Not measured: battery use and hours of running. With the phone's
screen off the clock falls to 0.7 to 0.9 GHz and everything crawls.

Speed in the PC's test device, before these changes: the first start takes about 5 minutes, later ones about 50 seconds; swiping between home pages in the first
minute after starting gave 14 frames a second. The emulated CPU is the limit (one thread, at 96 %), not drawing (24 %).

Known faults: for
the first minutes after a start broadcasts are slow, and the status bar clock can lag. `guest/host.sh` turns off, once, what
cannot work: Carrier IQ and S Voice, which crash, and `org.simalliance.openmobileapi.service`, which waits for a security
chip on the SIM card and so blocks all broadcasts.

## Engine

Current QEMU, built with the Android NDK as a library inside the app. The Windows version has the same engine as a program
of its own: see [windows.md](windows.md). The "ranchu" board of Google's 2016 emulator, for which the guest kernel is made, is
QEMU's standard `virt` machine plus five devices, so only those need adding.
Read from the running phone's device tree:

| Device | `compatible` | Address, size | SPI | On Android it connects to |
|---|---|---|---|---|
| Screen | `generic,goldfish-fb` | 0x9010000, 0x100 | 2 | a `SurfaceView` |
| Battery | `generic,goldfish-battery` | 0x9020000, 0x1000 | 3 | the phone's battery state |
| Sound | `generic,goldfish-audio` | 0x9030000, 0x100 | 4 | nothing: the guest kernel has no driver. The pipe carries it |
| Keys and touch | `generic,goldfish-events-keypad` | 0x9040000, 0x1000 | 5 | touch, Back, Home |
| Pipe | `generic,android-pipe` | 0xa010000, 0x2000 | 6 | see below |

The same as `virt`: GIC at 0x8000000 and 0x8010000, PL011 at 0x9000000 (SPI 1), 32 virtio-mmio slots from
0xa000000 (0x200 apart, SPI 16 on), RAM from 0x40000000 (1 GiB), Cortex-A15 (one in the 2016 emulator, one to four here,
started through PSCI). The root node must be
`compatible = "ranchu"` and `/firmware/android` must have `hardware = "ranchu"`. Disks: vda system, vdb cache, vdc data.

The command line is `qemu=1 androidboot.hardware=ranchu console=ttyAMA0,38400 android.qemud=1 qemu.gles=1 ndns=1`.

## The app

`android/app`, in Java without libraries, built by `android/build-app.sh` with the SDK's own tools (no Gradle). It needs
Android 10. `sh android/build-app.sh <work folder>` gives `android/out/LightEMU-arm64.apk`; `... arm64 debug` a version that
`run-as` can look into. Both are signed with `android/app/key.jks`: keep it, or updates cannot be installed over old versions.

- `MainActivity`: setting up, "Turn on", and the screen. `PhoneView` lays the T399's screen and keys out.
- `EngineService`: a process of its own, `:engine`, that loads QEMU as a library, `liblightemu-qemu.so`. It ends with QEMU, and
  the app then looks at the last line of `engine.log`: "off" means all went well. As a foreground service it lives on, paused,
  behind other apps.
- `android/qemu/app.c`: the native methods. The window goes straight to the renderer, which draws each frame in it, so none is
  read back. The engine's threads stay on the phone's fastest cores.
- `Importer` with `android/importer`: `lightemu-core` as a library. It takes the firmware and Google's package as open files,
  so the app needs no access to storage. Google's package can also be downloaded; its SHA-256 is checked.
- `guest/host.sh` in the T399 listens on the pipe `lightemu`: it sets the clock after a pause, and writes the disks before
  turning off. If it does not answer within 15 seconds, the app ends the engine.
- `assets/ramdisk`, from `core/examples/update.rs`: LightEMU's own files for the T399. The app puts them after the ramdisk made
  at import each time it starts the T399, and Linux lets the later files win. So a new version of the app needs no new import.
- A file `t399/adb` in the app's folder (debug version, `run-as org.lightemu touch files/t399/adb`) opens port 5565 for `adb`.

The app has QEMU in it, which is under GPL 2: whoever gets the app must be offered its source, that is, this project.

## Services behind the pipe

- `opengles`: the guest's OpenGL ES calls as a byte stream. TouchWiz needs OpenGL ES 2, so this is required.
  Google's decoder (`distrib/android-emugl` in `platform/external/qemu`) can feed the phone's own OpenGL ES driver.
- `qemud:gsm`: a modem that answers AT commands; see below.
- `lightemu`: ours, between the app and `guest/host.sh`.
- `lightemu-audio`: ours, the T399's sound; see below.
- `lightemu-files`: ours, files from the app; see below.
- `lightemu-vsync`: ours, the rhythm of the screen; see Speed.
- `qemud:boot-properties`: `qemu.le.time`, `ro.opengles.version`, `qemu.sf.lcd_density`, `qemu.hw.mainkeys`.
- `qemud:sensors`, `qemud:hw-control`, `qemud:gps`, `qemud:camera`: can answer "nothing here" at first.

## Building and trying it

`android/build-engine.sh <folder without spaces>` builds QEMU for arm64 and x86_64 into `android/out`; it needs the NDK,
Python and an MSYS2 or Git Bash with `make`. The sources go in `android/dl`:

`qemu-11.2.0.tar.xz` (download.qemu.org), `glib-2.86.5.tar.xz` (download.gnome.org), `pcre2-10.45.tar.bz2` and
`libffi-3.4.8.tar.gz` (GitHub releases), `libslirp-v4.9.1.tar.gz` (gitlab.freedesktop.org),
`android-emugl.tar.gz` (android.googlesource.com, `platform/external/qemu`, branch `emu-2.7-release`, folder
`android/android-emugl`), `meson-1.13.1-py3-none-any.whl` and `ninja-1.13.2-py3-none-win_amd64.whl` (PyPI).

Our own part of QEMU is `android/qemu`, which `apply.sh` adds to a clean tree: the board (`ranchu.c`), its screen, touch
panel and battery (`goldfish.c`), changes to QEMU itself (`speed.patch`), the pipe (`pipe.c`), the modem (`modem.c`), the shared screen (`frames.c`, `frames.h`), and a header for what older Android lacks.

`android/run-test.sh -qmp tcp:127.0.0.1:4444,server,nowait` starts the T399 from `adb shell`. `android/qmp.py` then takes
pictures of its screen and touches it from the PC.

What the kernel's drivers taught us: the screen can be 16 or 32 bits deep (register 0x24 says which; we use 16, as the old
emulator did). The touch panel reports up to ten fingers in Linux's slots (the
driver makes as many slots as the maximum of `ABS_MT_SLOT` says). It offers only the phone's own keys, because Android hides its on-screen keyboard when it sees
letter keys. The pipe driver knows two protocols: it writes 2 to register
0x24 and reads it back, and an answer of 0 or 1 selects the older one, which Google's 2016 emulator speaks. We use the newer
one (`pipe.c`): it gives physical addresses and up to 160 pieces per command. The layout of its command page differs from
the public Linux driver's; the comment in `pipe.c` has it.

### Speed

What made the difference, found with `simpleperf` from the NDK (push it and an unstripped `qemu-system-arm`):

- `minimum_page_bits = 12` in `ranchu.c`. Without it QEMU uses pages of 1 KiB and takes every page of 4 KiB for a "large"
  one, so any change to a mapping emptied the whole TLB.
- `speed.patch`, for QEMU itself. The TLBs of the last 8 address spaces are kept, so a switch between processes costs little;
  single pages are removed from other cores without stopping them; a short route finds the code after a jump.
- More than one core.
- Android 10 (API 29) as the oldest version, which has fast thread-local variables; and no wiping of registers and variables.
- `frames.c` stops looking for changes in the old frame buffer once OpenGL ES draws.
- `init.ranchu.rc` gives Dalvik more spare memory, so it collects garbage less often.

The second round, after `th` and `simpleperf` showed that both emulated cores mostly *waited* while frames were late:

- **The rhythm.** The guest kernel has 100 ticks a second and no finer timer, so SurfaceFlinger's 60 frames a second came 20, 20 and 10 ms
  apart. `guest/hwcomposer.c` is a display driver that takes the rhythm from the phone's own screen (`vsync.c`, pipe
  `lightemu-vsync`). This made the largest difference. Samsung's SurfaceFlinger waits for `Exynos.HWCService` once there is such a driver,
  so the driver starts that too.
- **Answers ahead** (`foresee` in `render.cpp`). Each frame had 11 calls for whose answer the guest stopped, about 5 ms in all. Most can be
  answered as they are sent; others that need the unfinished frame wait for it instead (`await`), but only for frames that were sent
  before they asked. Without that rule SurfaceFlinger could wait for a frame of its own, and the picture stood still for good. To
  check changes there, put random sleeps into the loop of `serve`: the old logic then froze within seconds.
- **Jumps** (`gen_jump_ptr` in `speed.patch`). Returns and calls to other pages look into the jump cache in generated code, not in a helper.
  The cache is larger, keeps processes and the two states of the VFP apart, and is not emptied for pages without code.
- Interrupts are turned off and on in generated code; blocks know their address (no `CF_PCREL`); no emulated PMU; `can_do_io` only with icount.
- QEMU is built with link-time optimisation.
- The drawing threads leave the two fastest cores to the emulated ones, and `speed_look` in `app.c` tells Android's performance hints that
  the emulated cores are behind while they are busy, so they run at the highest clock the phone allows.
- Android's log is off, unless the file `log` lies beside the disks in a debug build (or `lelog` is among the kernel's options).

The third round, after `simpleperf` showed that QEMU itself and the phone's kernel each took as much time as the translated code:

- **Fewer system calls and locks** (`speed.patch`). SEV, which Linux does at each release of a spinlock, only wakes a core that sleeps in WFE; WFE
  looks for 5 microseconds before it sleeps. The clock is read, and system calls and page faults begin and end, without QEMU's big lock, and who wants that
  lock tries for a moment before sleeping.
- **Faster translation.** The constants of a block are in a plain table, not in GLib's; the blocks of a region in a sorted list, not in a tree.
- **The kernel forgets less** (`patch_tlb` in `core/src/kernel.rs`, see Kernel). Starting a process gained most from this.
- Removing data pages of the kernel no longer searches the jump cache.
- **Profile.** `android/qemu/engine.profdata` tells the compiler which parts of QEMU are used most.

On a OnePlus CPH2749, averages of two runs each from the same disks, 2026-12-30:

| | 1.2.0 | Third round |
|---|---|---|
| Start | 11.3 s | 9.6 s |
| Music, Contacts | 1.72 s, 1.45 s | 1.12 s, 0.92 s |
| Calendar, Calculator | 0.76 s, 0.60 s | 0.55 s, 0.47 s |
| 150 small programs | 1.45 s | 0.92 s |
| Processor time for all of it | 83 s | 67 s |
| Swiping | 60 a second | 60 a second |

For about 33 s after it is switched on, the T399 starts Samsung's, Google's and T-Mobile's programs, which fill both cores; swiping then
pauses for 50 to 200 ms at times. Three cores for that time and two afterwards (all programs in a cpuset of two, those tied to the phone's
fast cores) were tried on a Galaxy S25+, two cool runs each: 4 pauses over 40 ms instead of 24, but the start took 10.9 s instead of 10.3,
apps opened up to 5 % slower and it took 10 % more processor time. So it stays at two. Switching a core off makes this kernel panic.

#### Profile

`PROFILE=make sh android/build-engine.sh <work folder> x86_64` builds a QEMU that counts, into `android/out/x86_64-profile`. Run it with
`LLVM_PROFILE_FILE=<file>.profraw` through a start, some apps and swiping, and end it with `quit` over QMP, or it writes nothing. Then
`llvm-profdata merge -o android/qemu/engine.profdata <file>.profraw`. The one from x86_64 serves arm64 as well; make a new one after larger
changes to `speed.patch`. An old one does no harm, it only helps less. `PROFILE=none` builds without.

The Android emulator for x86_64 can run arm64 programs, which tries the parts for phones without one: the app's kernel update works there.
The arm64 engine only comes as far as Android's first programs (about 38 s), then the emulator's translator runs out of memory for code
(`mmap_posix.cc` in `engine.log`). Version 1.2.0, which works on phones, ends there in the same way.

`android/build-app.sh <work folder> arm64 test` makes a debug build that installs beside the real app with a T399 of its own; use that for
measurements. Building the renderer with `GLFLAGS=-DLIGHTEMU_STATS` writes to `engine.log` what each frame takes.
Tested: 640 checksums in 8 jobs while swiping, 2,500 random actions. Samsung's Settings crashes in such tests by itself, at its
Bluetooth switch.

The patch bends one rule: an access that another core has already begun may still finish after its page was removed. A real
ARM would wait for it. It should matter only if the phone suspends a core at exactly that moment. Checked with 640
checksums in 8 parallel jobs that start many short-lived processes, on 4 cores, and 700 random actions on 2: no fault.

### Graphics

`android/gl`, built by `android/build-gl.sh`, is a library that QEMU loads (`-M ranchu,gl=<file>`). Each guest thread that
draws has a pipe, and here a thread with a real OpenGL ES context. Google's generated decoders (`gen/`) turn the stream back
into calls. `render.cpp` does the window system part: a guest window is a pbuffer, and each finished frame is copied to a
"colour buffer", an RGBA texture shared between contexts as an EGLImage, with the top row first. The one that
SurfaceFlinger posts is read back into the shared screen file.

Guest windows without alpha are still drawn in RGBA surfaces (`gDrawn`): OpenGL ES forbids the copy otherwise, and Adreno,
unlike the PC's driver, enforces it, which left the screen empty.

The guest is told only of extensions that Android 4.2's driver can pass on. `LIGHTEMU_GL_CHECK=1` reports OpenGL errors,
but also hides them from the guest, so always test without it too: SurfaceFlinger drops the picture on any error it finds.
Reading each frame back costs time; drawing straight to the app's surface would save it.

### Colours

Google's `gralloc.ranchu.so` in the T399 labels blue-green-red memory as red-green-blue. Samsung's startup animation uses such memory, and
came out with red and blue swapped. `guest/hwcomposer.c` runs where all of it is handed out and corrects the label.

### Sound

The kernel has no sound driver. `guest/audio.c` is an audio module for Android 4.2: it loads Samsung's silent one and replaces
its function `write`, which sends the sound (44.1 kHz, stereo, 16 bits) down the pipe `lightemu-audio`. Going through Samsung's
module avoids guessing the fields that Samsung added to Android's structures. `guest/build.sh` builds it with the NDK.

`android/qemu/audio.c` plays it with AAudio. It takes no more than 60 ms ahead, which keeps the T399 at the right speed, and
up to 200 ms after gaps. After 3 seconds of silence it gives the output back. `LIGHTEMU_SOUND=<file>` records what is played.
Checked: a tone of 20 s took 20.0 s and had no gaps, on the test device; no dropouts counted on the phone. While the T399
starts, its jingle can have gaps. `guest/host.sh` once sets the T399's volume to the maximum; the phone's keys do the rest.

Behind other apps the T399 pauses, unless it plays music (`Music.java`). Sound alone is not enough, or a game would run on without its
player. So `host.sh` looks in `dumpsys audio`: with a music player, the same app has the audio focus and the media buttons. (A service in
the foreground is no sign: Samsung's player has none while one looks at it.) While music plays, the app holds a wake lock and the
phone's audio focus: a call pauses the T399 until it is over, another player pauses it for good. It also pauses after 15 seconds without
sound. Nobody sees the pictures then, so the T399 gets only 2 beats a second for drawing (`vsync.c`): 12 to 20 % of one core on the test
device.

### Names

The T399 asks 10.0.2.3 for the addresses of servers. libslirp would pass that on to the server in `/etc/resolv.conf`, which
Android lacks, so `android/support/slirp.patch` sends the questions to `android/qemu/dns.c`, and that to Android's own
resolver. Until then no name could be looked up in the app, and Samsung's setup stayed at "In progress..." at the Samsung account.

### Modem

Google's `rild` loads the reference radio driver, `/system/lib/libreference-ril.so`, which Samsung left in the T399's own
system. It sends AT commands through the pipe `qemud:gsm`, unframed, and `modem.c` answers them:

- SIM card: the few files Android reads, one entry each in `sim_files`; any other file "does not exist".
- Network: always registered at home on 310260 (T-Mobile US), named "Android" as in Google's emulator.
- Signal: Samsung's Android takes the number of bars from the second byte of the GSM strength.
- Mobile data: "connects" to `eth0`, which already has its address, so it needs nothing more.
- Time zone: sent with the network's name, as real networks do, from the Android device's own setting.
- Calls ring for 15 seconds and end; text messages are refused (`+CMS ERROR: 38`). Nobody is there to receive either,
  so nothing is reported as answered or sent, unless the user has set the number up to answer. Emergency calls never are.

`-d unimp` logs commands that the modem does not know. Turning mobile data off also cuts `adb`, which uses the same card.

QEMU is under GPL 2; an app that contains it has to come with its source under that licence.

The app's menu (the three dots beside the T399's keys) plays the other side. A call that comes in rings for 30 seconds and can be
answered, held and ended from either side; there is only ever one call. A text is an SMS-DELIVER that `Sms.java` makes and
`modem.c` hands over as `+CMT`: always in UTF-16, in parts if it is longer than 70 characters, from a number or a name of up to
11 characters. While the T399 is busy, for instance soon after its first start, a text can take a minute to appear. During the
setup pages Android ignores calls.

"Numbers that answer" in the same menu is for calls and texts that the T399 makes. `modem.c` tells of them (`app_listen`; the lines are
in `modem.h`), and `OtherSide.java`, in the engine's process, looks the number up in the list that `Answers.java` keeps in `files/answers`:

- A call is picked up after 4 seconds; Android's MediaPlayer plays the sound, a copy of the user's file, and then the other side hangs up. It pauses
  while the call is on hold or the user looks at another app.
- A text is reported as sent, and the reply comes 3 seconds later; for a long one after its last part. Other texts are refused as before,
  also if the app gives no answer within 5 seconds.
- Numbers are the same with or without a country code if 7 digits agree at the end. One entry may stand for all other numbers. Emergency
  numbers cannot be entered, and that entry does not count for them.

Android sends all parts of a long text but the last with a request that the reference radio driver does not know, so they always failed.
`guest/ril.c`, preloaded into `rild`, makes ordinary ones of them. The Windows version has that too, but no numbers that answer yet: without a
listener the modem refuses all texts.

### Kernel

`core/src/kernel.rs` patches Google's kernel: NEON, and a hang of Linux 3.10.0 in `cgroup_attach_task` (one core loops for ever when a thread
ends at the wrong moment; it needs apps that start and stop quickly). The third part is for speed: the kernel works around a fault of the
Cortex-A9 (`CONFIG_ARM_ERRATA_720789`) by making all cores forget the addresses of all processes whenever one starts or ends. The emulated Cortex-A15
lacks that fault, so now they forget only that process's. The app patches the kernel of a T399 that is already set up, once
(`Importer.updateKernel`; raise `KERNEL` there with each new patch). The Windows version does the same at each start (`src/phone.rs`).

### Files

The app brings files to the T399's Download folder. `Courier.java` writes them into a socket whose other end `pipe.c` joins to the
pipe `lightemu-files`; `guest/receive.c`, which `host.sh` starts when it reads `files`, takes them out (its first lines describe the
messages) and answers each with an error number. A file has a hidden name until it is complete, and gets a number if there is one of its
name. Then `host.sh` starts Android's media scanner. 150 MB take a few seconds on the PC test device.

## Order of work

1. (done) QEMU and the libraries it needs, built for arm64 and x86_64 Android; the guest kernel starts and logs to the serial port.
2. (done) Screen, touch, keys and battery; Samsung's startup logo shows.
3. (done) The pipe, with boot properties and OpenGL ES; the lock screen and TouchWiz show.
4. (done) Modem and network.
5. (done) The app: importing on the phone, screen, touch and keys, pausing.
6. (done) Sound.
7. (done) More than one finger.
8. Battery state, microphone.
