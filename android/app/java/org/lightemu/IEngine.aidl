package org.lightemu;

import android.os.ParcelFileDescriptor;
import android.view.Surface;

/** The app's screen talks to the engine, which has a process of its own. */
interface IEngine {
    /** Starts the T399 unless it runs. */
    void start();
    /** Draws in this surface, or nowhere. The surface before it is free once this returns. */
    void surface(in Surface surface);
    int frames();
    oneway void running(boolean on);
    oneway void touch(in int[] fingers);
    oneway void key(int code, boolean down);
    oneway void off();
    /** What the T399's modem does: see Engine. */
    int modem();
    /** Lets it ring. The number has only digits, +, * and #. */
    oneway void call(String number);
    oneway void hangUp();
    /** A message comes in, as Sms makes them. */
    oneway void text(String pdu);
    /** Files come through this socket: see Courier. */
    oneway void files(in ParcelFileDescriptor socket);
}
