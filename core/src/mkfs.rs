//! Makes an empty ext4 file system with a journal, for the phone's data partition.
use crate::Res;
use std::{fs::File, io::{Seek, SeekFrom, Write}, path::Path, time::{SystemTime, UNIX_EPOCH}};

const BS: u64 = 4096;
const PER_GROUP: u64 = 32768;
const INODES: u32 = 8192;
const TABLE: u64 = INODES as u64 * 256 / BS;
const JOURNAL: u64 = 16384;
pub const GROUP_BYTES: u64 = PER_GROUP * BS;

fn put(b: &mut [u8], o: usize, v: &[u8]) { b[o..o + v.len()].copy_from_slice(v); }
fn p16(b: &mut [u8], o: usize, v: u64) { put(b, o, &(v as u16).to_le_bytes()); }
fn p32(b: &mut [u8], o: usize, v: u64) { put(b, o, &(v as u32).to_le_bytes()); }

/// Groups 0, 1 and powers of 3, 5 and 7 hold a copy of the superblock.
fn has_super(g: u64) -> bool {
    let power = |b: u64| { let mut p = b; while p < g { p *= b; } p == g };
    g <= 1 || power(3) || power(5) || power(7)
}

fn inode(mode: u64, links: u64, start: u64, blocks: u64, now: u64) -> [u8; 256] {
    let mut i = [0; 256];
    p16(&mut i, 0, mode);
    p32(&mut i, 4, blocks * BS);
    for o in [8, 12, 16] { p32(&mut i, o, now); }
    p16(&mut i, 26, links);
    p32(&mut i, 28, blocks * BS / 512);
    p32(&mut i, 32, 0x80000); // uses extents
    p16(&mut i, 40, 0xF30A);
    p16(&mut i, 42, 1);
    p16(&mut i, 44, 4);
    p16(&mut i, 56, blocks);
    p32(&mut i, 60, start);
    p16(&mut i, 128, 28);
    i
}

fn directory(entries: &[(u64, &str)]) -> Vec<u8> {
    let mut b = vec![0; BS as usize];
    let mut o = 0;
    for (n, (ino, name)) in entries.iter().enumerate() {
        let len = if n + 1 == entries.len() { BS as usize - o } else { (8 + name.len()).next_multiple_of(4) };
        p32(&mut b, o, *ino);
        p16(&mut b, o + 4, len as u64);
        b[o + 6] = name.len() as u8;
        b[o + 7] = 2;
        put(&mut b, o + 8, name.as_bytes());
        o += len;
    }
    b
}

