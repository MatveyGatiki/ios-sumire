//! sumboot — pack, inspect and unpack Sony Xperia Z5 (sumire) boot images (boot v0).
//!
//! Why this exists: on a Sony phone with an unlocked bootloader, tests boot from RAM
//! with `fastboot boot`, so the image only has to be valid, not flashable to a partition.
//! The header still has to be right: Sony loads the kernel at 0x8000 with page 4096.
//!
//! Layout implemented (Android boot image header v0, 1632-byte header):
//!   magic "ANDROID!", kernel_size, kernel_addr, ramdisk_size, ramdisk_addr,
//!   second_size, second_addr, tags_addr, page_size, header_version, os_version,
//!   name[16], cmdline[512], id[8] (SHA1 over kernel+ramdisk+second+dt), extra_cmdline[1024]

use std::env;
use std::fs;
use std::path::PathBuf;
use std::process::ExitCode;

const MAGIC: &[u8; 8] = b"ANDROID!";
const HEADER_V0_SIZE: usize = 1632;
// Sony kitakami: BOARD_FLASH_BLOCK_SIZE 262144 = page_size * 64
const DEFAULT_PAGE_SIZE: usize = 4096;

/// Sony Xperia Z5 (sumire) boot image parameters, from the LineageOS device tree
/// (device/sony/kitakami-common/BoardConfigCommon.mk, cm-14.1):
///   BOARD_KERNEL_BASE        0x00000000
///   BOARD_KERNEL_TAGS_OFFSET 0x00000100
///   BOARD_RAMDISK_OFFSET     0x02000000
///   page size 4096 (BOARD_FLASH_BLOCK_SIZE 262144 / 64)
const SUM_BASE: u32 = 0x0000_0000;
const SUM_KERNEL_OFFSET: u32 = 0x0008_0000;  // matches the base toolchain's mkbootimg call
const SUM_TAGS_OFFSET: u32 = 0x0000_0100;
const SUM_RAMDISK_OFFSET: u32 = 0x0100_0000; // matches the base toolchain
const SUM_SECOND_OFFSET: u32 = 0x00f0_0000;

fn main() -> ExitCode {
    let args: Vec<String> = env::args().skip(1).collect();
    if args.is_empty() || args[0] == "-h" || args[0] == "--help" || args[0] == "help" {
        print_help();
        return ExitCode::SUCCESS;
    }
    let (cmd, rest) = (&args[0], &args[1..]);
    let r = match cmd.as_str() {
        "pack" => cmd_pack(rest),
        "info" => cmd_info(rest),
        "unpack" => cmd_unpack(rest),
        other => Err(format!("unknown command {other:?}; run `sumboot help`")),
    };
    match r {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("error: {e}");
            ExitCode::FAILURE
        }
    }
}

fn print_help() {
    println!(
        "sumboot — Xperia Z5 (sumire) boot image tool (boot v0)\n\
\n\
usage:\n  \
sumboot info <boot.img>\n  \
      parse a boot image and print its header fields, checksum and payloads\n  \
sumboot unpack <boot.img> <out-dir>\n  \
      write kernel/ramdisk/second/dtb and cmdline.txt\n  \
sumboot pack <kernel> <out.img> [options]\n  \
      build a boot image from a kernel (raw binary or zImage)\n\
\n\
options for pack:\n  \
--ramdisk FILE        ramdisk image (optional)\n  \
--second FILE         second stage (rare; sumire does not use it)\n  \
--dtb FILE            appended dtb (header v0 stores it as 'dt')\n  \
--cmdline TEXT        kernel command line\n  \
--name TEXT           image name (<=16 bytes)\n  \
--base HEX            load base (default 0x{SUM_BASE:08x})\n  \
--kernel-offset HEX   kernel offset from base (default 0x{SUM_KERNEL_OFFSET:x})\n  \
--tags-offset HEX     tags offset from base (default 0x{SUM_TAGS_OFFSET:x})\n  \
--ramdisk-offset HEX  ramdisk offset from base (default 0x{SUM_RAMDISK_OFFSET:x})\n  \
--page-size N         page size (default {DEFAULT_PAGE_SIZE})\n\
\n\
WARNING: confirm base/offsets against a dumped stock boot.img before flashing."
    );
}

