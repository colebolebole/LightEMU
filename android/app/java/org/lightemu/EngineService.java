package org.lightemu;

import android.app.ActivityManager;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.os.Process;
import android.view.Surface;
import java.io.FileWriter;
import java.io.IOException;

/** Runs the engine. The process ends with it, so the next start gets a fresh one. */
public final class EngineService extends Service {
    static final String OFF = "org.lightemu.OFF";
    private boolean started;
    private final Handler main = new Handler(Looper.getMainLooper());
    private final Music music = new Music(this, main);
    private OtherSide other; // once the engine starts

    /** Whether the T399 is on, also when another process of ours turned it on. */
    static boolean runs(Context c) {
        // Only for an app's own services does this still answer, and that is what we ask about.
        for (ActivityManager.RunningServiceInfo s : c.getSystemService(ActivityManager.class).getRunningServices(100))
            if (s.service.getClassName().equals(EngineService.class.getName()) && s.started && s.pid != 0) return true;
        return false;
    }

    private final IEngine.Stub engine = new IEngine.Stub() {
        @Override public void start() {
            synchronized (EngineService.this) {
                if (started) return;
                started = true;
            }
            main.post(() -> other = new OtherSide(EngineService.this, main));
            Phone phone = new Phone(EngineService.this);
            new Thread(null, () -> {
                String log = phone.file("engine.log").getPath();
                try {
                    phone.update(EngineService.this);
                    Importer.updateKernel(phone);
                } catch (IOException e) {
                    say(log, "The T399's files cannot be written: " + e.getMessage(), false);
                    Process.killProcess(Process.myPid());
                }
                Engine.run(phone.arguments(), log);
            }, "engine", 16 << 20).start();
        }
        @Override public void surface(Surface s) {
            Engine.surface(s);
            if (s != null) s.release();
        }
        @Override public int frames() { return Engine.frames(); }
        @Override public void running(boolean on) { main.post(() -> {
                if (on) music.front(); else music.behind();
                if (other != null) other.seen(on);
            });
        }
        @Override public void touch(int[] fingers) { Engine.touch(fingers); }
        @Override public void key(int code, boolean down) { Engine.key(code, down); }
        @Override public void off() { turnOff(); }
        @Override public int modem() { return Engine.modem(); }
        @Override public void call(String number) { Engine.call(number); }
        @Override public void hangUp() { Engine.hangUp(); }
        @Override public void text(String pdu) { Engine.text(pdu); }
        @Override public void files(ParcelFileDescriptor socket) { Engine.files(socket.detachFd()); }
    };

    private static void say(String log, String what, boolean more) {
        try (FileWriter w = new FileWriter(log, more)) {
            w.write(what + "\n");
        } catch (IOException e) { /* only a message is lost */ }
    }

    /** The T399 writes its files and says goodbye, which ends this process. If it hangs, we do not wait for ever. */
    private void turnOff() {
        main.post(music::end);
        Engine.off();
        main.postDelayed(() -> {
            say(new Phone(this).file("engine.log").getPath(), "it did not answer\noff", true);
            Process.killProcess(Process.myPid());
        }, 15_000);
    }

    @Override public IBinder onBind(Intent i) { return engine; }

    @Override public int onStartCommand(Intent i, int flags, int id) {
        if (i != null && OFF.equals(i.getAction())) {
            if (started) turnOff(); else stopSelf();
            return START_NOT_STICKY;
        }
        NotificationManager m = getSystemService(NotificationManager.class);
        m.createNotificationChannel(new NotificationChannel("on", "While the T399 is on", NotificationManager.IMPORTANCE_LOW));
        PendingIntent open = PendingIntent.getActivity(this, 0, new Intent(this, MainActivity.class), PendingIntent.FLAG_IMMUTABLE);
        PendingIntent off = PendingIntent.getService(this, 1, new Intent(this, EngineService.class).setAction(OFF), PendingIntent.FLAG_IMMUTABLE);
        Notification n = new Notification.Builder(this, "on").setSmallIcon(R.drawable.small).setContentTitle("The T399 is on")
            .setContentText("It pauses while you use other apps, unless it plays music.").setContentIntent(open).setOngoing(true)
            .addAction(new Notification.Action.Builder(null, "Turn off", off).build()).build();
        if (Build.VERSION.SDK_INT >= 34) startForeground(1, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE);
        else startForeground(1, n);
        return START_NOT_STICKY;
    }
}
