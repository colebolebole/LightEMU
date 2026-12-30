//! The phone on disk, and the engine (windows/engine, android/qemu) that runs it.
use crate::{answers::{OtherSide, Store}, setup, sms};
use lightemu_core::{google_from, kernel_update, mkfs, prepare, ramdisk_update, Google, Progress, Res};
use std::{
    fs, io::{BufRead, BufReader, Read, Write}, net::TcpListener, path::{Path, PathBuf},
    process::{Child, ChildStdin, Command, Stdio},
    sync::{atomic::{AtomicBool, AtomicU8, Ordering}, mpsc::{channel, Sender}, Arc, Mutex},
    time::{Duration, Instant},
};

const SYSDIR: &str = "system-images/android-17/default/armeabi-v7a";
const SYSTEM: &str = "system-images/android-17/default/armeabi-v7a/system.img";
/// Our own adb server, so we neither disturb nor depend on one the user runs.
const ADB_SERVER_PORT: &str = "5937";
const ENGINE: &str = "lightemu/lightemu-engine.exe";

#[derive(Clone)]
pub struct Phone { root: PathBuf }

pub fn quiet(program: &Path) -> Command {
    let mut c = Command::new(program);
    #[cfg(windows)]
    std::os::windows::process::CommandExt::creation_flags(&mut c, 0x0800_0000); // CREATE_NO_WINDOW
    c.stdin(Stdio::null());
    c
}

/// Runs a command to its end, or kills it after `limit`.
fn finish(mut c: Command, limit: Duration) -> Res<String> {
    let mut child = c.stdout(Stdio::piped()).stderr(Stdio::null()).spawn()?;
    let mut out = child.stdout.take().ok_or("no output pipe")?;
    let reader = std::thread::spawn(move || {
        let mut v = vec![];
        let _ = std::io::Read::read_to_end(&mut out, &mut v);
        v
    });
    let end = Instant::now() + limit;
    let ok = loop {
        if let Some(s) = child.try_wait()? { break s.success(); }
        if Instant::now() > end { let _ = child.kill(); let _ = child.wait(); break false; }
        std::thread::sleep(Duration::from_millis(50));
    };
    if !ok { return Err("the command failed or took too long".into()); }
    Ok(String::from_utf8_lossy(&reader.join().unwrap_or_default()).trim().to_string())
}

impl Phone {
    /// LightEMU's folder: LIGHTEMU_HOME, or the nearest folder above the program with `engine` in it.
    pub fn locate() -> Res<Self> {
        if let Some(d) = std::env::var_os("LIGHTEMU_HOME") { return Ok(Self { root: d.into() }); }
        let exe = std::env::current_exe()?;
        let root = exe.ancestors().skip(1).find(|d| d.join("engine").is_dir())
            .ok_or("LightEMU's \"engine\" folder is missing.\n\nUnpack the whole zip file first (right click, \"Extract All\"), and then start lightemu.exe from the unpacked folder.")?;
        Ok(Self { root: root.into() })
    }

    fn engine(&self, p: &str) -> PathBuf { self.root.join("engine").join(p) }
    fn file(&self, p: &str) -> PathBuf { self.root.join("phone").join(p) }
    /// The numbers that answer the T399. A factory reset leaves them.
    pub fn answers(&self) -> Store { Store::new(self.file("answers")) }
    pub fn log(&self) -> PathBuf { self.file("emulator.log") }
    pub fn installed(&self) -> bool { self.file("ready").is_file() }

    /// Where packages may lie: LightEMU's own folders, and the user's downloads.
    fn folders(&self) -> Vec<PathBuf> {
        let mut v = vec![self.root.join("firmware"), self.root.clone(), self.root.join("engine"), self.engine("dl")];
        if let Some(u) = std::env::var_os("USERPROFILE") { v.push(PathBuf::from(u).join("Downloads")); }
        v
    }

    /// The T399's firmware, if it lies in one of the usual places.
    pub fn found_package(&self) -> Option<PathBuf> { setup::firmware(&self.folders()).into_iter().next() }

    fn has_tools(&self) -> bool { self.engine("platform-tools/adb.exe").is_file() }
    fn has_android(&self) -> bool { self.engine(SYSTEM).is_file() }