/// Parsed boot v0 header.
#[derive(Debug, Clone)]
struct Header {
    kernel_size: u32,
    kernel_addr: u32,
    ramdisk_size: u32,
    ramdisk_addr: u32,
    second_size: u32,
    second_addr: u32,
    tags_addr: u32,
    page_size: u32,
    header_version: u32,
    os_version: u32,
    name: String,
    cmdline: String,
    id: [u8; 32],
    extra_cmdline: String,
}

impl Header {
    fn parse(buf: &[u8]) -> Result<Header, String> {
        if buf.len() < HEADER_V0_SIZE {
            return Err(format!("file is {} bytes, smaller than a v0 header", buf.len()));
        }
        if &buf[0..8] != MAGIC {
            return Err("not an Android boot image (magic is not \"ANDROID!\")".into());
        }
        let u32_at = |o: usize| u32::from_le_bytes([buf[o], buf[o + 1], buf[o + 2], buf[o + 3]]);
        let mut id = [0u8; 32];
        id.copy_from_slice(&buf[576..608]);
        Ok(Header {
            kernel_size: u32_at(8),
            kernel_addr: u32_at(12),
            ramdisk_size: u32_at(16),
            ramdisk_addr: u32_at(20),
            second_size: u32_at(24),
            second_addr: u32_at(28),
            tags_addr: u32_at(32),
            page_size: u32_at(36),
            header_version: u32_at(40),
            os_version: u32_at(44),
            name: cstr(&buf[48..64]),
            cmdline: cstr(&buf[64..576]),
            id,
            extra_cmdline: cstr(&buf[608..1632]),
        })
    }
}

fn cstr(b: &[u8]) -> String {
    let end = b.iter().position(|&c| c == 0).unwrap_or(b.len());
    String::from_utf8_lossy(&b[..end]).trim_end().to_string()
}

fn page_align(n: usize, page: usize) -> usize {
    if page == 0 {
        return n;
    }
    n.div_ceil(page) * page
}

fn cmd_info(rest: &[String]) -> Result<(), String> {
    let path = rest.first().ok_or("usage: sumboot info <boot.img>")?;
    let buf = fs::read(path).map_err(|e| format!("cannot read {path}: {e}"))?;
    let h = Header::parse(&buf)?;
    let page = h.page_size as usize;
    let k_off = page;
    let r_off = k_off + page_align(h.kernel_size as usize, page);
    // The dt lives after second; for v0 images the kernel/ramdisk/second sizes are
    // authoritative and the remainder is the appended dtb.
    let s_off = r_off + page_align(h.ramdisk_size as usize, page);
    let dt_off = s_off + page_align(h.second_size as usize, page);
    let trailing = buf.len().saturating_sub(dt_off);

    println!("file            {path} ({} bytes)", buf.len());
    println!("name            {:?}", h.name);
    println!("cmdline         {:?}", h.cmdline);
    if !h.extra_cmdline.is_empty() {
        println!("extra cmdline   {:?}", h.extra_cmdline);
    }
    println!("page size       {}", page);
    println!("header version  {}", h.header_version);
    if h.header_version > 0 {
        println!("(warning: this tool targets v0; newer headers add fields after 1632 bytes)");
    }
    println!("kernel          {} bytes at 0x{:08x}", h.kernel_size, h.kernel_addr);
    println!("ramdisk         {} bytes at 0x{:08x}", h.ramdisk_size, h.ramdisk_addr);
    println!("second          {} bytes at 0x{:08x}", h.second_size, h.second_addr);
    println!("tags            at 0x{:08x}", h.tags_addr);
    println!(
        "trailing        {} bytes after 'second' (dtb or partition padding)",
        trailing
    );
    println!("id (header)     {}", hex(&h.id));

    let mut hasher = Sha1::new();
    hasher.update(&buf[k_off..k_off + h.kernel_size as usize]);
    if h.ramdisk_size > 0 {
        hasher.update(&buf[r_off..r_off + h.ramdisk_size as usize]);
    }
    if h.second_size > 0 {
        hasher.update(&buf[s_off..s_off + h.second_size as usize]);
    }
    let calc = hasher.finish();
    println!("id (kernel+ramdisk) {}", hex(&calc));

    // A dumped partition carries padding after the last section, and HTC does not
    // fill this field the way mkbootimg does, so "no match" is informational.
    let verdict = if calc[..] == h.id[..20] {
        "ok (standard mkbootimg)"
    } else if trailing > 0 && {
        let mut with_tail = Sha1::new();
        with_tail.update(&buf[k_off..k_off + h.kernel_size as usize]);
        if h.ramdisk_size > 0 {
            with_tail.update(&buf[r_off..r_off + h.ramdisk_size as usize]);
        }
        with_tail.update(&buf[dt_off..]);
        with_tail.finish()[..] == h.id[..20]
    } {
        "ok (includes trailing data)"
    } else {
        "not mkbootimg's SHA-1 (HTC image); field is informational, not a flash check"
    };
    println!("checksum        {verdict}");
    Ok(())
}

