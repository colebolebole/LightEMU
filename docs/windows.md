# The Windows version

`lightemu.exe` (Rust, `src/`) imports the firmware, shows the buttons and starts `engine/lightemu/lightemu-engine.exe`,
which is the T399 itself: QEMU 11.2 with our board, its window, its sound and its graphics in one program. Board, modem, pipe and
renderer are the Android app's (`android/qemu`, `android/gl`), and are described in [android.md](android.md). This page has only
what differs.

| File | What it does |
|---|---|
| `windows/engine/win.c` | The window, the four keys, mouse and touch, the lines to and from `lightemu.exe`, a report if it crashes |
| `windows/engine/wasapi.c` | Sound |
| `windows/engine/play.c` | Plays the user's sounds when the T399 calls a number that answers, through Windows' Media Foundation |
| `android/qemu/vsync.c` | The rhythm of 60 pictures a second |
| `android/gl/render.cpp` | Draws, through ANGLE |
| `src/phone.rs` | Starts the engine; calls, texts, files, apps |
| `src/setup.rs` | Finds the firmware, downloads what comes from Google |
| `src/sms.rs` | Makes the text message as the radio network would send it, and reads those that the T399 sends |
| `src/answers.rs` | The numbers that answer: the list, and what they do |

## Between the two programs

Lines of text on the engine's standard input and output; the comment at the top of `win.c` lists them. When the input ends,
because `lightemu.exe` closed or crashed, the T399 turns itself off properly, so its disks stay whole. The engine's own words go
to `phone/emulator.log`.

Installing apps and taking screenshots go through `adb`, on a port of 127.0.0.1 that is free at that moment.

At each start `lightemu.exe` renews our files in the phone's startup disk (`phone/initrd`) and the kernel's patches. So a phone
made by an older version needs no new import.

## Numbers that answer

They work as on Android (see [android.md](android.md)). The engine passes on what the modem tells as `told <line>`; `src/answers.rs` looks the
number up in `phone/answers/list` and says `answer`, `play <file>` or `sent <1 or 0>`. The sounds are copies beside the list. The engine is asked
first whether Windows can play a file (`can <file>`): MP3, M4A and WAV were tried. Windows editions without Media Foundation ("N") play none.
A factory reset leaves the list.

## Setting up

`src/setup.rs` looks for the firmware (a big `.zip` or `.tar.md5` with "T399" in its name) in `firmware/`, next to the program, and in the user's Downloads.
Google's packages may lie there too, or in `engine/dl`; what is missing is downloaded there with the `curl.exe` of Windows and checked. A broken
download goes on where it stopped. An unpacked package in `engine/system-images` or `engine/platform-tools` is used as it is.
`LIGHTEMU_MIRROR=<address>` takes the packages from another server with the same paths, for tests.

## Graphics

ANGLE turns OpenGL ES into Direct3D 11. Its other ways (Vulkan, desktop OpenGL) do not work here. Two rules it has that a phone's driver
does not:

- Only one thread may draw at a time, and it must say so when it takes over from another. `Turn` in `render.cpp` does both.
  Without it Direct3D crashes in `glDrawArrays`.
- No fences are used.

The rhythm comes from Windows' compositor when the monitor runs at about 60 Hz, and otherwise from a precise timer: on a faster monitor the
compositor's answer came late.

Two emulated cores are best. Four start slightly faster, but apps are slower.

## Measured

On the PC it was made on (GeForce RTX 4070 Ti SUPER, 179 Hz monitor), 2026-12-29:

| | |
|---|---|
| First start after importing | 70 s |
| Later starts | 9 to 11 s (2026-12-30; 1.2.0 took 12 s in the same test) |
| Swiping between home pages | 57 to 60 pictures a second, with single dips to 49 |
| Processor, at rest and while swiping | 0.08 and 0.8 of one core |
| Memory | 1.3 to 1.4 GB |

Not tested: a touch screen, a 60 Hz monitor, 3D games, other makers' graphics chips.

## Build the engine

From Git Bash, with a work folder that has no spaces in its path:

1. Have what [android.md](android.md) lists for its engine, and run `android/build-engine.sh <work folder>`: it unpacks the sources.
2. Unpack [llvm-mingw](https://github.com/mstorsjo/llvm-mingw/releases) (`llvm-mingw-20261215-ucrt-x86_64.zip`) in `android/src/`.
3. Run `windows/build-engine.sh <work folder>`.

ANGLE's two files come from the Android SDK's emulator (`emulator/lib64/gles_angle`); set `ANGLE` if it is elsewhere.
zlib's sources are in `windows/zlib`.

Two things to know when changing it: QEMU's `__try1` on sockets crashes with link-time optimisation, so `apply.sh` takes it out; and
the engine needs `-M ranchu,gl=angle`, without which it runs but draws nothing.