    /// Whether setting up has to download from Google. Takes a moment if the packages are there.
    pub fn needs_google(&self) -> bool {
        let f = self.folders();
        !(self.has_tools() || setup::have(&setup::TOOLS, &f).is_some()) || !(self.has_android() || setup::have(&setup::ANDROID, &f).is_some())
    }

    /// Makes a phone from the firmware. `download`: the user agrees to Google's licence, so fetch what is missing.
    pub fn import(&self, package: &Path, download: bool, progress: &Progress) -> Res<()> {
        self.check_engine()?;
        let _lock = self.lock()?;
        if setup::room(&self.root).is_some_and(|n| n < if self.installed() { 3 << 30 } else { 5 << 30 }) {
            return Err(format!("There is not enough free space on the disk with {}: setting up needs 5 GB.", self.root.display()).into());
        }
        let get = |p: &setup::Package| match setup::have(p, &self.folders()) {
            Some(f) => Ok(f),
            None if download => setup::download(p, &self.engine("dl"), progress),
            None => Err("Two packages from Google are missing. See READ ME FIRST.txt.".into()),
        };
        progress.set("Getting ready", 0.0);
        if !self.has_tools() { setup::unpack_tools(&get(&setup::TOOLS)?, &self.engine("platform-tools"))?; }
        let tmp = self.file("google.tmp");
        let _ = fs::remove_dir_all(&tmp);
        let done = (|| {
            let google = if self.has_android() { Google { dir: self.engine(SYSDIR) } } else {
                let zip = fs::File::open(get(&setup::ANDROID)?)?;
                fs::create_dir_all(&tmp)?;
                google_from(zip, &tmp, progress)?
            };
            prepare(package, &google, &self.file(""), progress)
        })();
        let _ = fs::remove_dir_all(&tmp);
        let build = done?;
        progress.set("Making the phone's storage", 1.0);
        if !self.file("userdata.img").is_file() { self.erase()?; }
        fs::write(self.file("ready"), build)?;
        Ok(())
    }

    fn check_engine(&self) -> Res<()> {
        if self.engine(ENGINE).is_file() { return Ok(()); }
        Err(format!("{} is missing. Unpack the whole LightEMU zip again; if it disappears, an antivirus program may have removed it.", self.engine(ENGINE).display()).into())
    }

    /// Held while the phone's files are in use, by this or another LightEMU.
    fn lock(&self) -> Res<fs::File> {
        let f = fs::create_dir_all(self.file("")).and_then(|_| fs::File::create(self.file("lock"))).map_err(|e| setup::cannot_write(&self.root, &e))?;
        f.try_lock().map_err(|_| "the phone is already on, or being prepared")?;
        Ok(f)
    }

    pub fn build(&self) -> String { fs::read_to_string(self.file("ready")).unwrap_or_default() }

    /// Factory reset: new, empty data and cache partitions.
    pub fn reset(&self) -> Res<()> {
        let _lock = self.lock()?;
        self.erase()
    }

    fn erase(&self) -> Res<()> {
        for f in ["userdata.img", "cache.img"] {
            match fs::remove_file(self.file(f)) {
                Err(e) if e.kind() != std::io::ErrorKind::NotFound => return Err(format!("cannot reset {f}: {e}").into()),
                _ => {}
            }
        }
        mkfs::ext4(&self.file("cache.img"), 128 << 20)?;
        mkfs::ext4(&self.file("userdata.img"), 2 << 30)
    }

