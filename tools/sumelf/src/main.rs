//! sumelf — build a Sony (msm8994) boot ELF image for the sumire shim.
//!
//! Sony's Little Kernel on the Z5 does not boot `ANDROID!` images the way
//! mkbootimg expects: the stock boot partition holds a 64-bit ELF whose
//! PT_LOAD segments are laid out by virtual address:
//!
//!   seg 0  vaddr 0x00080000  kernel (ARM64 Image)
//!   seg 1  vaddr 0x02000000  ramdisk
//!   seg 2  vaddr 0x01e00000  device tree blob
//!
//! (measured from a dumped stock boot partition: e_machine 0x28, e_entry 0x80000,
//! e_phoff 0x40, e_phentsize 0x38, p_flags 0, p_align 0, p_vaddr == p_paddr)
//!
//! Usage:
//!   sumelf make <kernel.bin> <dtb> <out.elf> [--ramdisk FILE]
//!
//! The kernel segment is placed first, then the ramdisk (if any), then the DTB,
//! each at its own virtual address, matching the stock image.

use std::env;
use std::fs;
use std::process::ExitCode;

const KERNEL_VADDR: u64 = 0x0008_0000;
const RAMDISK_VADDR: u64 = 0x0200_0000;
const DTB_VADDR: u64 = 0x01e0_0000;

const EHDR_SIZE: usize = 64;
const PHDR_SIZE: usize = 56;
const E_MACHINE: u16 = 0x28; // as in the stock Sony image
const E_TYPE_EXEC: u16 = 2;

fn put_u16(v: &mut Vec<u8>, x: u16) {
    v.extend_from_slice(&x.to_le_bytes());
}
fn put_u32(v: &mut Vec<u8>, x: u32) {
    v.extend_from_slice(&x.to_le_bytes());
}
fn put_u64(v: &mut Vec<u8>, x: u64) {
    v.extend_from_slice(&x.to_le_bytes());
}

struct Seg {
    vaddr: u64,
    data: Vec<u8>,
}

fn build_elf(segs: &[Seg]) -> Vec<u8> {
    let phoff = EHDR_SIZE;
    let phnum = segs.len();
    let first_off = EHDR_SIZE + PHDR_SIZE * phnum;

    let mut out = Vec::new();
    // e_ident
    out.extend_from_slice(&[0x7f, b'E', b'L', b'F', 2, 1, 1, 0x61, 0, 0, 0, 0, 0, 0, 0, 0]);
    put_u16(&mut out, E_TYPE_EXEC);
    put_u16(&mut out, E_MACHINE);
    put_u32(&mut out, 1); // e_version
    put_u64(&mut out, KERNEL_VADDR); // e_entry
    put_u64(&mut out, phoff as u64);
    put_u64(&mut out, 0); // e_shoff
    put_u32(&mut out, 0); // e_flags
    put_u16(&mut out, EHDR_SIZE as u16);
    put_u16(&mut out, PHDR_SIZE as u16);
    put_u16(&mut out, phnum as u16);
    put_u16(&mut out, 0); // e_shentsize
    put_u16(&mut out, 0); // e_shnum
    put_u16(&mut out, 0); // e_shstrndx
    assert_eq!(out.len(), EHDR_SIZE);

    let mut off = first_off as u64;
    let mut offs = Vec::with_capacity(phnum);
    for s in segs {
        offs.push(off);
        off += s.data.len() as u64;
    }
    for (s, o) in segs.iter().zip(offs.iter()) {
        put_u32(&mut out, 1); // p_type = PT_LOAD
        put_u32(&mut out, 0); // p_flags
        put_u64(&mut out, *o); // p_offset
        put_u64(&mut out, s.vaddr); // p_vaddr
        put_u64(&mut out, s.vaddr); // p_paddr
        put_u64(&mut out, s.data.len() as u64); // p_filesz
        put_u64(&mut out, s.data.len() as u64); // p_memsz
        put_u64(&mut out, 0); // p_align
    }
    assert_eq!(out.len(), first_off);

    for s in segs {
        out.extend_from_slice(&s.data);
    }
    out
}

