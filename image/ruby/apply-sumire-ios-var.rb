root = ARGV.fetch(0)
file = File.join(root, 'bsd/dev/op2_emmc.c')
backup = file + '.before-sumire-var'
File.write(backup, File.read(file)) unless File.exist?(backup)
source = File.read(backup)

def replace(source, old, new)
  abort "Patch anchor mismatch: #{old.lines.first}" unless source.scan(old).length == 1
  source.sub(old) { new }
end

anchor = 'static int op2_emmc_writable = 0;'
source = replace(source, anchor, anchor + "\n\n" + <<~'C')
  /* Keep the data volume outside the 6 GiB system image in userdata. */
  #define SUMIRE_VAR_START_BLOCK (8ULL * 1024 * 1024 * 1024 / EMMC_SECTOR_SIZE)
  #define SUMIRE_VAR_BLOCKS (512ULL * 1024 * 1024 / EMMC_SECTOR_SIZE)
  static bool sumire_var_ready;

  static bool
  op2_emmc_device_writable(dev_t dev)
  {
  	return minor(dev) == 1 ? sumire_var_ready : op2_emmc_writable != 0;
  }

  static uint64_t
  op2_emmc_device_blocks(dev_t dev)
  {
  	return minor(dev) == 1 ? SUMIRE_VAR_BLOCKS : op2_emmc.nblocks;
  }
C
source = replace(source, 'op2_emmc_open(__unused dev_t dev,', 'op2_emmc_open(dev_t dev,')
source = replace(source, "if (!op2_emmc.ready) {\n\t\treturn ENXIO;\n\t}\n\tif ((flags & FWRITE) && !op2_emmc_writable)",
  "if (!op2_emmc.ready || (minor(dev) == 1 && !sumire_var_ready)) {\n\t\treturn ENXIO;\n\t}\n\tif ((flags & FWRITE) && !op2_emmc_device_writable(dev))")
source = replace(source, "\tuint64_t off = (uint64_t)buf_blkno(bp) * op2_emmc.secsize;",
  "\tdev_t dev = buf_device(bp);\n\tuint64_t off = (uint64_t)buf_blkno(bp) * op2_emmc.secsize;")
source = replace(source, "\tuint64_t part_bytes = op2_emmc.nblocks * op2_emmc.secsize;\n\n\tbuf_setresid(bp, count);",
  "\tuint64_t part_bytes = op2_emmc_device_blocks(dev) * op2_emmc.secsize;\n\tuint64_t first_block = op2_emmc.first_block;\n\n\tbuf_setresid(bp, count);\n\tif (minor(dev) == 1) {\n\t\tif (!sumire_var_ready) {\n\t\t\terror = ENXIO;\n\t\t\tgoto done;\n\t\t}\n\t\tfirst_block += SUMIRE_VAR_START_BLOCK;\n\t}")
source = replace(source, "\t\tif (!op2_emmc_writable) {", "\t\tif (!op2_emmc_device_writable(dev)) {")
source = replace(source, 'uint64_t lba = op2_emmc.first_block + ((off + done_bytes)', 'uint64_t lba = first_block + ((off + done_bytes)')
source = replace(source, 'op2_emmc_ioctl(__unused dev_t dev,', 'op2_emmc_ioctl(dev_t dev,')
source = replace(source, '*o = op2_emmc.nblocks;', '*o = op2_emmc_device_blocks(dev);')
source = replace(source, '*f = op2_emmc_writable ? 1 : 0;', '*f = op2_emmc_device_writable(dev) ? 1 : 0;')
source = replace(source, '*o = op2_emmc_writable ? 2048 : 0;', '*o = op2_emmc_device_writable(dev) ? 2048 : 0;')
source = replace(source, 'op2_emmc_psize(__unused dev_t dev)', 'op2_emmc_psize(dev_t dev)')
source = replace(source, 'MIN(op2_emmc.nblocks, INT_MAX)', 'MIN(op2_emmc_device_blocks(dev), INT_MAX)')
source = replace(source, "\tif (!op2_emmc_writable) {", "\tif (!op2_emmc_device_writable(dev)) {")

