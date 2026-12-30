//! Text messages as a phone gets them from the network, SMS-DELIVER of 3GPP TS 23.040, and as it sends them, SMS-SUBMIT.
//! The Android app's Sms.java does the same.
use std::sync::atomic::{AtomicU8, Ordering};

pub const LONGEST: usize = 1000;
pub const LONGEST_NAME: usize = 11;
const WHOLE: usize = 70; // UTF-16 units in a message,
const PART: usize = 67; // and in a part of a longer one

/// The number without what people write between the digits, or None if it is none that can be called.
pub fn number(s: &str) -> Option<String> {
    let n: String = s.chars().filter(|c| !c.is_whitespace() && !"().-/".contains(*c)).collect();
    let digits = n.strip_prefix('+').unwrap_or(&n);
    ((1..=20).contains(&digits.len()) && digits.chars().all(|c| c.is_ascii_digit() || c == '*' || c == '#')).then_some(n)
}

/// The local time: year, month, day, hour, minute, second, and quarters of an hour east of UTC.
pub type Time = ([u32; 6], i32);

/// One or more messages in hex digits, each after 00: no message centre. `from` is a number or a name.
pub fn deliver(from: &str, text: &str, now: Time) -> Vec<String> {
    let units: Vec<u16> = text.encode_utf16().collect();
    let size = if units.len() <= WHOLE { WHOLE } else { PART };
    let (mut parts, mut at) = (vec![], 0);
    while at < units.len() || at == 0 {
        let mut end = units.len().min(at + size);
        if end < units.len() && (0xd800..0xdc00).contains(&units[end - 1]) { end -= 1; } // keeps an emoji whole
        parts.push(&units[at..end]);
        at = end.max(1);
    }
    static REFERENCE: AtomicU8 = AtomicU8::new(0);
    let (many, reference) = (parts.len() > 1, REFERENCE.fetch_add(1, Ordering::Relaxed));
    let head = format!("00{}{}0008{}", if many { "44" } else { "04" }, sender(from), time(now)); // 08: the text is in UTF-16
    parts.iter().enumerate().map(|(i, p)| {
        let mut s = format!("{head}{:02x}", p.len() * 2 + if many { 6 } else { 0 });
        if many { s += &format!("050003{reference:02x}{:02x}{:02x}", parts.len(), i + 1); }
        for u in *p { s += &format!("{u:04x}"); }
        s
    }).collect()
}

/// Of a message that the T399 sends: for whom it is, and whether no more parts of it follow.
#[derive(Debug, PartialEq)]
pub struct Sent { pub to: String, pub last: bool }

/// None if it is not such a message. `pdu` is in hex digits, after the message centre.
pub fn sent(pdu: &str) -> Option<Sent> {
    let b: Vec<usize> = pdu.as_bytes().chunks(2).map(|p| usize::from_str_radix(std::str::from_utf8(p).ok()?, 16).ok()).collect::<Option<_>>()?;
    let mut at = 1 + b.first()?;
    let (first, digits, kind) = (*b.get(at)?, *b.get(at + 2)?, *b.get(at + 3)?);
    if first & 3 != 1 { return None; }
    at += 4;
    let mut to = String::from(if kind & 0x70 == 0x10 { "+" } else { "" });
    for i in 0..digits { to.push(b"0123456789*#???f"[b.get(at + i / 2)? >> (i % 2 * 4) & 15] as char); }
    number(&to)?;
    at += digits.div_ceil(2) + 2; // and what kind of message it is
    at += match first >> 3 & 3 { 0 => 0, 2 => 1, _ => 7 } + 1; // how long it is valid, and its length
    let mut last = true;
    if first & 0x40 != 0 { // it begins with a header, which tells the parts of a long one
        let end = at + 1 + b.get(at)?;
        at += 1;
        while at < end {
            match b.get(at)? {
                0 => last = b.get(at + 3)? == b.get(at + 4)?,
                8 => last = b.get(at + 4)? == b.get(at + 5)?,
                _ => {}
            }
            at += 2 + b.get(at + 1)?;
        }
    }
    Some(Sent { to, last })
}

