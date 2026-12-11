path = File.join(ARGV.fetch(0), 'bsd/vfs/vfs_syscalls.c')
source = File.read(path)
exit if source.include?('Sumire var owner repair: changed=')

entry = "static int\nmount_common(char *fstypename, vnode_t pvp, vnode_t vp,\n"
abort 'Mount entry missing or ambiguous' unless source.scan(entry).length == 1
source.sub!(entry) { <<~'C' + entry }
  #if defined(ARM64_BOARD_SUMIRE)
  static void
  sumire_var_repair_owners(mount_t mp, vnode_t device)
  {
  	extern bool op2_emmc_is_sumire_var(dev_t dev);
  	int enabled = 0;
  	if (!PE_parse_boot_argn("sumire_repair_owners", &enabled, sizeof(enabled)) || !enabled ||
  	    !device || !op2_emmc_is_sumire_var(vnode_specrdev(device)) ||
  	    (vfs_flags(mp) & (MNT_RDONLY | MNT_IGNORE_OWNERSHIP)) ||
  	    strcmp(mp->mnt_vfsstat.f_fstypename, "hfs") != 0 ||
  	    strcmp(mp->mnt_vfsstat.f_mntonname, "/private/var") != 0)
  		return;

  	static const struct { ino64_t id; ino64_t parent; mode_t mode; } targets[] = {
  		{57, 2, 0711}, {59, 57, 0711}, {62, 59, 0700},
  	};
  	vnode_t nodes[3] = {NULL};
  	bool needs_repair[3] = {false};
  	vfs_context_t ctx = vfs_context_kernel();
  	unsigned changed = 0;
  	int error = 0;
  	for (unsigned i = 0; i < 3; i++) {
  		error = VFS_VGET(mp, targets[i].id, &nodes[i], ctx);
  		if (error)
  			goto done;
  		struct vnode_attr va;
  		VATTR_INIT(&va);
  		VATTR_WANTED(&va, va_parentid);
  		VATTR_WANTED(&va, va_uid);
  		VATTR_WANTED(&va, va_gid);
  		VATTR_WANTED(&va, va_mode);
  		error = vnode_getattr(nodes[i], &va, ctx);
  		if (error)
  			goto done;
  		if (!VATTR_ALL_SUPPORTED(&va) || !vnode_isdir(nodes[i]) ||
  		    va.va_parentid != targets[i].parent || (va.va_mode & 07777) != targets[i].mode ||
  		    !((va.va_uid == 0 && va.va_gid == 0) || (va.va_uid == 501 && va.va_gid == 501))) {
  			error = EINVAL;
  			goto done;
  		}
  		needs_repair[i] = va.va_uid == 0;
  	}

  	for (unsigned i = 0; i < 3; i++) {
  		if (!needs_repair[i])
  			continue;
  		struct vnode_attr va;
  		VATTR_INIT(&va);
  		VATTR_SET(&va, va_uid, 501);
  		VATTR_SET(&va, va_gid, 501);
  		error = vnode_setattr(nodes[i], &va, ctx);
  		if (error || !VATTR_ALL_SUPPORTED(&va)) {
  			if (!error)
  				error = ENOTSUP;
  			break;
  		}
  		changed++;
  	}
  done:
  	for (unsigned i = 0; i < 3; i++) {
  		if (nodes[i])
  			vnode_put(nodes[i]);
  	}
  	int sync_error = changed ? VFS_SYNC(mp, MNT_WAIT, ctx) : 0;
  	printf("Sumire var owner repair: changed=%u error=%d sync=%d\n", changed, error, sync_error);
  }
  #endif

C

notify = "\t\t/* Now that mount is setup, notify the listeners */\n"
abort 'Mount notification anchor missing or ambiguous' unless source.scan(notify).length == 1
source.sub!(notify) { "#if defined(ARM64_BOARD_SUMIRE)\n\t\tsumire_var_repair_owners(mp, device_vnode);\n#endif\n\n" + notify }
File.write(path, source)