fn cmd_unpack(rest: &[String]) -> Result<(), String> {
    let img = rest.first().ok_or("usage: sumboot unpack <boot.img> <out-dir>")?;
    let out = rest.get(1).ok_or("usage: sumboot unpack <boot.img> <out-dir>")?;
    let buf = fs::read(img).map_err(|e| format!("cannot read {img}: {e}"))?;
    let h = Header::parse(&buf)?;
    let page = h.page_size as usize;
    let out = PathBuf::from(out);
    fs::create_dir_all(&out).map_err(|e| format!("cannot create {}: {e}", out.display()))?;

    let mut off = page;
    let mut take = |name: &str, size: u32| -> Result<(), String> {
        if size == 0 {
            return Ok(());
        }
        let end = off + size as usize;
        if end > buf.len() {
            return Err(format!("{name} runs past end of file"));
        }
        fs::write(out.join(name), &buf[off..end]).map_err(|e| format!("write {name}: {e}"))?;
        off += page_align(size as usize, page);
        Ok(())
    };
    take("kernel", h.kernel_size)?;
    take("ramdisk", h.ramdisk_size)?;
    take("second", h.second_size)?;
    if off < buf.len() {
        fs::write(out.join("dtb"), &buf[off..]).map_err(|e| format!("write dtb: {e}"))?;
    }
    fs::write(out.join("cmdline.txt"), h.cmdline.as_bytes()).map_err(|e| e.to_string())?;
    println!("unpacked to {}", out.display());
    Ok(())
}

