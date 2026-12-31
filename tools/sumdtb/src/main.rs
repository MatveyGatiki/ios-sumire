//! sumdtb — build a minimal valid FDT (device tree blob) for the sumire shim.
//!
//! Why: Sony's Little Kernel refuses to boot an image without a DTB
//! ("FAILED (remote: 'dtb not found')"). The boot image format is a Linux ARM64
//! Image with the DTB appended and its offset stored at 0x2C of the image header
//! (that is what the OnePlus 2 port's build.py does with `pack_into("<I", ..., 0x2C, shim_len)`).
//!
//! The shim only needs `/chosen`, so a minimal tree is enough to get through the
//! bootloader and see the shim's output on the panel. A real Z5 DTB can replace it
//! later.
//!
//! Usage:
//!   sumdtb make <shim.bin> <out.bin> [--bootargs STR] [--ramdisk START:END]
//!
//! `--ramdisk` writes /chosen/linux,initrd-start and linux,initrd-end as u32.

use std::env;
use std::fs;
use std::process::ExitCode;

const FDT_MAGIC: u32 = 0xd00d_feed;
const FDT_BEGIN_NODE: u32 = 1;
const FDT_END_NODE: u32 = 2;
const FDT_PROP: u32 = 3;
const FDT_END: u32 = 9;
const FDT_VERSION: u32 = 17;
const FDT_LAST_COMP_VERSION: u32 = 16;
const HEADER_SIZE: usize = 40;
const RSVMAP_SIZE: usize = 16; // one empty entry

struct Strings {
    buf: Vec<u8>,
}

impl Strings {
    fn new() -> Self {
        Strings { buf: Vec::new() }
    }

    fn add(&mut self, s: &str) -> u32 {
        let off = self.buf.len() as u32;
        self.buf.extend_from_slice(s.as_bytes());
        self.buf.push(0);
        off
    }
}

fn align4(v: &mut Vec<u8>) {
    while v.len() % 4 != 0 {
        v.push(0);
    }
}

fn be32(v: &mut Vec<u8>, x: u32) {
    v.extend_from_slice(&x.to_be_bytes());
}

fn prop_str(st: &mut Strings, out: &mut Vec<u8>, name_off: u32, value: &str) {
    be32(out, FDT_PROP);
    be32(out, value.len() as u32 + 1);
    be32(out, name_off);
    out.extend_from_slice(value.as_bytes());
    out.push(0);
    align4(out);
}

fn prop_u32(st: &mut Strings, out: &mut Vec<u8>, name_off: u32, value: u32) {
    be32(out, FDT_PROP);
    be32(out, 4);
    be32(out, name_off);
    be32(out, value);
}

fn prop_str_list(st: &mut Strings, out: &mut Vec<u8>, name_off: u32, values: &[&str]) {
    let mut bytes = Vec::new();
    for v in values {
        bytes.extend_from_slice(v.as_bytes());
        bytes.push(0);
    }
    be32(out, FDT_PROP);
    be32(out, bytes.len() as u32);
    be32(out, name_off);
    out.extend_from_slice(&bytes);
    align4(out);
}
fn prop_u32_list(st: &mut Strings, out: &mut Vec<u8>, name_off: u32, values: &[u32]) {
    be32(out, FDT_PROP);
    be32(out, values.len() as u32 * 4);
    be32(out, name_off);
    for v in values {
        be32(out, *v);
    }
}
fn begin_node(out: &mut Vec<u8>, name: &str) {
    be32(out, FDT_BEGIN_NODE);
    out.extend_from_slice(name.as_bytes());
    out.push(0);
    align4(out);
}

fn build_fdt(bootargs: &str, ramdisk: Option<(u32, u32)>) -> Vec<u8> {
    let mut st = Strings::new();
    let n_compat = st.add("compatible");
    let n_ac = st.add("#address-cells");
    let n_sc = st.add("#size-cells");
    let n_bootargs = st.add("bootargs");
    let n_initrd_start = st.add("linux,initrd-start");
    let n_initrd_end = st.add("linux,initrd-end");
    let n_model = st.add("model");
    let n_msmid = st.add("qcom,msm-id");
    let n_boardid = st.add("qcom,board-id");

    let mut s = Vec::new();
    begin_node(&mut s, "");
    prop_str(&mut st, &mut s, n_model, "SoMC Sumire-DSDS");
    prop_str_list(&mut st, &mut s, n_compat, &["somc,sumire-dsds", "qcom,msm8994"]);
    prop_u32_list(&mut st, &mut s, n_msmid, &[207, 0x20001]);
    prop_u32_list(&mut st, &mut s, n_boardid, &[8, 0]);
    prop_u32(&mut st, &mut s, n_ac, 2);
    prop_u32(&mut st, &mut s, n_sc, 2);

    begin_node(&mut s, "chosen");
    prop_str(&mut st, &mut s, n_bootargs, bootargs);
    if let Some((start, end)) = ramdisk {
        prop_u32(&mut st, &mut s, n_initrd_start, start);
        prop_u32(&mut st, &mut s, n_initrd_end, end);
    }
    be32(&mut s, FDT_END_NODE);
    be32(&mut s, FDT_END_NODE);
    be32(&mut s, FDT_END);

    let off_struct = HEADER_SIZE + RSVMAP_SIZE;
    let off_strings = off_struct + s.len();
    let total = off_strings + st.buf.len();

    let mut out = Vec::with_capacity(total);
    be32(&mut out, FDT_MAGIC);
    be32(&mut out, total as u32);
    be32(&mut out, off_struct as u32);
    be32(&mut out, off_strings as u32);
    be32(&mut out, HEADER_SIZE as u32); // off_mem_rsvmap
    be32(&mut out, FDT_VERSION);
    be32(&mut out, FDT_LAST_COMP_VERSION);
    be32(&mut out, 0); // boot_cpuid_phys
    be32(&mut out, st.buf.len() as u32);
    be32(&mut out, s.len() as u32);
    out.resize(HEADER_SIZE + RSVMAP_SIZE, 0); // empty reserve map
    out.extend_from_slice(&s);
    out.extend_from_slice(&st.buf);
    out
}

