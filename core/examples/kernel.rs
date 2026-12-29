//! kernel <folder>: brings the file `kernel` in it up to date (see `kernel_update`).
fn main() -> lightemu_core::Res<()> {
    lightemu_core::kernel_update(std::path::Path::new(&std::env::args().nth(1).ok_or("kernel <folder>")?))
}
