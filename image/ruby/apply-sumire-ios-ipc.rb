root = ARGV.fetch(0)

def patch(root, path, replacements)
  file = File.join(root, path)
  source = File.read(file)
  replacements.each do |old, new|
    next if source.include?(new)
    abort "Unexpected source in #{path}: #{old.lines.first}" unless source.scan(old).length == 1
    source = source.sub(old) { new }
  end
  File.write(file, source)
end

patch(root, 'bsd/dev/op2_emmc.c', [
  ["\nvoid sumire_stack_start(void);", "\nvoid sumire_stack_start(void);\nint sumire_service_trace;"],
  ["\tint enabled = 0;\n\tthread_t thread;", "\tint enabled = 0;\n\tthread_t thread;\n\tPE_parse_boot_argn(\"sumire_ipc\", &sumire_service_trace, sizeof(sumire_service_trace));"]
])

patch(root, 'bsd/kern/kern_sig.c', [
  ["\t\texit_with_reason(p, W_EXITCODE(0, signum), (int *)NULL, TRUE, TRUE, 0, ut_exit_reason);", <<~'C'.rstrip]
  #if defined(ARM64_BOARD_SUMIRE)
  		extern int sumire_service_trace;
  		extern void sumire_stack_task(task_t task, const char *name, int pid);
  		if (sumire_service_trace && (signum & ~WCOREFLAG) == SIGABRT &&
  		    strcmp(p->p_comm, "securityd") == 0) {
  			printf("Sumire securityd abort pid=%d\n", p->p_pid);
  			sumire_stack_task(current_task(), "securityd", p->p_pid);
  		}
  #endif
  		exit_with_reason(p, W_EXITCODE(0, signum), (int *)NULL, TRUE, TRUE, 0, ut_exit_reason);
  C
])

patch(root, 'osfmk/ipc/mach_msg.c', [
  ['#include <sys/kdebug.h>', "#include <sys/kdebug.h>\n#if defined(ARM64_BOARD_SUMIRE)\nvoid proc_selfname(char *, int);\nvoid proc_name(int, char *, int);\nint proc_selfpid(void);\nextern int sumire_service_trace;\n#endif"],
  ["\t\tmr = ipc_kmsg_send(kmsg, option, msg_timeout);", <<~'C'.rstrip]
  #if defined(ARM64_BOARD_SUMIRE)
  		if (sumire_service_trace && (option & MACH_RCV_MSG)) {
  			char sender[32];
  			proc_selfname(sender, sizeof(sender));
  			if (strcmp(sender, "profiled") == 0 || strcmp(sender, "SpringBoard") == 0) {
  				static unsigned trace_count;
  				unsigned ticket = __sync_fetch_and_add(&trace_count, 1);
  				ipc_port_t dest = kmsg->ikm_header->msgh_remote_port;
  				if (ticket < 512 && IP_VALID(dest)) {
  					int receiver_pid = -1;
  					ip_lock(dest);
  					if (ip_active(dest) && dest->ip_receiver_name != MACH_PORT_NULL &&
  					    dest->ip_receiver != IPC_SPACE_NULL) {
  						receiver_pid = task_pid(dest->ip_receiver->is_task);
  					}
  					ip_unlock(dest);
  					char receiver[32] = "?";
  					if (receiver_pid > 0)
  						proc_name(receiver_pid, receiver, sizeof(receiver));
  					printf("Sumire IPC %s[%d] -> %s[%d] id=%d\n",
  					    sender, proc_selfpid(), receiver, receiver_pid, kmsg->ikm_header->msgh_id);
  				}
  			}
  		}
  #endif
  		mr = ipc_kmsg_send(kmsg, option, msg_timeout);
  C
])
