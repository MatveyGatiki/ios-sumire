path = File.join(ARGV.fetch(0), 'osfmk/kern/debug.c')
source = File.read(path)
entry = "#pragma clang diagnostic pop\n\n#if defined(__x86_64__) && (DEVELOPMENT || DEBUG)\n\t/* Turn off I/O tracing once we've panicked */"
hook = <<~'C'
  #if defined(ARM64_BOARD_SUMIRE)
  	/* Queue the reason before the debugger attempts to stop other CPUs. */
  	static atomic_bool panic_reported;
  	if (!atomic_exchange_explicit(&panic_reported, true, memory_order_relaxed)) {
  		char message[384];
  		if (panic_format_str && panic_args) {
  			va_list args;
  			va_copy(args, *panic_args);
  			vsnprintf(message, sizeof(message), panic_format_str, args);
  			va_end(args);
  		} else {
  			message[0] = '\0';
  		}
  		printf("Sumire early panic cpu=%u caller=0x%lx reason=%u: %s\n",
  		    (unsigned)cpu_number(), panic_caller, reason, message);
  	}
  #endif
C
exit if source.include?(hook)

# Recover a partial installation from an earlier version of the patcher.
previous_hook = /(?<=#pragma clang diagnostic pop\n\n)#if defined\(ARM64_BOARD_SUMIRE\)\n\t\/\* Queue the reason before the debugger attempts to stop other CPUs\. \*\/.*?^#endif\n\n(?=#if defined\(__x86_64__\) && \(DEVELOPMENT \|\| DEBUG\))/m
source.sub!(previous_hook, '')
abort 'Early panic entry missing or ambiguous' unless source.scan(entry).length == 1
source.sub!(entry) { entry.sub("\n\n") { "\n\n#{hook}\n" } }
File.write(path, source)
