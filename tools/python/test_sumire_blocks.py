"""Проверка формата повторов на синтетических данных, без образа телефона."""
import random
import struct
import unittest
from pathlib import Path
import runpy

codec = runpy.run_path(str(Path(__file__).with_name("sumire_blocks.py")))
encode = codec["encode"]
decode = codec["decode"]


def profile(blocks):
    data = bytearray(struct.pack("<8sIII", b"SMAUD041", len(blocks), 611, 614)) + bytes(1225)
    for i, halves in enumerate(blocks):
        data += struct.pack("<I32s", 3*i, bytes([i % 256]) * 32) + b"".join(halves)
    return bytes(data)


class BlockTest(unittest.TestCase):
    def test_duplicate(self):
        page = bytes([41]) * 2048
        raw = profile([(page, page), (bytes(2048), page)])
        wire = encode(raw)
        self.assertEqual(struct.unpack("<4H", wire[-8:]), (0,1,0,1))
        self.assertEqual(decode(wire), raw)
        self.assertEqual(wire[1245:1281],raw[1245:1281])
        self.assertEqual(wire[5377:5413],raw[5377:5413])

    def test_random(self):
        rng = random.Random(69)
        chunks = [bytes(2048)] + [rng.randbytes(2048) for _ in range(280)]
        for n in [1, 2, 32, 257, 1024]:
            data = profile([rng.choices(chunks, k=2) for _ in range(n)])
            encoded = encode(data)
            self.assertEqual(len(encoded), len(data) + 4*n)
            self.assertEqual(decode(encoded), data)

    def test_malformed(self):
        raw = profile([(bytes(2048), bytes(2048))]*2)
        good = encode(raw)
        for refs in ((1,0,0,0),(2,1,0,0),(0,1,2,1),(0,1,1,65535)):
            with self.assertRaises(ValueError):
                decode(good[:-8] + struct.pack("<4H", *refs))
        for broken in (good[:3329]+b"Z"+good[3330:],good[:-1],good+b"W",b"",good[1:],raw,
                       good[:8]+struct.pack("<I",12289)+good[12:]):
            with self.assertRaises(ValueError):
                decode(broken)
        for broken in (b"",raw[:-1],raw[1:],raw+b"N",good,profile([])):
            with self.assertRaises(ValueError):
                encode(broken)


if __name__ == "__main__":
    unittest.main()
