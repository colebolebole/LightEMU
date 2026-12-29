package org.lightemu;

import android.content.Context;
import android.media.AudioAttributes;
import android.media.AudioFocusRequest;
import android.media.AudioManager;
import android.os.Handler;
import android.os.PowerManager;

/**
 * Lets the T399 run on behind other apps while it plays music, and pauses it there otherwise. All on the main thread.
 * Other apps' sound comes first: when one wants to play, the T399 pauses.
 */
final class Music {
    private static final int LOOK_EVERY = 250, PATIENCE = 3000, QUIET = 15_000; // ms

    private final Context context;
    private final Handler main;
    private AudioFocusRequest focus;     // while it plays behind other apps
    private PowerManager.WakeLock awake; // the same
    private boolean held;                // for a call, say; it goes on after that
    private boolean ending;
    private int waited;                  // ms, for the answer or since the last sound

    Music(Context c, Handler main) {
        context = c;
        this.main = main;
    }

    /** The user sees the T399. */
    void front() {
        boolean played = focus != null;
        stop();
        Engine.running(true);
        if (played) Engine.wake(); // its screen may have gone dark
    }

    /** The T399 is turning off, and needs to run for that. */
    void end() {
        ending = true;
        stop();
    }

    /** The user sees something else. */
    void behind() {
        if (ending) return;
        stop();
        if (!Engine.sounds()) {
            Engine.running(false);
            return;
        }
        Engine.askMusic();
        waited = 0;
        main.postDelayed(ask, LOOK_EVERY);
    }

    private final Runnable ask = new Runnable() {
        @Override public void run() {
            int m = Engine.music();
            waited += LOOK_EVERY;
            if (m < 0 && waited < PATIENCE) main.postDelayed(this, LOOK_EVERY);
            else if (m != 1 || !play()) Engine.running(false);
        }
    };

    private boolean play() {
        AudioFocusRequest f = new AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
            .setAudioAttributes(new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA)
                .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC).build())
            .setOnAudioFocusChangeListener(this::changed, main).build();
        if (context.getSystemService(AudioManager.class).requestAudioFocus(f) != AudioManager.AUDIOFOCUS_REQUEST_GRANTED) return false;
        focus = f;
        awake = context.getSystemService(PowerManager.class).newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "lightemu:music");
        awake.acquire();
        waited = 0;
        main.postDelayed(look, LOOK_EVERY);
        return true;
    }

    private final Runnable look = new Runnable() {
        @Override public void run() {
            waited = held || Engine.sounds() ? 0 : waited + LOOK_EVERY * 4;
            if (waited < QUIET) { main.postDelayed(this, LOOK_EVERY * 4); return; }
            stop();
            Engine.running(false);
        }
    };

    private void changed(int to) {
        if (focus == null) return;
        if (to == AudioManager.AUDIOFOCUS_GAIN) {
            held = false;
            Engine.running(true);
        } else if (to == AudioManager.AUDIOFOCUS_LOSS_TRANSIENT) {
            held = true;
            Engine.running(false);
        } else if (to == AudioManager.AUDIOFOCUS_LOSS) {
            stop();
            Engine.running(false);
        } // else a short sound, for which Android itself turns this one down
    }

    private void stop() {
        main.removeCallbacks(ask);
        main.removeCallbacks(look);
        held = false;
        if (focus == null) return;
        context.getSystemService(AudioManager.class).abandonAudioFocusRequest(focus);
        focus = null;
        awake.release();
    }
}
