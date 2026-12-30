package org.lightemu;

import android.content.Context;
import android.net.Uri;
import android.media.MediaPlayer;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

/**
 * The numbers that answer when the T399 calls or texts them, as the user has set them up. MainActivity writes them, and
 * OtherSide, in the engine's process, reads them anew each time.
 */
final class Answers {
    /** One of them. Without a sound calls ring out, and without a reply texts are not sent. */
    static final class Answer {
        String number = "";    // as the user typed it, or empty for all others
        String sound = "";     // a file in `dir`, or empty
        String soundName = ""; // what the user calls it
        String reply = "";
    }

    private static final long LARGEST = 100L << 20;
    // Nobody shall take these for answered.
    private static final List<String> EMERGENCY = Arrays.asList("000", "08", "110", "112", "118", "119", "911", "999");

    final File dir;

    Answers(Context c) {
        dir = new File(c.getFilesDir(), "answers");
        dir.mkdirs();
    }

    List<Answer> all() {
        List<Answer> all = new ArrayList<>();
        try {
            JSONArray a = new JSONArray(new String(Files.readAllBytes(new File(dir, "list").toPath()), StandardCharsets.UTF_8));
            for (int i = 0; i < a.length(); i++) {
                JSONObject o = a.getJSONObject(i);
                Answer w = new Answer();
                w.number = o.optString("number");
                w.sound = o.optString("sound");
                w.soundName = o.optString("soundName");
                w.reply = o.optString("reply");
                all.add(w);
            }
        } catch (IOException | JSONException e) { /* there are none yet */ }
        return all;
    }

    /** Also deletes the sounds that none of them has. */
    void save(List<Answer> all) throws IOException {
        JSONArray a = new JSONArray();
        List<String> used = new ArrayList<>();
        try {
            for (Answer w : all) {
                a.put(new JSONObject().put("number", w.number).put("sound", w.sound).put("soundName", w.soundName).put("reply", w.reply));
                used.add(w.sound);
            }
        } catch (JSONException e) {
            throw new IOException(e);
        }
        File next = new File(dir, "list.new");
        Files.write(next.toPath(), a.toString().getBytes(StandardCharsets.UTF_8));
        Files.move(next.toPath(), new File(dir, "list").toPath(), StandardCopyOption.REPLACE_EXISTING);
        File[] files = dir.listFiles();
        if (files != null) for (File f : files) if (f.getName().startsWith("sound") && !used.contains(f.getName())) f.delete();
    }

    /** Copies a sound here, as the app may read the original only for now. Returns the file's name. Takes a moment. */
    String copy(Context c, Uri from) throws IOException {
        File to = File.createTempFile("sound", "", dir);
        boolean good = false;
        try (InputStream in = c.getContentResolver().openInputStream(from); OutputStream out = new FileOutputStream(to)) {
            if (in == null) throw new IOException("The file could not be read.");
            byte[] b = new byte[1 << 16];
            long n = 0;
            for (int r; (r = in.read(b)) > 0; out.write(b, 0, r)) if ((n += r) > LARGEST) throw new IOException("The file is larger than 100 MB.");
            good = true;
        } catch (RuntimeException e) {
            throw new IOException("The file could not be read.");
        } finally {
            if (!good) to.delete();
        }
        MediaPlayer p = new MediaPlayer();
        try {
            p.setDataSource(to.getPath());
            p.prepare();
            if (p.getTrackInfo().length > 0 && hasSound(p)) return to.getName();
        } catch (IOException | RuntimeException e) { /* below */ } finally {
            p.release();
        }
        to.delete();
        throw new IOException("This phone cannot play that file.");
    }

    private static boolean hasSound(MediaPlayer p) {
        for (MediaPlayer.TrackInfo t : p.getTrackInfo()) if (t.getTrackType() == MediaPlayer.TrackInfo.MEDIA_TRACK_TYPE_AUDIO) return true;
        return false;
    }

    static boolean emergency(String number) { return EMERGENCY.contains(digits(number)); }

    /** What is set up for a number that the T399 calls or texts, or null. */
    Answer find(String number) {
        if (emergency(number)) return null;
        Answer others = null;
        for (Answer w : all()) {
            if (w.number.isEmpty()) others = w;
            else if (same(w.number, number)) return w;
        }
        return others;
    }

    private static String digits(String number) {
        String n = Sms.number(number);
        return n == null ? "" : n.startsWith("+") ? n.substring(1) : n;
    }

    /** With or without the code of the country or the area. */
    static boolean same(String a, String b) {
        String x = digits(a), y = digits(b);
        if (x.length() > y.length()) { String t = x; x = y; y = t; }
        return !x.isEmpty() && (x.equals(y) || x.length() >= 7 && y.endsWith(x));
    }
}
