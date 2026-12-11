path = File.join(ARGV.fetch(0), 'osfmk/ipc/mach_msg.c')
source = File.read(path)
exit if source.include?('Sumire IPC receive-result pid=')
start = source.index("mach_msg_return_t\nmach_msg_receive_results(\n")
finish = start && source.index("\n}\n", start)
abort 'Receive results function missing' unless finish
body = source[start...finish]
abort 'Previous receive tracer missing' unless body.include?('Sumire IPC delivered pid=')

helper = <<~'C'
  #if defined(ARM64_BOARD_SUMIRE)
  static void
  sumire_trace_receive_result(const char *stage, mach_port_name_t port,
      mach_msg_id_t id, mach_msg_return_t result)
  {
  	if (!sumire_service_trace)
  		return;
  	char receiver[32];
  	proc_selfname(receiver, sizeof(receiver));
  	if (strcmp(receiver, "SpringBoard") != 0 && strcmp(receiver, "profiled") != 0)
  		return;
  	static unsigned successes, failures;
  	unsigned *count = result == MACH_MSG_SUCCESS ? &successes : &failures;
  	if (__sync_fetch_and_add(count, 1) < 1024)
  		printf("Sumire IPC receive-result pid=%d comm=%s tid=%llu stage=%s port=%x id=%d result=0x%x\n",
  		    proc_selfpid(), receiver, (unsigned long long)current_thread()->thread_id,
  		    stage, (unsigned)port, id, (unsigned)result);
  }
  #endif

C
previous = /#if defined\(ARM64_BOARD_SUMIRE\)\n\s*if \(sumire_service_trace && trace_port != MACH_PORT_NULL\).*?^#endif/m
abort 'Unexpected receive trace block' unless body.scan(previous).length == 1
body.sub!(previous) do
  "#if defined(ARM64_BOARD_SUMIRE)\n\t\tsumire_trace_receive_result(\"copyout-data\", trace_port, trace_id, mr);\n#endif"
end
early_return = "\n\t\treturn mr;"
abort 'Unexpected early receive return' unless body.scan(early_return).length == 1
body.sub!(early_return) do
  "\n#if defined(ARM64_BOARD_SUMIRE)\n\t\tsumire_trace_receive_result(\"dequeue\", MACH_PORT_NULL, 0, mr);\n#endif" + early_return
end
copyout_error = "\n\t\t/* already received importance, so have to undo that here */"
abort 'Unexpected header copyout path' unless body.scan(copyout_error).length == 1
body.sub!(copyout_error) do
  "\n#if defined(ARM64_BOARD_SUMIRE)\n\t\tsumire_trace_receive_result(\"copyout-rights\", MACH_PORT_NULL, kmsg->ikm_header->msgh_id, mr);\n#endif" + copyout_error
end
source[start...finish] = helper + body
File.write(path, source)
