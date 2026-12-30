package org.lightemu;

import android.Manifest;
import android.app.Activity;
import android.app.AlertDialog;
import android.content.ActivityNotFoundException;
import android.content.ClipData;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.content.pm.PackageManager;
import android.database.Cursor;
import android.graphics.Color;
import android.media.AudioManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.os.RemoteException;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;
import android.text.InputFilter;
import android.text.InputType;
import android.text.TextUtils;
import android.view.DisplayCutout;
import android.view.Gravity;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;
import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.List;

/** Setting up, turning on, and the T399's screen. */
public final class MainActivity extends Activity implements PhoneView.Listener, SurfaceHolder.Callback {
    private static final int FIRMWARE = 1, GOOGLE = 2, FILES = 3, SOUND = 4;
    private static Uri firmware, google; // for as long as the process lives
    private static boolean on;           // the engine runs, for a new screen in the same process

    private final Handler later = new Handler(Looper.getMainLooper());
    private Phone phone;
    private IEngine engine;
    private boolean bound, visible;
    private PhoneView view;
    private FrameLayout all;
    private View cover;
    private java.util.function.Consumer<Uri> soundChosen; // while the user chooses one
    private List<Uri> waiting; // files that were chosen before the engine was there again

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        setVolumeControlStream(AudioManager.STREAM_MUSIC); // the volume keys, also while nothing plays
        phone = new Phone(this);
        on |= EngineService.runs(this); // Android may have ended this process, but not the engine's
        if (on) turnOn(); else showStart(null);
    }

    @Override protected void onStart() {
        super.onStart();
        visible = true;
        call(e -> e.running(true));
    }

    @Override protected void onStop() {
        visible = false;
        call(e -> e.running(false));
        super.onStop();
    }

    @Override protected void onDestroy() {
        later.removeCallbacksAndMessages(null);
        unbind();
        super.onDestroy();
    }

    // ---- Before the T399 runs ----

    private int dp(int n) { return Math.round(n * getResources().getDisplayMetrics().density); }

    private LinearLayout page() {
        view = null;
        cover = null;
        fullScreen(false);
        LinearLayout p = new LinearLayout(this);
        p.setOrientation(LinearLayout.VERTICAL);
        p.setPadding(dp(24), dp(32), dp(24), dp(32));
        ScrollView s = new ScrollView(this);
        s.setFillViewport(true);
        s.setFitsSystemWindows(true);
        s.addView(p);
        setContentView(s);
        text(p, "LightEMU", 30, Color.WHITE, 0);
        text(p, "Samsung Galaxy Light, SGH-T399", 15, 0xFF9FB0BF, 2);
        return p;
    }

    private TextView text(LinearLayout to, String s, int size, int color, int above) {
        TextView t = new TextView(this);
        t.setText(s);
        t.setTextSize(size);
        t.setTextColor(color);
        t.setLineSpacing(0, 1.15f);
        LinearLayout.LayoutParams l = new LinearLayout.LayoutParams(-1, -2);
        l.topMargin = dp(above);
        to.addView(t, l);
        return t;
    }

    /** How much a button stands out. */
    private enum Look { MAIN, PLAIN, QUIET }

    private Button button(LinearLayout to, String s, Look look, int above, Runnable r) {
        Button b = new Button(this);
        b.setText(s);
        b.setAllCaps(false);
        b.setTextSize(16);
        b.setSingleLine();
        b.setEllipsize(TextUtils.TruncateAt.MIDDLE);
        b.setStateListAnimator(null);
        b.setBackgroundResource(look == Look.MAIN ? R.drawable.main : look == Look.PLAIN ? R.drawable.plain : R.drawable.quiet);
        b.setTextColor(getColorStateList(look == Look.MAIN ? R.color.on_main : look == Look.PLAIN ? R.color.on_plain : R.color.on_quiet));
        b.setOnClickListener(v -> r.run());
        LinearLayout.LayoutParams l = new LinearLayout.LayoutParams(-1, dp(52));
        l.topMargin = dp(above);
        to.addView(b, l);
        return b;
    }

    private void showStart(String problem) {
        getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        if (Importer.busy) { showBusy(); return; }
        String build = phone.build();
        if (build == null) { showSetup(problem); return; }
        LinearLayout p = page();
        text(p, "Firmware " + build, 15, 0xFF9FB0BF, 2);
        button(p, "Turn on", Look.MAIN, 40, this::turnOn);
        text(p, "The very first start takes 3 to 5 minutes, later ones about half a minute. The T399 pauses while you use "
            + "another app, unless it plays music.\n\nCalls and messages do not reach anyone. That includes emergency calls.", 14, 0xFF9FB0BF, 16);
        if (problem != null) text(p, problem, 14, 0xFFFFB4AB, 24);
        button(p, "Remove the T399", Look.QUIET, 48, this::remove);
    }

    private void remove() {
        new AlertDialog.Builder(this).setTitle("Remove the T399?")
            .setMessage("This deletes the T399 with all its apps, settings and files. You can set it up again with the firmware file.")
            .setNegativeButton("Keep", null)
            .setPositiveButton("Remove", (d, w) -> {
                File[] all = phone.dir.listFiles();
                if (all != null) for (File f : all) f.delete();
                firmware = google = null;
                showStart(null);
            }).show();
    }

    private void showSetup(String problem) {
        LinearLayout p = page();
        boolean downloaded = Importer.google(this).exists();
        text(p, "1.  Samsung's firmware", 18, Color.WHITE, 36);
        text(p, "The package for the SGH-T399, a .zip or .tar.md5 file of about 0.9 GB. It stays on this phone.", 14, 0xFF9FB0BF, 4);
        button(p, firmware != null ? name(firmware) : "Choose the file", Look.PLAIN, 10, () -> choose(FIRMWARE));

        text(p, "2.  Google's Android 4.2", 18, Color.WHITE, 32);
        text(p, "Drivers and a kernel come from Google's free emulator package. It is 124 MB from dl.google.com, under the "
            + "Android SDK license. By downloading it you agree to that license.", 14, 0xFF9FB0BF, 4);
        if (google == null && !downloaded) {
            button(p, "Download from Google", Look.PLAIN, 10, () -> { Importer.download(this); showBusy(); });
            button(p, "Read the license", Look.QUIET, 4, () -> {
                try {
                    startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse("https://developer.android.com/studio/terms")));
                } catch (ActivityNotFoundException e) { /* no browser */ }
            });
        }
        button(p, google != null ? name(google) : downloaded ? "Downloaded" : "I already have the file", google != null || downloaded ? Look.PLAIN : Look.QUIET, google != null || downloaded ? 10 : 4, () -> choose(GOOGLE));

        Button go = button(p, "Set up", Look.MAIN, 36, () -> {
            Importer.install(this, phone, firmware, google);
            showBusy();
        });
        go.setEnabled(firmware != null && (google != null || downloaded));
        text(p, "This takes about a minute and 4.3 GB of space.", 14, 0xFF9FB0BF, 6);
        if (problem != null) text(p, problem, 14, 0xFFFFB4AB, 16);
    }

    private void choose(int what) {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*")
            .putExtra(DocumentsContract.EXTRA_INITIAL_URI, DocumentsContract.buildDocumentUri("com.android.providers.downloads.documents", "downloads"));
        try {
            startActivityForResult(i, what);
        } catch (ActivityNotFoundException e) {
            showSetup("This phone has no app for choosing files.");
        }
    }

    @Override protected void onActivityResult(int what, int result, Intent i) {
        if (result != RESULT_OK || i == null) return;
        if (what == FILES) {
            List<Uri> all = new ArrayList<>();
            ClipData many = i.getClipData();
            if (many != null) for (int n = 0; n < many.getItemCount(); n++) all.add(many.getItemAt(n).getUri());
            else if (i.getData() != null) all.add(i.getData());
            if (!all.isEmpty()) take(all);
            return;
        }
        if (i.getData() == null) return;
        if (what == SOUND) {
            if (soundChosen != null) soundChosen.accept(i.getData());
            return;
        }
        if (what == FIRMWARE) firmware = i.getData(); else google = i.getData();
        showSetup(null);
    }

    private String name(Uri u) {
        try (Cursor c = getContentResolver().query(u, new String[] { OpenableColumns.DISPLAY_NAME }, null, null, null)) {
            if (c != null && c.moveToFirst() && c.getString(0) != null) return c.getString(0);
        } catch (RuntimeException e) { /* the file's app is at fault */ }
        return "Chosen";
    }

    private void showBusy() {
        LinearLayout p = page();
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        TextView what = text(p, "", 16, Color.WHITE, 48);
        ProgressBar bar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        bar.setMax(1000);
        LinearLayout.LayoutParams l = new LinearLayout.LayoutParams(-1, -2);
        l.topMargin = dp(16);
        p.addView(bar, l);
        later.post(new Runnable() {
            @Override public void run() {
                if (!Importer.busy) { showStart(Importer.error); return; }
                float[] part = new float[1];
                what.setText(Importer.now(part));
                bar.setIndeterminate(part[0] <= 0 || part[0] >= 1);
                bar.setProgress((int) (part[0] * 1000));
                later.postDelayed(this, 200);
            }
        });
    }

    // ---- While it runs ----

    /** Now that it may be seen, post the notification again. */
    @Override public void onRequestPermissionsResult(int what, String[] of, int[] given) {
        if (on && given.length > 0 && given[0] == PackageManager.PERMISSION_GRANTED) startForegroundService(new Intent(this, EngineService.class));
    }

    private interface Call { void on(IEngine e) throws RemoteException; }

    private void call(Call c) {
        if (engine == null) return;
        try {
            c.on(engine);
        } catch (RemoteException e) { /* it has just ended: see onServiceDisconnected */ }
    }

    private final ServiceConnection connection = new ServiceConnection() {
        @Override public void onServiceConnected(ComponentName n, IBinder b) {
            engine = IEngine.Stub.asInterface(b);
            call(IEngine::start);
            if (view != null && view.screen.getHolder().getSurface().isValid()) call(e -> e.surface(view.screen.getHolder().getSurface()));
            call(e -> e.running(visible));
            later.post(MainActivity.this::watch);
            if (waiting != null) take(waiting);
        }

        @Override public void onServiceDisconnected(ComponentName n) {
            unbind(); // or Android would start the service again
            on = false;
            String c = phone.complaint();
            showStart(c == null ? null : "The T399 stopped by itself. "
                + (c.isEmpty() ? "Android may have needed its memory, or the engine failed." : c));
        }
    };

    private void unbind() {
        engine = null;
        if (bound) unbindService(connection);
        bound = false;
    }

    private void turnOn() {
        // The notification has a button to turn the T399 off.
        if (Build.VERSION.SDK_INT >= 33 && !on && !getPackageName().endsWith(".test")) requestPermissions(new String[] { Manifest.permission.POST_NOTIFICATIONS }, 0);
        on = true;
        fullScreen(true);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        view = new PhoneView(this, this);
        view.screen.getHolder().addCallback(this);
        all = new FrameLayout(this);
        all.addView(view, new FrameLayout.LayoutParams(-1, -1));
        cover("Turning on the T399");
        all.setOnApplyWindowInsetsListener((v, i) -> {
            DisplayCutout d = i.getDisplayCutout();
            if (view != null) {
                if (d == null) view.setCutout(0, 0, 0, 0);
                else view.setCutout(d.getSafeInsetLeft(), d.getSafeInsetTop(), d.getSafeInsetRight(), d.getSafeInsetBottom());
            }
            return i;
        });
        setContentView(all);
        Intent i = new Intent(this, EngineService.class);
        startForegroundService(i);
        bound = bindService(i, connection, Context.BIND_AUTO_CREATE | Context.BIND_IMPORTANT | Context.BIND_ABOVE_CLIENT);
    }

    /** Hides the T399 while it has nothing to show. */
    private void cover(String why) {
        LinearLayout c = new LinearLayout(this);
        c.setOrientation(LinearLayout.VERTICAL);
        c.setGravity(Gravity.CENTER);
        c.setPadding(dp(32), 0, dp(32), 0);
        c.setBackgroundColor(Color.BLACK);
        c.setClickable(true); // so that touches end here
        c.addView(new ProgressBar(this), new LinearLayout.LayoutParams(dp(48), dp(48)));
        text(c, why, 16, Color.WHITE, 20).setGravity(Gravity.CENTER);
        all.addView(c, new FrameLayout.LayoutParams(-1, -1));
        cover = c;
    }

    /** Takes the cover away once the T399 draws. */
    private void watch() {
        if (engine == null || cover == null) return;
        try {
            if (engine.frames() > 0) {
                cover.setVisibility(View.GONE);
                cover = null;
                return;
            }
        } catch (RemoteException e) {
            return;
        }
        later.postDelayed(this::watch, 300);
    }

    @Override public void surfaceCreated(SurfaceHolder h) { }
    @Override public void surfaceChanged(SurfaceHolder h, int format, int w, int height) {
        call(e -> e.surface(h.getSurface()));
        // As the T399's own. On a screen with 90 pictures a second, say, some would show longer than others.
        if (Build.VERSION.SDK_INT >= 30) h.getSurface().setFrameRate(60, Surface.FRAME_RATE_COMPATIBILITY_DEFAULT);
    }
    @Override public void surfaceDestroyed(SurfaceHolder h) { call(e -> e.surface(null)); }

    @Override public void touch(int[] fingers) { call(e -> e.touch(fingers)); }
    @Override public void key(int code, boolean down) { call(e -> e.key(code, down)); }

    @Override public void powerHeld() {
        if (engine == null || isFinishing()) return;
        new AlertDialog.Builder(this).setTitle("Turn off the T399?").setNegativeButton("Cancel", null)
            .setPositiveButton("Turn off", (d, w) -> {
                cover("Turning off");
                call(IEngine::off);
            }).show();
    }

    // ---- What the app can do with the T399 ----

    /** What the T399's modem does, or that there is none yet. */
    private int modem() {
        try {
            return engine == null ? Engine.NONE : engine.modem();
        } catch (RemoteException e) {
            return Engine.NONE;
        }
    }

    private void say(String s) { Toast.makeText(this, s, Toast.LENGTH_LONG).show(); }

    @Override public void more() {
        if (engine == null || isFinishing()) return;
        int m = modem();
        String call = m == Engine.RINGING ? "Stop ringing" : m == Engine.BUSY ? "End the call from the other side" : "Fake call";
        new AlertDialog.Builder(this)
            .setItems(new String[] { call, "Fake text", "Numbers that answer", "Import files", "Turn off" }, (d, which) -> {
                if (which == 0) {
                    if (m == Engine.RINGING || m == Engine.BUSY) call(IEngine::hangUp); else if (ready()) fakeCall();
                } else if (which == 1) {
                    if (ready()) fakeText();
                } else if (which == 2) {
                    showAnswers();
                } else if (which == 3) {
                    chooseFiles();
                } else {
                    powerHeld();
                }
            }).show();
    }

    private boolean ready() {
        if (modem() != Engine.NONE) return true;
        say("The T399 has no signal. It may still be starting, or be in airplane mode.");
        return false;
    }

    private LinearLayout form() {
        LinearLayout p = new LinearLayout(this);
        p.setOrientation(LinearLayout.VERTICAL);
        p.setPadding(dp(24), dp(8), dp(24), 0);
        return p;
    }

    private EditText field(LinearLayout to, String hint, int type, int longest, String value) {
        EditText e = new EditText(this);
        e.setHint(hint);
        e.setInputType(type);
        e.setFilters(new InputFilter[] { new InputFilter.LengthFilter(longest) });
        e.setText(value);
        e.setSelection(e.length());
        LinearLayout.LayoutParams l = new LinearLayout.LayoutParams(-1, -2);
        l.topMargin = dp(8);
        to.addView(e, l);
        return e;
    }

    private interface Done { boolean now(); }

    /** The dialog stays while {@code done} is not satisfied. */
    private AlertDialog ask(String title, LinearLayout form, String yes, Done done) { return ask(title, form, yes, done, null, null); }

    /** With a third button, unless {@code other} is null. */
    private AlertDialog ask(String title, LinearLayout form, String yes, Done done, String other, Runnable otherwise) {
        ScrollView s = new ScrollView(this);
        s.addView(form);
        AlertDialog d = new AlertDialog.Builder(this).setTitle(title).setView(s).setNegativeButton("Cancel", null)
            .setPositiveButton(yes, null).setNeutralButton(other, (e, w) -> otherwise.run()).create();
        d.getWindow().setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_STATE_VISIBLE | WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE);
        d.show();
        d.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener(v -> { if (done.now()) d.dismiss(); });
        form.getChildAt(0).requestFocus();
        return d;
    }

    private String last(String what) { return getPreferences(MODE_PRIVATE).getString(what, ""); }
    private void keep(String what, String value) { getPreferences(MODE_PRIVATE).edit().putString(what, value).apply(); }

    private void fakeCall() {
        LinearLayout p = form();
        EditText number = field(p, "Phone number", InputType.TYPE_CLASS_PHONE, 30, last("caller"));
        text(p, "The T399 rings for 30 seconds. To see a name, save the number in its contacts first.", 13, 0xFF9FB0BF, 8);
        ask("Fake call", p, "Call", () -> {
            String n = Sms.number(number.getText().toString());
            if (n == null) {
                number.setError("Enter a phone number");
                return false;
            }
            keep("caller", number.getText().toString());
            if (modem() == Engine.IDLE) call(e -> e.call(n)); else say("The T399 cannot take a call now.");
            return true;
        });
    }

    /** The numbers that answer when the T399 calls or texts them. */
    private void showAnswers() {
        List<Answers.Answer> known = new Answers(this).all();
        List<String> lines = new ArrayList<>();
        for (Answers.Answer a : known) {
            lines.add((a.number.isEmpty() ? "All other numbers" : a.number) + "\n"
                + (a.sound.isEmpty() ? "" : "Calls: " + a.soundName) + (a.sound.isEmpty() || a.reply.isEmpty() ? "" : "\n")
                + (a.reply.isEmpty() ? "" : "Texts: " + a.reply.replace('\n', ' ')));
        }
        lines.add("Add a number");
        android.widget.ArrayAdapter<String> list = new android.widget.ArrayAdapter<String>(this, 0, lines) {
            @Override public View getView(int at, View old, android.view.ViewGroup in) {
                TextView t = old != null ? (TextView) old : new TextView(MainActivity.this);
                android.text.SpannableString s = new android.text.SpannableString(getItem(at));
                int first = getItem(at).indexOf('\n');
                if (first > 0) {
                    s.setSpan(new android.text.style.RelativeSizeSpan(0.8f), first, s.length(), 0);
                    s.setSpan(new android.text.style.ForegroundColorSpan(0xFF9FB0BF), first, s.length(), 0);
                }
                t.setText(s);
                t.setTextSize(16);
                t.setTextColor(at < known.size() ? Color.WHITE : 0xFF4FC3F7);
                t.setMaxLines(4);
                t.setEllipsize(TextUtils.TruncateAt.END);
                t.setPadding(dp(24), dp(12), dp(24), dp(12));
                return t;
            }
        };
        new AlertDialog.Builder(this).setTitle("Numbers that answer").setNegativeButton("Close", null)
            .setAdapter(list, (d, at) -> editAnswer(known, at < known.size() ? known.get(at) : null)).show();
    }

    private void editAnswer(List<Answers.Answer> known, Answers.Answer old) {
        Answers store = new Answers(this);
        Answers.Answer a = new Answers.Answer(); // what it becomes; `old` stays as it is until then
        if (old != null) {
            a.sound = old.sound;
            a.soundName = old.soundName;
        }
        boolean[] copying = { false };
        LinearLayout p = form();
        EditText number = field(p, "Number (empty: all others)", InputType.TYPE_CLASS_PHONE, 30, old == null ? "" : old.number);
        text(p, "When the T399 calls it", 14, Color.WHITE, 16);
        Button sound = button(p, "", Look.PLAIN, 6, () -> {
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*")
                .putExtra(Intent.EXTRA_MIME_TYPES, new String[] { "audio/*", "video/*", "application/ogg" });
            try {
                startActivityForResult(i, SOUND);
            } catch (ActivityNotFoundException e) {
                say("This phone has no app for choosing files.");
            }
        });
        Button none = button(p, "Remove the sound", Look.QUIET, 0, null);
        Runnable show = () -> {
            sound.setText(copying[0] ? "Copying…" : a.sound.isEmpty() ? "Choose a sound" : a.soundName);
            sound.setEnabled(!copying[0]);
            none.setVisibility(a.sound.isEmpty() || copying[0] ? View.GONE : View.VISIBLE);
        };
        none.setOnClickListener(v -> { a.sound = a.soundName = ""; show.run(); });
        show.run();
        text(p, "It picks up after a few seconds, plays the sound and hangs up. Without a sound it rings and nobody answers.", 13, 0xFF9FB0BF, 4);
        text(p, "When the T399 texts it", 14, Color.WHITE, 16);
        EditText reply = field(p, "Automatic reply", InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_MULTI_LINE | InputType.TYPE_TEXT_FLAG_CAP_SENTENCES
            | InputType.TYPE_TEXT_FLAG_AUTO_CORRECT, Sms.LONGEST, old == null ? "" : old.reply);
        reply.setMaxLines(6);
        text(p, "Without a reply, texts to it are not sent.", 13, 0xFF9FB0BF, 4);

        soundChosen = u -> {
            String called = name(u);
            copying[0] = true;
            show.run();
            new Thread(() -> {
                String file = null, problem = null;
                try {
                    file = store.copy(this, u);
                } catch (IOException e) {
                    problem = e.getMessage();
                }
                String f = file, why = problem;
                runOnUiThread(() -> {
                    copying[0] = false;
                    if (f != null) {
                        a.sound = f;
                        a.soundName = called;
                    } else {
                        say(why);
                    }
                    show.run();
                });
            }, "sound").start();
        };

        AlertDialog d = ask(old == null ? "Add a number" : "Number that answers", p, "Save", () -> {
            String n = number.getText().toString().trim();
            String wrong = n.isEmpty() ? null : Sms.number(n) == null ? "Enter a phone number"
                : Answers.emergency(n) ? "Emergency numbers cannot be used" : null;
            for (Answers.Answer o : known) {
                if (o != old && wrong == null && (n.isEmpty() ? o.number.isEmpty() : Answers.same(o.number, n))) wrong = "This number is in the list already";
            }
            if (wrong != null) {
                number.setError(wrong);
                number.requestFocus();
                return false;
            }
            if (copying[0]) {
                say("The sound is still being copied.");
                return false;
            }
            a.number = n;
            a.reply = reply.getText().toString().trim();
            if (a.sound.isEmpty() && a.reply.isEmpty()) {
                say("Choose a sound, or enter a reply.");
                return false;
            }
            List<Answers.Answer> all = new ArrayList<>(known);
            if (old == null) all.add(a); else all.set(all.indexOf(old), a);
            return save(store, all);
        }, old == null ? null : "Delete", () -> {
            List<Answers.Answer> all = new ArrayList<>(known);
            all.remove(old);
            save(store, all);
        });
        d.setOnDismissListener(x -> soundChosen = null);
        // The keyboard would hide half of it: only when it is asked for.
        d.getWindow().setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_STATE_HIDDEN | WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE);
    }

    private boolean save(Answers store, List<Answers.Answer> all) {
        try {
            store.save(all);
        } catch (IOException e) {
            say("This could not be saved: " + e.getMessage());
            return false;
        }
        later.post(this::showAnswers);
        return true;
    }

    private void fakeText() {
        LinearLayout p = form();
        EditText from = field(p, "From: a number or a name", InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_CAP_WORDS, 30, last("sender"));
        EditText body = field(p, "Message", InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_MULTI_LINE | InputType.TYPE_TEXT_FLAG_CAP_SENTENCES
            | InputType.TYPE_TEXT_FLAG_AUTO_CORRECT, Sms.LONGEST, "");
        body.setMaxLines(6);
        ask("Fake text", p, "Send", () -> {
            String f = from.getText().toString().trim(), t = body.getText().toString();
            if (f.isEmpty() || Sms.number(f) == null && f.length() > Sms.LONGEST_NAME) {
                from.setError(f.isEmpty() ? "Enter a number or a name" : "A name can have " + Sms.LONGEST_NAME + " characters");
                from.requestFocus();
                return false;
            }
            if (t.trim().isEmpty()) {
                body.setError("Enter a message");
                body.requestFocus();
                return false;
            }
            keep("sender", f);
            if (!ready()) return true;
            for (String pdu : Sms.deliver(f, t, System.currentTimeMillis())) call(e -> e.text(pdu));
            return true;
        });
    }

    private void chooseFiles() {
        try {
            startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*")
                .putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true), FILES);
        } catch (ActivityNotFoundException e) {
            say("This phone has no app for choosing files.");
        }
    }

    /** Brings files to the T399, and shows how far it is. */
    private void take(List<Uri> files) {
        waiting = null;
        if (engine == null) {
            if (on) waiting = files;
            return;
        }
        Courier c;
        try {
            ParcelFileDescriptor[] ends = ParcelFileDescriptor.createSocketPair();
            c = new Courier(this, files, ends[0]);
            call(e -> e.files(ends[1]));
            ends[1].close();
        } catch (IOException e) {
            say("The files cannot be sent: " + e.getMessage());
            return;
        }
        LinearLayout p = form();
        TextView what = text(p, "", 15, 0xFF9FB0BF, 8);
        ProgressBar bar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        bar.setMax(1000);
        LinearLayout.LayoutParams l = new LinearLayout.LayoutParams(-1, -2);
        l.topMargin = dp(12);
        p.addView(bar, l);
        AlertDialog d = new AlertDialog.Builder(this).setTitle("Importing files").setView(p).setCancelable(false)
            .setNegativeButton("Cancel", (x, w) -> c.cancel()).show();
        later.post(new Runnable() {
            @Override public void run() {
                if (!c.done) {
                    what.setText((c.count > 1 ? c.at + " of " + c.count + ": " : "") + c.name);
                    bar.setIndeterminate(c.part < 0);
                    bar.setProgress((int) (c.part * 1000));
                    later.postDelayed(this, 200);
                    return;
                }
                d.dismiss();
                String s = c.arrived == 0 ? "No files were imported." : c.arrived == 1 && c.count == 1 ? "“" + c.name + "” is in the T399's Download folder."
                    : c.arrived + (c.arrived == 1 ? " file is" : " files are") + " in the T399's Download folder.";
                if (c.problem == null) say(s);
                else if (!isFinishing()) new AlertDialog.Builder(MainActivity.this).setMessage(c.problem + "\n\n" + s).setPositiveButton("OK", null).show();
            }
        });
    }

    /** This phone's Back, by gesture or button, is the T399's Back. Its Home leaves the app. */
    @SuppressWarnings("deprecation")
    @Override public void onBackPressed() {
        if (engine == null) { super.onBackPressed(); return; }
        key(PhoneView.KEY_BACK, true);
        later.postDelayed(() -> key(PhoneView.KEY_BACK, false), 60);
    }

    @SuppressWarnings("deprecation")
    private void fullScreen(boolean on) {
        if (Build.VERSION.SDK_INT >= 30) {
            getWindow().setDecorFitsSystemWindows(!on);
            WindowInsetsController c = getWindow().getDecorView().getWindowInsetsController();
            if (c == null) return;
            if (on) {
                c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
                c.hide(WindowInsets.Type.systemBars());
            } else {
                c.show(WindowInsets.Type.systemBars());
            }
        } else {
            getWindow().getDecorView().setSystemUiVisibility(on ? View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_FULLSCREEN
                | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_STABLE : 0);
        }
    }
}
