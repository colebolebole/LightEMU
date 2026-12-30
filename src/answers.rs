//! The numbers that answer when the T399 calls or texts them, as the user has set them up. The Android app's Answers.java
//! and OtherSide.java do the same.
use crate::{phone::Remote, sms};
use lightemu_core::Res;
use std::{fs, path::{Path, PathBuf}, sync::atomic::{AtomicU64, Ordering}, thread, time::Duration};

/// One of them. Without a sound calls ring out, and without a reply texts are not sent.
#[derive(Clone, Default, PartialEq, Debug)]
pub struct Answer {
    /// As the user typed it, or empty for all others.
    pub number: String,
    /// A file in the folder, or empty, and what the user calls it.
    pub sound: String,
    pub sound_name: String,
    pub reply: String,
}

const PICK_UP: Duration = Duration::from_secs(4);
const HANG_UP: Duration = Duration::from_secs(1);
const REPLY: Duration = Duration::from_secs(3);
const LARGEST: u64 = 100 << 20;
/// Nobody shall take these for answered.
const EMERGENCY: [&str; 8] = ["000", "08", "110", "112", "118", "119", "911", "999"];

fn digits(number: &str) -> String { sms::number(number).unwrap_or_default().trim_start_matches('+').to_string() }

pub fn emergency(number: &str) -> bool { EMERGENCY.contains(&digits(number).as_str()) }

/// With or without the code of the country or the area.
pub fn same(a: &str, b: &str) -> bool {
    let (a, b) = (digits(a), digits(b));
    let (short, long) = if a.len() <= b.len() { (a, b) } else { (b, a) };
    !short.is_empty() && (short == long || short.len() >= 7 && long.ends_with(&short))
}

/// What is set up for a number that the T399 calls or texts.
fn find(all: &[Answer], number: &str) -> Option<Answer> {
    if emergency(number) { return None; }
    all.iter().find(|a| same(&a.number, number)).or_else(|| all.iter().find(|a| a.number.is_empty())).cloned()
}

/// The folder with the list and the sounds.
#[derive(Clone)]
pub struct Store { dir: PathBuf }

impl Store {
    pub fn new(dir: PathBuf) -> Self { Self { dir } }

    pub fn path(&self, sound: &str) -> PathBuf { self.dir.join(sound) }

    pub fn all(&self) -> Vec<Answer> { read(&fs::read_to_string(self.dir.join("list")).unwrap_or_default()) }

    /// Also deletes the sounds that none of them has.
    pub fn save(&self, all: &[Answer]) -> Res<()> {
        fs::create_dir_all(&self.dir)?;
        let new = self.dir.join("list.new");
        fs::write(&new, write(all))?;
        fs::rename(&new, self.dir.join("list"))?;
        for f in fs::read_dir(&self.dir)?.flatten() {
            let name = f.file_name().to_string_lossy().into_owned();
            if name.starts_with("sound") && !all.iter().any(|a| a.sound == name) { let _ = fs::remove_file(f.path()); }
        }
        Ok(())
    }

    /// Copies a sound here, so that it stays if the user moves theirs. Returns the name it has now.
    pub fn copy(&self, from: &Path) -> Res<String> {
        if fs::metadata(from)?.len() > LARGEST { return Err("The file is larger than 100 MB.".into()); }
        fs::create_dir_all(&self.dir)?;
        // Windows tells the kinds of sound by the ending.
        let end = from.extension().map(|e| format!(".{}", e.to_string_lossy())).unwrap_or_default();
        let name = (1..).map(|n| format!("sound{n}{end}")).find(|n| !self.path(n).exists()).unwrap_or_default();
        fs::copy(from, self.path(&name))?;
        Ok(name)
    }
}

/// A line for each, with a tab between the parts.
fn write(all: &[Answer]) -> String {
    let safe = |s: &str| s.replace('\\', "\\\\").replace('\t', "\\t").replace('\r', "").replace('\n', "\\n");
    all.iter().map(|a| [&a.number, &a.sound, &a.sound_name, &a.reply].map(|s| safe(s)).join("\t") + "\n").collect()
}

