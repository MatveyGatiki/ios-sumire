path = File.join(ARGV.fetch(0), 'bsd/vfs/vfs_syscalls.c')
source = File.read(path)
exit if source.include?('Sumire profiled rename begin')
entry = "rename(__unused proc_t p, struct rename_args *uap, __unused int32_t *retval)\n{\n"
abort 'rename entry missing or ambiguous' unless source.scan(entry).length == 1
source.sub!(entry) { entry + <<~'C' }
  #if defined(ARM64_BOARD_SUMIRE)
  	extern int sumire_service_trace;
  	static unsigned events;
  	if (sumire_service_trace && strcmp(p->p_comm, "profiled") == 0 &&
  	    __sync_fetch_and_add(&events, 1) < 256) {
  		char from[256], to[256];
  		int from_error = copyinstr(uap->from, from, sizeof(from), NULL);
  		int to_error = copyinstr(uap->to, to, sizeof(to), NULL);
  		unsigned long long tid = thread_tid(current_thread());
  		printf("Sumire profiled rename begin tid=%llu from=%s to=%s\n", tid,
  		    from_error ? "<unavailable>" : from, to_error ? "<unavailable>" : to);
  		uint64_t start = mach_absolute_time();
  		int error = renameat_internal(vfs_context_current(), AT_FDCWD, uap->from,
  		    AT_FDCWD, uap->to, UIO_USERSPACE, 0);
  		uint64_t elapsed_ns;
  		absolutetime_to_nanoseconds(mach_absolute_time() - start, &elapsed_ns);
  		printf("Sumire profiled rename end tid=%llu error=%d elapsed_ns=%llu\n",
  		    tid, error, (unsigned long long)elapsed_ns);
  		return error;
  	}
  #endif
C
source.sub!("#include <sys/proc_internal.h>\n", "#include <sys/proc_internal.h>\n#include <kern/clock.h>\n") unless source.include?('#include <kern/clock.h>')
File.write(path, source)
