#!/bin/sh
# Builds the guest helpers: three programs with devkitARM (freestanding, no libc), and with the NDK the drivers for sound and
# screen, and what helps the radio driver.
cd "$(dirname "$0")"
CC=${CC:-/opt/devkitpro/devkitARM/bin/arm-none-eabi-gcc}
for f in lelogd settime receive; do
  $CC -march=armv7-a -marm -O2 -static -nostdlib -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns -Wl,-Ttext=0x10000 -Wl,-z,max-page-size=4096 -s $f.c -o $f || exit 1
done
NDK=${NDK:-C:/Android/sdk/ndk/29.0.14206865}
# Android 4.2's linker knows only the old hash table and plain relocations.
for l in "audio audio.primary.ranchu.so" "hwcomposer hwcomposer.ranchu.so" "ril ril.so"; do
  set -- $l
  "$NDK/toolchains/llvm/prebuilt/windows-x86_64/bin/clang.exe" --target=armv7a-linux-androideabi21 -O2 -Wall -fPIC -shared -nostdlib \
    -fvisibility=hidden -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -U_FORTIFY_SOURCE -s \
    -Wl,--hash-style=sysv -Wl,--pack-dyn-relocs=none -Wl,-z,norelro -Wl,-z,max-page-size=4096 -Wl,-soname,$2 \
    $1.c -o $2 -ldl -lc || exit 1
done
