# Apply after apply-sumire-ios-ipc.rb.
path = File.join(ARGV.fetch(0), 'osfmk/ipc/mach_msg.c')
source = File.read(path)
start = source.index("\n\t\tif (sumire_service_trace && (option & MACH_RCV_MSG)) {")
finish = start && source.index("\n\t\tmr = ipc_kmsg_send(kmsg, option, msg_timeout);", start)
exit if source.include?('Sumire IPC send tid=')
abort 'Original Sumire IPC hook missing' unless start && finish

replacement = <<~'C'.rstrip

		if (sumire_service_trace) {
			char sender[32];
			proc_selfname(sender, sizeof(sender));
			if (strcmp(sender, "profiled") == 0 || strcmp(sender, "SpringBoard") == 0) {
				ipc_port_t dest = kmsg->ikm_header->msgh_remote_port;
				int receiver_pid = -1;
				if (IP_VALID(dest)) {
					ip_lock(dest);
					if (ip_active(dest) && dest->ip_receiver_name != MACH_PORT_NULL &&
					    dest->ip_receiver != IPC_SPACE_NULL) {
						receiver_pid = task_pid(dest->ip_receiver->is_task);
					}
					ip_unlock(dest);
				}
				/* Skip unresolved one-way messages, including kernel-port traffic. */
				if (receiver_pid > 0 || (option & MACH_RCV_MSG)) {
					static unsigned send_count;
					if (__sync_fetch_and_add(&send_count, 1) < 4096) {
						char receiver[32] = "?";
						if (receiver_pid > 0)
							proc_name(receiver_pid, receiver, sizeof(receiver));
						printf("Sumire IPC send tid=%llu %s[%d] -> %s[%d] id=%d combined=%d\n",
						    (unsigned long long)current_thread()->thread_id, sender,
						    proc_selfpid(), receiver, receiver_pid,
						    kmsg->ikm_header->msgh_id, (option & MACH_RCV_MSG) != 0);
					}
				}
			}
		}
  #endif
C
source[start...finish] = "\n" + replacement.delete_prefix("\n")

anchor = "\n\tif (option & MACH_RCV_MSG) {"
index = source.index(anchor, start)
abort 'Mach receive path missing' unless index
source.insert(index, "\n" + <<~'C'.rstrip)
  #if defined(ARM64_BOARD_SUMIRE)
	if (sumire_service_trace && (option & (MACH_SEND_MSG | MACH_RCV_MSG)) == MACH_RCV_MSG) {
		char receiver[32];
		proc_selfname(receiver, sizeof(receiver));
		if (strcmp(receiver, "profiled") == 0 || strcmp(receiver, "SpringBoard") == 0) {
			static unsigned receive_count;
			if (__sync_fetch_and_add(&receive_count, 1) < 4096) {
				printf("Sumire IPC receive tid=%llu %s[%d] port=%x\n",
				    (unsigned long long)current_thread()->thread_id,
				    receiver, proc_selfpid(), (unsigned)args->rcv_name);
			}
		}
	}
  #endif
C
File.write(path, source)
