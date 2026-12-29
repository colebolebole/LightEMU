//! Just enough ext4 to read files out of an Android system image and to
//! overwrite a file's contents in place.
use crate::Res;
use std::{collections::BTreeMap, fs::File, io::{Read, Seek, SeekFrom, Write}, path::Path};

fn u16(b: &[u8], o: usize) -> u64 { u16::from_le_bytes(b[o..o + 2].try_into().unwrap()) as u64 }
fn u32(b: &[u8], o: usize) -> u64 { u32::from_le_bytes(b[o..o + 4].try_into().unwrap()) as u64 }

/// Largest file we will read; nothing we need is near this.
const MAX_FILE: u64 = 64 << 20;

pub struct Ext4 {
    f: File,
    bs: u64,
    inodes_per_group: u64,
    inode_size: u64,
    first_block: u64,
    desc_size: u64,
}

struct Extent { logical: u64, len: u64, physical: u64, unwritten: bool }

impl Ext4 {
    pub fn open(path: &Path, writable: bool) -> Res<Self> {
        let mut f = File::options().read(true).write(writable).open(path)
            .map_err(|e| format!("cannot open {}: {e}", path.display()))?;
        let mut b = [0u8; 1024];
        f.seek(SeekFrom::Start(1024))?;
        f.read_exact(&mut b)?;
        if u16(&b, 56) != 0xEF53 || u32(&b, 24) > 6 || u32(&b, 40) == 0 {
            return Err(format!("{} is not an ext4 image", path.display()).into());
        }
        let is64 = u32(&b, 96) & 0x80 != 0;
        Ok(Self {
            f,
            bs: 1024 << u32(&b, 24),
            inodes_per_group: u32(&b, 40),
            inode_size: u16(&b, 88).max(128),
            first_block: u32(&b, 20),
            desc_size: if is64 { u16(&b, 254).max(32) } else { 32 },
        })
    }

    fn at(&mut self, off: u64, len: u64) -> Res<Vec<u8>> {
        let mut v = vec![0; len as usize];
        self.f.seek(SeekFrom::Start(off))?;
        self.f.read_exact(&mut v)?;
        Ok(v)
    }

    fn inode(&mut self, n: u64) -> Res<Vec<u8>> {
        if n == 0 { return Err("bad inode number".into()); }
        let (g, i) = ((n - 1) / self.inodes_per_group, (n - 1) % self.inodes_per_group);
        let d = self.at((self.first_block + 1) * self.bs + g * self.desc_size, 32)?;
        self.at(u32(&d, 8) * self.bs + i * self.inode_size, self.inode_size)
    }

    fn extents(&mut self, node: &[u8], depth_left: u32, out: &mut Vec<Extent>) -> Res<()> {
        if u16(node, 0) != 0xF30A { return Err("file does not use extents".into()); }
        let (n, depth) = (u16(node, 2) as usize, u16(node, 6));
        if 12 + n * 12 > node.len() || depth_left == 0 { return Err("damaged extent tree".into()); }
        for e in node[12..].chunks_exact(12).take(n) {
            if depth == 0 {
                let len = u16(e, 4);
                out.push(Extent {
                    logical: u32(e, 0),
                    len: if len > 32768 { len - 32768 } else { len },
                    physical: u32(e, 8) | u16(e, 6) << 32,
                    unwritten: len > 32768,
                });
            } else {
                let child = self.at((u32(e, 4) | u16(e, 8) << 32) * self.bs, self.bs)?;
                self.extents(&child, depth_left - 1, out)?;
            }
        }
        Ok(())
    }

    fn data(&mut self, ino: &[u8]) -> Res<Vec<u8>> {
        let size = u32(ino, 4);
        if size > MAX_FILE { return Err("file is unexpectedly large".into()); }
        let mut out = vec![0; size as usize];
        let mut ex = vec![];
        self.extents(&ino[40..100], 6, &mut ex)?;
        for e in ex.iter().filter(|e| !e.unwritten) {
            let start = e.logical * self.bs;
            if start >= size { continue; }
            let len = (e.len * self.bs).min(size - start);
            let d = self.at(e.physical * self.bs, len)?;
            out[start as usize..(start + len) as usize].copy_from_slice(&d);
        }
        Ok(out)
    }

    fn list(&mut self, ino: &[u8]) -> Res<BTreeMap<String, u64>> {
        let d = self.data(ino)?;
        let (mut o, mut r) = (0, BTreeMap::new());
        while o + 8 <= d.len() {
            let (n, rec, nl) = (u32(&d, o), u16(&d, o + 4) as usize, d[o + 6] as usize);
            if rec < 8 { break; }
            if n != 0 && o + 8 + nl <= d.len() {
                r.insert(String::from_utf8_lossy(&d[o + 8..o + 8 + nl]).into_owned(), n);
            }
            o += rec;
        }
        Ok(r)
    }

    fn find(&mut self, path: &str) -> Res<Vec<u8>> {
        let mut ino = self.inode(2)?;
        for part in path.split('/').filter(|p| !p.is_empty()) {
            let n = *self.list(&ino)?.get(part).ok_or_else(|| format!("/system{path} is missing"))?;
            ino = self.inode(n)?;
        }
        Ok(ino)
    }

    pub fn read(&mut self, path: &str) -> Res<Vec<u8>> {
        let ino = self.find(path)?;
        if u16(&ino, 0) >> 12 != 8 { return Err(format!("/system{path} is not a regular file").into()); }
        self.data(&ino)
    }

    /// Replaces a text file's contents, padding with newlines so its size stays the same.
    pub fn overwrite_text(&mut self, path: &str, text: &[u8]) -> Res<()> {
        let ino = self.find(path)?;
        let size = u32(&ino, 4) as usize;
        if text.len() > size { return Err(format!("no room to replace /system{path}").into()); }
        let mut d = text.to_vec();
        d.resize(size, b'\n');
        let mut ex = vec![];
        self.extents(&ino[40..100], 6, &mut ex)?;
        for e in &ex {
            let s = ((e.logical * self.bs) as usize).min(size);
            let t = (s + (e.len * self.bs) as usize).min(size);
            self.f.seek(SeekFrom::Start(e.physical * self.bs))?;
            self.f.write_all(&d[s..t])?;
        }
        if self.read(path)? != d { return Err(format!("could not replace /system{path}").into()); }
        Ok(())
    }
}
