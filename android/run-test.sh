#!/system/bin/sh
# Starts the T399 on an Android device from /data/local/tmp/le, which must hold qemu-system-arm, liblightemu-gl.so, kernel,
# ramdisk.img, system.img, and cache.img and data.img made by: cargo run -p lightemu-core --example mkfs <file> <MiB>
# CPUS, RAM (MiB) and KERNEL (more options for the kernel) can be set in the environment.
# adb reaches the T399 through port 5565 of the device; its log is serial.log.
cd /data/local/tmp/le; chmod 755 qemu-system-arm;
exec ./qemu-system-arm -M ranchu,frames=frames,gl=./liblightemu-gl.so -smp ${CPUS:-2} -m ${RAM:-1024} -kernel kernel -initrd ramdisk.img -display none -serial file:serial.log -monitor none -accel tcg,tb-size=256 \
 -append "qemu=1 androidboot.hardware=ranchu console=ttyAMA0,38400 android.qemud=1 qemu.gles=1 ndns=1 lelog $KERNEL" \
 -drive if=none,id=s,file=system.img,format=raw,read-only=on -device virtio-blk-device,drive=s \
 -drive if=none,id=c,file=cache.img,format=raw -device virtio-blk-device,drive=c \
 -drive if=none,id=d,file=data.img,format=raw -device virtio-blk-device,drive=d \
 -netdev user,id=n,hostfwd=tcp:127.0.0.1:5565-:5555 -device virtio-net-device,netdev=n "$@"
