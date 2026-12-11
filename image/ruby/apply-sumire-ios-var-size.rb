path = File.join(ARGV.fetch(0), 'bsd/dev/op2_emmc.c')
source = File.read(path)
old_bound = 'op2_emmc.first_block > UINT32_MAX - SUMIRE_VAR_START_BLOCK - SUMIRE_VAR_BLOCKS'
new_bound = 'op2_emmc.first_block > UINT32_MAX - SUMIRE_VAR_START_BLOCK - SUMIRE_VAR_MIN_BYTES / EMMC_SECTOR_SIZE'
if source.include?('sumire_var_blocks = volume_bytes')
  File.write(path, source.sub(old_bound, new_bound)) if source.include?(old_bound)
  exit
end

def replace_once(source, anchor, replacement)
  abort "Missing or ambiguous anchor: #{anchor.lines.first}" unless source.scan(anchor).length == 1
  source.sub!(anchor) { replacement }
end

replace_once(source, '#define SUMIRE_VAR_BLOCKS (512ULL * 1024 * 1024 / EMMC_SECTOR_SIZE)', <<~'C'.rstrip)
  #define SUMIRE_VAR_MIN_BYTES (512ULL * 1024 * 1024)
  #define SUMIRE_VAR_MAX_BYTES (2ULL * 1024 * 1024 * 1024)
  static uint64_t sumire_var_blocks;
C
replace_once(source, 'minor(dev) == 1 ? SUMIRE_VAR_BLOCKS : op2_emmc.nblocks',
             'minor(dev) == 1 ? sumire_var_blocks : op2_emmc.nblocks')
replace_once(source, 'SUMIRE_VAR_START_BLOCK + SUMIRE_VAR_BLOCKS ||',
             'SUMIRE_VAR_START_BLOCK + SUMIRE_VAR_MIN_BYTES / EMMC_SECTOR_SIZE ||')
replace_once(source, old_bound, new_bound)
replace_once(source, "\tif (header[0] != 'H'", "\tconst uint64_t volume_bytes = (uint64_t)block_size * block_count;\n\tif (header[0] != 'H'")
replace_once(source, "\t    (uint64_t)block_size * block_count != SUMIRE_VAR_BLOCKS * EMMC_SECTOR_SIZE) {\n" \
                     "\t\tprintf(\"Sumire var: expected 512 MiB HFS volume at userdata + 8 GiB\\n\");",
  <<~'C'.rstrip)
  	    (volume_bytes != SUMIRE_VAR_MIN_BYTES && volume_bytes != SUMIRE_VAR_MAX_BYTES) ||
  	    volume_bytes / EMMC_SECTOR_SIZE > op2_emmc.nblocks - SUMIRE_VAR_START_BLOCK ||
  	    op2_emmc.first_block + SUMIRE_VAR_START_BLOCK + volume_bytes / EMMC_SECTOR_SIZE - 1 > UINT32_MAX) {
  		printf("Sumire var: unsupported HFS geometry at userdata + 8 GiB\n");
C
replace_once(source, "\tsumire_var_ready = true;", "\tsumire_var_blocks = volume_bytes / EMMC_SECTOR_SIZE;\n\tsumire_var_ready = true;")
replace_once(source, 'printf("Sumire var: /dev/disk0s2 read-write at userdata + 8 GiB (512 MiB)\n");',
             'printf("Sumire var: /dev/disk0s2 read-write at userdata + 8 GiB (%llu MiB)\n", (unsigned long long)(volume_bytes >> 20));')
File.write(path, source)