anchor = "static int op2_emmc_init(void)"
source = replace(source, anchor, <<~'C' + "\n" + anchor)
  #if defined(ARM64_BOARD_SUMIRE)
  static void
  sumire_emmc_probe_var(const char *partition)
  {
  	int enabled = 0;
  	PE_parse_boot_argn("sumire_var", &enabled, sizeof(enabled));
  	if (!enabled || strcmp(partition, "userdata") != 0 || op2_emmc_writable) {
  		return;
  	}
  	if (op2_emmc.nblocks < SUMIRE_VAR_START_BLOCK + SUMIRE_VAR_BLOCKS ||
  	    op2_emmc.first_block > UINT32_MAX - SUMIRE_VAR_START_BLOCK - SUMIRE_VAR_BLOCKS) {
  		printf("Sumire var: userdata is too small or outside controller address space\n");
  		return;
  	}
  	uint32_t header_lba = (uint32_t)(op2_emmc.first_block + SUMIRE_VAR_START_BLOCK + 2);
  	if (op2_emmc_read_retry(header_lba, op2_sector_buf) != 0) {
  		printf("Sumire var: cannot read volume header\n");
  		return;
  	}
  	const uint8_t *header = op2_sector_buf;
  	uint32_t block_size = ((uint32_t)header[40] << 24) | ((uint32_t)header[41] << 16) |
  	    ((uint32_t)header[42] << 8) | header[43];
  	uint32_t block_count = ((uint32_t)header[44] << 24) | ((uint32_t)header[45] << 16) |
  	    ((uint32_t)header[46] << 8) | header[47];
  	if (header[0] != 'H' || (header[1] != '+' && header[1] != 'X') ||
  	    block_size < EMMC_SECTOR_SIZE || (block_size & (block_size - 1)) != 0 ||
  	    (uint64_t)block_size * block_count != SUMIRE_VAR_BLOCKS * EMMC_SECTOR_SIZE) {
  		printf("Sumire var: expected 512 MiB HFS volume at userdata + 8 GiB\n");
  		return;
  	}
  	sumire_var_ready = true;
  	op2_emmc.nblocks = SUMIRE_VAR_START_BLOCK;
  	printf("Sumire var: /dev/disk0s2 read-write at userdata + 8 GiB (512 MiB)\n");
  }
  #endif
C
source = replace(source, "\t\terror = op2_emmc_find_partition(want);\n\t}", <<~'C'.rstrip.gsub(/^((?!#).)/, "\t\\1"))
  	error = op2_emmc_find_partition(want);
  #if defined(ARM64_BOARD_SUMIRE)
  	if (error == 0) {
  		sumire_emmc_probe_var(want);
  	}
  #endif
  }
C
old = [
  "\tdevfs_make_node(op2_emmc.bdev, DEVFS_BLOCK, UID_ROOT, GID_OPERATOR, 0640, \"disk0s2\");",
  "\tdevfs_make_node(makedev(op2_emmc.cmajor, 0), DEVFS_CHAR, UID_ROOT, GID_OPERATOR, 0640, \"rdisk0s2\");"
].join("\n")
source = replace(source, old, <<~'C'.rstrip.gsub(/^((?!#).)/, "\t\\1"))
  #if defined(ARM64_BOARD_SUMIRE)
  if (sumire_var_ready) {
  	devfs_make_node(makedev(op2_emmc.bmajor, 1), DEVFS_BLOCK, UID_ROOT, GID_OPERATOR, 0640, "disk0s2");
  	devfs_make_node(makedev(op2_emmc.cmajor, 1), DEVFS_CHAR, UID_ROOT, GID_OPERATOR, 0640, "rdisk0s2");
  }
  #else
  devfs_make_node(op2_emmc.bdev, DEVFS_BLOCK, UID_ROOT, GID_OPERATOR, 0640, "disk0s2");
  devfs_make_node(makedev(op2_emmc.cmajor, 0), DEVFS_CHAR, UID_ROOT, GID_OPERATOR, 0640, "rdisk0s2");
  #endif
C
File.write(file, source)