fn main() -> ExitCode {
    let args: Vec<String> = env::args().skip(1).collect();
    if args.len() < 4 || args[0] != "make" {
        eprintln!("usage: sumelf make <kernel.bin> <dtb> <out.elf> [--ramdisk FILE]");
        return ExitCode::from(2);
    }
    let kernel = match fs::read(&args[1]) {
        Ok(v) => v,
        Err(e) => {
            eprintln!("cannot read {}: {e}", args[1]);
            return ExitCode::from(1);
        }
    };
    let dtb = match fs::read(&args[2]) {
        Ok(v) => v,
        Err(e) => {
            eprintln!("cannot read {}: {e}", args[2]);
            return ExitCode::from(1);
        }
    };
    if dtb.len() < 8 || &dtb[0..4] != [0xd0, 0x0d, 0xfe, 0xed] {
        eprintln!("not an FDT (bad magic)");
        return ExitCode::from(1);
    }
    let mut ramdisk: Option<Vec<u8>> = None;
    let mut i = 4;
    while i < args.len() {
        match args[i].as_str() {
            "--ramdisk" if i + 1 < args.len() => {
                match fs::read(&args[i + 1]) {
                    Ok(v) => ramdisk = Some(v),
                    Err(e) => {
                        eprintln!("cannot read {}: {e}", args[i + 1]);
                        return ExitCode::from(1);
                    }
                }
                i += 2;
            }
            other => {
                eprintln!("unknown argument: {other}");
                return ExitCode::from(2);
            }
        }
    }

    let mut segs = vec![Seg { vaddr: KERNEL_VADDR, data: kernel }];
    if let Some(r) = ramdisk {
        segs.push(Seg { vaddr: RAMDISK_VADDR, data: r });
    }
    segs.push(Seg { vaddr: DTB_VADDR, data: dtb });

    let img = build_elf(&segs);
    if let Err(e) = fs::write(&args[3], &img) {
        eprintln!("cannot write {}: {e}", args[3]);
        return ExitCode::from(1);
    }
    println!(
        "wrote {}: {} bytes, {} segments (kernel {} @0x{:x}, dtb {} @0x{:x})",
        args[3],
        img.len(),
        segs.len(),
        segs[0].data.len(),
        segs[0].vaddr,
        segs.last().unwrap().data.len(),
        segs.last().unwrap().vaddr
    );
    ExitCode::SUCCESS
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn elf_header_matches_stock_layout() {
        let e = build_elf(&[
            Seg { vaddr: KERNEL_VADDR, data: vec![0xaa; 16] },
            Seg { vaddr: DTB_VADDR, data: vec![0xd0, 0x0d, 0xfe, 0xed] },
        ]);
        assert_eq!(&e[0..4], &[0x7f, b'E', b'L', b'F']);
        assert_eq!(e[4], 2); // 64-bit
        assert_eq!(u16::from_le_bytes([e[0x12], e[0x13]]), 0x28);
        assert_eq!(u64::from_le_bytes(e[0x18..0x20].try_into().unwrap()), 0x80000);
        assert_eq!(u16::from_le_bytes([e[0x36], e[0x37]]), 56);
        assert_eq!(u16::from_le_bytes([e[0x38], e[0x39]]), 2);
        // первый сегмент начинается сразу за program headers
        assert_eq!(e.len(), 64 + 2 * 56 + 16 + 4);
    }

    #[test]
    fn segment_addresses_are_the_stock_ones() {
        let e = build_elf(&[Seg { vaddr: DTB_VADDR, data: vec![0; 8] }]);
        let ph = 64;
        let vaddr = u64::from_le_bytes(e[ph + 0x10..ph + 0x18].try_into().unwrap());
        assert_eq!(vaddr, DTB_VADDR);
    }
}
