"""Разбор причин остановки штатных приложений. Хранятся только адреса кода."""
import re
from collections import defaultdict

# Порядок совпадает с таблицей s69_kinds в exception.c.
KINDS = (
    ("pref", "Preferences"),
    ("sb", "SpringBoard"),
    ("photo", "MobileSlideShow"),
    ("asset", "assetsd"),
    ("media", "mediaserverd"),
    ("widget", "PhotosWidget"),
    ("itunes", "itunescloudd"),
    ("calc", "Calculator"),
    ("contacts", "Contacts"),
    ("stocks", "Stocks"),
    ("reminders", "Reminders"),
    ("tv", "AppleTV"),
    ("contactsd", "contactsd"),
    ("dataaccess", "dataaccessd"),
    ("accounts", "accountsd"),
    ("home", "Home"),
    ("compass", "Compass"),
    ("library", "medialibraryd"),
    ("notes", "MobileNotes"),
    ("music", "Music"),
    ("mail", "MobileMail"),
    ("maps", "Maps"),
    ("weather", "Weather"),
    ("files", "Files"),
    ("books", "Books"),
    ("friends", "FindMyFriends"),
    ("bridge", "Bridge"),
    ("podcasts", "Podcasts"),
    ("news", "News"),
    ("camera", "Camera"),
)
_STATE = re.compile(
    r"(POSTSIG_FATAL|PROC_EXIT_CRASH): pid=([1-9][0-9]{0,6})\[([A-Za-z0-9_.-]{1,31})\] "
    r"pc=0x([0-9a-f]{1,16}) lr=0x([0-9a-f]{1,16})"
    r" sp=0x[0-9a-f]{1,16} x0=0x[0-9a-f]{1,16} x1=0x[0-9a-f]{1,16} x16=0x[0-9a-f]{1,16}")
_EXIT = re.compile(
    r"PROC_EXIT: pid=([1-9][0-9]{0,6})\[([A-Za-z0-9_.-]{1,31})\] "
    r"rv=0x([0-9a-f]{1,2}) \(sig (10|11), exit 0\) reason_ns=[0-9]{1,8} code=0x[0-9a-f]{1,16}")
_FAULT = re.compile(
    r"Sumire fault k=([0-9]|[12][0-9]) pid=([1-9][0-9]{0,6}) sig=(10|11) tick=([1-9][0-9]{0,19}) "
    r"slide=([a-f0-9]{1,8}) pc=([a-f0-9]{1,16}) lr=([a-f0-9]{1,16}) bt:((?: [a-f0-9]{1,16}){0,16})")
_SLIDE = re.compile(r"Sumire stack [A-Za-z0-9_.-]{1,63}\[[1-9][0-9]{0,6}\] "
                    r"slide=([a-f0-9]{1,8}) threads=[1-9][0-9]{0,4}")


def records(text):
    """Не совмещать адреса разных прогонов, процессов и неполных записей."""
    slides, states, exits, faults = set(), defaultdict(list), defaultdict(list), defaultdict(list)
    seen = 0
    for seq, line in enumerate(text.replace("\r", "").split("\n")):
        line = line.rstrip(" \t")
        if line.startswith("Sumire UI stacks begin 1 "):
            seen += 1
        match = _SLIDE.fullmatch(line)
        if match:
            slides.add(int(match[1], 16))
        elif (match := _STATE.fullmatch(line)):
            states[match[2]].append((seq, match[1], match[3], int(match[4], 16), int(match[5], 16)))
        elif (match := _EXIT.fullmatch(line)):
            exits[match[1]].append((seq, match[2], int(match[3], 16), int(match[4])))
        elif (match := _FAULT.fullmatch(line)):
            slides.add(int(match[5], 16))
            faults[match[2]].append((seq, match))
    if len(slides) != 1 or seen > 1:
        return
    slide, = slides
    if slide & 4095:
        return
    for pid, pairs in states.items():
        if len(pairs) != 2 or len(exits[pid]) != 1 or len(faults[pid]) > 1:
            continue
        (start, marker, name, pc, lr), end = pairs
        seq, app, value, sig = exits[pid][0]
        if (marker != "POSTSIG_FATAL" or end[1:] != ("PROC_EXIT_CRASH", name, pc, lr) or
                not start < seq < end[0] or app != name or value & 127 != sig or
                name not in dict(KINDS).values()):
            continue
        frames = []
        if faults[pid]:
            index, m = faults[pid][0]
            if (not start < index < seq or KINDS[int(m[1])][1] != name or int(m[3]) != sig or
                    int(m[4]) >= 1 << 64 or int(m[6], 16) != pc or int(m[7], 16) != lr):
                continue
            frames = [int(token, 16) for token in m[8].split()]
        if all(not (addr & 3) and 0x180000000 <= addr-slide < 0x1aeffc000
               for addr in [pc, lr, *frames]):
            yield name, sig, slide, pc, lr, frames


def fault_stacks(text, selected="all"):
    for name, sig, slide, pc, lr, frames in records(text):
        if selected != "all" and selected != name:
            continue
        yield f"Sumire stack {name} slide={slide:x} threads=1"
        tail = "".join(f" {addr:x}" for addr in frames)
        yield f"Sumire stack {name} signal={sig} pc={pc:x} lr={lr:x} bt:{tail}"
