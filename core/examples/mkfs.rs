//! mkfs <file> <MiB>: for checking the formatter against a real e2fsck.
fn main() -> lightemu_core::Res<()> {
    let a: Vec<String> = std::env::args().collect();
    lightemu_core::mkfs::ext4(a[1].as_ref(), a[2].parse::<u64>()? << 20)
}