fn main() -> ExitCode {
    let args: Vec<String> = env::args().skip(1).collect();
    if args.len() < 2 || (args[0] != "make" && args[0] != "fdt") {
        eprintln!("usage:");
        eprintln!("  sumdtb fdt <out.dtb> [--bootargs STR] [--ramdisk START:END]");
        eprintln!("  sumdtb make <shim.bin> <out.bin> [--bootargs STR] [--ramdisk START:END]");
        return ExitCode::from(2);
    }
    let mode = args[0].clone();
    let mut bootargs = String::from("console=ttyMSM0,115200n8 androidboot.hardware=qcom");
    let mut ramdisk = None;
    let mut i = if mode == "make" { 3 } else { 2 };
    while i < args.len() {
        match args[i].as_str() {
            "--bootargs" if i + 1 < args.len() => {
                bootargs = args[i + 1].clone();
                i += 2;
            }
            "--ramdisk" if i + 1 < args.len() => {
                let parts: Vec<&str> = args[i + 1].split(':').collect();
                if parts.len() != 2 {
                    eprintln!("--ramdisk wants START:END (hex, e.g. 0x10000000:0x10100000)");
                    return ExitCode::from(2);
                }
                let p = |s: &str| u32::from_str_radix(s.trim_start_matches("0x"), 16);
                match (p(parts[0]), p(parts[1])) {
                    (Ok(a), Ok(b)) => ramdisk = Some((a, b)),
                    _ => {
                        eprintln!("bad --ramdisk numbers");
                        return ExitCode::from(2);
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

    if mode == "fdt" {
        let dtb = build_fdt(&bootargs, ramdisk);
        if let Err(e) = fs::write(&args[1], &dtb) {
            eprintln!("cannot write {}: {e}", args[1]);
            return ExitCode::from(1);
        }
        println!("wrote {}: {} bytes", args[1], dtb.len());
        return ExitCode::SUCCESS;
    }

    let shim = match fs::read(&args[1]) {
        Ok(v) => v,
        Err(e) => {
            eprintln!("cannot read {}: {e}", args[1]);
            return ExitCode::from(1);
        }
    };
    if shim.len() < 0x40 {
        eprintln!("shim too small");
        return ExitCode::from(1);
    }

    // Pad the image to a 4096-byte boundary, as build.py does.
    let mut img = shim;
    let rem = img.len() % 4096;
    if rem != 0 {
        img.resize(img.len() + (4096 - rem), 0);
    }
    let dtb_off = img.len() as u32;

    let dtb = build_fdt(&bootargs, ramdisk);
    img.extend_from_slice(&dtb);

    // 0x2C of the ARM64 Image header: offset of the appended DTB.
    img[0x2C..0x30].copy_from_slice(&dtb_off.to_le_bytes());

    if let Err(e) = fs::write(&args[2], &img) {
        eprintln!("cannot write {}: {e}", args[2]);
        return ExitCode::from(1);
    }
    println!(
        "wrote {}: {} bytes, dtb at 0x{:x} ({} bytes), bootargs {:?}",
        args[2],
        img.len(),
        dtb_off,
        dtb.len(),
        bootargs
    );
    ExitCode::SUCCESS
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn fdt_header_is_valid() {
        let f = build_fdt("console=ttyMSM0", None);
        let be = |o: usize| u32::from_be_bytes([f[o], f[o + 1], f[o + 2], f[o + 3]]);
        assert_eq!(be(0), FDT_MAGIC);
        assert_eq!(be(4) as usize, f.len());
        assert_eq!(be(8) as usize, HEADER_SIZE + RSVMAP_SIZE);
        assert_eq!(be(20), FDT_VERSION);
        assert_eq!(be(24), FDT_LAST_COMP_VERSION);
        // struct starts with FDT_BEGIN_NODE
        let off = be(8) as usize;
        assert_eq!(be(off), FDT_BEGIN_NODE);
    }

    #[test]
    fn fdt_contains_chosen_bootargs() {
        let f = build_fdt("hello-sumire", Some((0x1000_0000, 0x1010_0000)));
        let s = String::from_utf8_lossy(&f);
        assert!(s.contains("chosen"));
        assert!(s.contains("hello-sumire"));
        assert!(s.contains("#address-cells"));
    }
}