    pub fn start(&self, window: bool) -> Res<Running> {
        let lock = self.lock()?;
        self.check_engine()?;
        // What a phone from an older version needs. Its own files come after the ramdisk: Linux takes the last of each.
        let mut ramdisk = fs::read(self.file("ramdisk.img"))?;
        ramdisk.extend(ramdisk_update()?);
        fs::write(self.file("initrd"), ramdisk)?;
        kernel_update(&self.file(""))?;
        if !self.file("cache.img").is_file() { mkfs::ext4(&self.file("cache.img"), 128 << 20)?; }

        // The port on which adb reaches the phone. Another program could take it meanwhile; then the engine says so.
        let port = TcpListener::bind(("127.0.0.1", 0))?.local_addr()?.port();
        // QEMU wants a comma in a file's name written twice.
        let name = |f: &str| self.file(f).to_string_lossy().replace(',', ",,");
        let mut c = quiet(&self.engine(ENGINE));
        if !window { c.arg("--hidden"); }
        c.args(["-M", "ranchu,gl=angle", "-smp", "2", "-m", "1024", "-accel", "tcg,tb-size=256", "-display", "none", "-monitor", "none"])
            .arg("-kernel").arg(self.file("kernel")).arg("-initrd").arg(self.file("initrd"))
            .args(["-append", "qemu=1 androidboot.hardware=ranchu console=ttyAMA0,38400 android.qemud=1 qemu.gles=1 ndns=1"])
            .args(["-serial", &format!("file:{}", name("kernel.log"))]);
        for (id, f, more) in [("s", "system.img", ",read-only=on"), ("c", "cache.img", ""), ("d", "userdata.img", "")] {
            c.args(["-drive", &format!("if=none,id={id},format=raw{more},file={}", name(f))])
                .args(["-device", &format!("virtio-blk-device,drive={id}")]);
        }
        c.args(["-netdev", &format!("user,id=n,hostfwd=tcp:127.0.0.1:{port}-:5555"), "-device", "virtio-net-device,netdev=n"]);
        let mut child = c.stdin(Stdio::piped()).stdout(Stdio::piped()).stderr(fs::File::create(self.log())?).spawn()?;

        let state = Arc::new(State {
            input: Mutex::new(child.stdin.take().ok_or("no input pipe")?), modem: AtomicU8::new(0), off: AtomicBool::new(false),
            asked: Mutex::new(None), other: OtherSide::new(self.answers()),
        });
        let remote = Remote { phone: self.clone(), port, state: state.clone() };
        let (told, out) = (state.clone(), child.stdout.take().ok_or("no output pipe")?);
        std::thread::spawn(move || for l in BufReader::new(out).lines().map_while(Result::ok) {
            if let Some(n) = l.strip_prefix("modem ") { told.modem.store(n.parse().unwrap_or(0), Ordering::Relaxed); }
            if l == "off" { told.off.store(true, Ordering::Relaxed); }
            if let Some(what) = l.strip_prefix("told ") { told.other.told(what, &remote); }
            if l == "played" { told.other.played(&remote); }
            if let Some(can) = l.strip_prefix("can ") && let Some(a) = told.asked.lock().ok().and_then(|mut a| a.take()) { let _ = a.send(can == "1"); }
        });
        Ok(Running { phone: self.clone(), child, port, state, _lock: lock })
    }

    fn adb_command(&self, port: u16, args: &[&str]) -> Command {
        let mut c = quiet(&self.engine("platform-tools/adb.exe"));
        c.env("ANDROID_ADB_SERVER_PORT", ADB_SERVER_PORT).env("ANDROID_SDK_HOME", self.file(""));
        if args[0] != "connect" && args[0] != "kill-server" { c.args(["-s", &format!("127.0.0.1:{port}")]); }
        c.args(args);
        c
    }
}

/// What the engine and we tell each other: see windows/engine/win.c.
struct State {
    input: Mutex<ChildStdin>, modem: AtomicU8, off: AtomicBool,
    /// Who waits for the engine's "can".
    asked: Mutex<Option<Sender<bool>>>,
    other: OtherSide,
}

pub struct Running { phone: Phone, child: Child, port: u16, state: Arc<State>, _lock: fs::File }

impl Running {
    pub fn alive(&mut self) -> bool { matches!(self.child.try_wait(), Ok(None)) }
    /// Once it is not alive: whether that was as it should be.
    pub fn went_well(&self) -> bool { self.state.off.load(Ordering::Relaxed) }
    pub fn remote(&self) -> Remote { Remote { phone: self.phone.clone(), port: self.port, state: self.state.clone() } }

    /// The phone writes its disks and turns itself off. The engine sees to it that this does not take for ever.
    pub fn stop(&mut self) {
        let _ = self.remote().tell("off");
        let end = Instant::now() + Duration::from_secs(30);
        while self.alive() && Instant::now() < end { std::thread::sleep(Duration::from_millis(100)); }
        if self.alive() { let _ = self.child.kill(); }
        let _ = finish(self.phone.adb_command(self.port, &["kill-server"]), Duration::from_secs(5));
    }
}

/// What the phone's modem does.
#[derive(Clone, Copy, PartialEq)]
pub enum Modem { None, Idle, Ringing, Busy }

