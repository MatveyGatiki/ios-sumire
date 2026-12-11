source_path = File.join(ARGV.fetch(0), 'bsd/dev/op2_emmc.c')
source = File.read(source_path)
old = 'if (!strcmp(name, "SpringBoard") || !strcmp(name, "backboardd")) {'
replacement = <<~'C'.rstrip.gsub("\n", "\n\t")
  if (!strcmp(name, "SpringBoard") || !strcmp(name, "backboardd") ||
      !strcmp(name, "profiled") || !strcmp(name, "securityd") ||
      !strcmp(name, "logd")) {
C
exit if source.include?(replacement)
abort 'Unexpected stack-sampling code' unless source.scan(old).length == 1
File.write(source_path, source.sub(old) { replacement })
