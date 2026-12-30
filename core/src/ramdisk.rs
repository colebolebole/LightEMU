//! Builds the startup ramdisk: Samsung's own, minus the services for hardware that is not
//! there, plus Google's emulator drivers in /vendor/lib, which Android searches first.
use crate::{ext4::Ext4, Res};
use flate2::{read::GzDecoder, write::GzEncoder, Compression};
use std::{collections::BTreeMap, io::{Read, Write}};

type Files = BTreeMap<String, (u32, Vec<u8>)>;
const EXE: u32 = 0o100755;
const FILE: u32 = 0o100644;

/// Services that wait for, or crash without, the phone's modem, TrustZone or flash layout.
const DROP: [&str; 11] = ["icd", "at_distributor", "mobicore", "ipsec-daemon", "prepare_param", "sysmon",
    "flash_recovery", "sdumpstate", "bugreport", "eng_console", "ril-daemon"];

/// First come, first served: these win over /system/build.prop.
const DEFAULT_PROP: &str = "ro.secure=0\nro.allow.mock.location=1\nro.debuggable=1\n\
    persist.sys.usb.config=adb\nro.board.platform=goldfish\n";

const FSTAB: &str = "/dev/block/vda /system ext4 ro wait\n\
    /dev/block/vdc /data ext4 noatime,nosuid,nodev,nomblk_io_submit wait\n\
    /dev/block/vdb /cache ext4 noatime,nosuid,nodev,nomblk_io_submit wait\n";

fn unpack(gz: &[u8]) -> Res<Files> {
    let mut d = vec![];
    GzDecoder::new(gz).read_to_end(&mut d)?;
    let (mut o, mut r) = (0, Files::new());
    let bad = "damaged ramdisk";
    loop {
        let h = d.get(o..o + 110).ok_or(bad)?;
        if &h[..6] != b"070701" { return Err(bad.into()); }
        let f = |i: usize| -> Res<usize> { Ok(usize::from_str_radix(std::str::from_utf8(&h[6 + i * 8..14 + i * 8])?, 16)?) };
        let (mode, size, nlen) = (f(1)?, f(6)?, f(11)?);
        let name = d.get(o + 110..(o + 110 + nlen).saturating_sub(1)).ok_or(bad)?;
        let name = String::from_utf8_lossy(name).into_owned();
        let body = (o + 110 + nlen).next_multiple_of(4);
        if name == "TRAILER!!!" { return Ok(r); }
        r.insert(name, (mode as u32, d.get(body..body + size).ok_or(bad)?.to_vec()));
        o = (body + size).next_multiple_of(4);
    }
}

fn pack(files: &Files) -> Res<Vec<u8>> {
    let mut o: Vec<u8> = vec![];
    let end = (String::from("TRAILER!!!"), (0, vec![]));
    for (i, (name, (mode, data))) in files.iter().chain([(&end.0, &end.1)]).enumerate() {
        write!(o, "070701")?;
        for v in [i + 1, *mode as usize, 0, 0, 1, 0, data.len(), 0, 0, 0, 0, name.len() + 1, 0] { write!(o, "{v:08x}")?; }
        o.extend(name.as_bytes());
        o.push(0);
        o.resize(o.len().next_multiple_of(4), 0);
        o.extend(data);
        o.resize(o.len().next_multiple_of(4), 0);
    }
    let mut z = GzEncoder::new(vec![], Compression::default());
    z.write_all(&o)?;
    Ok(z.finish()?)
}

fn trim_init(rc: &str) -> String {
    let (mut out, mut skip) = (String::new(), false);
    for l in rc.lines() {
        let mut w = l.split_whitespace();
        let first = if l.starts_with([' ', '\t']) { None } else { w.next() };
        if let Some(k @ ("service" | "on" | "import")) = first {
            skip = k == "service" && w.next().is_some_and(|n| DROP.contains(&n));
        }
        let gone = ["icd", "insmod", "eng_console", "cpboot", "symlink /system/vendor /vendor"];
        if !skip && !gone.iter().any(|g| l.contains(g)) { out += l; out.push('\n'); }
    }
    out
}

