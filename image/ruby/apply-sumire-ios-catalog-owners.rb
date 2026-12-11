root = ARGV.fetch(0)
emmc_path = File.join(root, 'bsd/dev/op2_emmc.c')
catalog_path = File.join(root, 'bsd/op2_hfs/core/hfs_catalog.c')
emmc = File.read(emmc_path)
catalog = File.read(catalog_path)
prototype = "bool op2_emmc_is_sumire_var(dev_t dev);\n"
definition = "bool\nop2_emmc_is_sumire_var(dev_t dev)\n"
if emmc.include?(definition) && catalog.include?('op2_emmc_is_sumire_var(hfsmp->hfs_raw_dev)')
  File.write(emmc_path, emmc.sub(definition, prototype + "\n" + definition)) unless emmc.include?(prototype)
  exit
end

device_anchor = 'static int op2_emmc_ioctl(dev_t dev, u_long cmd, caddr_t data, __unused int flag,'
abort 'eMMC ioctl anchor missing or ambiguous' unless emmc.scan(device_anchor).length == 1
emmc.sub!(device_anchor) { <<~'C' + device_anchor }
  #if defined(ARM64_BOARD_SUMIRE)
  bool op2_emmc_is_sumire_var(dev_t dev);

  bool
  op2_emmc_is_sumire_var(dev_t dev)
  {
  	return sumire_var_ready && dev == makedev(op2_emmc.bmajor, 1);
  }
  #endif

C

anchor = "\t\tattrp->ca_uid = (bsd->ownerID == 501) ? 0 : bsd->ownerID;\n" \
         "\t\tattrp->ca_gid = (bsd->groupID == 501) ? 0 : bsd->groupID;\n"
abort 'Catalog owner translation missing or ambiguous' unless catalog.scan(anchor).length == 1
catalog.sub!(anchor) { <<~'C' }
  		bool remap_mobile_id = true;
  #if defined(ARM64_BOARD_SUMIRE)
  		/* /var is an iOS volume where 501 is the real mobile account. */
  		extern bool op2_emmc_is_sumire_var(dev_t dev);
  		remap_mobile_id = !op2_emmc_is_sumire_var(hfsmp->hfs_raw_dev);
  #endif
  		attrp->ca_uid = (remap_mobile_id && bsd->ownerID == 501) ? 0 : bsd->ownerID;
  		attrp->ca_gid = (remap_mobile_id && bsd->groupID == 501) ? 0 : bsd->groupID;
C
File.write(emmc_path, emmc)
File.write(catalog_path, catalog)