/// `bytes` must be a whole number of block groups (128 MiB each).
pub fn ext4(path: &Path, bytes: u64) -> Res<()> {
    if bytes == 0 || !bytes.is_multiple_of(GROUP_BYTES) || bytes > 128 * GROUP_BYTES {
        return Err("unsupported file system size".into());
    }
    let groups = bytes / GROUP_BYTES;
    let time = SystemTime::now().duration_since(UNIX_EPOCH)?;
    let now = time.as_secs();
    let mut uuid = [0; 16];
    put(&mut uuid, 0, &time.as_nanos().wrapping_mul(0x9E37_79B9_7F4A_7C15_F39C_C060_5CED_C835).to_le_bytes());
    uuid[7] = uuid[7] & 15 | 0x40;
    uuid[8] = uuid[8] & 63 | 0x80;

    // Each group: superblock and descriptors (some groups), two bitmaps, the inode table.
    let meta = |g: u64| if has_super(g) { 2 } else { 0 };
    let used = |g: u64| meta(g) + 2 + TABLE + if g == 0 { 2 + JOURNAL } else { 0 };
    let root = meta(0) + 2 + TABLE;
    let (lost, journal) = (root + 1, root + 2);

    let mut table = vec![0; BS as usize];
    for g in 0..groups {
        let (o, base) = (g as usize * 32, g * PER_GROUP + meta(g));
        p32(&mut table, o, base);
        p32(&mut table, o + 4, base + 1);
        p32(&mut table, o + 8, base + 2);
        p16(&mut table, o + 12, PER_GROUP - used(g));
        p16(&mut table, o + 14, INODES as u64 - if g == 0 { 11 } else { 0 });
        p16(&mut table, o + 16, if g == 0 { 2 } else { 0 });
    }

    let mut sb = [0; 1024];
    p32(&mut sb, 0, groups * INODES as u64);
    p32(&mut sb, 4, groups * PER_GROUP);
    p32(&mut sb, 12, (0..groups).map(|g| PER_GROUP - used(g)).sum());
    p32(&mut sb, 16, groups * INODES as u64 - 11);
    p32(&mut sb, 24, 2);
    p32(&mut sb, 28, 2);
    p32(&mut sb, 32, PER_GROUP);
    p32(&mut sb, 36, PER_GROUP);
    p32(&mut sb, 40, INODES as u64);
    p32(&mut sb, 48, now);
    p16(&mut sb, 54, 0xFFFF);
    p16(&mut sb, 56, 0xEF53);
    p16(&mut sb, 58, 1); // clean
    p16(&mut sb, 60, 1); // carry on after errors
    p32(&mut sb, 64, now);
    p32(&mut sb, 76, 1);
    p32(&mut sb, 84, 11);
    p16(&mut sb, 88, 256);
    p32(&mut sb, 92, 0x0C); // journal, extended attributes
    p32(&mut sb, 96, 0x42); // typed directory entries, extents
    p32(&mut sb, 100, 0x43); // sparse superblocks, large files, large inodes
    put(&mut sb, 104, &uuid);
    put(&mut sb, 120, b"data");
    p32(&mut sb, 224, 8);
    p16(&mut sb, 348, 28);
    p16(&mut sb, 350, 28);

    let mut f = File::create(path)?;
    f.set_len(bytes)?;
    let mut at = |o: u64, d: &[u8]| -> Res<()> { f.seek(SeekFrom::Start(o))?; f.write_all(d)?; Ok(()) };
    for g in 0..groups {
        let base = g * PER_GROUP;
        if has_super(g) {
            p16(&mut sb, 90, g);
            at(base * BS + if g == 0 { 1024 } else { 0 }, &sb)?;
            at((base + 1) * BS, &table)?;
        }
        let mut bits = vec![0u8; BS as usize];
        for b in 0..used(g) as usize { bits[b / 8] |= 1 << (b % 8); }
        at((base + meta(g)) * BS, &bits)?;
        let mut bits = vec![0u8; BS as usize];
        bits[INODES as usize / 8..].fill(0xFF); // there are no such inodes
        if g == 0 { put(&mut bits, 0, &[0xFF, 0x07]); }
        at((base + meta(g) + 1) * BS, &bits)?;
    }
    let slot = |n: u64| (meta(0) + 2) * BS + (n - 1) * 256;
    at(slot(2), &inode(0o40755, 3, root, 1, now))?;
    at(slot(8), &inode(0o100600, 1, journal, JOURNAL, now))?;
    at(slot(11), &inode(0o40700, 2, lost, 1, now))?;
    at(root * BS, &directory(&[(2, "."), (2, ".."), (11, "lost+found")]))?;
    at(lost * BS, &directory(&[(11, "."), (2, "..")]))?;
    // The journal's own superblock is big-endian.
    let mut j = [0; 1024];
    for (o, v) in [(0, 0xC03B_3998), (4, 4), (12, BS as u32), (16, JOURNAL as u32), (20, 1), (24, 1), (64, 1)] {
        put(&mut j, o, &u32::to_be_bytes(v));
    }
    put(&mut j, 48, &uuid);
    at(journal * BS, &j)?;
    Ok(())
}

#[cfg(test)]
mod tests {
    #[test]
    fn makes_a_file_system_the_reader_accepts() {
        let p = std::env::temp_dir().join(format!("lightemu-mkfs-{}.img", std::process::id()));
        super::ext4(&p, 2 * super::GROUP_BYTES).unwrap();
        let missing = crate::ext4::Ext4::open(&p, false).and_then(|mut e| e.read("/nothing"));
        let folder = crate::ext4::Ext4::open(&p, false).and_then(|mut e| e.read("/lost+found"));
        std::fs::remove_file(&p).unwrap();
        assert!(missing.unwrap_err().to_string().contains("missing"));
        assert!(folder.unwrap_err().to_string().contains("not a regular file"));
        assert!(super::ext4(&p, 1000).is_err());
    }
}
