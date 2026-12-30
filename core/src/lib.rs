//! Turns an SGH-T399 firmware package into the files the emulator starts from.
//! Shared by the Windows and Android apps, so nothing here may depend on either.
mod ext4;
mod firmware;
mod kernel;
pub mod mkfs;
mod ramdisk;

use ext4::Ext4;
use std::{fs::{self, File}, io, path::{Path, PathBuf}, sync::{Arc, Mutex}};

pub type Res<T> = Result<T, Box<dyn std::error::Error + Send + Sync>>;

/// What a long job is doing, shared with whoever shows it.
#[derive(Clone, Default)]
pub struct Progress(Arc<Mutex<(String, f32)>>);

impl Progress {
    pub fn set(&self, what: &str, part: f32) {
        let mut p = self.0.lock().unwrap();
        if p.0 != what { p.0 = what.into(); }
        p.1 = part;
    }
    pub fn get(&self) -> (String, f32) { self.0.lock().unwrap().clone() }
}

/// Google's Android 4.2 emulator image, unpacked.
pub struct Google { pub dir: PathBuf }

/// Writes system.img, ramdisk.img and kernel into `out` and returns the firmware's build name.
/// The files already in `out` are only touched once the package has proved good.
pub fn prepare(package: &Path, google: &Google, out: &Path, progress: &Progress) -> Res<String> {
    let package = File::open(package).map_err(|e| format!("cannot open {}: {e}", package.display()))?;
    prepare_from(package, google, out, progress)
}

pub fn prepare_from(package: File, google: &Google, out: &Path, progress: &Progress) -> Res<String> {
    let fresh = out.join("system.new");
    let made = make(package, google, &fresh, progress);
    if made.is_err() { let _ = fs::remove_file(&fresh); }
    let (ramdisk, kernel, build) = made?;
    fs::write(out.join("ramdisk.img"), ramdisk)?;
    fs::write(out.join("kernel"), kernel)?;
    fs::rename(&fresh, out.join("system.img"))?;
    Ok(build)
}

/// What to put after a ramdisk made by an older version, to bring LightEMU's own files in it up to date.
pub fn ramdisk_update() -> Res<Vec<u8>> { ramdisk::update() }

/// Brings a kernel made by an older version up to date. Harmless if it is.
pub fn kernel_update(dir: &Path) -> Res<()> {
    let old = fs::read(dir.join("kernel"))?;
    let new = kernel::patch(&old)?;
    if new != old {
        fs::write(dir.join("kernel.new"), new)?;
        fs::rename(dir.join("kernel.new"), dir.join("kernel"))?;
    }
    Ok(())
}

/// All that the Android app needs, in `dir`: what `prepare` writes, and empty disks for the phone's own data
/// unless there are some. `google` is Google's Android 4.2 emulator package as it comes, a zip.
pub fn install(package: File, google: File, dir: &Path, progress: &Progress) -> Res<String> {
    let tmp = dir.join("google.tmp");
    let _ = fs::remove_dir_all(&tmp);
    fs::create_dir_all(&tmp)?;
    let done = install_with(package, google, dir, &tmp, progress);
    let _ = fs::remove_dir_all(&tmp);
    done
}

/// Unpacks into `dir` what is needed of Google's package, a zip.
pub fn google_from(package: File, dir: &Path, progress: &Progress) -> Res<Google> {
    progress.set("Reading Google's Android 4.2", 0.0);
    let not = "this is not Google's Android 4.2 emulator package (armeabi-v7a-17_r06.zip)";
    let mut z = zip::ZipArchive::new(package).map_err(|_| not)?;
    for name in ["system.img", "ramdisk.img", "kernel-ranchu"] {
        let mut f = z.by_name(&format!("armeabi-v7a/{name}")).map_err(|_| not)?;
        io::copy(&mut f, &mut File::create(dir.join(name))?)?;
    }
    Ok(Google { dir: dir.into() })
}

fn install_with(package: File, google: File, dir: &Path, tmp: &Path, progress: &Progress) -> Res<String> {
    let google = google_from(google, tmp, progress)?;
    let build = prepare_from(package, &google, dir, progress)?;
    for (name, mib) in [("cache.img", 128), ("data.img", 2048)] {
        let at = dir.join(name);
        if !at.exists() {
            let new = dir.join("disk.tmp");
            mkfs::ext4(&new, mib << 20)?;
            fs::rename(new, at)?;
        }
    }
    Ok(build)
}

fn make(package: File, google: &Google, system: &Path, progress: &Progress) -> Res<(Vec<u8>, Vec<u8>, String)> {
    let boot = firmware::unpack(package, system, progress)?;
    progress.set("Preparing the system", 1.0);
    let mut t399 = Ext4::open(system, true)?;
    let prop = String::from_utf8_lossy(&t399.read("/build.prop")?).into_owned();
    let get = |k: &str| prop.lines().find_map(|l| l.strip_prefix(k)?.strip_prefix('=')).unwrap_or("?").to_string();
    let model = get("ro.product.model");
    if model != "SGH-T399" { return Err(format!("this firmware is for the {model}, not the SGH-T399").into()); }
    let mut sdk = Ext4::open(&google.dir.join("system.img"), false)?;
    t399.overwrite_text("/lib/egl/egl.cfg", b"0 0 android\n0 1 emulation\n")?;
    t399.overwrite_text("/etc/audio_policy.conf", &sdk.read("/etc/audio_policy.conf")?)?;
    let ramdisk = ramdisk::build(firmware::ramdisk_of(&boot)?, &fs::read(google.dir.join("ramdisk.img"))?, &mut sdk)?;
    let kernel = kernel::patch(&fs::read(google.dir.join("kernel-ranchu"))?)?;
    Ok((ramdisk, kernel, get("ro.build.PDA")))
}
