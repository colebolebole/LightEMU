//! lightemu-core as C functions, for importer.c.
use lightemu_core::{Progress, install, kernel_update};
use std::{ffi::{CStr, CString, c_char, c_int}, fs::File, os::fd::{FromRawFd, OwnedFd}, panic, path::Path, sync::OnceLock};

fn progress() -> &'static Progress {
    static P: OnceLock<Progress> = OnceLock::new();
    P.get_or_init(Progress::default)
}

fn give(s: String) -> *mut c_char { CString::new(s.replace('\0', " ")).unwrap().into_raw() }

/// Takes both files over. Returns "+" and the firmware's build, or "-" and what went wrong; free it with `importer_free`.
///
/// # Safety
/// The files are open and nobody else's, and `dir` is a C string.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn importer_install(package: c_int, google: c_int, dir: *const c_char) -> *mut c_char {
    let [package, google] = [package, google].map(|f| File::from(unsafe { OwnedFd::from_raw_fd(f) }));
    let dir = unsafe { CStr::from_ptr(dir) }.to_string_lossy().into_owned();
    progress().set("", 0.0);
    let done = panic::catch_unwind(|| install(package, google, Path::new(&dir), progress()).map_err(|e| e.to_string()));
    give(match done {
        Ok(Ok(build)) => format!("+{build}"),
        Ok(Err(e)) => format!("-{e}"),
        Err(_) => "-this file could not be understood".into(),
    })
}

/// Brings the kernel in `dir` up to date. Returns "+", or "-" and what went wrong; free it with `importer_free`.
///
/// # Safety
/// `dir` is a C string.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn importer_kernel(dir: *const c_char) -> *mut c_char {
    let dir = unsafe { CStr::from_ptr(dir) }.to_string_lossy().into_owned();
    give(match panic::catch_unwind(|| kernel_update(Path::new(&dir)).map_err(|e| e.to_string())) {
        Ok(Ok(())) => "+".into(),
        Ok(Err(e)) => format!("-{e}"),
        Err(_) => "-the kernel could not be understood".into(),
    })
}

/// What `importer_install` is doing; free it with `importer_free`.
///
/// # Safety
/// `part` can be written.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn importer_progress(part: *mut f32) -> *mut c_char {
    let (what, p) = progress().get();
    unsafe { *part = p };
    give(what)
}

/// # Safety
/// `s` came from here.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn importer_free(s: *mut c_char) { drop(unsafe { CString::from_raw(s) }); }
