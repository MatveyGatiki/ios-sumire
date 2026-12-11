path = File.join(ARGV.fetch(0), 'osfmk/ipc/mach_msg.c')
source = File.read(path)
exit if source.include?('Sumire IPC accountsd send-result')

hook = "\t\tmr = ipc_kmsg_send(kmsg, option, msg_timeout);"
abort 'Unexpected Mach send path' unless source.scan(hook).length == 1
source.sub!(hook) do
  <<~'C'.rstrip
    #if defined(ARM64_BOARD_SUMIRE)
    		/* Save the ID before ownership of kmsg can pass to the receiver. */
    		bool trace_accountsd_send = false;
    		mach_msg_id_t trace_send_id = 0;
    		if (sumire_service_trace) {
    			char sender[32];
    			proc_selfname(sender, sizeof(sender));
    			trace_accountsd_send = strcmp(sender, "accountsd") == 0 &&
    			    kmsg->ikm_header->msgh_id == 268435456;
    			if (trace_accountsd_send)
    				trace_send_id = kmsg->ikm_header->msgh_id;
    		}
    #endif
    		mr = ipc_kmsg_send(kmsg, option, msg_timeout);
    #if defined(ARM64_BOARD_SUMIRE)
    		if (trace_accountsd_send) {
    			static unsigned successes, failures;
    			unsigned *count = mr == MACH_MSG_SUCCESS ? &successes : &failures;
    			if (__sync_fetch_and_add(count, 1) < 256)
    				printf("Sumire IPC accountsd send-result pid=%d tid=%llu id=%d result=0x%x\n",
    				    proc_selfpid(), (unsigned long long)current_thread()->thread_id,
    				    trace_send_id, (unsigned)mr);
    		}
    #endif
  C
end
File.write(path, source)
