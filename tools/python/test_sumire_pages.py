"""Синтетический профиль приложений. Никаких обращений к устройству."""
import hashlib
import importlib.util
from pathlib import Path
import random
import struct
import unittest
from unittest.mock import patch
import zlib


path = Path(__file__).with_name("sumire-audio-trial.py")
spec = importlib.util.spec_from_file_location("sumire_trial", path)
trial = importlib.util.module_from_spec(spec)
spec.loader.exec_module(trial)
OLD = b"a"*611
NEW = b"b"*614
PAIR = OLD + NEW


def check_pair(old, new):
    if old != OLD or new != NEW:
        raise ValueError("synthetic profile")


def make_rows(n):
    rng = random.Random(70)
    pieces = [rng.randbytes(2048) for _ in range(n)]
    if n % 2:
        pieces.append(pieces[0])
    return [trial.ENTRY.pack(i*3, hashlib.sha256(bytes([i%256])).digest()) + left + right
            for i, (left, right) in enumerate(zip(pieces[::2], pieces[1::2]))]


class PagedTest(unittest.TestCase):
    def setUp(self):
        # Искусственная пара в памяти действует только в этом экземпляре модуля.
        p = patch.object(trial, "check_profile", check_pair)
        self.addCleanup(p.stop)
        p.start()

    def test_roundtrip(self):
        for n in (1, 2, 31, 32, 33, 63, 64, 65, 513):
            with self.subTest(n=n):
                rows = make_rows(n)
                data = trial.paged_encode(rows, PAIR)
                self.assertEqual(len(data) % 8192, 0)
                self.assertEqual(trial.paged_check(data, rows, PAIR), (n, (n+31)//32))
                self.assertEqual(trial.paged_encode(rows, PAIR), data)

    def test_one_fragment_many_pages(self):
        rows = [trial.ENTRY.pack(i, bytes(32)) + bytes(4096) for i in range(502)]
        data = trial.paged_encode(rows, PAIR)
        self.assertEqual(trial.paged_check(data, rows, PAIR), (1, 1))

    def test_rejected_rows(self):
        rows = make_rows(4)
        for bad in ([], [rows[0]]*2, rows[::-1], [rows[0][:-1]], [rows[0]+b"!"],
                    [struct.pack("<I", trial.PLUGIN.start)+rows[0][4:]],
                    [struct.pack("<I", trial.SIZE//trial.BLOCK)+rows[0][4:]]):
            with self.assertRaises(ValueError):
                trial.paged_encode(bad, PAIR)
        data = trial.paged_encode(rows, PAIR)
        for bad in (rows[:-1], rows[::-1], [rows[0]+b"!", rows[1]],
                    [rows[0][:-1], rows[1]], [rows[0], rows[1][:36]+rows[0][36:]]):
            with self.assertRaises(ValueError):
                trial.paged_check(data, bad, PAIR)
        with self.assertRaises(ValueError):
            trial.paged_encode(rows, PAIR[:-1])
        with self.assertRaises(ValueError):
            trial.paged_check(data, rows, PAIR[:-1])

    def test_wire_damage(self):
        rows = make_rows(33)
        data = trial.paged_encode(rows, PAIR)
        _, _, _, _, pos, end, _ = trial.PAGE_HEADER.unpack_from(data)
        start, size, _ = trial.GROUP_INDEX.unpack_from(data, pos)
        for index in (0, 8, 12, 16, 20, 24, 28, 32, 643, 1257, 1260, 1264, 1296,
                      1300, pos, pos+4, pos+8, pos+40, start, start+size-1, end-1, end):
            with self.subTest(index=index):
                changed = data.copy()
                changed[index] ^= 128
                with self.assertRaises(ValueError):
                    trial.paged_check(changed, rows, PAIR)
        for bad in (b"", data[:-1], data[:-8192], data + bytes(8192)):
            with self.assertRaises(ValueError):
                trial.paged_check(bad, rows, PAIR)

    def test_group_checks_even_with_recomputed_hash(self):
        rows = make_rows(1)
        data = trial.paged_encode(rows, PAIR)
        pos = trial.PAGE_HEADER.unpack_from(data)[4]
        start, size, _ = trial.GROUP_INDEX.unpack_from(data, pos)
        raw = zlib.decompress(data[start:start+size])
        for buf, extra in ((raw+b"!", b""), (raw[:-1], b""), (raw, b"!"),
                           (raw[:-1]+b"!", b""), (bytes(len(raw)), b"")):
            with self.subTest(length=len(buf), extra=len(extra)):
                packet = zlib.compress(buf, 9)+extra
                bad = data[:start]+packet
                struct.pack_into("<I", bad, 24, len(bad))
                trial.GROUP_INDEX.pack_into(bad, pos, start, len(packet), hashlib.sha256(buf).digest())
                bad += bytes(-len(bad) % 8192)
                with self.assertRaises(ValueError):
                    trial.paged_check(bad, rows, PAIR)


class ProfileTest(unittest.TestCase):
    def test_synthetic_rejected_by_real_validator(self):
        with self.assertRaises(ValueError):
            trial.paged_encode(make_rows(1), PAIR)


if __name__ == "__main__":
    unittest.main()
