package org.lightemu;

import android.content.Context;
import android.graphics.Rect;
import android.view.HapticFeedbackConstants;
import android.view.MotionEvent;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewConfiguration;
import android.view.ViewGroup;
import android.widget.ImageButton;

/** The T399's screen, as large as fits below the camera, and its keys under it. */
final class PhoneView extends ViewGroup {
    interface Listener {
        /** All fingers on the screen, as Engine.touch wants them. */
        void touch(int[] fingers);
        void key(int code, boolean down);
        /** The power key was held. */
        void powerHeld();
        /** The key for what this app can do with the T399. */
        void more();
    }

    // Linux's key codes
    private static final int KEY_HOME = 102, KEY_POWER = 116, KEY_MENU = 139;
    static final int KEY_BACK = 158;

    final SurfaceView screen;
    private final View[] keys;
    private final Rect cut = new Rect();
    private final Listener to;

    PhoneView(Context c, Listener to) {
        super(c);
        this.to = to;
        setBackgroundColor(0xFF000000);
        screen = new SurfaceView(c);
        screen.setContentDescription("The T399's screen");
        screen.setOnTouchListener(this::touched);
        addView(screen);
        ImageButton more = new ImageButton(c);
        more.setImageResource(R.drawable.more);
        more.setContentDescription("Calls, texts and files");
        more.setBackgroundResource(android.R.drawable.list_selector_background);
        more.setOnClickListener(v -> to.more());
        addView(more);
        keys = new View[] {
            key(R.drawable.power, "Power key", KEY_POWER), key(R.drawable.menu, "Menu key", KEY_MENU),
            key(R.drawable.home, "Home key", KEY_HOME), key(R.drawable.back, "Back key", KEY_BACK), more,
        };
    }

    private final Runnable held = new Runnable() {
        @Override public void run() {
            keys[0].setPressed(false);
            keys[0].performHapticFeedback(HapticFeedbackConstants.LONG_PRESS);
            to.powerHeld();
        }
    };

    private ImageButton key(int icon, String name, int code) {
        ImageButton b = new ImageButton(getContext());
        b.setImageResource(icon);
        b.setContentDescription(name);
        b.setBackgroundResource(android.R.drawable.list_selector_background);
        b.setOnTouchListener((v, e) -> {
            int a = e.getActionMasked();
            if (a == MotionEvent.ACTION_DOWN) {
                v.setPressed(true);
                v.performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY);
                if (code == KEY_POWER) v.postDelayed(held, ViewConfiguration.getLongPressTimeout() + 200);
                else to.key(code, true);
            } else if (a == MotionEvent.ACTION_UP || a == MotionEvent.ACTION_CANCEL) {
                boolean pressed = v.isPressed();
                v.setPressed(false);
                v.removeCallbacks(held);
                if (code != KEY_POWER) to.key(code, false);
                else if (pressed && a == MotionEvent.ACTION_UP) v.performClick();
            }
            return true;
        });
        if (code == KEY_POWER) b.setOnLongClickListener(v -> { to.powerHeld(); return true; });
        // For the power key, and for screen readers, which do not touch.
        b.setOnClickListener(v -> { to.key(code, true); v.postDelayed(() -> to.key(code, false), 60); });
        addView(b);
        return b;
    }

    private boolean touched(View v, MotionEvent e) {
        int a = e.getActionMasked(), n = e.getPointerCount(), gone = a == MotionEvent.ACTION_POINTER_UP ? e.getActionIndex() : -1;
        if (a == MotionEvent.ACTION_UP || a == MotionEvent.ACTION_CANCEL) n = 0;
        int[] fingers = new int[(gone < 0 ? n : n - 1) * 3];
        for (int i = 0, at = 0; i < n; i++) {
            if (i == gone) continue;
            fingers[at++] = e.getPointerId(i);
            fingers[at++] = (int) (e.getX(i) * Phone.WIDTH / v.getWidth());
            fingers[at++] = (int) (e.getY(i) * Phone.HEIGHT / v.getHeight());
        }
        to.touch(fingers);
        return true;
    }

    /** The parts of the window that the camera or rounded corners take. */
    void setCutout(int left, int top, int right, int bottom) {
        cut.set(left, top, right, bottom);
        requestLayout();
    }

    private int dp(int n) { return Math.round(n * getResources().getDisplayMetrics().density); }

    @Override protected void onMeasure(int w, int h) {
        setMeasuredDimension(MeasureSpec.getSize(w), MeasureSpec.getSize(h));
    }

    @Override protected void onLayout(boolean changed, int l, int t, int r, int b) {
        int w = r - l - cut.left - cut.right, h = b - t - cut.top - cut.bottom, bar = dp(56);
        float scale = Math.min((float) w / Phone.WIDTH, (float) (h - bar) / Phone.HEIGHT);
        int sw = Math.round(Phone.WIDTH * scale), sh = Math.round(Phone.HEIGHT * scale), left = cut.left + (w - sw) / 2;
        bar = Math.min(h - sh, dp(96));
        int top = cut.top + (h - sh - bar) / 2;
        put(screen, left, top, sw, sh);
        for (int i = 0; i < keys.length; i++) put(keys[i], left + sw * i / keys.length, top + sh, sw / keys.length, bar);
    }

    private static void put(View v, int x, int y, int w, int h) {
        v.measure(MeasureSpec.makeMeasureSpec(w, MeasureSpec.EXACTLY), MeasureSpec.makeMeasureSpec(h, MeasureSpec.EXACTLY));
        v.layout(x, y, x + w, y + h);
    }
}