/// Talks to the running phone; can be used from another thread.
#[derive(Clone)]
pub struct Remote { phone: Phone, port: u16, state: Arc<State> }

impl Remote {
    pub fn other(&self) -> &OtherSide { &self.state.other }

    pub fn tell(&self, line: &str) -> Res<()> {
        let mut i = self.state.input.lock().map_err(|_| "the engine is gone")?;
        writeln!(i, "{line}")?;
        Ok(i.flush()?)
    }

    pub fn modem(&self) -> Modem {
        match self.state.modem.load(Ordering::Relaxed) { 1 => Modem::Idle, 2 => Modem::Ringing, 3 => Modem::Busy, _ => Modem::None }
    }

    pub fn call(&self, number: &str) -> Res<()> { self.tell(&format!("call {number}")) }
    pub fn hang_up(&self) -> Res<()> { self.tell("hangup") }

    pub fn text(&self, from: &str, text: &str) -> Res<()> {
        for m in sms::deliver(from, text, local_time()) { self.tell(&format!("text {m}"))?; }
        Ok(())
    }

    /// Copies a sound for a number that answers, if Windows can play it. Returns its new name.
    pub fn take_sound(&self, from: &Path) -> Res<String> {
        let store = self.phone.answers();
        let name = store.copy(from)?;
        let (tx, rx) = channel();
        *self.state.asked.lock().map_err(|_| "the engine is gone")? = Some(tx);
        self.tell(&format!("can {}", store.path(&name).display()))?;
        if rx.recv_timeout(Duration::from_secs(15)) == Ok(true) { return Ok(name); }
        let _ = fs::remove_file(store.path(&name));
        Err("Windows cannot play that file.".into())
    }

    /// Puts files into the phone's Download folder. Returns how many arrived, and why others did not.
    pub fn files(&self, files: &[PathBuf], progress: &Progress) -> Res<(usize, Option<String>)> {
        let door = TcpListener::bind(("127.0.0.1", 0))?;
        door.set_nonblocking(true)?;
        // So that no other program on this PC gets the files.
        let word: String = {
            use std::hash::{BuildHasher, Hasher};
            (0..4).map(|_| format!("{:016x}", std::collections::hash_map::RandomState::new().build_hasher().finish())).collect()
        };
        self.tell(&format!("files {} {word}", door.local_addr()?.port()))?;
        let end = Instant::now() + Duration::from_secs(10);
        let mut to = loop {
            match door.accept() {
                Ok((mut s, _)) => {
                    s.set_nonblocking(false)?;
                    s.set_read_timeout(Some(Duration::from_secs(5)))?;
                    let mut b = vec![0; word.len()];
                    if s.read_exact(&mut b).is_ok() && b == word.as_bytes() { break s; }
                }
                Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => std::thread::sleep(Duration::from_millis(20)),
                Err(e) => return Err(e.into()),
            }
            if Instant::now() > end { return Err("the phone does not take files yet".into()); }
        };
        to.set_read_timeout(Some(Duration::from_secs(60)))?;
        let (mut arrived, mut problem) = (0, None);
        for (i, f) in files.iter().enumerate() {
            let name = file_name(f);
            let what = if files.len() > 1 { format!("{} of {}: {name}", i + 1, files.len()) } else { name.clone() };
            match send_file(&mut to, f, &name, &|part| progress.set(&what, part)) {
                Ok(0) => arrived += 1,
                Ok(28) => { problem = Some("The phone's storage is full.".into()); break; } // ENOSPC
                Ok(n) => problem = Some(format!("The phone could not save {name} (error {n}).")),
                Err(Sending::File) => problem = Some(format!("{name} could not be read.")),
                Err(Sending::Phone) => {
                    problem = Some("The phone stopped taking files. If it was only just turned on, wait for its home screen.".into());
                    break;
                }
            }
        }
        Ok((arrived, problem))
    }

    pub fn adb(&self, args: &[&str], seconds: u64) -> Res<String> {
        finish(self.phone.adb_command(self.port, args), Duration::from_secs(seconds))
    }

    pub fn booted(&self) -> bool {
        // The first one also starts adb's server, which can take long: it looks at all that is on USB. It must not be cut short.
        let _ = self.adb(&["connect", &format!("127.0.0.1:{}", self.port)], 30);
        self.adb(&["shell", "getprop", "sys.boot_completed"], 5).is_ok_and(|s| s == "1")
    }

