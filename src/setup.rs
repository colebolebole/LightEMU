//! Setting up: finds the firmware, and gets from Google what the T399 needs besides it.
use crate::phone::quiet;
use lightemu_core::{Progress, Res};
use sha2::{Digest, Sha256};
use std::{fs::{self, File}, io::{Read, Write}, path::{Path, PathBuf}, time::Duration};

/// A package of Google's. `local` is where it lies in the engine folder until it is no longer needed.
pub struct Package { name: &'static str, path: &'static str, size: u64, sha256: &'static str, what: &'static str }

/// adb, for installing apps and screenshots.
pub const TOOLS: Package = Package {
    name: "platform-tools_r37.0.4-win.zip", path: "platform-tools_r37.0.4-win.zip", size: 8_186_951,
    sha256: "03970b47fa3fa4115287c1ed1a47226bbee4d7af467abf42b31ddcdbac02722a", what: "Google's adb",
};
/// The emulator's Android 4.2: a kernel and drivers.
pub const ANDROID: Package = Package {
    name: "armeabi-v7a-17_r06.zip", path: "sys-img/android/armeabi-v7a-17_r06.zip", size: 124_437_041,
    sha256: "f6953289a7e2bd2fd9a6418afe445a7f3dde4e07dcdbbdfa1b80c9cf5abcef93", what: "Google's Android 4.2",
};
pub const LICENCE: &str = "https://developer.android.com/studio/terms";

fn good(file: &Path, p: &Package) -> Res<bool> {
    if fs::metadata(file).map(|m| m.len()).unwrap_or(0) != p.size { return Ok(false); }
    let (mut f, mut sha, mut b) = (File::open(file)?, Sha256::new(), vec![0u8; 1 << 20]);
    loop {
        let n = f.read(&mut b)?;
        if n == 0 { break; }
        sha.update(&b[..n]);
    }
    Ok(sha.finalize().iter().map(|x| format!("{x:02x}")).collect::<String>() == p.sha256)
}

/// The package in one of `folders`, if it is there and whole.
pub fn have(p: &Package, folders: &[PathBuf]) -> Option<PathBuf> {
    folders.iter().map(|d| d.join(p.name)).find(|f| good(f, p).unwrap_or(false))
}

/// Downloads a package into `folder` with the curl that is part of Windows. A broken download goes on where it stopped.
pub fn download(p: &Package, folder: &Path, progress: &Progress) -> Res<PathBuf> {
    fs::create_dir_all(folder).map_err(|e| cannot_write(folder, &e))?;
    let (part, to) = (folder.join(format!("{}.part", p.name)), folder.join(p.name));
    let what = format!("Downloading {} ({} MB)", p.what, p.size.div_ceil(1_000_000));
    progress.set(&what, 0.0);
    // For another place that has the same files, if Google's should ever go away. They are checked all the same.
    let from = std::env::var("LIGHTEMU_MIRROR").unwrap_or("https://dl.google.com/android/repository".into());
    let curl = PathBuf::from(std::env::var_os("SystemRoot").unwrap_or("C:\\Windows".into())).join("System32/curl.exe");
    let mut child = quiet(&curl)
        .args(["-fsSL", "--connect-timeout", "20", "--speed-limit", "1000", "--speed-time", "30", "--retry", "2", "-C", "-", "-o"])
        .arg(&part).arg(format!("{from}/{}", p.path)).spawn()
        .map_err(|e| format!("Windows' download program curl.exe cannot be started: {e}"))?;
    let status = loop {
        if let Some(s) = child.try_wait()? { break s; }
        progress.set(&what, fs::metadata(&part).map_or(0.0, |m| m.len() as f32 / p.size as f32));
        std::thread::sleep(Duration::from_millis(150));
    };
    // 33 and 416: there was nothing left to fetch.
    if !status.success() && fs::metadata(&part).map_or(0, |m| m.len()) != p.size {
        return Err(match status.code() {
            Some(5 | 6 | 7) => "Google's server cannot be reached. Check the internet connection and try again.".into(),
            Some(23) => format!("The download cannot be written into {}. Is the disk full?", folder.display()),
            Some(22) => format!("Google's server does not offer {} any more.", p.name),
            Some(c) => format!("The download was interrupted (curl {c}). Try again: it goes on where it stopped."),
            None => "The download was interrupted. Try again: it goes on where it stopped.".into(),
        }.into());
    }
    progress.set(&format!("Checking {}", p.what), 1.0);
    if !good(&part, p)? {
        let _ = fs::remove_file(&part);
        return Err("The download is damaged. Please try again.".into());
    }
    fs::rename(&part, &to)?;
    Ok(to)
}

