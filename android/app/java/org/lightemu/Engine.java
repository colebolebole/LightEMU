package org.lightemu;

import android.view.Surface;

/** QEMU, in liblightemu-qemu.so (android/qemu/app.c). */
final class Engine {
    static { System.loadLibrary("lightemu-qemu"); }

    /** Runs QEMU until the T399 is off, and then ends the process. What it says goes to the file {@code log}. */
    static native void run(String[] args, String log);
    /** All fingers that are down now: a number that each keeps, x and y, one after the other. */
    static native void touch(int[] fingers);
    static native void key(int code, boolean down);
    static native void running(boolean on);
    static native void off();
    static native void surface(Surface surface);
    static native int frames();
    /** What modem() says: it is off, there is no call, one comes in, one goes out or is on. */
    static final int NONE = 0, IDLE = 1, RINGING = 2, BUSY = 3;
    static native int modem();
    static native void call(String number);
    static native void hangUp();
    static native void text(String pdu);
    /** Takes the socket over. */
    static native void files(int fd);
}
