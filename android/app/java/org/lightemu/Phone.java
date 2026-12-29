package org.lightemu;

import android.content.Context;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;

/** The files of the T399. */
final class Phone {
    static final int WIDTH = 480, HEIGHT = 800;
    /** What it takes: 1.4 GB of system, up to 2.1 GB of its own data, and 0.6 GB for a moment while setting up. */
    static final long ROOM = 4_300_000_000L;

    final File dir;

    Phone(Context c) {
        dir = new File(c.getFilesDir(), "t399");
        dir.mkdirs();
    }

    File file(String name) { return new File(dir, name); }

    /** The firmware's build, or null before it is set up. */
    String build() {
        try {
            return new String(Files.readAllBytes(file("ready").toPath()), StandardCharsets.UTF_8);
        } catch (IOException e) {
            return null;
        }
    }

    void setBuild(String build) throws IOException {
        Files.write(file("ready").toPath(), build.getBytes(StandardCharsets.UTF_8));
    }

    /** The engine's last words (maybe none) if something went wrong, or null if the T399 was turned off. */
    String complaint() {
        try (RandomAccessFile f = new RandomAccessFile(file("engine.log"), "r")) {
            f.seek(Math.max(0, f.length() - 1500));
            byte[] end = new byte[(int) (f.length() - f.getFilePointer())];
            f.readFully(end);
            String last = "";
            for (String s : new String(end, StandardCharsets.UTF_8).split("\n")) {
                if (!s.trim().isEmpty() && !s.startsWith("s_gl") && !s.startsWith("gl: ")) last = s.trim();
            }
            return last.equals("off") ? null : last;
        } catch (IOException e) {
            return "";
        }
    }

    /**
     * Puts this version's own files for the T399 after the ramdisk that was made when it was set up. Linux unpacks both,
     * and the later files win, so that an update of the app reaches a T399 that is there already.
     */
    void update(Context c) throws IOException {
        try (InputStream ours = c.getAssets().open("ramdisk"); OutputStream out = new FileOutputStream(file("initrd"))) {
            Files.copy(file("ramdisk.img").toPath(), out);
            byte[] b = new byte[1 << 16];
            for (int n; (n = ours.read(b)) > 0;) out.write(b, 0, n);
        }
    }

    String[] arguments() {
        String net = "user,id=n";
        // For developers, on builds that allow run-as: adb to the T399. Not otherwise, as any app could use it.
        if (file("adb").exists()) net += ",hostfwd=tcp:127.0.0.1:5565-:5555";
        return new String[] {
            "qemu", "-M", "ranchu,gl=liblightemu-gl.so", "-smp", "2", "-m", "1024",
            "-kernel", file("kernel").getPath(), "-initrd", file("initrd").getPath(),
            "-append", "qemu=1 androidboot.hardware=ranchu console=ttyAMA0,38400 android.qemud=1 qemu.gles=1 ndns=1" + (file("log").exists() ? " lelog" : ""),
            "-display", "none", "-monitor", "none", "-serial", "file:" + file("serial.log"), "-accel", "tcg,tb-size=256",
            "-drive", "if=none,id=s,format=raw,read-only=on,file=" + file("system.img"), "-device", "virtio-blk-device,drive=s",
            "-drive", "if=none,id=c,format=raw,file=" + file("cache.img"), "-device", "virtio-blk-device,drive=c",
            "-drive", "if=none,id=d,format=raw,file=" + file("data.img"), "-device", "virtio-blk-device,drive=d",
            "-netdev", net, "-device", "virtio-net-device,netdev=n",
        };
    }
}
