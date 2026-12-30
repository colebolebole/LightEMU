package org.lightemu;

import java.nio.charset.StandardCharsets;
import java.text.Normalizer;
import java.util.ArrayList;
import java.util.List;
import java.util.TimeZone;

/** Text messages as a phone gets them from the network, SMS-DELIVER of 3GPP TS 23.040, and as it sends them, SMS-SUBMIT. */
final class Sms {
    static final int LONGEST = 1000, LONGEST_NAME = 11;
    private static final int WHOLE = 70, PART = 67; // UTF-16 units in a message, and in a part of a longer one
    private static int reference;

    /** The number without what people write between the digits, or null if it is none that can be called. */
    static String number(String s) {
        String n = s.replaceAll("[\\s().\\-/]", "");
        return n.matches("\\+?[0-9*#]{1,20}") ? n : null;
    }

    /** One or more messages in hex digits, each after 00: no message centre. {@code from} is a number or a name. */
    static List<String> deliver(String from, String text, long now) {
        List<String> parts = new ArrayList<>(), all = new ArrayList<>();
        int size = text.length() <= WHOLE ? WHOLE : PART;
        for (int at = 0; at < text.length() || at == 0; ) {
            int end = Math.min(text.length(), at + size);
            if (end < text.length() && Character.isHighSurrogate(text.charAt(end - 1))) end--; // keeps an emoji whole
            parts.add(text.substring(at, end));
            at = Math.max(end, 1);
        }
        boolean many = parts.size() > 1;
        if (many) reference = reference + 1 & 0xff;
        String head = "00" + (many ? "44" : "04") + sender(from) + "0008" + time(now); // 08: the text is in UTF-16
        for (int i = 0; i < parts.size(); i++) {
            byte[] b = parts.get(i).getBytes(StandardCharsets.UTF_16BE);
            StringBuilder s = new StringBuilder(head);
            hex(s, b.length + (many ? 6 : 0));
            if (many) for (int x : new int[] { 5, 0, 3, reference, parts.size(), i + 1 }) hex(s, x);
            for (byte x : b) hex(s, x);
            all.add(s.toString());
        }
        return all;
    }

    /** Of a message that the T399 sends: for whom it is, and whether no more parts of it follow. */
    static final class Sent {
        final String to;
        final boolean last;
        Sent(String to, boolean last) { this.to = to; this.last = last; }
    }

    /** Null if it is not such a message. {@code pdu} is in hex digits, after the message centre. */
    static Sent sent(String pdu) {
        try {
            int[] b = new int[pdu.length() / 2];
            for (int i = 0; i < b.length; i++) b[i] = Integer.parseInt(pdu.substring(i * 2, i * 2 + 2), 16);
            int at = 1 + b[0], first = b[at], digits = b[at + 2], type = b[at + 3];
            if ((first & 3) != 1) return null;
            at += 4;
            StringBuilder to = new StringBuilder((type & 0x70) == 0x10 ? "+" : "");
            for (int i = 0; i < digits; i++) to.append("0123456789*#???f".charAt(b[at + i / 2] >> i % 2 * 4 & 15));
            if (number(to.toString()) == null) return null;
            at += (digits + 1) / 2 + 2; // and what kind of message it is
            int until = first >> 3 & 3; // how long it is valid
            at += (until == 0 ? 0 : until == 2 ? 1 : 7) + 1;
            boolean last = true;
            if ((first & 0x40) != 0) { // it begins with a header, which tells the parts of a long one
                int end = at + 1 + b[at];
                for (at++; at < end; at += 2 + b[at + 1]) {
                    if (b[at] == 0) last = b[at + 3] == b[at + 4];
                    else if (b[at] == 8) last = b[at + 4] == b[at + 5];
                }
            }
            return new Sent(to.toString(), last);
        } catch (IndexOutOfBoundsException | NumberFormatException e) {
            return null;
        }
    }

    private static void hex(StringBuilder s, int b) { s.append(String.format("%02x", b & 0xff)); }

    private static String sender(String from) {
        StringBuilder s = new StringBuilder();
        String n = number(from);
        if (n != null) {
            boolean plus = n.startsWith("+");
            if (plus) n = n.substring(1);
            hex(s, n.length());
            hex(s, plus ? 0x91 : 0x81);
            if (n.length() % 2 == 1) n += "f";
            n = n.replace('*', 'a').replace('#', 'b');
            for (int i = 0; i < n.length(); i += 2) s.append(n.charAt(i + 1)).append(n.charAt(i));
            return s.toString();
        }
        // A name, in GSM's alphabet of 7 bits, which are packed.
        String name = Normalizer.normalize(from, Normalizer.Form.NFD).replaceAll("\\p{M}", "");
        if (name.length() > LONGEST_NAME) name = name.substring(0, LONGEST_NAME);
        hex(s, (name.length() * 7 + 3) / 4);
        hex(s, 0xd0);
        int bits = 0, have = 0;
        for (char c : name.toCharArray()) {
            int g = c == '@' ? 0 : c == '$' ? 2 : c == '_' ? 0x11 : c < 0x80 && (Character.isLetterOrDigit(c) || " !\"#%&'()*+,-./:;<=>?".indexOf(c) >= 0) ? c : '?';
            bits |= g << have;
            have += 7;
            if (have >= 8) {
                hex(s, bits);
                bits >>= 8;
                have -= 8;
            }
        }
        if (have > 0) hex(s, bits);
        return s.toString();
    }

    /** The time here and how many quarters of an hour it is from UTC, each with its digits swapped. */
    private static String time(long now) {
        java.util.Calendar c = java.util.Calendar.getInstance();
        c.setTimeInMillis(now);
        int quarters = TimeZone.getDefault().getOffset(now) / 900_000;
        StringBuilder s = new StringBuilder();
        for (int v : new int[] { c.get(java.util.Calendar.YEAR) % 100, c.get(java.util.Calendar.MONTH) + 1, c.get(java.util.Calendar.DAY_OF_MONTH),
            c.get(java.util.Calendar.HOUR_OF_DAY), c.get(java.util.Calendar.MINUTE), c.get(java.util.Calendar.SECOND) }) hex(s, v % 10 << 4 | v / 10);
        int q = Math.abs(quarters);
        hex(s, q % 10 << 4 | q / 10 | (quarters < 0 ? 8 : 0));
        return s.toString();
    }
}