/// Unpacks adb into `to`.
pub fn unpack_tools(package: &Path, to: &Path) -> Res<()> {
    let mut z = zip::ZipArchive::new(File::open(package)?)?;
    fs::create_dir_all(to).map_err(|e| cannot_write(to, &e))?;
    // adb.exe comes last: it says that all is there.
    for name in ["NOTICE.txt", "AdbWinApi.dll", "AdbWinUsbApi.dll", "adb.exe"] {
        let mut v = vec![];
        z.by_name(&format!("platform-tools/{name}"))?.read_to_end(&mut v)?;
        File::create(to.join(name)).and_then(|mut f| f.write_all(&v)).map_err(|e| cannot_write(to, &e))?;
    }
    Ok(())
}

pub fn cannot_write(folder: &Path, e: &std::io::Error) -> String {
    format!("LightEMU cannot write into {} ({e}). Move its folder somewhere else, such as your Documents, and try again.", folder.display())
}

/// Files that look like the T399's firmware, the newest first.
pub fn firmware(folders: &[PathBuf]) -> Vec<PathBuf> {
    let mut v: Vec<_> = folders.iter().filter_map(|d| fs::read_dir(d).ok()).flatten().flatten().filter_map(|e| {
        let (name, m) = (e.file_name().to_string_lossy().to_lowercase(), e.metadata().ok()?);
        let kind = [".zip", ".tar", ".tar.md5"].iter().any(|x| name.ends_with(x));
        (kind && name.contains("t399") && m.is_file() && m.len() > 300_000_000).then(|| (m.modified().ok(), e.path()))
    }).collect();
    v.sort_by(|a, b| b.cmp(a));
    v.into_iter().map(|x| x.1).collect()
}

/// Bytes that are free where `folder` is.
pub fn room(folder: &Path) -> Option<u64> {
    #[cfg(windows)]
    {
        use std::os::windows::ffi::OsStrExt;
        #[link(name = "kernel32")]
        unsafe extern "system" { fn GetDiskFreeSpaceExW(dir: *const u16, free: *mut u64, total: *mut u64, all_free: *mut u64) -> i32; }
        let w: Vec<u16> = folder.as_os_str().encode_wide().chain([0]).collect();
        let mut free = 0;
        if unsafe { GetDiskFreeSpaceExW(w.as_ptr(), &mut free, std::ptr::null_mut(), std::ptr::null_mut()) } != 0 { return Some(free); }
    }
    let _ = folder;
    None
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn finds_only_the_t399s_firmware() {
        let d = std::env::temp_dir().join(format!("lightemu-test-{}", std::process::id()));
        fs::create_dir_all(&d).unwrap();
        for (n, size) in [("T399UVUAQE1_TMB.zip", 400_000_000), ("holiday.zip", 400_000_000), ("t399-notes.zip", 10), ("T399.jpg", 400_000_000)] {
            File::create(d.join(n)).unwrap().set_len(size).unwrap();
        }
        let found = firmware(&[d.clone(), d.join("not there")]);
        fs::remove_dir_all(&d).unwrap();
        assert_eq!(found, [d.join("T399UVUAQE1_TMB.zip")]);
    }

    #[test]
    fn a_wrong_package_is_not_taken() {
        let f = std::env::temp_dir().join(format!("lightemu-pack-{}", std::process::id()));
        File::create(&f).unwrap().set_len(TOOLS.size).unwrap();
        assert!(!good(&f, &TOOLS).unwrap());
        fs::remove_file(&f).unwrap();
    }
}