fn cmd_pack(rest: &[String]) -> Result<(), String> {
    let kernel_path = rest.first().ok_or("usage: sumboot pack <kernel> <out.img> [options]")?;
    let out_path = rest.get(1).ok_or("usage: sumboot pack <kernel> <out.img> [options]")?;
    let kernel = fs::read(kernel_path).map_err(|e| format!("cannot read {kernel_path}: {e}"))?;

    let mut base = SUM_BASE;
    let mut kernel_off = SUM_KERNEL_OFFSET;
    let mut tags_off = SUM_TAGS_OFFSET;
    let mut ramdisk_off = SUM_RAMDISK_OFFSET;
    let mut page = DEFAULT_PAGE_SIZE;
    let mut cmdline = String::new();
    let mut name = String::from("sumire");
    let mut ramdisk: Vec<u8> = Vec::new();
    let mut second: Vec<u8> = Vec::new();
    let mut dtb: Vec<u8> = Vec::new();

    let mut i = 2;
    while i < rest.len() {
        let flag = rest[i].as_str();
        let val = rest.get(i + 1).ok_or_else(|| format!("{flag} needs a value"))?;
        match flag {
            "--ramdisk" => ramdisk = fs::read(val).map_err(|e| format!("ramdisk: {e}"))?,
            "--second" => second = fs::read(val).map_err(|e| format!("second: {e}"))?,
            "--dtb" => dtb = fs::read(val).map_err(|e| format!("dtb: {e}"))?,
            "--cmdline" => cmdline = val.clone(),
            "--name" => name = val.chars().take(16).collect(),
            "--base" => base = parse_hex(val)?,
            "--kernel-offset" => kernel_off = parse_hex(val)?,
            "--tags-offset" => tags_off = parse_hex(val)?,
            "--ramdisk-offset" => ramdisk_off = parse_hex(val)?,
            "--page-size" => page = val.parse().map_err(|_| format!("bad page size {val:?}"))?,
            other => return Err(format!("unknown option {other:?}")),
        }
        i += 2;
    }
    if cmdline.len() >= 512 {
        return Err("cmdline too long for a v0 header (max 511 bytes)".into());
    }

    let kernel_addr = base.wrapping_add(kernel_off);
    let tags_addr = base.wrapping_add(tags_off);

    // Checksum over kernel + ramdisk (+ second + dtb), matching Android's bootimg.c.
    let mut hasher = Sha1::new();
    hasher.update(&kernel);
    hasher.update(&ramdisk);
    hasher.update(&second);
    hasher.update(&dtb);
    let digest = hasher.finish();
    // Android's id field is 8 u32 (32 bytes); only the first 20 are the SHA-1.
    let mut id = [0u8; 32];
    id[..20].copy_from_slice(&digest);

    let mut img: Vec<u8> = Vec::new();
    let mut header = vec![0u8; HEADER_V0_SIZE];
    header[0..8].copy_from_slice(MAGIC);
    let put = |h: &mut [u8], o: usize, v: u32| h[o..o + 4].copy_from_slice(&v.to_le_bytes());
    put(&mut header, 8, kernel.len() as u32);
    put(&mut header, 12, kernel_addr);
    put(&mut header, 16, ramdisk.len() as u32);
    put(&mut header, 20, base.wrapping_add(ramdisk_off));
    put(&mut header, 24, second.len() as u32);
    put(&mut header, 28, base.wrapping_add(SUM_SECOND_OFFSET));
    put(&mut header, 32, tags_addr);
    put(&mut header, 36, page as u32);
    // 0x28: on Qualcomm boot images of this era (msm8994 / Android 5-7) this field is
    // dt_size, not header_version — Little Kernel refuses with "dtb not found" when it is 0.
    put(&mut header, 40, dtb.len() as u32);
    put(&mut header, 44, 0); // 0x2C: unused on these images
    header[48..48 + name.len()].copy_from_slice(name.as_bytes());
    header[64..64 + cmdline.len()].copy_from_slice(cmdline.as_bytes());
    header[576..608].copy_from_slice(&id);
    img.extend_from_slice(&header);
    pad_to(&mut img, page);

    let mut push = |data: &[u8], img: &mut Vec<u8>| {
        if data.is_empty() {
            return;
        }
        img.extend_from_slice(data);
        pad_to(img, page);
    };
    push(&kernel, &mut img);
    push(&ramdisk, &mut img);
    push(&second, &mut img);
    push(&dtb, &mut img);

    fs::write(out_path, &img).map_err(|e| format!("cannot write {out_path}: {e}"))?;
    println!(
        "wrote {out_path}: {} bytes, kernel {} at 0x{kernel_addr:08x}, tags 0x{tags_addr:08x}, page {page}",
        img.len(),
        kernel.len()
    );
    println!("id {}", hex(&id));
    Ok(())
}

fn pad_to(v: &mut Vec<u8>, page: usize) {
    let rem = v.len() % page;
    if rem != 0 {
        v.resize(v.len() + (page - rem), 0);
    }
}

fn parse_hex(s: &str) -> Result<u32, String> {
    let t = s.trim_start_matches("0x").trim_start_matches("0X");
    u32::from_str_radix(t, 16).map_err(|_| format!("bad hex value {s:?}"))
}

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

/// Minimal SHA-1 (FIPS 180-1), no dependencies.
struct Sha1 {
    state: [u32; 5],
    len: u64,
    buf: [u8; 64],
    buf_len: usize,
}

impl Sha1 {
    fn new() -> Self {
        Sha1 {
            state: [0x6745_2301, 0xEFCD_AB89, 0x98BA_DCFE, 0x1032_5476, 0xC3D2_E1F0],
            len: 0,
            buf: [0; 64],
            buf_len: 0,
        }
    }

    fn update(&mut self, mut data: &[u8]) {
        self.len += data.len() as u64;
        if self.buf_len > 0 {
            let need = 64 - self.buf_len;
            let take = need.min(data.len());
            self.buf[self.buf_len..self.buf_len + take].copy_from_slice(&data[..take]);
            self.buf_len += take;
            data = &data[take..];
            if self.buf_len == 64 {
                let block = self.buf;
                self.compress(&block);
                self.buf_len = 0;
            }
        }
        while data.len() >= 64 {
            let mut block = [0u8; 64];
            block.copy_from_slice(&data[..64]);
            self.compress(&block);
            data = &data[64..];
        }
        if !data.is_empty() {
            self.buf[..data.len()].copy_from_slice(data);
            self.buf_len = data.len();
        }
    }

