require 'tempfile'

cache_path, *ranges = ARGV
objdump = '/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/llvm-objdump'
File.open(cache_path, 'rb') do |cache|
  cache.seek(16)
  offset, count = cache.read(8).unpack('V2')
  cache.seek(offset)
  maps = Array.new(count) { cache.read(32).unpack('Q<3V2') }
  read_va = lambda do |address, size|
    map = maps.find { |base, length, _| address >= base && address + size <= base + length }
    next unless map
    cache.seek(map[2] + address - map[0])
    cache.read(size)
  end

  ranges.each do |range|
    if range.start_with?('symbols=')
      image_name, pattern = range.delete_prefix('symbols=').split(':', 2)
      cache.seek(24)
      image_offset, image_count = cache.read(8).unpack('V2')
      image = image_count.times.find do |index|
        cache.seek(image_offset + index * 32 + 24)
        path_offset = cache.read(4).unpack1('V')
        cache.seek(path_offset)
        File.basename(cache.read(512).split("\0", 2).first) == image_name
      end
      abort "Missing image #{image_name}" unless image
      cache.seek(image_offset + image * 32)
      base = cache.read(8).unpack1('Q<')
      _, _, _, _, commands, bytes = read_va.call(base, 32).unpack('V6')
      entries = read_va.call(base + 32, bytes)
      cursor = 0
      commands.times do
        command, length = entries[cursor, 8].unpack('V2')
        if command == 2
          symbols_offset, count, strings_offset, strings_size = entries[cursor + 8, 16].unpack('V4')
          cache.seek(symbols_offset)
          symbols = cache.read(count * 16)
          cache.seek(strings_offset)
          strings = cache.read(strings_size)
          count.times do |index|
            name_offset, type, _, _, address = symbols[index * 16, 16].unpack('VCCvQ<')
            next unless (type & 0x0e) == 0x0e && name_offset < strings_size
            name = strings[name_offset...strings.index("\0", name_offset)]
            puts "#{image_name} #{address.to_s(16)} #{name}" if name.match?(Regexp.new(pattern))
          end
        end
        cursor += length
      end
      next
    end
    start, finish = range.split(':').map { |value| Integer(value, 16) }
    code = read_va.call(start, finish - start) or abort "Unmapped range #{range}"
    header = [0xfeedfacf, 0x0100000c, 0, 1, 1, 152, 0, 0].pack('V8')
    segment = [0x19, 152, '__TEXT', start, code.size, 184, code.size, 7, 5, 1, 0].pack('V2a16Q<4V4')
    section = ['__text', '__TEXT', start, code.size, 184, 2, 0, 0, 0x80000400, 0, 0, 0].pack('a16a16Q<2V8')
    Tempfile.create(['sumire-cache-', '.o']) do |object|
      object.binmode
      object.write(header + segment + section + code)
      object.flush
      pages = {}
      IO.popen([objdump, '-d', '--no-show-raw-insn', object.path], 'r') do |listing|
        listing.each_line do |line|
          annotation = nil
          if line =~ /^\s*([0-9a-f]+):\s+adrp\s+(x\d+),\s*(#-?(?:0x[0-9a-f]+|\d+)|0x[0-9a-f]+)/i
            pc, reg, target = $1.to_i(16), $2, $3
            pages[reg] = target.start_with?('#') ? (pc & ~0xfff) + Integer(target[1..-1]) : Integer(target)
          elsif line =~ /\b(add|ldr)\s+x\d+,\s*\[?(x\d+),\s*#(0x[0-9a-f]+|\d+)/i
            op, reg, displacement = $1, $2, Integer($3)
            if pages[reg]
              address = pages[reg] + displacement
              address = read_va.call(address, 8)&.unpack1('Q<').to_i & 0xfffffffff if op == 'ldr'
              annotation = read_va.call(address, 96)&.split("\0", 2)&.first
              annotation = nil unless annotation&.match?(/\A[ -~]{3,}\z/n)
            end
          end
          puts annotation ? "#{line.rstrip} ; #{annotation}" : line
        end
      end
      abort 'llvm-objdump failed' unless $?.success?
    end
  end
end
