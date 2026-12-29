//! update <file>: writes what the Android app puts after the T399's ramdisk (see `ramdisk_update`).
fn main() -> lightemu_core::Res<()> {
    Ok(std::fs::write(std::env::args().nth(1).ok_or("update <file>")?, lightemu_core::ramdisk_update()?)?)
}