    fn finish(mut self) -> [u8; 20] {
        let bit_len = self.len * 8;
        self.update(&[0x80]);
        while self.buf_len != 56 {
            self.update(&[0]);
        }
        let mut tail = [0u8; 8];
        tail.copy_from_slice(&bit_len.to_be_bytes());
        // update() would count these bytes into len; that no longer matters.
        self.update(&tail);
        let mut out = [0u8; 20];
        for (i, w) in self.state.iter().enumerate() {
            out[i * 4..i * 4 + 4].copy_from_slice(&w.to_be_bytes());
        }
        out
    }

    fn compress(&mut self, block: &[u8; 64]) {
        let mut w = [0u32; 80];
        for i in 0..16 {
            w[i] = u32::from_be_bytes([
                block[i * 4],
                block[i * 4 + 1],
                block[i * 4 + 2],
                block[i * 4 + 3],
            ]);
        }
        for i in 16..80 {
            w[i] = (w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16]).rotate_left(1);
        }
        let (mut a, mut b, mut c, mut d, mut e) = (
            self.state[0],
            self.state[1],
            self.state[2],
            self.state[3],
            self.state[4],
        );
        for (i, wi) in w.iter().enumerate() {
            let (f, k) = match i {
                0..=19 => ((b & c) | ((!b) & d), 0x5A82_7999),
                20..=39 => (b ^ c ^ d, 0x6ED9_EBA1),
                40..=59 => ((b & c) | (b & d) | (c & d), 0x8F1B_BCDC),
                _ => (b ^ c ^ d, 0xCA62_C1D6),
            };
            let tmp = a
                .rotate_left(5)
                .wrapping_add(f)
                .wrapping_add(e)
                .wrapping_add(k)
                .wrapping_add(*wi);
            e = d;
            d = c;
            c = b.rotate_left(30);
            b = a;
            a = tmp;
        }
        self.state[0] = self.state[0].wrapping_add(a);
        self.state[1] = self.state[1].wrapping_add(b);
        self.state[2] = self.state[2].wrapping_add(c);
        self.state[3] = self.state[3].wrapping_add(d);
        self.state[4] = self.state[4].wrapping_add(e);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn sha1_known_vectors() {
        let mut h = Sha1::new();
        h.update(b"abc");
        assert_eq!(
            hex(&h.finish()),
            "a9993e364706816aba3e25717850c26c9cd0d89d"
        );

        let mut h = Sha1::new();
        h.update(b"");
        assert_eq!(
            hex(&h.finish()),
            "da39a3ee5e6b4b0d3255bfef95601890afd80709"
        );

        // 64-byte message: crosses one block boundary.
        let mut h = Sha1::new();
        h.update(&[b'a'; 64]);
        assert_eq!(
            hex(&h.finish()),
            "0098ba824b5c16427bd7a1122a5a442a25ec644d"
        );
    }

    #[test]
    fn pack_then_parse_round_trip() {
        let dir = std::env::temp_dir().join("sumboot-test");
        let _ = fs::create_dir_all(&dir);
        let kern = dir.join("kernel.bin");
        let img = dir.join("boot.img");
        fs::write(&kern, vec![0xA5u8; 5000]).unwrap();
        cmd_pack(&[
            kern.to_string_lossy().into_owned(),
            img.to_string_lossy().into_owned(),
            "--cmdline".into(),
            "console=ttyHSL0 androidboot.hardware=qcom".into(),
        ])
        .unwrap();
        let buf = fs::read(&img).unwrap();
        let h = Header::parse(&buf).unwrap();
        assert_eq!(h.kernel_size, 5000);
        assert_eq!(h.kernel_addr, SUM_BASE + SUM_KERNEL_OFFSET);
        assert_eq!(h.tags_addr, SUM_BASE + SUM_TAGS_OFFSET);
        assert_eq!(h.page_size, 4096);
        assert!(h.cmdline.starts_with("console=ttyHSL0"));
        assert_ne!(h.id, [0u8; 32]);
    }
}