fn swapped(digits: &str) -> String {
    let d: Vec<char> = digits.chars().collect();
    d.chunks(2).flat_map(|p| [*p.get(1).unwrap_or(&'f'), p[0]]).collect()
}

fn sender(from: &str) -> String {
    if let Some(n) = number(from) {
        let digits = n.trim_start_matches('+');
        let kind = if n.starts_with('+') { "91" } else { "81" };
        return format!("{:02x}{kind}{}", digits.len(), swapped(&digits.replace('*', "a").replace('#', "b")));
    }
    // A name, in GSM's alphabet of 7 bits, which are packed.
    let codes: Vec<u32> = from.chars().take(LONGEST_NAME).map(|c| match c {
        '@' => 0, '$' => 2, '_' => 0x11,
        c if c.is_ascii_alphanumeric() || " !\"#%&'()*+,-./:;<=>?".contains(c) => c as u32,
        _ => '?' as u32,
    }).collect();
    let mut s = format!("{:02x}d0", (codes.len() * 7).div_ceil(4));
    let (mut bits, mut have) = (0, 0);
    for c in codes {
        bits |= c << have;
        have += 7;
        if have >= 8 {
            s += &format!("{:02x}", bits & 0xff);
            bits >>= 8;
            have -= 8;
        }
    }
    if have > 0 { s += &format!("{bits:02x}"); }
    s
}

fn time((t, quarters): Time) -> String {
    let q = quarters.unsigned_abs();
    let mut s: String = t.iter().map(|v| format!("{}{}", v % 10, v / 10 % 10)).collect();
    s += &format!("{:02x}", q % 10 << 4 | q / 10 | if quarters < 0 { 8 } else { 0 });
    s
}

#[cfg(test)]
mod tests {
    use super::*;

    // What Sms.java makes of the same, which the T399 has shown rightly.
    const T: Time = ([1969, 12, 31, 19, 0, 0], -20);

    #[test]
    fn as_the_android_app() {
        assert_eq!(deliver("+1 (555) 123-4567", "Hi 😀", T), ["00040b915155214365f700089621139100000a0a004800690020d83dde00"]);
        assert_eq!(deliver("T-Mobile", "Hi 😀", T), ["00040ed0d456f32d4eb3cb00089621139100000a0a004800690020d83dde00"]);
        assert_eq!(deliver("Mom", "Hi 😀", T), ["000406d0cd771b00089621139100000a0a004800690020d83dde00"]);
    }

    #[test]
    fn long_ones() {
        let p = deliver("123", &("x".repeat(66) + "😀" + &"y".repeat(70)), T);
        assert_eq!(p.len(), 3);
        assert!(p[0].starts_with("0044038121f300089621139100000a8a050003"));
        // After the reference: of 3, the first, and so on.
        assert_eq!(&p[0][40..44], "0301");
        assert!(p[1][40..].starts_with("0302d83dde000079"));
        assert_eq!(&p[2][40..], "030300790079007900790079");
    }

    #[test]
    fn what_the_phone_sends() {
        let is = |pdu: &str, to: &str, last| assert_eq!(sent(pdu), Some(Sent { to: to.into(), last }), "{pdu}");
        // These two are the T399's own.
        is("0011000a8155153254760000ff13c8329bfd8e84e5e548fe5d8fd0d1657919", "5551234567", true);
        is("0051000a8155153254760000ff3c0500031e0202dae5f93c7c2e47a8e8f43c929e47c211f6db7d8eb4cbf379f85c8e50d1e979243d8f8423ecb7fb1c6997e7f3f0b90c", "5551234567", true);
        is("0041000A81551532547600008C050003070201", "5551234567", false);
        is("0041000A81551532547600088C0608040007030261", "5551234567", false);
        is("0001000B915155214365F700000161", "+15551234567", true);
        is("07911326040000F00100038121F300000161", "123", true);
        for bad in ["", "0", "00", "zz", "é", "0001000A8155", "0000000A815515325476000001"] { assert_eq!(sent(bad), None, "{bad}"); }
    }

    #[test]
    fn numbers() {
        assert_eq!(number("(555) 123-4567").as_deref(), Some("5551234567"));
        assert_eq!(number("Mom"), None);
        assert_eq!(number("+"), None);
    }
}
