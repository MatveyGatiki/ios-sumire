root = ARGV.fetch(0)
debug_path = File.join(root, 'osfmk/kern/debug.c')
sleh_path = File.join(root, 'osfmk/arm64/sleh.c')
debug = File.read(debug_path)
sleh = File.read(sleh_path)

old_format = '%s pc=0x%016llx far=0x%016llx esr=0x%08x lr=0x%016llx (saved state: %p%s)'
new_format = 'PC=%016llx FAR=%016llx ESR=%08x LR=%016llx %s (saved state: %p%s)'
old_args = "\t    msg,\n#if defined(ARM64_BOARD_SUMIRE)\n\t    state->pc, state->far, state->esr, state->lr,\n#endif"
new_args = "#if defined(ARM64_BOARD_SUMIRE)\n\t    state->pc, state->far, state->esr, state->lr,\n#endif\n\t    msg,"
old_print = 'printf("Sumire early panic cpu=%u caller=0x%lx reason=%u: %s\n",' +
  "\n\t\t    (unsigned)cpu_number(), panic_caller, reason, message);"
new_print = 'printf("%s\nSumire early panic cpu=%u caller=0x%lx reason=%u\n",' +
  "\n\t\t    message, (unsigned)cpu_number(), panic_caller, reason);"

def replace_once(source, before, after)
  return if source.include?(after)
  abort "Missing or ambiguous anchor: #{before.inspect}" unless source.scan(before).length == 1
  source.sub!(before) { after }
end

replace_once(sleh, old_format, new_format)
replace_once(sleh, old_args, new_args)
replace_once(debug, old_print, new_print)
File.write(sleh_path, sleh)
File.write(debug_path, debug)