    pub fn install(&self, apk: &Path) -> Res<()> {
        // Android 4.2 predates streamed installs, and reports failure only in its output.
        let tmp = "/data/local/tmp/lightemu.apk";
        self.adb(&["push", &apk.to_string_lossy(), tmp], 120)?;
        let out = self.adb(&["shell", "pm", "install", "-r", tmp], 180)?;
        let _ = self.adb(&["shell", "rm", tmp], 5);
        if out.contains("Success") { Ok(()) } else {
            Err(out.lines().find(|l| l.contains("Failure")).unwrap_or("the phone refused the app").to_string().into())
        }
    }

    pub fn screenshot(&self, to: &Path) -> Res<()> {
        let tmp = "/data/local/tmp/lightemu.png";
        self.adb(&["shell", "screencap", "-p", tmp], 15)?;
        self.adb(&["pull", tmp, &to.to_string_lossy()], 15)?;
        Ok(())
    }
}

/// How the phone will call a file: without what Android cannot have in names.
fn file_name(f: &Path) -> String {
    let n = f.file_name().unwrap_or_default().to_string_lossy();
    let n = n.trim_start_matches('.').replace(['\\', '/', ':', '*', '?', '"', '<', '>', '|'], "_");
    let (mut stem, end) = match n.rfind('.') { Some(i) if n.len() - i <= 12 => (n[..i].to_string(), n[i..].to_string()), _ => (n, String::new()) };
    if stem.is_empty() { stem = "file".into(); }
    while stem.len() + end.len() > 200 { stem.pop(); }
    stem + &end
}

enum Sending { File, Phone }

/// Sends one file as guest/receive.c takes it, and returns the phone's answer: 0 or the number of an error.
fn send_file(to: &mut std::net::TcpStream, f: &Path, name: &str, progress: &dyn Fn(f32)) -> Result<u8, Sending> {
    let mut put = |kind: u8, d: &[u8]| {
        let mut head = vec![kind];
        head.extend((d.len() as u32).to_le_bytes());
        to.write_all(&head).and_then(|_| to.write_all(d)).map_err(|_| Sending::Phone)
    };
    let mut from = fs::File::open(f).map_err(|_| Sending::File)?;
    let size = from.metadata().map(|m| m.len()).unwrap_or(0).max(1);
    let (mut b, mut done) = (vec![0; 1 << 16], 0);
    put(b'F', name.as_bytes())?;
    loop {
        match from.read(&mut b) {
            Ok(0) => break,
            Ok(n) => { put(b'D', &b[..n])?; done += n as u64; progress((done as f32 / size as f32).min(1.0)); }
            Err(_) => { put(b'X', &[])?; return Err(Sending::File); }
        }
    }
    put(b'E', &[])?;
    let mut answer = [0];
    to.read_exact(&mut answer).map_err(|_| Sending::Phone)?;
    Ok(answer[0])
}

#[cfg(windows)]
fn local_time() -> sms::Time {
    #[repr(C)]
    #[derive(Default, Clone, Copy)]
    struct Time { year: u16, month: u16, weekday: u16, day: u16, hour: u16, minute: u16, second: u16, ms: u16 }
    #[repr(C)]
    struct Zone { bias: i32, name: [u16; 32], from: Time, standard: i32, summer_name: [u16; 32], summer_from: Time, summer: i32 }
    unsafe extern "system" {
        fn GetLocalTime(t: *mut Time);
        fn GetTimeZoneInformation(z: *mut Zone) -> u32;
    }
    let mut t = Time::default();
    let mut z = Zone { bias: 0, name: [0; 32], from: t, standard: 0, summer_name: [0; 32], summer_from: t, summer: 0 };
    // Both only fill in what they are given.
    let summer = unsafe { GetLocalTime(&mut t); GetTimeZoneInformation(&mut z) } == 2;
    ([t.year, t.month, t.day, t.hour, t.minute, t.second].map(u32::from), -(z.bias + if summer { z.summer } else { z.standard }) / 15)
}

#[cfg(not(windows))]
fn local_time() -> sms::Time { ([2013, 10, 1, 12, 0, 0], 0) }
