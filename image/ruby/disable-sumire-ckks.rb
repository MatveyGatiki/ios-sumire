require 'digest'

input, output = ARGV
abort 'Usage: disable-sumire-ckks.rb INPUT OUTPUT' unless ARGV.length == 2
binary = File.binread(input)
abort 'Expected thin ARM64 Mach-O' unless binary.unpack('V2') == [0xfeedfacf, 0x0100000c]

address = 0x100069b94
cursor = 32
offset = nil
binary[16, 4].unpack1('V').times do
  command, size = binary[cursor, 8].unpack('V2')
  abort 'Malformed load command' if size < 8 || cursor + size > binary.bytesize
  if command == 0x19 && binary[cursor + 8, 16].delete("\0") == '__TEXT'
    vmaddr, _, fileoff, filesize = binary[cursor + 24, 32].unpack('Q<4')
    offset = fileoff + address - vmaddr if address >= vmaddr && address + 8 <= vmaddr + filesize
  end
  cursor += size
end
abort 'CKKS function does not match the iOS 12.5.7 reference' unless offset &&
  binary.byteslice(offset, 16) == [0xd100c3ff, 0xa9014ff4, 0xa9027bfd, 0x910083fd].pack('V4')

puts "Input SHA-256  #{Digest::SHA256.hexdigest(binary)}"
binary[offset, 8] = [0x52800000, 0xd65f03c0].pack('V2') # mov w0, #0; ret
File.open(output, 'wbx') { |file| file.write(binary) }
puts "Output SHA-256 #{Digest::SHA256.hexdigest(binary)}"
