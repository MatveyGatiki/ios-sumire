path = File.join(ARGV.fetch(0), 'bsd/op2_hfs/core/hfs_vnops.c')
source = File.read(path)
exit if source.include?('Sumire HFS owner cnid=')

anchor = <<~'C'.lines.map { |line| "\t#{line}" }.join
  if (((nuid != (uid_t)VNOVAL) || (ngid != (gid_t)VNOVAL)) &&
      ((error = hfs_chown(vp, nuid, ngid, cred, p)) != 0))
  	goto out;
C
abort 'HFS ownership update anchor missing or ambiguous' unless source.scan(anchor).length == 1

before = <<~'C'
  #if defined(ARM64_BOARD_SUMIRE)
  	uid_t old_uid = cp->c_uid;
  	gid_t old_gid = cp->c_gid;
  #endif
C
after = <<~'C'
  #if defined(ARM64_BOARD_SUMIRE)
  	/* Catalog IDs for /mobile, /mobile/Library and its Caches on SumireVar. */
  	if ((old_uid != cp->c_uid || old_gid != cp->c_gid) && vnode_isdir(vp) &&
  	    (cp->c_cnid == 57 || cp->c_cnid == 59 || cp->c_cnid == 62) &&
  	    strcmp((const char *)hfsmp->vcbVN, "SumireVar") == 0) {
  		static unsigned owner_trace_count;
  		if (__sync_fetch_and_add(&owner_trace_count, 1) < 64) {
  			char name[32];
  			proc_selfname(name, sizeof(name));
  			printf("Sumire HFS owner cnid=%u %s[%d] %u:%u -> %u:%u\n",
  			    cp->c_cnid, name, proc_selfpid(), old_uid, old_gid, cp->c_uid, cp->c_gid);
  		}
  	}
  #endif
C
source.sub!(anchor) { before + anchor + after }
source.sub!("#include <sys/param.h>\n", "#include <sys/param.h>\n#if defined(ARM64_BOARD_SUMIRE)\n#include <sys/proc.h>\n#endif\n")
File.write(path, source)
