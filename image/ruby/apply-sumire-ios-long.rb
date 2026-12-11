root = ARGV.fetch(0)
def update(root, relative)
  file = File.join(root, relative)
  backup = file + '.before-sumire-long'
  File.write(backup, File.read(file)) unless File.exist?(backup)
  File.write(file, yield(File.read(backup)))
end
def replace(source, original, replacement)
  abort "Patch does not match exactly once: #{original.lines.first}" unless source.scan(original).length == 1
  source.sub(original) { replacement }
end

update(root, 'bsd/dev/op2_emmc.c') do |source|
  anchor = "int op2_emmc_rootdev(dev_t *dev)\n{"
  source = replace(source, anchor, <<~'C' + anchor)
    #if defined(ARM64_BOARD_SUMIRE)
    bool sumire_emmc_readonly_device(dev_t dev);
    bool
    sumire_emmc_readonly_device(dev_t dev)
    {
      return op2_emmc.ready && dev == op2_emmc.bdev && !op2_emmc_writable;
    }
    #endif

  C
  source = replace(source, "static void\nsumire_stack_thread(", "static void __attribute__((noreturn))\nsumire_stack_thread(")
  replace(source, <<~'OLD'.gsub(/^/, "\t"), <<~'NEW'.gsub(/^/, "\t"))
    const int intervals[] = {80, 55, 55, 45};
    for (unsigned i = 0; i < sizeof(intervals) / sizeof(intervals[0]); i++) {
    	(void)tsleep(&channel, PZERO, "sumire-stack", intervals[i] * hz);
  OLD
    for (unsigned i = 0;; i++) {
    	const int interval = i == 0 ? 80 : i < 4 ? 55 : 90;
    	(void)tsleep(&channel, PZERO, "sumire-stack", interval * hz);
  NEW
end

update(root, 'bsd/vfs/vfs_subr.c') do |source|
  replace(source, "\t\tmp->mnt_flag &= ~MNT_RDONLY;", <<~'C'.rstrip.gsub(/^((?!#).)/, "\t\t\\1"))
    #if defined(ARM64_BOARD_SUMIRE)
    extern bool sumire_emmc_readonly_device(dev_t dev);
    if (!sumire_emmc_readonly_device(rootdev))
    #endif
    	mp->mnt_flag &= ~MNT_RDONLY;
  C
end

update(root, 'bsd/vfs/vfs_syscalls.c') do |source|
  replace(source, "\tif (mp->mnt_flag & MNT_ROOTFS) {\n\t\tflags &= ~MNT_RDONLY;\n\t}", <<~'C'.rstrip.gsub(/^((?!#).)/, "\t\\1"))
    if (mp->mnt_flag & MNT_ROOTFS) {
    #if defined(ARM64_BOARD_SUMIRE)
    	extern bool sumire_emmc_readonly_device(dev_t dev);
    	if (sumire_emmc_readonly_device(rootdev))
    		flags |= MNT_RDONLY;
    	else
    #endif
    		flags &= ~MNT_RDONLY;
    }
  C
end
