root = ARGV.fetch(0)
ipc = File.join(root, 'osfmk/ipc/mach_msg.c')
stacks = File.join(root, 'bsd/dev/op2_emmc.c')
changes = {
  ipc => [
    ['strcmp(sender, "profiled") == 0;', 'strcmp(sender, "profiled") == 0 || strcmp(sender, "accountsd") == 0;'],
    ['strcmp(receiver, "profiled") == 0;', 'strcmp(receiver, "profiled") == 0 || strcmp(receiver, "accountsd") == 0;'],
    ['strcmp(receiver, "profiled") != 0)', 'strcmp(receiver, "profiled") != 0 && strcmp(receiver, "accountsd") != 0)']
  ],
  stacks => [['!strcmp(name, "logd")) {', '!strcmp(name, "logd") || !strcmp(name, "accountsd")) {']]
}
updated = changes.to_h do |path, replacements|
  source = File.read(path)
  replacements.each do |before, after|
    next if source.include?(after)
    abort "Missing or ambiguous trace anchor in #{path}: #{before}" unless source.scan(before).length == 1
    source.sub!(before) { after }
  end
  [path, source]
end
updated.each { |path, source| File.write(path, source) }
