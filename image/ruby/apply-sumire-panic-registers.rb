path = File.join(ARGV.fetch(0), 'osfmk/arm64/sleh.c')
source = File.read(path)

format = 'pc=0x%016llx far=0x%016llx esr=0x%08x lr=0x%016llx'
exit if source.include?(format)

original = "\tpanic_plain(\"%s (saved state: %p%s)\\n\""
arguments = "\t    msg, ss, (ss_valid ? \"\" : \" INVALID\"),"
[original, arguments].each do |anchor|
  abort "Expected one panic anchor in #{path}" unless source.scan(anchor).length == 1
end

source.sub!(original) do
  "\tpanic_plain(\n#if defined(ARM64_BOARD_SUMIRE)\n\t    \"%s #{format} (saved state: %p%s)\\n\"\n#else\n\t    \"%s (saved state: %p%s)\\n\"\n#endif"
end
source.sub!(arguments) do
  "\t    msg,\n#if defined(ARM64_BOARD_SUMIRE)\n\t    state->pc, state->far, state->esr, state->lr,\n#endif\n\t    ss, (ss_valid ? \"\" : \" INVALID\"),"
end
File.write(path, source)
