cache, report = ARGV
File.open(cache, 'rb') do |file|
  def read_at(file, offset, size)
    file.seek(offset)
    file.read(size)
  end

  mapping_offset, mapping_count, image_offset, image_count =
    read_at(file, 16, 16).unpack('V4')
  mappings = read_at(file, mapping_offset, mapping_count * 32)
    .unpack('Q<*').each_slice(4).map { |address, size, offset, _| [address, size, offset] }
  to_offset = lambda do |address|
    range = mappings.find { |base, size, _| address >= base && address < base + size }
    range && address - range[0] + range[2]
  end
  images = (0...image_count).map do |index|
    address, _, _, path_offset = read_at(file, image_offset + 32 * index, 32).unpack('Q<Q<Q<V')
    [address, read_at(file, path_offset, 512).split("\0", 2).first]
  end.sort_by(&:first)
  symbols = {}
  slide = 0
  File.foreach(report) do |line|
    if line =~ /Sumire stack .* slide=([0-9a-f]+)/
      slide = $1.to_i(16)
    elsif line.include?(' bt:') && line.include?('Sumire stack ')
      values = line.scan(/(?:pc|lr)=([a-f0-9]+)/).flatten + line.split(' bt:', 2)[1].split
      results = values.uniq.map do |value|
        address = value.to_i(16) - slide
        next unless to_offset.call(address)
        index = images.bsearch_index { |base, _| base > address }
        base, path = images[index ? index - 1 : -1]
        next if address < base
        entries = symbols[base] ||= begin
          offset = to_offset.call(base)
          _, _, _, _, count, length = read_at(file, offset, 32).unpack('V6')
          commands = read_at(file, offset + 32, length)
          cursor = 0
          found = []
          count.times do
            command, size = commands[cursor, 8].unpack('V2')
            if command == 2
              symoff, nsyms, stroff, strsize = commands[cursor + 8, 16].unpack('V4')
              strings = read_at(file, stroff, strsize)
              table = read_at(file, symoff, nsyms * 16)
              nsyms.times do |n|
                ix, type, _, _, addr = table[n * 16, 16].unpack('VCCvQ<')
                next unless (type & 0x0e) == 0x0e && addr >= base && ix < strsize
                found << [addr, strings[ix, strings.index("\0", ix) - ix]]
              end
            end
            cursor += size
          end
          found.sort_by(&:first)
        end
        symbol_index = entries.bsearch_index { |addr, _| addr > address }
        symbol = entries[symbol_index ? symbol_index - 1 : -1]
        detail = symbol && (address - symbol[0]).between?(0, 4096) ?
          " #{symbol[1]}+0x#{(address - symbol[0]).to_s(16)}" : ''
        "#{value} #{File.basename(path)}+0x#{(address - base).to_s(16)}#{detail}"
      end
      results.compact!
      puts line.strip, *results unless results.empty?
    end
  end
end
