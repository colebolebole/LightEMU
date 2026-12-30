//! Patches Google's "ranchu" emulator kernel: so that NEON code can run, and so that it does not hang,
//! and so that processes start and end faster.
//!
//! The kernel turns the floating point unit on when a process first uses it, by trapping the
//! undefined instruction. It was built without CONFIG_NEON, so its trap handler only knows VFP
//! instructions: a program whose first such instruction is NEON (Samsung's init, for one) is
//! killed. The unit itself is there and its registers are saved in full, so it is enough to
//! send NEON instructions down the VFP path. An instruction that is truly undefined traps again
//! with the unit on, and is then rejected as before.
//!
//! The hang is a fault of Linux 3.10.0 that 3.10.26 no longer has ("cgroup: fix to break the while loop in
//! cgroup_attach_task() correctly"). Android moves threads between groups all the time. Moving a single one that is just
//! ending, or in that group already, went on through the other threads of its process, and if it had gone from their
//! list meanwhile, the end never came: one core ran for ever, and the phone stood still.
//!
//! The kernel is built with a way around a fault of the Cortex-A9 (CONFIG_ARM_ERRATA_720789): it never names the process
//! whose addresses the cores shall forget. So whenever a process starts or ends, all cores forget all addresses of all
//! processes, and single pages go from every process. The emulated Cortex-A15 has no such fault, and forgetting too much
//! costs the emulator dearly. The patch makes it what Linux does without that option.
use crate::Res;
use flate2::{read::GzDecoder, write::DeflateEncoder, Compression, Crc};
use std::io::{Read, Write};

/// The end of call_fpe in arch/arm/kernel/entry-armv.S, as compiled in this kernel.
const CALL_FPE: [u32; 8] = [
    0xe3100302, // tst   r0, #0x08000000
    0x13100301, // tstne r0, #0x04000000
    0x01a0f00e, // moveq pc, lr
    0xe2008c0f, // and   r8, r0, #0x00000f00
    0xe3a07001, // mov   r7, #1
    0xe28a6050, // add   r6, r10, #TI_USED_CP
    0xe7c67428, // strb  r7, [r6, r8, lsr #8]
    0xe08ff328, // add   pc, pc, r8, lsr #6
];
/// Offset of coprocessor 10's slot ("b do_vfp") in the jump table that follows.
const CP10_SLOT: usize = 0x4c;

fn word(d: &[u8], o: usize) -> u32 { u32::from_le_bytes(d[o..o + 4].try_into().unwrap()) }
fn bytes(w: &[u32]) -> Vec<u8> { w.iter().flat_map(|w| w.to_le_bytes()).collect() }
fn branch(cond: u32, at: usize, to: usize) -> u32 {
    cond << 28 | 0x0a00_0000 | ((to as i64 - at as i64 - 8) >> 2) as u32 & 0x00ff_ffff
}

const UNKNOWN: &str = "this emulator kernel is not the one LightEMU knows";

/// Where these instructions are, if it is just one place.
fn find(d: &[u8], code: &[u32]) -> Option<usize> {
    let sig = bytes(code);
    let mut hits = (0..d.len() - 0x100).step_by(4).filter(|&o| d[o..].starts_with(&sig));
    match (hits.next(), hits.next()) { (Some(a), None) => Some(a), _ => None }
}

/// Both do nothing to a kernel that has them already.
fn patch_image(d: &mut [u8]) -> Res<()> {
    patch_neon(d)?;
    patch_cgroup(d)?;
    patch_tlb(d)
}