fn read(list: &str) -> Vec<Answer> {
    let plain = |s: &str| {
        let (mut o, mut c) = (String::new(), s.chars());
        while let Some(x) = c.next() {
            o.push(if x != '\\' { x } else { match c.next() { Some('t') => '\t', Some('n') => '\n', other => other.unwrap_or('\\') } });
        }
        o
    };
    list.lines().filter_map(|l| {
        let mut p = l.split('\t').map(plain);
        Some(Answer { number: p.next()?, sound: p.next()?, sound_name: p.next()?, reply: p.next()? })
    }).collect()
}

/// Plays who the T399 calls and texts.
pub struct OtherSide {
    store: Store,
    /// Goes up with each call that begins or ends, so that what was planned for one before does not happen.
    call: AtomicU64,
}

impl OtherSide {
    pub fn new(store: Store) -> Self { Self { store, call: AtomicU64::new(0) } }

    /// See android/qemu/modem.h.
    pub fn told(&self, what: &str, to: &Remote) {
        match what.split_once(' ').unwrap_or((what, "")) {
            ("call", number) => {
                self.end(to);
                let Some(a) = find(&self.store.all(), number).filter(|a| !a.sound.is_empty()) else { return };
                let sound = self.store.path(&a.sound);
                if !sound.is_file() { return; }
                self.later(PICK_UP, to, move |to| {
                    let _ = to.tell("answer");
                    let _ = to.tell(&format!("play {}", sound.display()));
                });
            }
            ("hold", _) => { let _ = to.tell("pause"); }
            ("go", _) => { let _ = to.tell("resume"); }
            ("end", _) => self.end(to),
            ("text", pdu) => {
                let sent = sms::sent(pdu);
                let a = sent.as_ref().and_then(|s| find(&self.store.all(), &s.to)).filter(|a| !a.reply.is_empty());
                let _ = to.tell(if a.is_some() { "sent 1" } else { "sent 0" });
                if let (Some(s), Some(a)) = (sent, a) && s.last {
                    let to = to.clone();
                    thread::spawn(move || { thread::sleep(REPLY); let _ = to.text(&s.to, &a.reply); });
                }
            }
            _ => {}
        }
    }

    /// The sound is over. "end" follows.
    pub fn played(&self, to: &Remote) { self.later(HANG_UP, to, |to| { let _ = to.hang_up(); }); }

    fn end(&self, to: &Remote) {
        self.call.fetch_add(1, Ordering::SeqCst);
        let _ = to.tell("silence");
    }

    /// Does it then, if it is still the same call.
    fn later(&self, wait: Duration, to: &Remote, what: impl FnOnce(&Remote) + Send + 'static) {
        let (to, call) = (to.clone(), self.call.load(Ordering::SeqCst));
        thread::spawn(move || {
            thread::sleep(wait);
            if to.other().call.load(Ordering::SeqCst) == call { what(&to); }
        });
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn answer(number: &str, reply: &str) -> Answer { Answer { number: number.into(), reply: reply.into(), ..Default::default() } }

    #[test]
    fn finds_numbers() {
        let mut all = vec![answer("(555) 123-4567", "a"), answer("123", "b")];
        let reply = |all: &[Answer], n: &str| find(all, n).map(|a| a.reply);
        assert_eq!(reply(&all, "+15551234567").as_deref(), Some("a"));
        assert_eq!(reply(&all, "1234567").as_deref(), Some("a"));
        assert_eq!(reply(&all, "123").as_deref(), Some("b"));
        assert_eq!(reply(&all, "9123"), None);
        all.insert(0, answer("", "c"));
        assert_eq!(reply(&all, "9123").as_deref(), Some("c"));
        assert_eq!(reply(&all, "123").as_deref(), Some("b"));
        for n in ["911", "112", "+911"] { assert_eq!(reply(&all, n), None); }
    }

    #[test]
    fn keeps_the_list() {
        let all = vec![answer("", "two\nlines\tand \\n \\"), Answer { number: "+1 555".into(), sound: "sound1.mp3".into(), sound_name: "Hé llo.mp3".into(), reply: "".into() }];
        assert_eq!(read(&write(&all)), all);
        assert_eq!(read(""), vec![]);
    }
}
