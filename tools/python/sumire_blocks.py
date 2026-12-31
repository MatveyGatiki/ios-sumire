"""Обратимое устранение повторов для временного набора приложений v69.

Храним неизменённые номера блоков и SHA-256 исходных данных. Для каждой
половины блока записываем ноль либо индекс первого такого фрагмента плюс 1.
Ссылки всегда назад и только на буквальные данные. Таблица следует за
профилем. Её размер известен до распаковки.
"""
import struct

PREFIX = 1245
RECORD = 4132
HALF = 2048
LIMIT = 12288
ZERO = bytes(HALF)


def _count(raw, stride):
    n, remainder = divmod(len(raw) - PREFIX, stride)
    if (remainder or not 0 < n <= LIMIT or
            struct.unpack_from("<8sIII", raw) != (b"SMAUD041", n, 611, 614)):
        raise ValueError("invalid stock profile")
    return n


def _offset(i):
    return PREFIX + RECORD * (i // 2) + 36 + HALF * (i % 2)


def encode(raw):
    n = _count(raw, RECORD)
    out, refs, seen = bytearray(raw), bytearray(n * 4), {}
    for i in range(2 * n):
        off = _offset(i)
        block = bytes(raw[off:off + HALF])
        start = seen.setdefault(block, i)
        if start != i:
            struct.pack_into("<H", refs, i * 2, start + 1)
            out[off:off + HALF] = ZERO
    return bytes(out + refs)


def decode(encoded):
    n = _count(encoded, RECORD + 4)
    size = PREFIX + n * RECORD
    out = bytearray(encoded[:size])
    refs = struct.unpack_from(f"<{n * 2}H", encoded, size)
    for i, value in enumerate(refs):
        if not value:
            continue
        off = _offset(i)
        if value > i or refs[value - 1] or out[off:off + HALF] != ZERO:
            raise ValueError("invalid stock reference")
        start = _offset(value - 1)
        out[off:off + HALF] = out[start:start + HALF]
    return bytes(out)
