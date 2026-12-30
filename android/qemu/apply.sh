#!/bin/sh
# apply.sh <qemu source>: adds the ranchu board to a clean QEMU 11.2.0 tree. Safe to repeat.
set -e
H=$(cd "$(dirname "$0")" && pwd)
cmp -s "$H/../gl/render.h" "$1/hw/arm/render.h" || cp "$H/../gl/render.h" "$1/hw/arm/render.h"
for f in ranchu.c goldfish.c pipe.c modem.c modem.h audio.c audio.h vsync.c vsync.h dns.c frames.c frames.h app.c app.h jni.c audio-android.c; do cmp -s "$H/$f" "$1/hw/arm/$f" || cp "$H/$f" "$1/hw/arm/$f"; done
for f in win.c wasapi.c play.c play.h; do cmp -s "$H/../../windows/engine/$f" "$1/hw/arm/$f" || cp "$H/../../windows/engine/$f" "$1/hw/arm/$f"; done
# speed.patch changes QEMU itself; a changed patch takes the place of the one applied before.
if ! cmp -s "$H/speed.patch" "$1/speed-applied"; then
  (cd "$1" && export GIT_CEILING_DIRECTORIES="$(dirname "$(pwd)")" && { [ ! -f speed-applied ] || git apply -R speed-applied; } && git apply "$H/speed.patch")
  cp "$H/speed.patch" "$1/speed-applied"
fi
# The rest makes the whole build reconfigure, so only do it when this script has changed.
cmp -s "$0" "$1/ranchu-applied" && exit 0
sed -i '/CONFIG_RANCHU/d' "$1/hw/arm/meson.build"
# On Windows, windows/engine/win.c has the program's beginning.
# Closing a socket there is guarded against what only happens under a debugger, in a way that link-time optimisation breaks.
sed -i 's/^    __try1(win32_close_exception_handler) {$/    {/; s/^    __except1 {$/    {/' "$1/util/oslib-win32.c"
grep -q lightemu_main "$1/system/main.c" || sed -i 's/^int main(int argc, char \*\*argv)$/#ifdef _WIN32\nint lightemu_main(int argc, char **argv);\n#endif\n&/; s/^    qemu_init(argc, argv);$/#ifdef _WIN32\n    return lightemu_main(argc, argv);\n#endif\n&/' "$1/system/main.c"
cat > "$1/ranchu-meson" <<'K'
# LightEMU's board (CONFIG_RANCHU) and this platform's part of it
ranchu_src = files('ranchu.c', 'goldfish.c', 'frames.c', 'pipe.c', 'modem.c', 'audio.c', 'vsync.c', 'app.c') # CONFIG_RANCHU
if host_os == 'windows' # CONFIG_RANCHU
  arm_common_ss.add(when: 'CONFIG_RANCHU', if_true: [ranchu_src, files('win.c', 'wasapi.c', 'play.c'), declare_dependency(link_args: ['-llightemu-gl', '-lEGL', '-lGLESv2', '-lc++', '-ldwmapi', '-lavrt', '-lole32', '-lgdi32', '-lwinmm'])])
else # CONFIG_RANCHU
  arm_common_ss.add(when: 'CONFIG_RANCHU', if_true: [ranchu_src, files('dns.c', 'jni.c', 'audio-android.c'), cc.find_library('android'), cc.find_library('aaudio')])
endif # CONFIG_RANCHU
K
sed -i "/^arm_common_ss = ss.source_set()/r $1/ranchu-meson" "$1/hw/arm/meson.build"
sed -i '/^config RANCHU/,$d' "$1/hw/arm/Kconfig"
cat >> "$1/hw/arm/Kconfig" <<K

config RANCHU
    bool
    depends on TCG && ARM
    select ARM_GIC
    select ARM_GICV5 # the CPU code refers to it
    select DEVICE_TREE
    select FRAMEBUFFER
    select PL011
    select VIRTIO_MMIO
K
cat > "$1/configs/devices/arm-softmmu/default.mak" <<K
CONFIG_RANCHU=y
CONFIG_VIRTIO_BLK=y
CONFIG_VIRTIO_NET=y
K
# Only for running QEMU out of its build folder, and Windows lacks the symlinks it makes.
sed -i '/symlink-install-tree\.py/d' "$1/meson.build"
cp "$0" "$1/ranchu-applied"
