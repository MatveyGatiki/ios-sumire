from pathlib import Path
from struct import pack, unpack_from

def static_executable(name):
    source = Path(f'{name}-linked').read_bytes()
    offset = 32
    segments = []
    for _ in range(unpack_from('<I', source, 16)[0]):
        kind, length = unpack_from('<II', source, offset)
        if kind == 0x19:
            segment = unpack_from('<II16sQQQQIIII', source, offset)
            label = segment[2].rstrip(b'\0')
            assert label in (b'__PAGEZERO', b'__TEXT', b'__LINKEDIT'), label
            if label in (b'__PAGEZERO', b'__TEXT'):
                segments.append(pack('<II16sQQQQIIII', *segment[:1], 72, *segment[2:9], 0, 0))
            if label == b'__TEXT':
                base, _, fileoff, filesize = segment[3:7]
        if kind == 0x80000028:
            entry, = unpack_from('<Q', source, offset+8)
        offset += length
    assert fileoff == 0 and offset < entry < filesize
    state = bytearray(272)
    state[256:264] = pack('<Q', base+entry)
    commands = b''.join(segments) + pack('<6I', 0x32, 24, 2, 0xc0000, 0xc0000, 0)
    commands += pack('<4I', 5, 288, 6, 68) + state
    assert len(segments) == 2
    header = pack('<8I', 0xfeedfacf, 0x100000c, 0, 2, 4, len(commands), 1, 0)
    image = bytearray(source[:filesize])
    image[:offset] = (header+commands).ljust(offset, b'\0')
    Path(name).write_bytes(image)

for name in ('launchd','cat','wc','display'):
    static_executable(name)


