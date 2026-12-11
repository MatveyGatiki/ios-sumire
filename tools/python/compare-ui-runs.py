"""Compare active UI submission rates before the first volume key in COM logs."""

import argparse
import re
import statistics
from pathlib import Path


INTERVAL = re.compile(
    rb"interval: ms=(\d+) input=(\d+) submitted=(\d+) present=(\d+) "
    rb"kicks=(\d+) off=(\d+)"
)
VOLUME_DOWN = re.compile(rb"posted key 0x(?:e9|ea) DOWN", re.I)


def trace(data):
    phase = "initial"
    windows = {}
    asleep = False
    captures = {}
    for line in data.splitlines():
        if b"OP2 FB: display off" in line:
            asleep = True
        elif asleep and b"OP2 FB: display on" in line:
            phase = "after wake"
            asleep = False
        key = re.search(rb"volume capture: usage=(e9|ea) start=(\d+)", line)
        if key:
            phase = "volume +" if key[1] == b"e9" else "volume -"
            captures[key[2]] = [phase]
        event = re.search(rb"volume (first swap|touch|end|services) start=(\d+) (.*)", line)
        if event and event[2] in captures:
            value = (event[1] + b" " + event[3]).decode("ascii", errors="replace").strip()
            if value not in captures[event[2]]:
                captures[event[2]].append(value)
        interval = INTERVAL.search(line)
        gap = re.search(rb"max_gap_us=(\d+)", line)
        if interval and gap and int(interval[2]) and interval[6] == b"0":
            windows.setdefault(phase, []).append((int(interval[1]), int(interval[3]), int(gap[1])))
    results = [" | ".join(events) for events in captures.values()]
    for phase, values in windows.items():
        elapsed, frames, gaps = zip(*values)
        results.append(f"{phase}: {sum(frames) * 1000 / sum(elapsed):.2f} submissions/s, "
                       f"longest completed gap in touch windows {max(gaps) / 1000:.1f} ms")
    return results


def report(path):
    data = path.read_bytes()
    first_press = VOLUME_DOWN.search(data)
    section = data[:first_press.start()] if first_press else data
    active = []
    for match in INTERVAL.finditer(section):
        ms, inputs, submitted, presented, kicks, off = map(int, match.groups())
        if ms and inputs and not off:
            active.append((ms, submitted, presented, kicks))
    if not active:
        return "\n".join([f"{path.name}: no baseline touch intervals", *trace(data)])
    elapsed, frames, presents, kicks = map(sum, zip(*active))
    rates = [frames * 1000 / ms for ms, frames, _, _ in active]
    phase = "before volume" if first_press else "no volume marker"
    baseline = (f"{path.name} ({phase}): {len(active)} active windows, "
            f"{elapsed / 1000:.3f}s, submitted/present/kick={frames}/{presents}/{kicks}, "
            f"weighted={frames * 1000 / elapsed:.2f}/s, median={statistics.median(rates):.2f}/s")
    return "\n".join([baseline, *trace(data)])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("logs", type=Path, nargs="+")
    for log in parser.parse_args().logs:
        print(report(log))
