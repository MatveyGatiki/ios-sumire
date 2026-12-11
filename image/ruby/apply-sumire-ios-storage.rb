root = ARGV.fetch(0)
emmc_path = File.join(root, 'bsd/dev/op2_emmc.c')
hfs_path = File.join(root, 'bsd/op2_hfs/core/hfs_vnops.c')
emmc = File.read(emmc_path)
hfs = File.read(hfs_path)
if emmc.include?('Sumire eMMC: cache size KiB=') && hfs.include?('Sumire HFS auth cnid=')
  if hfs.sub!('mode=%o mountflags=%x', 'mode=%o mountflags=%llx')
    File.write(hfs_path, hfs)
  end
  exit
end

def replace_once(source, anchor, replacement)
  abort "Missing or ambiguous anchor: #{anchor.lines.first}" unless source.scan(anchor).length == 1
  source.sub!(anchor) { replacement }
end

read_start = emmc.index('static int sdhc_read_single_block(uint32_t lba, uint8_t *buf)')
read_end = read_start && emmc.index("\n/*\n * Multi-block PIO read", read_start)
abort 'Single-block PIO reader missing' unless read_end
reader = emmc[read_start...read_end]
replace_once(reader, 'sdhc_read_single_block(uint32_t lba, uint8_t *buf)',
             'sdhc_read_pio_block(uint16_t opcode, uint32_t argument, uint8_t *buf)')
replace_once(reader, 'sdhc_wr32(SDHCI_ARGUMENT, lba);', 'sdhc_wr32(SDHCI_ARGUMENT, argument);')
replace_once(reader, '(17 << 8) | cmd_flags', '(opcode << 8) | cmd_flags')
emmc[read_start...read_end] = reader + <<~'C'

  static int sdhc_read_single_block(uint32_t lba, uint8_t *buf)
  {
  	return sdhc_read_pio_block(17, lba, buf);
  }

  #if defined(ARM64_BOARD_SUMIRE)
  /* Called under op2_emmc_lock, after all preceding synchronous writes. */
  static int op2_emmc_flush_cache(void)
  {
  	enum { EXT_CSD_CACHE_CTRL = 33, EXT_CSD_FLUSH_CACHE = 32, EXT_CSD_CACHE_SIZE = 249 };
  	const uint16_t r1 = SDHCI_CMD_INDEX_CHECK | SDHCI_CMD_CRC_CHECK | SDHCI_CMD_RESP_SHORT;
  	const uint32_t error_mask = 0xfdffa080u;
  	const uint32_t ready_for_data = 1u << 8;
  	static int cache_enabled = -1;
  	uint32_t status;

  	if (op2_emmc_dat0_wait() != 0)
  		return ETIMEDOUT;
  	if (cache_enabled < 0) {
  		uint32_t words[128];
  		const uint8_t *ext_csd = (const uint8_t *)words;
  		if (sdhc_read_pio_block(8, 0, (uint8_t *)words) != 0)
  			return EIO;
  		uint32_t cache_size = (uint32_t)ext_csd[EXT_CSD_CACHE_SIZE] |
  		    (uint32_t)ext_csd[EXT_CSD_CACHE_SIZE + 1] << 8 |
  		    (uint32_t)ext_csd[EXT_CSD_CACHE_SIZE + 2] << 16 |
  		    (uint32_t)ext_csd[EXT_CSD_CACHE_SIZE + 3] << 24;
  		cache_enabled = cache_size != 0 && (ext_csd[EXT_CSD_CACHE_CTRL] & 1);
  		printf("Sumire eMMC: cache size KiB=%u enabled=%d\n", cache_size, cache_enabled);
  	}
  	if (cache_enabled) {
  		const uint32_t argument = (3u << 24) | (EXT_CSD_FLUSH_CACHE << 16) | (1u << 8);
  		if (sdhc_send_cmd(6, argument, (r1 & ~3u) | SDHCI_CMD_RESP_SHORT_BUSY, &status) != 0 ||
  		    (status & error_mask) != 0)
  			return EIO;
  		if (op2_emmc_dat0_wait() != 0)
  			return ETIMEDOUT;
  	}
  	if (sdhc_send_cmd(13, 0x00010000, r1, &status) != 0 ||
  	    (status & error_mask) != 0 ||
  	    (status & ready_for_data) == 0 || ((status >> 9) & 0xf) != 4)
  		return EIO;
  	return 0;
  }
  #endif
C
ioctl_anchor = "\tcase DKIOCGETBLOCKSIZE:\n"
replace_once(emmc, ioctl_anchor, <<~'C' + ioctl_anchor)
  #if defined(ARM64_BOARD_SUMIRE)
  	case DKIOCSYNCHRONIZE:
  	case DKIOCSYNCHRONIZECACHE: {
  		if (!op2_emmc_lock)
  			return ENXIO;
  		lck_mtx_lock(op2_emmc_lock);
  		int error = op2_emmc_flush_cache();
  		lck_mtx_unlock(op2_emmc_lock);
  		return error;
  	}
  #endif
C

auth_anchor = "\t\tvap->va_supported |= VNODE_ATTR_AUTH & ~VNODE_ATTR_va_acl;\n"
replace_once(hfs, auth_anchor, auth_anchor + <<~'C')
  #if defined(ARM64_BOARD_SUMIRE)
  		if (vnode_isdir(vp) && (cp->c_cnid == 57 || cp->c_cnid == 59 || cp->c_cnid == 62) &&
  		    strcmp((const char *)VTOHFS(vp)->vcbVN, "SumireVar") == 0) {
  			static unsigned seen;
  			const unsigned bit = 1u << (cp->c_cnid - 57);
  			if (!(__sync_fetch_and_or(&seen, bit) & bit)) {
  				printf("Sumire HFS auth cnid=%u uid=%u gid=%u mode=%o mountflags=%llx\n",
  				    cp->c_cnid, vap->va_uid, vap->va_gid, vap->va_mode,
  				    vfs_flags(vnode_mount(vp)));
  			}
  		}
  #endif
C
File.write(emmc_path, emmc)
File.write(hfs_path, hfs)
