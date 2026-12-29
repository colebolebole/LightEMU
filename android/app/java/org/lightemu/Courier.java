package org.lightemu;

import android.content.ContentResolver;
import android.content.Context;
import android.database.Cursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;
import android.webkit.MimeTypeMap;
import java.io.FileNotFoundException;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.List;

/** Takes files of this phone to the T399's Download folder. guest/receive.c is at the other end. */
final class Courier {
    private static final int ENOSPC = 28;
    private static final int LONGEST_NAME = 200; // bytes; the T399 allows 255, and may add a number

    final int count;
    /** What it does now. */
    volatile int arrived, at;
    volatile String name = "";
    /** How much of this file is through, or -1 if its size is unknown. */
    volatile float part;
    volatile boolean done;
    /** Why files are missing, or null. */
    volatile String problem;

    private final ContentResolver from;
    private final List<Uri> files;
    private final ParcelFileDescriptor socket;
    private volatile boolean cancelled;

    /** Starts at once. The other end of {@code socket} belongs to the engine. */
    Courier(Context c, List<Uri> files, ParcelFileDescriptor socket) {
        from = c.getApplicationContext().getContentResolver();
        this.files = files;
        this.socket = socket;
        count = files.size();
        new Thread(this::run, "courier").start();
    }

    /** What has arrived stays. */
    void cancel() {
        cancelled = true;
        hangUp();
    }

    private void hangUp() {
        try {
            android.system.Os.shutdown(socket.getFileDescriptor(), android.system.OsConstants.SHUT_RDWR); // wakes the thread
        } catch (android.system.ErrnoException e) { /* it is closed already */ }
    }

    private void run() {
        try (InputStream in = new ParcelFileDescriptor.AutoCloseInputStream(socket.dup());
             OutputStream out = new ParcelFileDescriptor.AutoCloseOutputStream(socket)) {
            for (Uri u : files) {
                if (cancelled) break;
                part = -1;
                name = name(u);
                at++;
                if (!send(u, in, out)) break;
            }
        } catch (IOException | RuntimeException e) {
            if (!cancelled) problem = "The T399 stopped taking files. If it has only just been turned on, wait for its home screen and try again.";
        }
        done = true;
    }

    /** False if it makes no sense to go on. Throws if the T399 is gone. */
    private boolean send(Uri u, InputStream in, OutputStream out) throws IOException {
        long size = size(u), n = 0;
        byte[] b = new byte[1 << 16];
        message(out, 'F', name.getBytes(StandardCharsets.UTF_8), -1);
        InputStream file = null;
        try {
            try {
                file = from.openInputStream(u);
                if (file == null) throw new FileNotFoundException();
            } catch (IOException | RuntimeException e) {
                return unreadable(out);
            }
            for (int r; ; ) {
                try {
                    r = file.read(b);
                } catch (IOException | RuntimeException e) {
                    return unreadable(out);
                }
                if (r < 0) break;
                message(out, 'D', b, r);
                n += r;
                part = size > 0 ? Math.min(1, (float) n / size) : -1;
            }
        } finally {
            if (file != null) try { file.close(); } catch (IOException e) { /* it was only read */ }
        }
        message(out, 'E', b, 0);
        int error = in.read();
        if (error < 0) throw new IOException();
        if (error == 0) arrived++;
        else if (error == ENOSPC) problem = "The T399's storage is full.";
        else problem = "The T399 could not save “" + name + "” (error " + error + ").";
        return error != ENOSPC;
    }

    private boolean unreadable(OutputStream out) throws IOException {
        message(out, 'X', new byte[0], 0);
        problem = "“" + name + "” could not be read.";
        return true;
    }

    private static void message(OutputStream out, char kind, byte[] b, int n) throws IOException {
        if (n < 0) n = b.length;
        out.write(new byte[] { (byte) kind, (byte) n, (byte) (n >> 8), (byte) (n >> 16), (byte) (n >> 24) });
        if (n > 0) out.write(b, 0, n);
    }

    private long size(Uri u) {
        try (Cursor c = from.query(u, new String[] { OpenableColumns.SIZE }, null, null, null)) {
            return c != null && c.moveToFirst() && !c.isNull(0) ? c.getLong(0) : -1;
        } catch (RuntimeException e) {
            return -1;
        }
    }

    /** The file's name, with an ending: by that the T399 knows music, photos and videos. */
    private String name(Uri u) {
        String s = null;
        try (Cursor c = from.query(u, new String[] { OpenableColumns.DISPLAY_NAME }, null, null, null)) {
            if (c != null && c.moveToFirst()) s = c.getString(0);
        } catch (RuntimeException e) { /* the file's app is at fault */ }
        s = s == null ? "" : s.replaceAll("[\\p{Cntrl}\\\\/:*?\"<>|]", "_").trim().replaceAll("^\\.+", "");
        if (s.isEmpty()) s = "file";
        int dot = s.lastIndexOf('.');
        String end = dot > 0 && s.length() - dot <= 12 ? s.substring(dot) : "";
        s = s.substring(0, s.length() - end.length());
        if (end.isEmpty()) {
            String type = null;
            try {
                type = from.getType(u);
            } catch (RuntimeException e) { /* as above */ }
            String known = type == null ? null : MimeTypeMap.getSingleton().getExtensionFromMimeType(type);
            if (known != null) end = "." + known;
        }
        while ((s + end).getBytes(StandardCharsets.UTF_8).length > LONGEST_NAME) s = s.substring(0, s.offsetByCodePoints(s.length(), -1));
        return s + end;
    }
}