const NOP: u32 = 0xe1a00000;
/// The ends of three functions in arch/arm: each instruction as it is, and what it becomes.
const TLB_MM: [(u32, u32); 7] = [ // flush_tlb_mm: r2 is the process's number (ASID)
    (0xe3130801, 0xe3130801), // tst   r3, #TLB_V6_U_ASID
    (0x1e082f57, 0x1e082f57), // mcrne p15, 0, r2, c8, c7, 2
    (0xe3a02000, NOP),        // mov   r2, #0
    (0xe3130501, 0xe3130501), // tst   r3, #TLB_V7_UIS_ASID
    (0x1e082f13, 0x1e082f53), // mcrne p15, 0, r2, c8, c3, 0    all of all; 2: all of this process
    (0xf57ff04f, 0xf57ff04f), // dsb
    (0xe12fff1e, 0xe12fff1e), // bx    lr
];
const TLB_PAGE: [(u32, u32); 7] = [ // flush_tlb_page: r1 is the page and the process's number
    (0xe3120010, 0xe3120010), // tst   r2, #TLB_V6_U_PAGE
    (0x1e081f37, 0x1e081f37), // mcrne p15, 0, r1, c8, c7, 1
    (0xe3c11eff, NOP),        // bic   r1, r1, #0xff0
    (0xe3c1100f, NOP),        // bic   r1, r1, #0xf
    (0xe3120601, 0xe3120601), // tst   r2, #TLB_V7_UIS_PAGE
    (0x1e081f73, 0x1e081f33), // mcrne p15, 0, r1, c8, c3, 3    this page of all; 1: of this process
    (0xf57ff04f, 0xf57ff04f), // dsb
];
const TLB_RANGE: [(u32, u32); 5] = [ // v7wbi_flush_user_tlb_range
    (0xe20330ff, 0xe20330ff), // and   r3, r3, #0xff            the process's number
    (0xe3a03000, NOP),        // mov   r3, #0
    (0xe1830600, 0xe1830600), // orr   r0, r3, r0, lsl #12
    (0xe1a01601, 0xe1a01601), // lsl   r1, r1, #12
    (0xee080f73, 0xee080f33), // mcr   p15, 0, r0, c8, c3, 3    as above
];

fn patch_tlb(d: &mut [u8]) -> Res<()> {
    for part in [&TLB_MM[..], &TLB_PAGE, &TLB_RANGE] {
        let (old, new): (Vec<u32>, Vec<u32>) = part.iter().copied().unzip();
        let (old, new) = (bytes(&old), bytes(&new));
        // Some have a twin for processors whose cores must be told one by one. It is right there too.
        let mut found = false;
        for a in (0..d.len() - 0x100).step_by(4) {
            found |= d[a..].starts_with(&new);
            if d[a..].starts_with(&old) {
                d[a..a + new.len()].copy_from_slice(&new);
                found = true;
            }
        }
        if !found { return Err(UNKNOWN.into()); }
    }
    Ok(())
}

/// The loop in cgroup_attach_task, from "ent.cgrp == cgrp" to "tsk->flags & PF_EXITING".
fn attach_loop(fixed: bool) -> [u32; 20] {
    let mut code = [
        0x0a000009, // beq   next                       it is in that group already
        0xe1a00006, 0xe1a01004, 0xe28d2028, 0xe3a03020, 0xeb065fca, // flex_array_put(group, i, &ent, GFP_ATOMIC)
        0xe3500000, 0x1a000025, // BUG_ON(retval != 0)
        0xe3590000, // cmp   r9, #0                     threadgroup
        0xe2844001, // add   r4, r4, #1                 i++
        0x0a000023, // beq   out                        break
        0xe59a32a4, // next: ldr r3, [r10, #0x2a4]      while_each_thread
        0xe58d3028, 0xe59da028, 0xe24aafa9, 0xe157000a, 0x0a00001d,
        0xe59a300c, 0xe3130004, // tst  tsk->flags, #PF_EXITING
        0x1afffff6, // bne   next
    ];
    if fixed {
        code.swap(8, 9); // and both branches go to the cmp, which is now right before the beq
        code[0] = branch(0, 0, 9 * 4);
        code[19] = branch(1, 19 * 4, 9 * 4);
    }
    code
}

