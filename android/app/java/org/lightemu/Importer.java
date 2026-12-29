package org.lightemu;

import android.content.Context;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.security.MessageDigest;

/** Sets the T399 up from the two packages. Its state is static: it goes on if Android makes the screen anew. */
final class Importer {
    static final String GOOGLE = "https://dl.google.com/android/repository/sys-img/android/armeabi-v7a-17_r06.zip";
    static final String GOOGLE_SHA256 = "f6953289a7e2bd2fd9a6418afe445a7f3dde4e07dcdbbdfa1b80c9cf5abcef93";
    static final long GOOGLE_SIZE = 124437041;

    static volatile boolean busy;
    static volatile String error;
    private static volatile String step = "";
    private static volatile float part;
    private static volatile boolean inside;

    private static native String install(int firmware, int google, String dir);
    private static native String progress(float[] part);
    private static native String kernel(String dir);

    private static final String KERNEL = "2"; // goes up when core/src/kernel.rs has something new

    /** Brings the kernel of a T399 up to date that an older version set up. Takes a second, once. */
    static void updateKernel(Phone phone) throws IOException {
        java.nio.file.Path done = phone.file("kernel.version").toPath();
        if (java.nio.file.Files.exists(done) && new String(java.nio.file.Files.readAllBytes(done)).equals(KERNEL)) return;
        try {
            System.loadLibrary("importer");
        } catch (UnsatisfiedLinkError e) {
            return; // the build for testing on a PC
        }
        String r = kernel(phone.dir.getPath());
        // If it did not work, the T399 still starts as before.
        if (r.startsWith("+")) java.nio.file.Files.write(done, KERNEL.getBytes());
    }

    /** What it does now, with how much of it is done in part[0]. */
    static String now(float[] p) {
        if (inside) return progress(p);
        p[0] = part;
        return step;
    }

    static File google(Context c) { return new File(c.getFilesDir(), "google.zip"); }

    private interface Work { void run() throws Exception; }

    private static void begin(String what, Work w) {
        busy = true;
        error = null;
        step = what;
        part = 0;
        new Thread(() -> {
            try {
                w.run();
            } catch (UnsatisfiedLinkError e) {
                error = "This build of the app cannot set up a phone.";
            } catch (Exception e) {
                error = e.getMessage() != null ? e.getMessage() : e.toString();
            }
            inside = false;
            busy = false;
        }, "importer").start();
    }

    static void download(Context c) {
        File to = google(c), tmp = new File(c.getFilesDir(), "google.part");
        begin("Downloading Google's Android 4.2", () -> {
            try {
                MessageDigest sha = MessageDigest.getInstance("SHA-256");
                HttpURLConnection h = (HttpURLConnection) new URL(GOOGLE).openConnection();
                h.setConnectTimeout(20_000);
                h.setReadTimeout(20_000);
                if (h.getResponseCode() != 200) throw new IOException("Google's server answered " + h.getResponseCode() + ".");
                try (InputStream in = h.getInputStream(); OutputStream out = new FileOutputStream(tmp)) {
                    byte[] b = new byte[1 << 16];
                    long n = 0;
                    for (int r; (r = in.read(b)) > 0; part = (float) (n += r) / GOOGLE_SIZE) {
                        sha.update(b, 0, r);
                        out.write(b, 0, r);
                    }
                }
                StringBuilder s = new StringBuilder();
                for (byte x : sha.digest()) s.append(String.format("%02x", x));
                if (!s.toString().equals(GOOGLE_SHA256)) throw new IOException("The download is damaged. Please try again.");
                if (!tmp.renameTo(to)) throw new IOException("The download could not be kept.");
            } catch (java.net.UnknownHostException e) {
                throw new IOException("There is no internet connection.");
            } finally {
                tmp.delete();
            }
        });
    }

    /** {@code google} may be null if it was downloaded. */
    static void install(Context c, Phone phone, Uri firmware, Uri google) {
        begin("Setting up", () -> {
            if (c.getFilesDir().getUsableSpace() < (phone.build() == null ? Phone.ROOM : Phone.ROOM / 2)) throw new IOException("There is not enough free space: this needs 4.3 GB.");
            System.loadLibrary("importer");
            int f = open(c, firmware);
            int g = google != null ? open(c, google) : ParcelFileDescriptor.open(google(c), ParcelFileDescriptor.MODE_READ_ONLY).detachFd();
            inside = true;
            String r = install(f, g, phone.dir.getPath());
            inside = false;
            if (r.startsWith("-")) throw new IOException(Character.toUpperCase(r.charAt(1)) + r.substring(2) + ".");
            phone.setBuild(r.substring(1));
            google(c).delete();
        });
    }

    private static int open(Context c, Uri u) throws IOException {
        ParcelFileDescriptor p = c.getContentResolver().openFileDescriptor(u, "r");
        if (p == null) throw new IOException("This file cannot be opened.");
        return p.detachFd();
    }

}
