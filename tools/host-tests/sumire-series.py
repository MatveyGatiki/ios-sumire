#!/usr/bin/env python3
"""Воспроизведение серии v39–71 из Git без внешних томов, ВМ и телефона.

Адаптировано из стендового build/lab-v71/patchcheck.py. Источники остаются
без изменений. Если задан --output, каталог создаётся только после проверки.
"""
import argparse
import hashlib
import json
from pathlib import Path, PurePosixPath
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
KERNEL = ROOT / "kernel"
TREES = ("ios-base", "xnu-diagnostic")


def verify(data, expected, label):
    actual = hashlib.sha256(data).hexdigest()
    if actual != expected:
        raise ValueError(f"{label}: SHA-256 {actual}, expected {expected}")


def original_bytes(data, crlf):
    if not crlf:
        return data
    lines = data.split(b"\n")
    for number in crlf:
        if number < 1 or number >= len(lines):
            raise ValueError("invalid CRLF position")
        lines[number-1] += b"\r"
    return b"\n".join(lines)


def replay(work):
    series = json.loads((KERNEL / "sumire-v71-series.json").read_bytes())
    if list(series) != [str(n) for n in range(39, 72)]:
        raise ValueError("incomplete version sequence")
    last = {}
    count = pairs = 0
    for v, files in series.items():
        if not files:
            raise ValueError(f"empty manifest v{v}")
        for key, expected in files.items():
            rel = PurePosixPath(key)
            if (not rel.parts or rel.parts[0] not in TREES or ".." in rel.parts
                    or "\\" in key or ":" in key or rel.as_posix() != key):
                raise ValueError(f"invalid path {key}")
            snapshot = f"{rel.stem}.before-v{v}{rel.suffix}"
            b = (KERNEL / "snapshots" / snapshot).read_bytes()
            verify(b, expected["before"], snapshot)
            dest = work / rel
            if key in last:
                if dest.read_bytes() != b:
                    raise ValueError(f"chain discontinuity v{v}: {key}")
            else:
                dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(b.replace(b"\r\n", b"\n"))

        # Несколько файлов одной версии могут быть в общем патче.
        patches = sorted((KERNEL / "patches").glob(f"sumire-v{v}-*.patch"))
        if not patches:
            raise ValueError(f"missing patches v{v}")
        groups = {tree: [] for tree in TREES}
        for patch in patches:
            tree = "ios-base" if patch.stem.endswith(("-metal", "-volume")) else "xnu-diagnostic"
            data = patch.read_bytes().replace(b"\r\n", b"\n")
            names = [line[6:].decode("utf-8") for line in data.splitlines()
                     if line.startswith((b"--- a/", b"+++ b/"))]
            if not names or any(f"{tree}/{name}" not in files for name in names):
                raise ValueError(f"unexpected target in {patch.name}")
            groups[tree].append(str(patch))
        for tree, paths in groups.items():
            if paths:
                subprocess.run(["git", "-c", "core.autocrlf=false", "apply",
                                "--whitespace=nowarn", *paths], cwd=work / tree, check=True)
        for key, expected in files.items():
            dest = work / key
            data = original_bytes(dest.read_bytes(), expected.get("crlf", ()))
            verify(data, expected["after"], f"v{v} {key}")
            if "crlf" in expected:
                dest.write_bytes(data)
            last[key] = expected["after"]
        count += len(patches)
        pairs += len(files)
    present = {p.relative_to(work).as_posix() for p in work.rglob("*") if p.is_file()}
    if present != set(last) or (count, pairs, len(last)) != (140, 162, 15):
        raise ValueError(f"unexpected final source set: {count} patches, {pairs} pairs, "
                         f"{len(last)} sources, changed paths: {sorted(present ^ set(last))}")
    for key, digest in last.items():
        verify((work / key).read_bytes(), digest, key)
    print(f"v39-v71: {len(series)} versions, {count} patches, {pairs} pairs, {len(last)} final sources OK")


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--output", type=Path, help="новый каталог для проверенных исходников")
    args = cli.parse_args()
    if args.output is not None and (args.output.exists() or args.output.is_symlink()):
        cli.error("каталог назначения уже существует")
    with tempfile.TemporaryDirectory(prefix="sumire-series-") as tmp:
        work = Path(tmp)
        replay(work)
        if args.output is not None:
            shutil.copytree(work, args.output)


if __name__ == "__main__":
    main()