/// The files that are LightEMU's own.
fn ours() -> [(&'static str, u32, &'static [u8]); 9] {
    [
        ("init.ranchu.rc", 0o100750, include_bytes!("../../guest/init.ranchu.rc")),
        ("lightemu/clock.sh", EXE, include_bytes!("../../guest/clock.sh")),
        ("lightemu/host.sh", EXE, include_bytes!("../../guest/host.sh")),
        ("lightemu/settime", EXE, include_bytes!("../../guest/settime")),
        ("lightemu/receive", EXE, include_bytes!("../../guest/receive")),
        ("lightemu/lelogd", EXE, include_bytes!("../../guest/lelogd")),
        ("lightemu/ril.so", FILE, include_bytes!("../../guest/ril.so")),
        ("vendor/lib/hw/hwcomposer.ranchu.so", FILE, include_bytes!("../../guest/hwcomposer.ranchu.so")),
        // The kernel has no sound driver; this one sends the sound through the emulator's pipe.
        ("vendor/lib/hw/audio.primary.ranchu.so", FILE, include_bytes!("../../guest/audio.primary.ranchu.so")),
    ]
}

/// A ramdisk of only those. Linux unpacks several in a row, and later files win: put after a ramdisk that an older
/// version built, this brings it up to date.
pub fn update() -> Res<Vec<u8>> {
    pack(&ours().into_iter().map(|(n, mode, d)| (n.to_string(), (mode, d.to_vec()))).collect())
}

pub fn build(samsung: &[u8], google: &[u8], sdk: &mut Ext4) -> Res<Vec<u8>> {
    let mut f = unpack(samsung)?;
    let mut g = unpack(google)?;
    f.retain(|k, _| !k.starts_with("lib/modules/") && !k.contains("garda") && k != "sbin/cbd" && k != "lpm.rc");
    for n in ["sbin/adbd", "ueventd.ranchu.rc"] {
        f.insert(n.into(), g.remove(n).ok_or_else(|| format!("the emulator ramdisk has no {n}"))?);
    }
    let rc = f.get("init.rc").ok_or("boot.img has no init.rc")?;
    let rc = trim_init(&String::from_utf8_lossy(&rc.1));
    let mut put = |n: &str, mode: u32, d: Vec<u8>| { f.insert(n.into(), (mode, d)); };
    put("init.rc", 0o100750, rc.into());
    put("default.prop", FILE, DEFAULT_PROP.into());
    put("fstab.ranchu", 0o100640, FSTAB.into());

    for d in ["lightemu", "vendor", "vendor/lib", "vendor/lib/hw", "vendor/lib/egl"] { put(d, 0o40755, vec![]); }
    for l in ["etc", "firmware", "pittpatt", "lib/liblvverx.so", "lib/liblvvetx.so"] {
        put(&format!("vendor/{l}"), 0o120777, format!("/system/vendor/{l}").into());
    }
    for (n, mode, d) in ours() { put(n, mode, d.to_vec()); }
    for b in ["qemud", "qemu-props", "sdcard", "rild"] { put(&format!("lightemu/{b}"), EXE, sdk.read(&format!("/bin/{b}"))?); }
    for h in ["gralloc", "sensors", "gps", "camera"] {
        put(&format!("vendor/lib/hw/{h}.ranchu.so"), FILE, sdk.read(&format!("/lib/hw/{h}.ranchu.so"))?);
    }
    put("vendor/lib/hw/lights.ranchu.so", FILE, sdk.read("/lib/hw/lights.goldfish.so")?);
    for l in ["egl/libEGL_emulation.so", "egl/libGLESv1_CM_emulation.so", "egl/libGLESv2_emulation.so",
        "libOpenglSystemCommon.so", "libGLESv1_enc.so", "libGLESv2_enc.so", "lib_renderControl_enc.so"] {
        put(&format!("vendor/lib/{l}"), FILE, sdk.read(&format!("/lib/{l}"))?);
    }
    pack(&f)
}
