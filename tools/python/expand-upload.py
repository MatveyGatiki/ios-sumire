from pathlib import Path
from struct import pack_into, unpack_from

source = Path('upload-small.hfs').read_bytes()
header = bytearray(source[1024:1536])
block, old_total, old_free = unpack_from('>III', header, 40)
logical, _, alloc_count, bitmap_start, extent_count = unpack_from('>QIIII', header, 112)
assert block == 2048 and alloc_count == extent_count == 1
total = 512
assert old_total <= len(source)//block < total <= block*8
disk = bytearray(total*block)
disk[:len(source)] = source
disk[len(source)-1024:len(source)-512] = bytes(512)
bitmap = bitmap_start*block
def used(n):
    return bool(disk[bitmap+n//8] & (0x80 >> (n%8)))
assert sum(not used(n) for n in range(old_total)) == old_free
for n in range(old_total, total): disk[bitmap+n//8] &= ~(0x80 >> (n%8))
disk[bitmap+(total-1)//8] |= 1
free = sum(not used(n) for n in range(total))
pack_into('>III', header, 44, total, free, old_total)
pack_into('>Q', header, 112, total//8)
disk[1024:1536] = disk[-1024:-512] = header
Path('upload.hfs').write_bytes(disk)
print(f'{total} blocks, {free} free ({free*block} bytes)')

