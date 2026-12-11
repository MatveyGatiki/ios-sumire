# Apply to the split IPC tracer. Mach port names are scoped to the owning task.
path = File.join(ARGV.fetch(0), 'osfmk/ipc/mach_msg.c')
source = File.read(path)
exit if source.include?('Sumire IPC handoff pid=')

start = source.index("\n\t\tif (sumire_service_trace) {")
finish = start && source.index("\n\t\tmr = ipc_kmsg_send(kmsg, option, msg_timeout);", start)
abort 'Split IPC send hook missing' unless start && finish
abort 'Unexpected send hook' unless source[start...finish].include?('Sumire IPC send tid=')
source[start...finish] = "\n" + <<~'C'.rstrip
  	if (sumire_service_trace) {
  		char sender[32];
  		proc_selfname(sender, sizeof(sender));
  		int sender_pid = proc_selfpid();
  		bool watched_sender = strcmp(sender, "SpringBoard") == 0 ||
  		    strcmp(sender, "profiled") == 0;
  		mach_msg_header_t *header = kmsg->ikm_header;
  		ipc_port_t dest = header->msgh_remote_port;
  		ipc_port_t reply = header->msgh_local_port;
  		mach_port_name_t dest_name = MACH_PORT_NULL, reply_name = MACH_PORT_NULL;
  		int receiver_pid = -1, reply_pid = -1;
  		char receiver[32] = "?";
  		if (IP_VALID(dest)) {
  			ip_lock(dest);
  			if (ip_active(dest) && dest->ip_receiver_name != MACH_PORT_NULL &&
  			    dest->ip_receiver != IPC_SPACE_NULL) {
  				dest_name = dest->ip_receiver_name;
  				receiver_pid = task_pid(dest->ip_receiver->is_task);
  			}
  			ip_unlock(dest);
  		}
  		if (receiver_pid > 0)
  			proc_name(receiver_pid, receiver, sizeof(receiver));
  		bool watched_receiver = strcmp(receiver, "SpringBoard") == 0 ||
  		    strcmp(receiver, "profiled") == 0;
  		if (watched_sender && IP_VALID(reply)) {
  			ip_lock(reply);
  			if (ip_active(reply) && reply->ip_receiver_name != MACH_PORT_NULL &&
  			    reply->ip_receiver != IPC_SPACE_NULL) {
  				reply_name = reply->ip_receiver_name;
  				reply_pid = task_pid(reply->ip_receiver->is_task);
  			}
  			ip_unlock(reply);
  		}
  		if ((watched_sender && reply_name != MACH_PORT_NULL && reply_pid == sender_pid) ||
  		    (watched_receiver && header->msgh_local_port == MACH_PORT_NULL)) {
  			static unsigned count;
  			if (__sync_fetch_and_add(&count, 1) < 1024) {
  				printf("Sumire IPC handoff pid=%d comm=%s tid=%llu peer=%d/%s "
  				    "dst=%x reply=%d:%x id=%d\n",
  				    sender_pid, sender, (unsigned long long)current_thread()->thread_id,
  				    receiver_pid, receiver, (unsigned)dest_name, reply_pid,
  				    (unsigned)reply_name, header->msgh_id);
  			}
  		}
  	}
  #endif
C
# Remove the profiled-only rename probe from this diagnostic build.
vfs_path = File.join(ARGV.fetch(0), 'bsd/vfs/vfs_syscalls.c')
vfs = File.read(vfs_path)
if vfs.include?('Sumire profiled rename begin')
  entry = "rename(__unused proc_t p, struct rename_args *uap, __unused int32_t *retval)\n{\n"
  probe = /#{Regexp.escape(entry)}#if defined\(ARM64_BOARD_SUMIRE\)\n(?:(?!^#endif).)*?Sumire profiled rename begin.*?^#endif\n/m
  abort 'Unexpected rename probe' unless vfs.scan(probe).length == 1
  vfs.sub!(probe) { entry }
  File.write(vfs_path, vfs)
end
File.write(path, source)
