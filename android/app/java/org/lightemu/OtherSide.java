package org.lightemu;

import android.content.Context;
import android.media.AudioAttributes;
import android.media.MediaPlayer;
import android.os.Handler;
import java.io.File;
import java.io.IOException;

/** Plays who the T399 calls and texts, as set up in Answers. All on the main thread, but for the listening. */
final class OtherSide {
    private static final int PICK_UP = 4000, HANG_UP = 1000, REPLY = 3000; // ms

    private final Handler main;
    private final Answers answers;
    private MediaPlayer player;   // from the call to its end
    private boolean answered, held, seen = true;

    OtherSide(Context c, Handler main) {
        this.main = main;
        answers = new Answers(c);
        Thread t = new Thread(() -> {
            for (;;) {
                String what = Engine.listen();
                main.post(() -> told(what));
            }
        }, "other side");
        t.setDaemon(true);
        t.start();
    }

    /** Whether the T399 runs: it stands still behind other apps, and so does the call. */
    void seen(boolean yes) {
        seen = yes;
        play();
    }

    /** See modem.h. */
    private void told(String what) {
        if (what.startsWith("call ")) called(what.substring(5));
        else if (what.equals("hold") || what.equals("go")) { held = what.equals("hold"); play(); }
        else if (what.equals("end")) end();
        else if (what.startsWith("text ")) texted(what.substring(5));
    }

    private void called(String number) {
        end();
        Answers.Answer a = answers.find(number);
        if (a == null || a.sound.isEmpty()) return;
        MediaPlayer p = new MediaPlayer();
        try {
            p.setAudioAttributes(new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA)
                .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH).build());
            p.setDataSource(new File(answers.dir, a.sound).getPath());
            p.prepare();
        } catch (IOException | RuntimeException e) { // it rings out
            p.release();
            return;
        }
        p.setOnCompletionListener(q -> main.postDelayed(hangUp, HANG_UP));
        p.setOnErrorListener((q, w, x) -> { main.post(hangUp); return true; });
        player = p;
        main.postDelayed(pickUp, PICK_UP);
    }

    private final Runnable pickUp = () -> {
        answered = true;
        Engine.answer();
        play();
    };

    private final Runnable hangUp = Engine::hangUp; // "end" follows

    private void play() {
        if (player == null || !answered) return;
        try {
            boolean on = seen && !held;
            if (on && !player.isPlaying() && !main.hasCallbacks(hangUp)) player.start();
            else if (!on && player.isPlaying()) player.pause();
        } catch (IllegalStateException e) { /* it has failed, and hangs up */ }
    }

    private void end() {
        main.removeCallbacks(pickUp);
        main.removeCallbacks(hangUp);
        if (player != null) player.release();
        player = null;
        answered = held = false;
    }

    private void texted(String pdu) {
        Sms.Sent s = Sms.sent(pdu);
        Answers.Answer a = s == null ? null : answers.find(s.to);
        boolean ok = a != null && !a.reply.isEmpty();
        Engine.sent(ok);
        if (ok && s.last) main.postDelayed(() -> {
            for (String p : Sms.deliver(s.to, a.reply, System.currentTimeMillis())) Engine.text(p);
        }, REPLY);
    }
}
