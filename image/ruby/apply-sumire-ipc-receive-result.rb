# Apply after apply-sumire-ipc-reply-ports.rb.
path = File.join(ARGV.fetch(0), 'osfmk/ipc/mach_msg.c')
source = File.read(path)
exit if source.include?('Sumire IPC delivered pid=')
abort 'Reply-port tracer missing' unless source.include?('Sumire IPC handoff pid=')

receive = "mach_msg_receive_results(\n\tmach_msg_size_t *sizep)\n{"
start = source.index(receive)
finish = start && source.index("\n}\n", start)
abort 'Receive results function missing' unless finish
body = source[start...finish]
put = "\t\tmr = ipc_kmsg_put(kmsg, option, rcv_addr, rcv_size, trailer_size, &size);"
abort 'Unexpected successful receive path' unless body.lines.count { |line| line.chomp == put } == 1
body.sub!(put) do
  <<~'C'.rstrip
    #if defined(ARM64_BOARD_SUMIRE)
    		/* ipc_kmsg_put consumes kmsg. Preserve only the decoded header fields. */
    		mach_msg_id_t trace_id = kmsg->ikm_header->msgh_id;
    		mach_port_name_t trace_port = CAST_MACH_PORT_TO_NAME(kmsg->ikm_header->msgh_local_port);
    #endif
    		mr = ipc_kmsg_put(kmsg, option, rcv_addr, rcv_size, trailer_size, &size);
    #if defined(ARM64_BOARD_SUMIRE)
    		if (sumire_service_trace && trace_port != MACH_PORT_NULL) {
    			char receiver[32];
    			proc_selfname(receiver, sizeof(receiver));
    			if (strcmp(receiver, "SpringBoard") == 0 || strcmp(receiver, "profiled") == 0) {
    				static unsigned count;
    				if (__sync_fetch_and_add(&count, 1) < 1024)
    					printf("Sumire IPC delivered pid=%d comm=%s tid=%llu port=%x id=%d result=0x%x\n",
    					    proc_selfpid(), receiver, (unsigned long long)self->thread_id,
    					    (unsigned)trace_port, trace_id, (unsigned)mr);
    			}
    		}
    #endif
  C
end
source[start...finish] = body
source.sub!('Sumire IPC handoff pid=', 'Sumire IPC send-attempt pid=')
source.sub!('Sumire IPC receive tid=', 'Sumire IPC wait tid=')
File.write(path, source)