fn patch_cgroup(d: &mut [u8]) -> Res<()> {
    let fixed = attach_loop(true);
    if find(d, &fixed).is_some() { return Ok(()); }
    let a = find(d, &attach_loop(false)).ok_or(UNKNOWN)?;
    d[a..a + fixed.len() * 4].copy_from_slice(&bytes(&fixed));
    Ok(())
}

fn patch_neon(d: &mut [u8]) -> Res<()> {
    // The part of the new code that does not depend on where things are.
    if find(d, &[0xe200840f, 0xe358040f]).is_some_and(|a| word(d, a - 12) == CALL_FPE[0]) { return Ok(()); }
    let a = find(d, &CALL_FPE).ok_or(UNKNOWN)?;
    let slot = a + CP10_SLOT;
    let b = word(d, slot);
    if b >> 24 != 0xea { return Err(UNKNOWN.into()); }
    let vfp = (slot as i64 + 8 + (((b << 8) as i32) >> 6) as i64) as usize;
    let go = a + 9 * 4;
    let code = [
        0xe3100302,             // tst   r0, #0x08000000
        0x13100301,             // tstne r0, #0x04000000
        branch(0, a + 8, go),   // beq   go              ARM NEON, Thumb NEON load/store
        0xe200840f,             // and   r8, r0, #0x0f000000
        0xe358040f,             // cmp   r8, #0x0f000000
        branch(0, a + 20, go),  // beq   go              Thumb NEON data processing
        0xe2008c0e,             // and   r8, r0, #0x00000e00
        0xe3580c0a,             // cmp   r8, #0x00000a00 coprocessors 10 and 11: VFP
        0x11a0f00e,             // movne pc, lr
        0xe3a07001,             // go: mov r7, #1
        0xe5ca705a,             // strb  r7, [r10, #TI_USED_CP + 10]
        0xe5ca705b,             // strb  r7, [r10, #TI_USED_CP + 11]
        branch(14, a + 48, vfp),// b     do_vfp
    ];
    d[a..a + code.len() * 4].copy_from_slice(&bytes(&code));
    Ok(())
}

/// Returns the zImage with its payload patched. The payload keeps its exact length, because
/// the zImage's own loader has offsets into it built in.
pub fn patch(zimage: &[u8]) -> Res<Vec<u8>> {
    let start = zimage.windows(4).position(|w| w == [0x1f, 0x8b, 8, 0]).ok_or("the emulator kernel has no gzip payload")?;
    let mut rest = &zimage[start..];
    let mut image = vec![];
    // The bufread decoder consumes only the gzip member itself.
    flate2::bufread::GzDecoder::new(&mut rest).read_to_end(&mut image)?;
    let old_len = zimage.len() - start - rest.len();
    patch_image(&mut image)?;

    let mut enc = DeflateEncoder::new(vec![], Compression::best());
    enc.write_all(&image)?;
    let packed = enc.finish()?;
    let pad = old_len.checked_sub(18 + packed.len()).ok_or("the patched kernel does not fit")?;
    // Fill up with empty deflate blocks: 6 bytes (fixed + stored) or 5 bytes (stored) each.
    let six = pad % 5;
    let five = pad.checked_sub(six * 6).ok_or("the patched kernel does not fit")? / 5;
    let mut gz = zimage[start..start + 10].to_vec();
    for _ in 0..six { gz.extend([2, 0, 0, 0, 0xff, 0xff]); }
    for _ in 0..five { gz.extend([0, 0, 0, 0xff, 0xff]); }
    gz.extend(packed);
    let mut crc = Crc::new();
    crc.update(&image);
    gz.extend(crc.sum().to_le_bytes());
    gz.extend((image.len() as u32).to_le_bytes());

    let mut check = vec![];
    GzDecoder::new(&gz[..]).read_to_end(&mut check)?;
    if gz.len() != old_len || check != image { return Err("repacking the kernel failed".into()); }
    let mut out = zimage.to_vec();
    out[start..start + old_len].copy_from_slice(&gz);
    Ok(out)
}
