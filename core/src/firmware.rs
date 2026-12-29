//! Reads Samsung's Odin packages: a zip (optional) holding a tar with an MD5 trailer,
//! holding boot.img and a sparse system.img.
use crate::{Progress, Res};
use md5::{Digest, Md5};
use std::{fs::File, io::{self, BufWriter, Read, Seek, SeekFrom, Write}, path::Path};

const TAIL: usize = 4096;

/// Hands data on while hashing it, holding back the end, where the MD5 trailer sits.
struct Hasher<R> { inner: R, md5: Md5, tail: Vec<u8>, read: u64, total: u64, progress: Progress }

impl<R: Read> Read for Hasher<R> {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        let n = self.inner.read(buf)?;
        self.tail.extend_from_slice(&buf[..n]);
        if self.tail.len() > 1 << 20 {
            let cut = self.tail.len() - TAIL;
            self.md5.update(&self.tail[..cut]);
            self.tail.drain(..cut);
        }
        self.read += n as u64;
        self.progress.set("Unpacking the firmware", self.read as f32 / self.total.max(1) as f32);
        Ok(n)
    }
}

/// Unpacks system.img into `system_out` and returns boot.img.
pub fn unpack(mut f: File, system_out: &Path, progress: &Progress) -> Res<Vec<u8>> {
    let mut magic = [0u8; 4];
    f.read_exact(&mut magic)?;
    f.seek(SeekFrom::Start(0))?;
    if &magic == b"PK\x03\x04" {
        let mut z = zip::ZipArchive::new(f)?;
        let i = (0..z.len())
            .find(|&i| z.by_index_raw(i).is_ok_and(|e| {
                let n = e.name().map(|n| n.to_lowercase()).unwrap_or_default();
                n.ends_with(".tar") || n.ends_with(".tar.md5")
            }))
            .ok_or("this zip holds no .tar.md5 firmware file")?;
        let e = z.by_index(i)?;
        let size = e.size();
        tar(e, size, system_out, progress)
    } else {
        let size = f.metadata()?.len();
        tar(io::BufReader::with_capacity(1 << 20, f), size, system_out, progress)
    }
}

fn tar(inner: impl Read, total: u64, system_out: &Path, progress: &Progress) -> Res<Vec<u8>> {
    let mut r = Hasher { inner, md5: Md5::new(), tail: vec![], read: 0, total, progress: progress.clone() };
    let (mut boot, mut system) = (None, false);
    loop {
        let mut h = [0u8; 512];
        r.read_exact(&mut h).map_err(|_| "the firmware file is cut short")?;
        if h.iter().all(|&b| b == 0) { break; }
        if &h[257..262] != b"ustar" { return Err("this is not a Samsung firmware package".into()); }
        let name = String::from_utf8_lossy(&h[..100]).trim_end_matches('\0').to_string();
        let octal = String::from_utf8_lossy(&h[124..136]).trim_matches(|c| c == '\0' || c == ' ').to_string();
        let size = u64::from_str_radix(&octal, 8).map_err(|_| "damaged tar header")?;
        let mut body = (&mut r).take(size);
        match name.as_str() {
            "boot.img" if size < 64 << 20 => { let mut v = vec![]; body.read_to_end(&mut v)?; boot = Some(v); }
            "system.img" => { unsparse(&mut body, system_out)?; system = true; }
            _ => {}
        }
        io::copy(&mut body, &mut io::sink())?;
        io::copy(&mut (&mut r).take((512 - size % 512) % 512), &mut io::sink())?;
    }
    io::copy(&mut r, &mut io::sink())?;
    check_md5(r.md5, &r.tail)?;
    if !system { return Err("the package has no system.img".into()); }
    boot.ok_or_else(|| "the package has no boot.img".into())
}

/// The trailer is a line "<md5>  <name>" after the tar's zero padding.
fn check_md5(mut md5: Md5, tail: &[u8]) -> Res<()> {
    let cut = tail.iter().rposition(|&b| b == 0).map_or(0, |p| p + 1);
    let line = String::from_utf8_lossy(&tail[cut..]).to_lowercase();
    let Some(want) = line.split_whitespace().next() else { return Ok(()) }; // plain .tar
    md5.update(&tail[..cut]);
    let have: String = md5.finalize().iter().map(|b| format!("{b:02x}")).collect();
    if have != want { return Err("the firmware's MD5 does not match: the download is damaged".into()); }
    Ok(())
}

fn unsparse(r: &mut impl Read, out: &Path) -> Res<()> {
    let mut h = [0u8; 28];
    r.read_exact(&mut h)?;
    let w = |o| u32::from_le_bytes(h[o..o + 4].try_into().unwrap()) as u64;
    let s = |o| u16::from_le_bytes(h[o..o + 2].try_into().unwrap()) as u64;
    if w(0) != 0xED26FF3A { return Err("system.img is not in the expected sparse format".into()); }
    let (fh, ch, bs, blocks, chunks) = (s(8), s(10), w(12), w(16), w(20));
    if fh < 28 || ch < 12 || bs == 0 || bs * blocks > 8 << 30 { return Err("damaged system.img header".into()); }
    let skip = |r: &mut dyn Read, n: u64| io::copy(&mut r.take(n), &mut io::sink()).map(|_| ());
    skip(r, fh - 28)?;
    let mut f = BufWriter::with_capacity(1 << 20, File::create(out)?);
    f.get_ref().set_len(bs * blocks)?;
    let mut pos = 0;
    for _ in 0..chunks {
        let mut c = [0u8; 12];
        r.read_exact(&mut c)?;
        skip(r, ch - 12)?;
        let kind = u16::from_le_bytes([c[0], c[1]]);
        let n = u32::from_le_bytes(c[4..8].try_into().unwrap()) as u64;
        let total = u32::from_le_bytes(c[8..12].try_into().unwrap()) as u64;
        if pos + n > blocks { return Err("damaged system.img chunk".into()); }
        match kind {
            0xCAC1 => {
                f.seek(SeekFrom::Start(pos * bs))?;
                if io::copy(&mut r.take(n * bs), &mut f)? != n * bs { return Err("system.img is cut short".into()); }
            }
            0xCAC2 => {
                let mut v = [0u8; 4];
                r.read_exact(&mut v)?;
                if v != [0; 4] {
                    f.seek(SeekFrom::Start(pos * bs))?;
                    for _ in 0..n * bs / 4 { f.write_all(&v)?; }
                }
            }
            _ => skip(r, total.saturating_sub(ch))?,
        }
        pos += n;
    }
    f.flush()?;
    Ok(())
}

/// The gzipped ramdisk inside an Android boot image.
pub fn ramdisk_of(boot: &[u8]) -> Res<&[u8]> {
    if boot.len() < 40 || &boot[..8] != b"ANDROID!" { return Err("boot.img is not an Android boot image".into()); }
    let w = |o: usize| u32::from_le_bytes(boot[o..o + 4].try_into().unwrap()) as usize;
    let (kernel, size, page) = (w(8), w(16), w(36));
    if page == 0 { return Err("damaged boot.img".into()); }
    let start = page * (1 + kernel.div_ceil(page));
    boot.get(start..start + size).ok_or_else(|| "damaged boot.img".into())
}
