"""Summarize anonymous counters from one Sumire UI v39-v71 boot."""
import argparse
from collections import Counter
from pathlib import Path
import re
import runpy

_FAULTS = runpy.run_path(str(Path(__file__).with_name("sumire_faults.py")))


def rows(data, pattern):
    return [tuple(map(int, m.groups())) for m in re.finditer(pattern, data)]


def percentile(values, percent):
    """Nearest-rank percentile. A missing group stays unknown."""
    if not values:
        return None
    return sorted(values)[(len(values)*percent+99)//100 - 1]


def power_report(data):
    # Bound a button's evidence at the next Power-down, not the next touch.
    # Events logged by different CPUs may be serialized in different order.
    keys = rows(data, r"Sumire event id=(\d+) key=30 down=1 tick=(\d+) off=(\d)")
    states = [(int(t), s) for s, t in re.findall(r"OP2 FB: display (on|off) tick=(\d+) changed=1", data)]
    lights = [(int(t), s) for s, rb, t in re.findall(
        r"Sumire WLED: (on|off) readback=([0-9a-f]+) tick=(\d+)", data)
        if (s, rb) in {("on", "80"), ("off", "00")}]
    blanks = rows(data, r"Sumire blank tick=(\d+)")
    wakes = rows(data, r"Sumire wake first kick tick=(\d+)")
    for idx, (i, t, was_off) in enumerate(keys):
        stop = min(keys[idx+1][1] if idx+1 < len(keys) else t + 20*19200000, t + 20*19200000)
        which = "on" if was_off else "off"
        when = min((tick for tick, s in states if t <= tick < stop and which == s), default=None)
        if when is None:
            yield f"power id={i} expected={which} display=unobserved"
            continue
        last = min((tick for tick, s in states if when < tick < stop and which != s), default=stop)
        def since(tick):
            return f"{(tick-t)/19200:.1f}"
        led = ",".join(f"{s}@{since(tick)}" for tick, s in sorted(lights) if when <= tick < last)
        what, values = ("first_kick", wakes) if was_off else ("blank", blanks)
        first = min((tick for tick, in values if when <= tick < last), default=None)
        yield (f"power id={i} expected={which} display_ms={since(when)} "
               f"{what}_ms={since(first) if first else '-'} wled_ms={led or '-'}")


def wake_report(data):
    """Match a launch to its own display transition, prime and first real swap."""
    data = data.replace("\r", "")
    changes = sorted((int(t), s) for s, t in re.findall(
        r"^OP2 FB: display (on|off) tick=(\d+) changed=1[ \t]*$", data, re.M))
    primes = set(rows(data, r"(?m)^Sumire wakeprime tick=(\d+) wake=(\d+)[ \t]*$"))
    kicks = set(rows(data, r"(?m)^Sumire wake first kick tick=(\d+) age_ms=(\d+)[ \t]*$"))
    seen = set()
    for tick, wake, prime, mode, plan, phase in rows(data,
            r"(?m)^Sumire wakephase tick=(\d+) wake=(\d+) prime=(\d+) mode=([0-6]) plan=([0-5]) phase=([0-4])[ \t]*$"):
        if not wake or wake > tick or wake in seen or (tick, (tick-wake)//19200) not in kicks:
            continue
        if max((c for c in changes if c[0] <= tick), default=None) != (wake, "on"):
            continue
        if prime and (not wake <= prime <= tick or (prime, wake) not in primes):
            continue
        if plan and (plan != 1 or mode != 1 or not prime):
            continue
        seen.add(wake)
        request = f"{(prime-wake)/19200:.2f}" if prime else "-"
        yield (f"wake tick={wake} prime_ms={request} first_kick_ms={(tick-wake)/19200:.2f} "
               f"mode={mode} plan={plan} quarter={phase if phase < 4 else 'unknown'}")


def io_report(data):
    # Times are controller-level intervals, not application FPS or end-to-end latency.
    windows = rows(data, r"Sumire IO2 tick=(\d+) prio=(\d) root_n=(\d+) root_us=(\d+) "
                   r"wait_us=(\d+) peak_us=(\d+) write_us=(\d+) wqmax_us=(\d+) yield=(\d+) lent_us=(\d+)")
    for mode in sorted({w[1] for w in windows}):
        group = [w for w in windows if w[1] == mode and w[2]]
        if not group:
            continue
        peaks = [w[5]/1000 for w in group]
        yield (f"root prio={mode} nwin={len(group)} n={sum(w[2] for w in group)} "
               f"mean_wait_ms={sum(w[4] for w in group)/sum(w[2] for w in group)/1000:.2f} "
               f"window_peak_ms p50={percentile(peaks,50):.1f} p95={percentile(peaks,95):.1f} "
               f"max={max(peaks):.1f} yield_calls={sum(w[8] for w in windows if w[1] == mode)}")
    pixel = list(re.finditer(r"Sumire pixels tick=\d+ checked=\d+ changed=\d+ large=\d+ aba=\d+ "
                             r"copywait=\d waited=\d+ late=\d+ copy_us=\d+",data))
    if pixel:
        yield pixel[-1][0]


def trial_report(data):
    """Report each observed stage independently. A RAM root alone proves no daemon start."""
    for pat in [
        r"Sumire volatile: mode=[23] var_ram_mib=\d+ persistent=0",
        r"Sumire audio: validated \d+ root blocks in RAM",
        r"Sumire audio: first RAM root read",
        r"Sumire jobs format=\d+ valid=[01] keys=\d+ matched=\d+ target=[012] bytes=\d+",
        r"Sumire audio: (?:root base mismatch index=\d+, no audio trial|probe failed, volatile storage only)",
        r"Sumire profile step=\d+ mask=[0-9a-fA-F]+ oldid=[01] mode=[0-7]+ links=\d+ bytes=\d+",
        r"Sumire audio: volatile profile stage=\d+ error=-?\d+ residual=-?\d+ verified=[01]",
        r"Sumire volatile: (?:incompatible arguments|allocation failed), refusing mount",
        r"Sumire volatile: used_kib=\d+ written_kib=\d+ read_kib=\d+ physical_writes=\d+",
    ]:
        matches = re.findall(pat, data)
        if matches:
            yield matches[-1]
    scratch = rows(data, r"(?m)^Sumire scratch reserved_mib=(\d{1,3}) cap_mib=(96|192)[ \t]*$")
    scratch = [(size, cap) for size, cap in scratch if 16 <= size <= cap and not size % 2]
    if scratch:
        yield f"scratch reserved_mib={scratch[-1][0]} cap_mib={scratch[-1][1]}"
    refused = rows(data, r"(?m)^Sumire volatile: grow refused reserved_mib=(\d{1,3})[ \t]*$")
    denied = sum(16 <= amount <= 192 and not amount % 2 for amount, in refused)
    if denied:
        yield f"scratch allocation refused x{denied}"
    failures = data.count("Sumire volatile: full, refusing write") + denied
    if failures:
        yield f"volatile ENOSPC x{failures}"
    victims = re.findall(r"memorystatus: killing_(?:top|idle)_process pid \d+ "
                         r"\[([^\]\n]+)\] \(vm-pageshortage \d+\)", data)
    if victims:
        counts = Counter(victims)
        yield (f"memory shortage victims={len(victims)} mediaserverd={counts['mediaserverd']} "
               f"mediaremoted={counts['mediaremoted']} tccd={counts['tccd']} assetsd={counts['assetsd']}")
    services = rows(data, r"Sumire services id=(\d+) mediaserverd=(\d+) mediaremoted=(\d+) "
                    r"audiomxd=(\d+) searchd=(\d+) kbd=(\d+)")
    if services:
        ids = [r[0] for r in services if r[1]]
        counts = " ".join(f"{name}={sum(bool(r[i]) for r in services)}" for i, name in enumerate(
            ("mediaserverd", "mediaremoted", "audiomxd", "searchd", "kbd"), 1))
        yield (f"service samples n={len(services)} {counts} "
               f"media_first_id={ids[0] if ids else '-'} media_last_id={ids[-1] if ids else '-'}")
    top = re.findall(r"OP2 TOP: (\d+)MHz T(-?\d+)C(!?) busy (\d+)%/400", data)
    if top:
        mhz, temps, limited, busy = zip(*top)
        yield (f"CPU TOP n={len(top)} throttled={limited.count('!')} "
               f"MHz={min(map(int,mhz))}..{max(map(int,mhz))} "
               f"SoC_C={min(map(int,temps))}..{max(map(int,temps))} "
               f"busy_p50={percentile(list(map(int,busy)),50)}%/400")
    readings = re.findall(r"OP2Battery: soc 0x[0-9a-fA-F]+ \((\d+)%\) \d+mV -?\d+ma temp=(-?\d+\.\d\d)C "
                          r"external=[01] charging=([01]) full=[01] sram_v=[01] sram_t=([01])", data)
    if readings:
        valid = [r for r in readings if r[3] == "1"]
        temp = valid[-1][1] if valid else "-"
        yield (f"battery last_soc={readings[-1][0]}% charging={readings[-1][2]} "
               f"last_valid_C={temp} valid_n={len(valid)} latest_valid={readings[-1][3]}")


def gpu_report(data):
    # A draw with a missing texture can succeed with all-zero samples.
    # These are log counts; the driver rate-limits some warnings.
    refused = rows(data, r"gemNew (\d+) bytes refused: no contiguous memory below 4 GB")
    if refused:
        sizes = Counter(r[0] for r in refused)
        yield "gemNew contiguous refused " + " ".join(f"{n}B={sizes[n]}" for n in sorted(sizes))
    for token in ("buffer slots in use", "not from the GPU pool", "NOT physically contiguous",
                  "free list full:", "G texture not on the GPU:", "P cpu tex fragment",
                  "is not bound: it reads zeros", "OP2 GPU GUARD:"):
        if token in data:
            yield f"{token} x{data.count(token)}"
    bindings = re.findall(r"draw: (?:vertex|fragment) texture \d+ is not bound: it reads zeros", data)
    if bindings:
        yield f"missing texture bindings logged={len(bindings)}"
    constants = re.findall(r"draw: (?:vertex|fragment) constant buffer \d+ is not bound: it reads zeros", data)
    if constants:
        yield f"missing constant buffer bindings logged={len(constants)}"
    alloc = rows(data, r"Sumire alloc size=(\d+) reserved=(\d+) ok=(\d) us=(\d+) tick=(\d+)")
    for size in sorted(set(a[0] for a in alloc)):
        cases = [a for a in alloc if a[0] == size]
        yield (f"alloc logged size={size} n={len(cases)} pool_ok={sum(bool(a[1] and a[2]) for a in cases)} "
               f"refused={sum(not a[2] for a in cases)} max_us={max(a[3] for a in cases)}")
    for pat in [
        r"Sumire pool tick=\d+ medium=\d+ fallback=\d+ rescued=\d+ refused=\d+ slow=\d+",
        r"Sumire surface tick=\d+ write=\d+ trap=\d+ init=\d+ read=\d+ clean=\d+ mode=\d",
        r"Sumire tiles tick=\d+ pairs=\d+ equal=\d+ triples=\d+ back=\d+ quiet=\d+ alt=\d+ biggest=\d+ cost_us=\d+",
        r"Sumire pace tick=\d+ limit_us=\d+ min_us=\d+ under60=\d+ short=\d+",
    ]:
        matches = re.findall(pat, data)
        if matches:
            yield matches[-1]
    stats = {}
    for match in re.finditer(r"M (\w+): S \d+ commits, \d+ draws \(\d+ failed, \d+ skipped\)", data):
        stats[match[1]] = match[0]
    yield from stats.values()


def render_report(data):
    # Independent windows. Encoding includes resource uploads and draws, and
    # can overlap other work; never add its elapsed time to pipeline times.
    enc = rows(data, r"V39 enc backboardd t=(\d+):(\d+) n=(\d+) ms=(\d+) max_us=(\d+) lock_us=(\d+)")
    valid = [w for w in enc if w[1] > w[0] and w[2] > 0]
    if valid:
        n = sum(w[2] for w in valid)
        peaks = [w[4]/1000 for w in valid]
        yield (f"backboardd enc windows={len(valid)} passes={n} "
               f"mean_ms={sum(w[3] for w in valid)/n:.2f} "
               f"peak_ms p95={percentile(peaks,95):.1f} max={max(peaks):.1f} "
               f"lock_total_ms={sum(w[5] for w in valid)/1000:.1f}")
    timing = rows(data, r"V16 t=(\d+):(\d+) p=(\d+)/(\d+) s=(\d+)/(\d+) w=(\d+)/(\d+) backboardd\b")
    if timing:
        totals = [sum(v) for v in zip(*timing)]
        yield (f"backboardd timing windows={len(timing)} pipeline={totals[2]}/{totals[3]}ms "
               f"submit={totals[4]}/{totals[5]}ms wait={totals[6]}/{totals[7]}ms")
    spans = rows(data, r"V39 slow backboardd pass=(\d+):(\d+) lock_us=(\d+)")
    pauses = rows(data, r"Sumire submit id=(\d+) swap=\d+ tick=(\d+) dt_us=(\d+)")
    # Only the logged spans are measured. Merge overlaps rather than
    # double-counting the same ticks in an input-to-submit interval.
    for i, end, us in pauses:
        if us < 500000:
            continue
        start = end - (us * 192 // 10)
        until = start
        total = count = 0
        for a,b,_ in sorted(spans):
            if b <= start or a >= end or b <= a:
                continue
            count += 1
            total += max(0, min(b,end) - max(until,a))
            until = max(until,b)
        yield (f"long submit id={i} duration_ms={us/1000:.1f} "
               f"logged_slow_enc_spans={count} overlap_ms={total/19200:.1f}")


LINK_FIELDS = {
    "tx": "mode kicks busy armed capped defers stat fifo irq timeout pll",
    "traffic": "near busy waits capped moved us peak stat",
    "verify": "enabled copied diff px later altered drift rough peak cost_us max_us slow",
    "usage": "pub inc dec traps live peak close missing invalid busy_write",
}
LINK_HEX = {"stat", "fifo", "irq", "timeout", "pll"}
LINK_TOTALS = ("tx.kicks tx.busy tx.defers traffic.near traffic.busy traffic.waits traffic.capped "
               "traffic.us verify.copied verify.diff verify.later verify.altered verify.rough "
               "verify.cost_us usage.inc usage.dec usage.busy_write").split()


def link_snapshots(data):
    """Skip torn records. Status flags are sticky, never cumulative error counts."""
    samples = {}
    for part, fields in LINK_FIELDS.items():
        keys = fields.split()
        record = " ".join(k + (r"=([a-fA-F0-9]+)" if k in LINK_HEX else r"=(\d+)") for k in keys)
        for m in re.finditer(r"^Sumire " + part + r" tick=(\d+) " + record + r"[ \t]*$", data.replace("\r",""), re.M):
            t = int(m[1])
            s = samples.setdefault(t, {})
            for k, v in zip(keys, m.groups()[1:]):
                s[f"{part}.{k}"] = int(v, 16 if k in LINK_HEX else 10)
    return samples


def link_report(data):
    for line in re.findall(r"Sumire link (?:inactive )?tick=\d+ (?:next=\d+ )?ctrl=[a-fA-F0-9]+ stat=[a-fA-F0-9]+"
                           r"(?: fifo=[a-fA-F0-9]+ irq=[a-fA-F0-9]+ timeout=[a-fA-F0-9]+ pll=[a-fA-F0-9]+)?",data)[-4:]:
        yield line
    samples = link_snapshots(data)
    for part, fields in LINK_FIELDS.items():
        tick = max((t for t,v in samples.items() if part+"."+fields.split()[0] in v),default=None)
        if tick is None:
            continue
        s = samples[tick]
        output = []
        for key in fields.split():
            val = s[part+"."+key]
            output.append(key+"="+(hex(val) if key in LINK_HEX else str(val)))
        yield f"Sumire {part} tick={tick} " + " ".join(output)
        if part=="tx" and s["tx.kicks"]:
            yield (f"DSI flags observed cmd_fifo_0x80={int(bool(s['tx.fifo'] & 0x80))} "
                   f"lane_0xcccc0000={int(bool(s['tx.fifo'] & 0xcccc0000))} "
                   f"irq_error={int(bool(s['tx.irq'] & (1 << 24)))} "
                   f"pll_unlock={int(bool(s['tx.pll'] & (1 << 16)))}")


PANEL_RX = re.compile(
    r"^Sumire mdp tick=(\d+) mode=([EHJKLZ]) epoch=(\d+) shown=([01]) irq=([\da-f]+) "
    r"polls=(\d+) busy=(\d+) line=(\d+) out_lt_pp=(\d+) peak=(\d+) fifo=([\da-f]+) timeout=([\da-f]+)[ \t]*$", re.M)


def panel_report(data):
    """Separate commanded modes, actual transfers and measured signatures."""
    data = data.replace("\r", "")
    records = [
        r"mdss tick=\d+ rev=[a-f0-9]+ mdp=[a-f0-9]+ sel=[a-f0-9]+ ctl=[a-f0-9]+ layers=[a-f0-9]+ "
        r"pipe=[a-f0-9]+ fmt=[a-f0-9]+ unpack=[a-f0-9]+ stride=\d+ irq=[a-f0-9]+ eligible=[01]",
        r"scan tick=\d+ " + " ".join(k+"=[a-f0-9]+" for k in
            "tear vs ht init start thresh out pp wm0 wm1 wm2 qos fetch".split()),
        r"smp tick=\d+ fetch=\d+ rd=\d+ wr=\d+ unequal=\d+",
        r"panelrefuse tick=\d+ mode=[A-Z] eligible=[01] aux=[01] restore=[01]",
        r"restored tick=\d+ normal=[12]",
    ]
    for pat in records:
        for line in re.findall(r"^Sumire "+pat+r"[ \t]*$", data, re.M)[-3:]:
            yield line
    status = list(PANEL_RX.finditer(data))
    if status:
        m = status[-1]
        yield m[0]
        yield f"MDP flags intf1_underrun={int(bool(int(m[5],16) & (1<<26)))}"
    p = re.compile(r"^Sumire panel tick=(\d+) mode=([HJKLZ]) auto=([01]) active=\d+ frames=(\d+) "
                   r"replay=(\d+) alt=(\d+) skip=(\d+) clones=(\d+) clone_us=(\d+) "
                   r"slow=(\d+) peak=(\d+) cost=(\d+) checks=(\d+) wrong=(\d+)[ \t]*$",re.M)
    sig = re.compile(r"^Sumire misr tick=(\d+) mode=([HJKLZ]) lm=(\d+) pairs=(\d+) diff=(\d+) "
                     r"missed=(\d+) block=(\d+) link=(\d+) pairs2=(\d+) diff2=(\d+) "
                     r"missed2=(\d+) block2=(\d+)[ \t]*$",re.M)
    end = re.compile(r"^Sumire panelend tick=(\d+) old=([HJKLZ]) reason=(\d+) restore=[01][ \t]*$",re.M)
    endings = {(m[1],m[2]):m[3] for m in end.finditer(data)}
    signatures = {(m[1],m[2]):m for m in sig.finditer(data)}
    snapshots = list(p.finditer(data))
    for m in snapshots:
        key = m[1],m[2]
        if key not in endings and m is not snapshots[-1]:
            continue
        label = "auto" if int(m[3]) else "manual"
        reason = endings.get(key, "open")
        base = (f"display {m[2]}@{m[1]} {label} end={reason} frames={m[4]} repeats={m[5]} "
                f"alternate={m[6]} skipped={m[7]} clones={m[8]} clone_us={m[9]}")
        if m[2] in "KLZ":
            cost = f"{int(m[12])/int(m[13])/1000:.2f}" if int(m[13]) else "-"
            yield base+f" mean_copy_ms={cost} peak_us={m[11]} slow={m[10]} checks={m[13]} wrong={m[14]}"
            continue
        s = signatures.get(key)
        if s is None:
            yield base+" misr=unobserved"
            continue
        def result(i):
            changed = f"{s[i+2]}/{s[i+1]}" if int(s[i+1]) else "-"
            return f"{s[i]} diff={changed} missed={s[i+3]} blocked={s[i+4]}"
        yield base+" mixer="+result(3)+" interface="+result(8)


def sync_report(data):
    """Quantify only paired, monotonic snapshots within one sync epoch."""
    data = data.replace("\r", "")
    for label, keys in [
        ("wire", "trig lane lane_ctrl phyerr eot clkout cmd dcs stream size"),
        ("clocks", "vsync src cfg mdp pclk byte pcfg m n d bcfg"),
    ]:
        pat = r"^Sumire " + label + r" tick=\d+ " + " ".join(k+r"=[a-f0-9]+" for k in keys.split())
        for row in re.findall(pat + r"[ \t]*$", data, re.M)[-3:]:
            # In v45 the legacy register label came from the wrong offset.
            has_46 = re.search(r"^Sumire (?:v(?:46|47):|poll tick=|keyprobe |squares tick=|sweep tick=)", data, re.M)
            if "Sumire v45:" in data or (not has_46 and "Sumire sync tick=" in data):
                row = row.replace(" pclk=", " raw_2334=")
            yield row
    for row in re.findall(r"^Sumire phy tick=\d+ timing=[a-f0-9]+(?:,[a-f0-9]+){11}[ \t]*$", data, re.M)[-3:]:
        yield row
    sensor = re.findall(
        r"^Sumire sensor tick=(\d+) cfg=([a-f0-9]+) reads=\d+ ones=\d+ edges=\d+ gaps=\d+ dur_us=\d+ "
        r"tracking=[01] period=(\d+) ok=(\d+) miss=(\d+)[ \t]*$", data, re.M)
    if sensor:
        ok = [int(r[2]) for r in sensor if 307200 <= int(r[2]) <= 332800]
        span = f"{min(ok)/19200:.3f}..{max(ok)/19200:.3f}" if ok else "-"
        yield f"TE logged_period_ms={span} last_reported_ok={sensor[-1][3]} miss={sensor[-1][4]}"
    # The old and new modes share a timestamp at a switch. Never key solely by tick.
    phase = {}
    for m in re.finditer(
            r"^Sumire phase45 tick=(\d+) epoch=(\d+) q0=(\d+) q1=(\d+) q2=(\d+) q3=(\d+) unknown=(\d+) "
            r"us=(\d+) peak=(\d+) late_us=(\d+) slow=(\d+) wide=(\d+) phyerr=([0-9a-f]+)[ \t]*$", data, re.M):
        phase[(m[1],m[2])] = (tuple(map(int, m.groups()[2:-1])), int(m[13],16))
    frames = {}
    for m in re.finditer(
            r"^Sumire sync tick=(\d+) mode=([0-6]) epoch=(\d+) period=\d+ starts=(\d+) plan=(\d+) hit=(\d+) "
            r"late=(\d+) stale=(\d+) bypass=(\d+) cancel=(\d+)[ \t]*$",data,re.M):
        key = m[1],m[3]
        if key not in phase:
            continue
        values, raw = phase[key]
        if sum(values[:5]) != int(m[4]):
            continue
        row = int(m[1]), tuple(map(int,m.groups()[3:])) + values, raw
        frames.setdefault((m[3],m[2]),[]).append(row)
    for (epoch,mode), sample in frames.items():
        if len(sample) < 2:
            continue
        if any(b[0] <= a[0] or any(y < x for x,y in zip(a[1],b[1])) for a,b in zip(sample, sample[1:])):
            continue
        first,last = sample[0],sample[-1]
        vals = [b-a for a,b in zip(first[1],last[1])]
        n,plan,hit,late,stale,bypass,cancel = vals[:7]
        q0,q1,q2,q3,unk,us,peak,late_us,slow,wide = vals[7:]
        if not n and not plan:
            continue
        mean = f"{us/(hit+late)/1000:.2f}" if hit+late else "-"
        yield (f"sync {mode}/{epoch} starts={n} planned={plan} hit={hit} late={late} "
               f"no_ref={stale} bypass={bypass} cancelled={cancel} q={q0},{q1},{q2},{q3} unknown={unk} "
               f"mean_after_copy_ms={mean} over25={slow} wide={wide} phy_flags={last[2] & 0x11111:#x}")


def sweep_report(data):
    """Separate new frames from repeat STARTs. A marker is a logged START, not proof of screen content."""
    data = data.replace("\r", "")
    poll = rows(data, r"(?m)^Sumire poll tick=(\d+) retained=(\d+) slides=(\d+) lost=(\d+) window_us=(\d+)[ \t]*$")
    if poll:
        _, kept, slides, lost, us = poll[-1]
        yield f"TE poll retained={kept} slides={slides} lost={lost} window_ms={us/1000:.2f}"
    for t, awake in rows(data, r"(?m)^Sumire sweeprefuse tick=(\d+) awake=([01])[ \t]*$"):
        yield f"sweep refused tick={t} awake={awake}"
    seen = set(rows(data, r"(?m)^Sumire squares tick=(\d+) mode=([1-5])[ \t]*$"))
    for row in rows(data,
            r"(?m)^Sumire sweep tick=(\d+) mode=([1-5]) reason=([0-3]) visible=(\d+) real=(\d+) "
            r"repeats=(\d+) hit=(\d+) late=(\d+) missed=(\d+) stale=(\d+) us=(\d+) peak=(\d+)[ \t]*$"):
        end, mode, reason, begin, real, n, hit, late, missed, stale, us, peak = row
        if (hit + late != n or us > n*peak or peak > us or begin > end or (n and not begin)
                or (begin and not real) or (not reason and (not begin or end-begin < 4*19200000))):
            continue
        length = f"{(end-begin)/19200:.1f}" if begin else "-"
        mean = f"{us/n:.1f}" if n else "-"
        tag = "paired" if (begin,mode) in seen else "unknown"
        state = ("complete", "command", "inactive", "timeout")[reason]
        yield (f"sweep {mode} {state} label={tag} ms={length} real={real} repeats={n} "
               f"hit={hit} late={late} missed={missed} stale_checks={stale} mean_us={mean} peak_us={peak}")


def probe_report(data):
    """Match an isolated key-down to the sampler anchor. Do not infer service activity."""
    data = data.replace("\r", "")
    keys = [(int(t), int(i), key) for i,key,t in re.findall(
        r"^Sumire event id=(\d+) key=(e9|ea) down=1 tick=(\d+) off=0[ \t]*$", data, re.M)]
    shots = {}
    for stamp, base, step in rows(data, r"(?m)^Sumire keyprobe tick=(\d+) base=(\d+) step=([0-3])[ \t]*$"):
        if base and base <= stamp < base+600*19200:
            shots.setdefault(base, []).append((step, stamp))
    for base, entries in sorted(shots.items()):
        matches = [(i,k) for t,i,k in keys if 0 <= base-t < 20*19200]
        if (len(matches) != 1 or any(i >= j or t >= u for (i,t),(j,u) in zip(entries,entries[1:]))):
            continue
        seq, key = matches[0]
        offsets = {i: f"{(t-base)/19200:.2f}" for i,t in entries}
        yield f"keyprobe id={seq} key={key} request_ms=" + ",".join(offsets.get(i,"-") for i in range(4))


def volume_report(data):
    """A nearby marker shows temporal proximity only. Never infer a HUD or sound."""
    data = data.replace("\r", "")
    hal = sorted(rows(data,r"(?m)^Sumire HAL tick=(\d+) event=([1-9]|1[0-7]) value=(\d{1,4})[ \t]*$"))
    hal = [(t,e,v) for t,e,v in hal if v<=1000]
    if "Sumire audio: OP2NullAudio extent read" in data:
        yield "HAL extent read"
    if not hal:
        return
    counts = Counter(e for t,e,v in hal)
    names = ("factory","init","listed","read","changed","same","notify_error")
    yield "HAL logged " + " ".join(f"{s}={counts[i]}" for i,s in enumerate(names,1))
    if any(i >= 8 for i in counts) or "Sumire keyprobe ready=" in data:
        extra = ("control_class", "device_level", "default_scope", "start_io", "add_client",
                 "device_writable_query", "control_writable_query", "scope", "device_get", "device_set")
        yield "HAL detail " + " ".join(f"{s}={counts[i]}" for i,s in enumerate(extra,8))
    keys = sorted((int(t),int(i),key) for i,key,t in re.findall(
        r"^Sumire event id=(\d+) key=(e9|ea) down=1 tick=(\d+) off=0[ \t]*$",data,re.M))
    if keys:
        kicks = {i:t for i,t in rows(data,r"Sumire kick id=(\d+) swap=\d+ tick=(\d+) dt_us=\d+")}
        dt = [(kicks[i]-t)/19200 for t,i,key in keys if i in kicks and kicks[i]>=t]
        span = f"{min(dt):.3f}..{max(dt):.3f}" if dt else "-"
        changes = 0
        for index,(tick,seq,key) in enumerate(keys):
            stop = min(tick+19200000, keys[index+1][0] if index+1 < len(keys) else tick+19200000)
            for when,event,value in hal:
                if tick <= when < stop and event in (5,6):
                    changes += 1
                    yield f"HAL near id={seq} key={key} dt_ms={(when-tick)/19200:.2f} set={value} changed={event==5}"
        yield (f"volume up={sum(key=='e9' for t,i,key in keys)} down={sum(key=='ea' for t,i,key in keys)} "
               f"kicks={len(dt)} kick_ms={span} near_set={changes}")


def pcm_windows(data):
    """Return valid HAL reports only. Frame counters cover the reported windows only."""
    for tick, flags, frames, active in rows(data.replace("\r", ""),
            r"(?m)^Sumire PCM tick=([0-9]{1,20}) flags=([0-9]{1,4}) "
            r"frames=([0-9]{1,7}) nonzero=([0-9]{1,7})[ \t]*$"):
        if (tick < 1 << 64 and flags & 1 and flags <= 1023 and active <= frames <= 48000 * 60
                and (not frames or flags & 8) and (not flags & (64 | 128 | 256) or flags & 8)):
            yield tick, flags, frames, active


def pcm_report(data):
    """Do not infer physical playback from observing WriteMix."""
    windows = list(pcm_windows(data))
    if not windows:
        return
    flags = 0
    for _, observed, _, _ in windows:
        flags |= observed
    labels = ("ready", "will", "start", "write", "stop", "layout_error", "nonfinite",
              "left_s16", "right_s16", "format_error")
    yield "V56 PCM seen=" + ",".join(label for i, label in enumerate(labels) if flags & (1 << i))
    yield (f"V56 PCM windows={len(windows)} sampled_frames={sum(w[2] for w in windows)} "
           f"nonzero={sum(w[3] for w in windows)} active_windows={sum(w[3] > 0 for w in windows)}")
    if any(w[3] for w in windows):
        yield f"V56 PCM first_active_report_tick={next(w[0] for w in windows if w[3])}"


PHOTO_TARGETS = ("MobileSlideShow", "Preferences", "assetsd", "PhotosWidget")


def service_report(data, lab=59):
    """A cached page read does not establish that the job ran."""
    for two, valid, peak, temp, throttled in rows(data, r"(?m)^Sumire TSENS two_point=([01]) "
            r"valid=([0-9]{1,2}) peak=(-?[0-9]{1,2}) max_c=(-?[0-9]{1,4}) throttled=([01])[ \t]*$"):
        if valid == 0 and peak == -1 and temp == -1000:
            yield f"V{lab} TSENS no valid reading"
        elif 1 <= valid <= 16 and 0 <= peak < 16 and -40 < temp < 150:
            mode = "two_point" if two else "defaults"
            yield f"V{lab} TSENS {mode} valid={valid} hottest={peak} soc_c={temp} limited={throttled}"
    for item, in rows(data, r"(?m)^Sumire servicepage id=([0-3])[ \t]*$"):
        yield f"V{lab} page " + ("tone_plist", "tone_binary", "assets_plist", "assets_binary")[item]
    for app, caller, op, err in rows(data, r"(?m)^Sumire photoquery app=([01]) from=([01]) "
                                    r"op=([0-3]) err=([0-9]{1,3})[ \t]*$"):
        target = ("MobileSlideShow", "assetsd")[app]
        source = ("self", "tccd")[caller]
        field = ("status", "identity", "cdhash", "team")[op]
        yield f"V{lab} lookup {target} from={source} {field} errno={err}"
    if lab >= 60:
        for due, in rows(data, r"(?m)^Sumire tone due=([0-9]{1,20})[ \t]*$"):
            if 0 < due < 1 << 64:
                yield f"V{lab} tone due={due}"
        if re.search(r"(?m)^(?:OP2 GPU user: )?V60 tone waiting[ \t]*$", data):
            yield f"V{lab} tone waiting"
    for name, status in re.findall(r"(?m)^(?:OP2 GPU user: )?V" + str(min(lab, 60)) + r" tone (spawn|exit)=(-?[0-9]{1,3})[ \t]*$", data):
        yield f"V{lab} tone {name}={status}"
    for gate, mobile in rows(data, r"(?m)^(?:OP2 GPU user: )?V" + str(min(lab, 60)) + r" tone gate=(0|1|58) mobile=([01])[ \t]*$"):
        yield f"V{lab} tone gate={gate} mobile={mobile}"


STOCK_APPS = ("Music FaceTime MobileCal MobileMail Maps Weather MobileNotes Reminders Stocks "
              "News AppleTV MobileStore Books Home Tips Podcasts FindMyFriends Contacts Files "
              "Bridge VoiceMemos Compass Calculator Fitness").split()
STOCK_ACTORS = ("lsd", "installd", "Calculator", "Contacts", "Stocks", "MobileSlideShow",
                "assetsd", "tccd", "medialibraryd", "itunescloudd",
                "MobileCal", "Reminders", "VoiceMemos", "FaceTime", "Tips", "MobileStore", "AppleTV", "Fitness",
                "dataaccessd", "contactsd", "accountsd", "Home", "Compass", "Camera", "MobileMail",
                "MobileNotes", "Music", "Maps", "Weather", "FindMyFriends", "Books", "Files",
                "Podcasts", "Bridge", "News", "PhotosWidget")
STOCK_FILES = ("", "privacy_store", "photos_store", "media_store", "media_wal", "media_shm",
               "calculator_info", "contacts_info", "stocks_info", "catalog", "catalog_temp",
               "media_folder", "other_media_store", "address_book", "address_wal", "address_shm",
               "address_images", "calendar", "accounts", "privacy_wal", "privacy_shm",
               "photos_wal", "photos_shm", "address_folder", "photos_folder", "contacts_folder",
               "photo_data", "address_journal", "metal_module", "metal_info", "photos_info")


def full_report(data):
    """Свидетельства передачи, проверки сжатых групп и установки различаются."""
    end = r"[ \t]*$"
    ready = re.search(r"(?m)^Sumire v70 USB ready bytes=123781120 code=97695aad" + end, data)
    if ready:
        yield "V70 USB requested bytes=123781120"
    finish = re.search(r"(?m)^Sumire v70 USB finished=([0-9]{1,9}) rc=([0-9]{1,3}) ms=([0-9]{1,8})" + end, data)
    passed = False
    if finish and ready and ready.end() < finish.start():
        size, rc, ms = map(int, finish.groups())
        if size <= 123781120 and (rc or size == 123781120):
            yield f"V70 USB received={size} errno={rc} ms={ms}"
            passed = not rc
    verified = re.search(r"(?m)^Sumire v70 groups=3721 pieces=119054 verified" + end, data)
    published = re.search(r"(?m)^Sumire v70 full ready pages=75938 groups=3721 bytes=123781120" + end, data)
    final = re.search(r"(?m)^Sumire audio: validated 75938 root blocks in RAM" + end, data)
    rejected = re.search(r"(?m)^Sumire v70 full rejected rc=([1-9][0-9]{0,2}) fallback=13" + end, data)
    if rejected:
        yield f"V70 full rejected errno={int(rejected[1])}"
    if passed and verified and published and final and not rejected and (
            finish.end() < verified.start() < published.start() < final.start()):
        yield "V70 full verified pages=75938 groups=3721"
    if re.search(r"(?m)^Sumire audio: validated 9410 root blocks in RAM" + end, data):
        yield "V70 embedded verified pages=9410"
    for hit, miss in rows(data, r"(?m)^Sumire v70 cache hit=([0-9]{1,10}) miss=([0-9]{1,10})" + end)[-1:]:
        if max(hit,miss) < 1 << 32:
            yield f"V70 cache hits={hit} misses={miss}"


def access_report(data, lab):
    """Keep the caller's public status separate from metadata and the SpringBoard control."""
    end = r"[ \t]*$"
    targets = ("Contacts", "MobileSlideShow", "PhotosWidget", "SpringBoard")
    last = 4 if lab >= 71 else 3
    status = ("undetermined", "restricted", "denied", "authorized", "unavailable", "abi", "unknown", "exception")
    for app, code in re.findall(rf"(?m)^(?:OP2 GPU user: )?V{lab} access app=([1-{last}]) (begin|state=[0-7])" + end, data):
        state = code if code == "begin" else status[int(code[-1])]
        yield f"V{lab} access {targets[int(app)-1]} {state}"
    kinds = ("metadata", "status", "identity")
    for app, service, kind, err in rows(data, rf"(?m)^Sumire v{lab} request app=([0-3]) service=([01]) "
                                       r"kind=([0-2]) err=([0-9]{1,3})" + end):
        target = ("Contacts", "contactsd", "MobileSlideShow", "PhotosWidget")[app]
        source = "tccd" if service else "self"
        yield f"V{lab} request {target} from={source} {kinds[kind]} errno={err}"


def endpoint_report(data, lab):
    """The first 106 marker precedes the local readbacks. It cannot identify later callers."""
    checks = [tick for tick, in rows(data, r"(?m)^Sumire tone tick=([0-9]{1,20}) "
                                      r"step=106 status=0 value=1[ \t]*$") if 0 < tick < 1 << 64]
    boundary = checks[0] if len(checks) == 1 else None
    labels = ("selector_class", "current_item", "available_items", "item_kind", "item_name",
              "source", "sources", "actual_rate", "buffers", "layout")
    count = 0
    for tick, event, value in rows(data, r"(?m)^Sumire HAL tick=([0-9]{1,20}) "
                                   r"event=([1-9]|[12][0-9]|30) value=([0-9]{1,4})[ \t]*$"):
        if not 0 < tick < 1 << 64 or (value > 1000 if event <= 20 else value != 1):
            continue
        count += 1
        if count > 96 or event <= 20:
            continue
        phase = "unknown" if boundary is None or tick == boundary else "before" if tick < boundary else "after"
        yield f"V{lab} HAL property={labels[event-21]} relative_to_probe={phase} tick={tick}"
    if count >= 96:
        yield f"V{lab} HAL log_limit=96"


def catalog_report(data, lab):
    pre = rf"(?m)^(?:OP2 GPU user: )?V{lab} stock "
    end = r"[ \t]*$"
    labels = ("missing", "installed", "protected", "invalid", "unregistered", "unknown", "exception")
    if lab >= 68:
        for packed, raw in rows(data, r"(?m)^Sumire zlib packed=(\d{1,8}) expanded=(\d{1,8})" + end):
            if (packed, raw) == {68: (7130780, 31520141), 69: (8317851, 38879233),
                                70: (8318512, 38883365), 71: (8320145, 38883365)}.get(lab):
                yield f"V{lab} stock expanded bytes={raw} wire={packed}"
        for step, err, saved in rows(data, r"(?m)^Sumire catalog step=([1-7]) err=([0-9]{1,3}) saved=([01])" + end):
            if bool(saved)==(step==7) and bool(saved)==(err==0):
                yield f"V{lab} catalog step={step} errno={err} saved={saved}"
        for line in re.findall(pre + r"(pending|open unavailable)" + end, data):
            yield f"V{lab} stock {line}"
        for slot, state in rows(data, pre + r"slot=([0-9]{1,2}) state=([1-6])" + end):
            if 1 <= slot <= len(STOCK_APPS):
                yield f"V{lab} stock {STOCK_APPS[slot-1]} state={labels[state]}"
    else:
        for code, needed in rows(data, pre + r"refresh=([0-4]) needed=([0-9]{1,2})" + end):
            if needed <= 24 and (code == 0) == (needed == 0):
                state = ("unneeded", "accepted", "declined", "unavailable", "exception")[code]
                yield f"V{lab} stock refresh={state} needed={needed}"
        for line in re.findall(pre + r"(pending|refresh begin|open unavailable)" + end, data):
            yield f"V{lab} stock {line}"
        for slot, before, after in rows(data, pre + r"slot=([0-9]{1,2}) before=([1-6]) after=([0-6])" + end):
            if 1 <= slot <= len(STOCK_APPS):
                yield f"V{lab} stock {STOCK_APPS[slot-1]} before={labels[before]} after={labels[after]}"
    for code, slot in rows(data, pre + r"native=([0145]) slot=([0-9]{1,2})" + end):
        if 1 <= slot <= len(STOCK_APPS):
            state = {0: "placed", 1: "existing", 4: "unavailable", 5: "rollback"}[code]
            yield f"V{lab} stock {STOCK_APPS[slot-1]} native={state}"
    actors = 36 if lab >= 70 else 35 if lab >= 69 else 18 if lab >= 68 else 10
    for actor, in rows(data, r"(?m)^Sumire stock active=([0-9]|[1-3][0-9])" + end):
        if actor >= actors:
            continue
        yield f"V{lab} process {STOCK_ACTORS[actor]} open_seen"
    events = Counter(rows(data, r"(?m)^Sumire stock file actor=([0-9]|[1-3][0-9]) item=([1-9]|[1-2][0-9]|30) "
                          r"write=([01]) err=([0-9]{1,3})" + end))
    for (actor, item, write, err), count in sorted(events.items()):
        if actor >= actors or item > (30 if lab >= 70 else 27 if lab >= 69 else 12):
            continue
        yield (f"V{lab} file {STOCK_ACTORS[actor]} {STOCK_FILES[item]} "
               f"write={write} err={err} samples={count}")


def home_report(data, lab=62):
    """Separate missing resources from actual placement. Ignore unrelated log text."""
    pre = rf"(?m)^(?:OP2 GPU user: )?V{lab} "
    registration = r"(?m)^(?:OP2 GPU user: )?V62 "
    end = r"[ \t]*$"
    for app, found, abi, installed, dummy, prohibited, bundle, container in rows(data,
            registration + r"registration app=([0-9]) found=([01]) abi=([01]) installed=([01]) "
            r"placeholder=([01]) prohibited=([01]) bundle=([01]) container=([01])" + end):
        if (abi and not found) or (not abi and any([installed, dummy, prohibited, bundle, container])):
            continue
        if (app == 2 and lab < 64) or (app >= 3 and lab < 66) or (app >= 6 and lab < 69):
            continue
        name = ("MobileSlideShow", "Preferences", "Camera", "Calculator", "Contacts", "Stocks",
                "Reminders", "AppleTV", "Home", "Compass")[app]
        if not abi:
            yield f"V{lab} registration {name} found={found} status=unknown"
        else:
            yield (f"V{lab} registration {name} installed={installed} placeholder={dummy} "
                   f"prohibited={prohibited} bundle={bundle} container={container}")
    if lab >= 67:
        yield from catalog_report(data, lab)
    if lab == 66:
        for app, stage in rows(data, pre + r"stock app=([0-2]) stage=([0-6])" + end):
            name = ("Calculator", "Contacts", "Stocks")[app]
            outcome = ("files_missing", "registered", "protected", "api_missing",
                       "submitted", "denied", "exception")[stage]
            yield f"V{lab} stock {name} {outcome}"
    if lab >= 66:
        for target, code in re.findall(pre + r"stock (native|camera)=([0145])" + end, data):
            label = {"0": "placed", "1": "existing", "4": "unavailable", "5": "rollback"}[code]
            yield f"V{lab} stock {target} {label}"
        for status in re.findall(pre + r"stock (open accepted|open refused|exception)" + end, data):
            yield f"V{lab} stock {status}"
    events = r"begin|asleep|awake|unavailable" if lab >= 64 else r"begin|timeout|unavailable"
    for line in re.findall(pre + rf"(home (?:{events})|registration (?:exception|unavailable))" + end, data):
        yield f"V{lab} " + line
    for i, in rows(data, pre + r"home exception=([0-9]{1,2})" + end):
        if i <= 24:
            yield f"V{lab} home exception={i}"
    for i, cause in rows(data, pre + r"home slot=([0-9]{1,2}) status=([2-5])" + end):
        if 1 <= i <= 24:
            why = ("missing", "artwork", "refused", "rollback")[cause-2]
            yield f"V{lab} home slot={i} failure={why}"
    for marks in rows(data, pre + r"home placed=([0-9]{1,2}) existing=([0-9]{1,2}) missing=([0-9]{1,2}) "
            r"artwork=([0-9]{1,2}) refused=([0-9]{1,2}) rollback=([0-9]{1,2})" + end):
        if sum(marks) == 24:
            yield (f"V{lab} " + "home placed={} existing={} missing={} artwork={} refused={} rollback={}".format(*marks))


def audioqueue_report(data, lab=58):
    """Interpret the short output-only trial independently of HAL counters."""
    steps = ("", "launch", "category", "activate", "outputs", "rate", "channels",
             "queue", "allocate", "enqueue", "start", "clock_100ms", "clock_500ms",
             "returned", "stop", "dispose", "deactivate", "exception", "gate", "done")
    limits = (0, 0, 1, 1, 128, 384000, 128, 1, 5, 6, 0, 480000, 480000, 6, 0, 0, 1, 0, 0, 0)
    if lab >= 61:
        steps += ("preferred_rate", "select_device", "device_rate", "device_channels",
                  "live_outputs", "live_rate")
        limits += (1, 1, 384000, 128, 128, 384000)
    if lab >= 62:
        for phase in ("before", "failed"):
            steps += tuple(phase + "_" + item for item in ("device_rate", "device_channels", "outputs", "rate"))
            limits += (384000, 128, 128, 384000)
    if lab >= 63:
        steps += ("before_device", "live_device", "failed_device")
        limits += (3, 3, 3)
    if lab >= 65:
        steps += ("queue_resolved", "default_resolved", "op2_resolved", "queue_is_default",
                  "queue_is_op2", "default_is_op2", "transport", "queue_plugin",
                  "op2_alive", "op2_default_capable", "op2_running")
        limits += (1, 1, 1, 1, 1, 1, 3, 2, 1, 1, 1)
    if lab >= 67:
        steps += ("default_uid_read", "devices", "default_transport", "default_plugin", "unreadable_devices")
        limits += (1, 32, 3, 2, 32)
    if lab >= 68:
        steps += ("direct_api", "direct_op2", "direct_stream", "direct_format", "direct_create",
                  "direct_start", "direct_calls", "direct_frames", "direct_bad", "direct_stop",
                  "direct_destroy", "direct_nonzero", "media_schema")
        limits += (1, 1, 1, 1, 1, 1, 480000, 480000, 480000, 0, 0, 480000, 1)
    if lab >= 69:
        steps += ("remote_component", "remote_instance", "remote_input_off", "remote_output_on",
                  "remote_format", "remote_callback", "remote_initialize", "remote_readback",
                  "remote_op2", "remote_default_unchanged", "remote_start", "remote_stop",
                  "remote_uninitialize", "remote_dispose", "remote_calls", "remote_frames",
                  "remote_bad", "remote_nonzero")
        limits += (1,)*11 + (0,)*3 + (480000,)*4
    if lab >= 70:
        for phase in ("idle", "active", "stopped"):
            steps += tuple(f"remote_{phase}_{key}" for key in ("device", "anywhere", "stream", "unit", "rate", "channels"))
            limits += (1, 1, 1, 1, 384000, 128)
        steps += ("remote_outputs", "remote_session_rate", "remote_session_exception")
        limits += (128, 384000, 0)
    if lab >= 71:
        steps += ("photo_dirs_created", "endpoint_probe", "speaker_source", "speaker_sources",
                  "stereo_buffers", "stereo_layout", "actual_rate_48k")
        limits += (7, 1, 1, 1, 1, 1, 1)
    for tick, step, status, value in rows(data, r"(?m)^Sumire tone tick=([0-9]{1,20}) "
            r"step=([1-9]|[1-9][0-9]|10[0-9]|11[01]) status=(-?[0-9]{1,10}) value=([0-9]{1,10})[ \t]*$"):
        if not (0 < tick < 1 << 64 and -(1 << 31) <= status < 1 << 31):
            continue
        if step >= len(steps) or (lab >= 69 and 57 <= step <= 64):
            continue
        if step in (11, 12) and value == 0xffffffff:
            value = "invalid"
        elif value > limits[step]:
            continue
        if step >= 34 and status and value:
            continue
        if (step == 105 and not 0 <= status <= 255) or (step == 106 and (status, value) != (0, 1)):
            continue
        if 34 <= step <= 36:
            value = ("unknown", "OP2NullAudio", "virtual", "other")[value]
        if step in (43, 50):
            value = ("unknown", "built-in", "virtual", "other")[value]
        if step in (44, 51):
            value = ("unknown", "VirtualAudio", "other")[value]
        yield f"V{lab} tone {steps[step]} status={status} value={value} tick={tick}"
    copies = Counter(rows(data, r"(?m)^Sumire metacopy app=([0-3]) from=([012]) "
                          r"state=([123]) err=([0-9]{1,3})[ \t]*$"))
    for (app, caller, state, err), count in sorted(copies.items()):
        if app == 3 and lab < 60:
            continue
        target = PHOTO_TARGETS[app]
        source = ("self", "tccd", "other")[caller]
        kind = ("", "empty", "size", "full")[state]
        yield f"V{lab} copy {target} from={source} {kind} errno={err} x{count}"
    for app, item, op, err in rows(data, r"(?m)^Sumire photofs app=([0-7]) item=([0-9]|1[0-3]) "
                                 r"op=([0-3]) err=([0-9]{1,3})[ \t]*$"):
        if lab < 69 and (app > 2 or item > 6):
            continue
        caller = ("MobileSlideShow", "assetsd", "tccd", "Contacts", "contactsd",
                  "dataaccessd", "accountsd", "Reminders")[app]
        leaf = ("Media", "DCIM", "PhotoData", "MISC", "Photos.sqlite", "assetsd-cache", "TCC.db",
                "AddressBook", "AddressBook.sqlitedb", "AddressBookImages.sqlitedb", "Contacts",
                "Accounts3.sqlite", "Photos", "Calendar.sqlitedb")[item]
        operation = ("open", "access", "stat", "mkdir")[op]
        yield f"V{lab} filesystem {caller} {leaf} {operation} errno={err}"


def photo_report(data, lab):
    """Keep the profile request, daemon samples and metadata observations separate."""
    for state, request in rows(data, r"(?m)^Sumire photojob state=([012]) request=([01])[ \t]*$"):
        if request and state != 1:
            continue
        mode = ("unspecified", "disabled", "enabled")[state]
        yield f"V{lab} assetsd profile={mode} request={request}"
    counts = Counter(rows(data, r"(?m)^Sumire metadata app=([0-3]) from=([012]) state=([0-3])[ \t]*$"))
    for app, caller, state in sorted(counts):
        if app == 3 and lab < 60:
            continue
        target = PHOTO_TARGETS[app]
        source = ("self", "tccd", "other")[caller]
        result = ("error", "empty", "short_buffer", "present")[state]
        yield f"V{lab} metadata {target} from={source} {result} x{counts[app, caller, state]}"
    if lab >= 60:
        sizes = Counter(rows(data, r"(?m)^Sumire metasize app=([0-3]) from=([012]) match=([01])[ \t]*$"))
        for (app, caller, match), count in sorted(sizes.items()):
            source = ("self", "tccd", "other")[caller]
            yield f"V{lab} metadata_length {PHOTO_TARGETS[app]} from={source} match={match} x{count}"


def hud_report(data):
    """Use the exact button timestamp. A view query is not proof of photons."""
    data = data.replace("\r", "")
    prefix = r"(?m)^(?:OP2 GPU user: )?V(48|49|50|51|52|53|54) "
    av = [p for p in rows(data, prefix +
          r"av key=(\d+) route=([012]) abi=([0-3]) ring=(\d+) media=(\d+) cat=([0-3]) now=(\d+) us=(\d+)[ \t]*$")
          if max(p[4], p[5], p[7]) <= 1001]
    hud = rows(data, prefix + r"hud tick=(\d+) key=(\d+) kind=([0-4]) level=(\d+) code=(\d+)[ \t]*$")
    keys = {int(t): (int(i), k) for i,k,t in re.findall(
        r"^Sumire event id=(\d+) key=(e9|ea) down=1 tick=(\d+) off=0[ \t]*$", data, re.M)}
    readback = rows(data, r"(?m)^Sumire HAL tick=(\d+) event=20 value=(\d+)[ \t]*$")
    for version in (48,49,50,51,52,53,54):
        samples = [p for p in av if p[0] == version and (p[1] == 0 or p[1] in keys)]
        entries = [(t,k,kind,level,c) for v,t,k,kind,level,c in hud if v==version
                   and k in keys and 0<=t-k<=1600*19200 and level<=1001 and 1<=c<=15]
        if not samples and not entries:
            continue
        if samples:
            _,_,route,abi,ring,media,cat,now,_ = samples[-1]
            yield (f"V{version} av n={len(samples)} route={route} abi={abi} ring={ring} "
                   f"media={media} cat={cat} now={now} max_us={max(p[-1] for p in samples)}")
        requested = {k for t,k,kind,level,c in entries if kind==3 and c==9}
        busy = {k for t,k,kind,level,c in entries if kind==3 and c==5}
        shown = set()
        times = []
        for t,k,kind,level,c in sorted(entries):
            if k in shown or kind not in (1,2,4) or c!=11 or level>1000:
                continue
            source = "native" if kind!=4 else "virtual"
            ack = kind==4 and k in requested and any(k<=at<=t and val==level for at,val in readback)
            i,button=keys[k]
            delay=(t-k)/19200
            yield (f"V{version} view id={i} key={button} source={source} level={level} "
                   f"hal_match={int(ack)} ms={delay:.2f}")
            shown.add(k)
            times.append(delay)
        duration = "-" if not times else (
            f"{min(times):.2f}/{percentile(times,50):.2f}/{max(times):.2f}")
        yield (f"V{version} keys={len(keys)} ask={len(requested)} busy={len(busy)} "
               f"view={len(shown)} ms_min_p50_max={duration}")
    panels = set()
    for version,t,end,edge,flags,code in rows(data, r"(?m)^(?:OP2 GPU user: )?V(49|50|51|52|53|54) center tick=(\d+) "
                                     r"end=(\d+) edge=(\d+) flags=(\d+) code=(\d+)[ \t]*$"):
        if 0<end<=t and flags<=31 and 1<=code<=12:
            yield f"V{version} center edge={edge} flags={flags} code={code} after_ms={(t-end)/19200:.2f}"
            if version >= 50 and code in (10,11):
                panels.add((version,end))
    for version,end,path,views,tiles,bars,fills,dots in rows(data, r"(?m)^(?:OP2 GPU user: )?V(50|51|52|53|54) panel end=(\d+) "
            r"path=([0-4]) views=(\d+) tiles=(\d+) bars=(\d+) fills=(\d+) dots=(\d+)[ \t]*$"):
        if (version,end) in panels and fills<=bars and tiles+bars+dots<=views<=1600:
            panels.remove((version,end))
            yield (f"V{version} panel path={path} views={views} tiles={tiles} bars={bars} "
                   f"fills={fills} dots={dots}")
    lab = 51 if "Sumire v51: display lab" in data or "V51 " in data or "Sumire stills ready" in data else 50
    if "Sumire v52: display lab" in data or re.search(r"(?m)^(?:OP2 GPU user: )?V52 ", data):
        lab = 52
    if "Sumire v53: display lab" in data or re.search(r"(?m)^(?:OP2 GPU user: )?V53 ", data):
        lab = 53
    # The v54 graphics and Settings modules are shared. IOLog can be absent on UART.
    current = ("Sumire v60: display lab" in data or "Sumire v60: scratch 16 MiB" in data
               or "V60 plugin=39 " in data or re.search(
                   r"(?m)^(?:(?:OP2 GPU user: )?V60 tone (?:waiting|spawn=[0-9]{1,3}|exit=-?[0-9]{1,3}|gate=(?:0|1|58) mobile=[01])"
                   r"|Sumire (?:tone due=[1-9][0-9]{0,19}|metasize app=[0-3] from=[012] match=[01]))[ \t]*$", data)
               or re.search(r"(?m)^Sumire widget(?:throw|abort) tick=[0-9]{1,20} slide=", data))
    output_lab = ("Sumire v61: display lab" in data or "Sumire v61: scratch 16 MiB" in data or
                  re.search(r"(?m)^Sumire (?:metacheck app=[0-3] from=[012] match=[01]|"
                            r"rendered tick=[0-9]{1,20} frames=[0-9]{1,9} active=[0-9]{1,9} dropped=[0-9]{1,9}|"
                            r"tone tick=[0-9]{1,20} step=2[0-5] status=-?[0-9]{1,10} value=[0-9]{1,10})[ \t]*$", data))
    app_lab = ("Sumire v63: display lab" in data or "Sumire v63: scratch 16 MiB" in data
               or "V63 plugin=41 " in data or re.search(r"(?m)^(?:OP2 GPU user: )?V63 home ", data)
               or (not re.search(r"Sumire v(?:[45][0-9]|6[0-2]): (?:display lab|scratch)", data)
                   and re.search(r"(?m)^Sumire tone tick=[0-9]{1,20} step=3[4-6] status=-?[0-9]{1,10} value=[0-3][ \t]*$", data)))
    wake_lab = ("Sumire v64: display lab" in data or "Sumire v64: scratch 16 MiB" in data
                or "V64 plugin=42 " in data or re.search(r"(?m)^(?:OP2 GPU user: )?V64 home ", data))
    media_lab = ("Sumire v71: display lab" in data or "Sumire v71: scratch 16 MiB" in data or
                 "V71 plugin=48 " in data or re.search(r"(?m)^(?:OP2 GPU user: )?V71 (?:stock|home|access) ", data) or
                 re.search(r"(?m)^Sumire zlib packed=8320145 expanded=38883365[ \t]*$", data))
    paged_lab = ("Sumire v70: display lab" in data or "Sumire v70: scratch 16 MiB" in data or
                 "V70 plugin=47 " in data or re.search(r"(?m)^(?:OP2 GPU user: )?V70 (?:stock|home|access) ", data))
    shared_lab = ("Sumire v69: display lab" in data or "Sumire v69: scratch 16 MiB" in data
                  or "V69 plugin=46 " in data or re.search(r"(?m)^(?:OP2 GPU user: )?V69 (?:stock|home|library) ", data)
                  or "Sumire zlib packed=8317851 expanded=38879233" in data)
    inventory_lab = ("Sumire v68: display lab" in data or "Sumire v68: scratch 16 MiB" in data
                     or "V68 plugin=45 " in data or re.search(r"(?m)^(?:OP2 GPU user: )?V68 (?:stock|home) ", data)
                     or re.search(r"(?m)^Sumire catalog step=[1-7] err=[0-9]{1,3} saved=[01][ \t]*$", data)
                     or "Sumire zlib packed=7130780 expanded=31520141" in data)
    catalog_lab = ("Sumire v67: display lab" in data or "Sumire v67: scratch 16 MiB" in data
                   or "V67 plugin=44 " in data or re.search(r"(?m)^(?:OP2 GPU user: )?V67 (?:stock|home) ", data)
                   or re.search(r"(?m)^Sumire stock active=[0-9][ \t]*$", data))
    apps_lab = ("Sumire v66: display lab" in data or "Sumire v66: scratch 16 MiB" in data
                or "V66 plugin=43 " in data or re.search(r"(?m)^(?:OP2 GPU user: )?V66 (?:stock|home) ", data))
    route_lab = ("Sumire v65: display lab" in data or "Sumire v65: scratch 16 MiB" in data)
    home = list(home_report(data, 71 if media_lab else 70 if paged_lab else 69 if shared_lab else 68 if inventory_lab else 67 if catalog_lab else 66 if apps_lab else 64 if wake_lab or route_lab else 63 if app_lab else 62))
    desktop = (media_lab or paged_lab or shared_lab or inventory_lab or catalog_lab or apps_lab or route_lab or wake_lab or app_lab or home or "Sumire v62: display lab" in data or "Sumire v62: scratch 16 MiB" in data
               or "V62 plugin=40 " in data or re.search(
                   r"(?m)^Sumire tone tick=[0-9]{1,20} step=(?:2[6-9]|3[0-3]) status=-?[0-9]{1,10} value=[0-9]{1,10}[ \t]*$", data))
    version = 71 if media_lab else 70 if paged_lab else 69 if shared_lab else 68 if inventory_lab else 67 if catalog_lab else 66 if apps_lab else 65 if route_lab else 64 if wake_lab else 63 if app_lab else 62 if desktop else 61 if output_lab else 60 if current else 59
    if version == 70:
        yield from full_report(data)
    if version >= 70:
        yield from access_report(data, version)
    if version >= 71:
        yield from endpoint_report(data, version)
    yield from home
    services = list(service_report(data, version))
    latest = (desktop or output_lab or current or services or "Sumire v59: display lab" in data or "Sumire v59: scratch 16 MiB" in data
              or "V59 plugin=38 " in data)
    probe = list(audioqueue_report(data, version if latest else 58))
    if latest:
        lab = version
        yield from services
        yield from probe
    elif (probe or "Sumire v58: display lab" in data or "Sumire v58: scratch 16 MiB" in data
            or re.search(r"(?m)^Sumire media(?:throw|abort) tick=[0-9]{1,20} slide=", data)):
        lab = 58
        yield from probe
    elif ("Sumire v57: display lab" in data or "Sumire v57: scratch 16 MiB" in data
            or re.search(r"(?m)^Sumire scratch reserved_mib=\d{1,3} cap_mib=(?:96|192)[ \t]*$", data)):
        lab = 57
    elif ("Sumire v56: display lab" in data or "Sumire v56: scratch 192 MiB" in data
            or next(pcm_windows(data), None) is not None):
        lab = 56
    elif ("Sumire v55: display lab" in data or "Sumire v55: scratch 192 MiB" in data
            or re.search(r"(?m)^Sumire (?:photojob state=(?:[02] request=0|1 request=[01])"
                         r"|metadata app=[012] from=[012] state=[0-3])[ \t]*$", data)):
        lab = 55
    elif "Sumire v54: display lab" in data or re.search(r"(?m)^(?:OP2 GPU user: )?V54 ", data):
        lab = 54
    if lab >= 61:
        for tick, frames, active, dropped in rows(data, r"(?m)^Sumire rendered tick=([0-9]{1,20}) "
                r"frames=([0-9]{1,9}) active=([0-9]{1,9}) dropped=([0-9]{1,9})[ \t]*$"):
            if (0 < tick < 1 << 64 and active <= frames <= 48000 * 3600 and
                    dropped <= 48000 * 3600 and (frames or dropped)):
                yield f"V{lab} rendered total={frames} active={active} dropped={dropped} tick={tick}"
        checks = Counter(rows(data, r"(?m)^Sumire metacheck app=([0-3]) from=([012]) match=([01])[ \t]*$"))
        for (app, caller, match), count in sorted(checks.items()):
            source = ("self", "tccd", "other")[caller]
            yield f"V{lab} metadata_digest {PHOTO_TARGETS[app]} from={source} match={match} x{count}"
    if lab >= 55:
        yield from photo_report(data, lab)
    if lab >= 54:
        reads = rows(data, r"(?m)^Sumire wallpaper read=([1-3])[ \t]*$")
        if reads:
            yield f"V{lab} wallpaper pages=" + ",".join(str(p) for p, in reads)
        states = rows(data, r"(?m)^Sumire photostate id=(\d+) photos=([01]) settings=([01]) "
                      r"assetsd=([01]) tccd=([01])[ \t]*$")
        if states:
            yield (f"V{lab} samples={len(states)} photos={sum(s[1] for s in states)} "
                   f"settings={sum(s[2] for s in states)} assetsd={sum(s[3] for s in states)} "
                   f"tccd={sum(s[4] for s in states)}")
    if lab >= 53:
        yield from wallpaper_report(data, min(lab, 54))
    if lab in (51, 52):
        ready = len(re.findall(r"(?m)^Sumire stills ready tick=\d+[ \t]*$", data))
        installed = len(re.findall(rf"(?m)^(?:OP2 GPU user: )?V{lab} stills installed[ \t]*$", data))
        yield f"V{lab} stills ready={ready} installed={installed}"
    if lab == 52:
        # Preserve order. Presentation is distinct from a user's decision to set a wallpaper.
        for match in re.finditer(
                r"(?m)^(?:OP2 GPU user: )?V52 stills (?:button=([12]) hit=([01]) modules=(\d{1,2})"
                r"|grid=(\d{1,2}) count=(\d{1,3}) route=([01]))[ \t]*$", data):
            place,hit,modules,step,count,route = match.groups()
            if place and 2 <= int(modules) <= 24:
                yield f"V52 stills button={place} hit={hit} modules={modules}"
            if step and 1 <= int(step) <= 24 and int(count) <= 128:
                s = int(step)
                if (route == "0" and s > 7) or (route == "1" and 5 <= s <= 7):
                    continue
                if s not in (3,4,23) and int(count):
                    continue
                yield f"V52 stills grid={step} count={count} route={route}"
    elif lab == 51:
        for state,count in rows(data, r"(?m)^(?:OP2 GPU user: )?V51 stills grid=([0-5]) count=(\d+)[ \t]*$"):
            if count<=128:
                yield f"V51 stills grid={state} count={count}"
    data = re.sub(r"(?m)^(Sumire prefthrow [^\n]{238,239})(?=Sumire prefabort tick=)", r"\1\n", data)
    albums = rows(data, r"(?m)^Sumire albums id=(\d+) assetsd=([01]) photolibraryd=([01])[ \t]*$")
    if albums:
        yield (f"V{lab} albums samples={len(albums)} assetsd={sum(x for _,x,_ in albums)} "
               f"photolibraryd={sum(x for _,_,x in albums)}")
    if lab >= 54:
        yield from crash_report(data, lab, "photo", "MobileSlideShow")
        yield from crash_report(data, lab, "asset", "assetsd")
    if lab >= 58:
        yield from crash_report(data, lab, "media", "mediaserverd")
    if lab >= 60:
        yield from crash_report(data, lab, "widget", "PhotosWidget")
    if lab >= 65:
        yield from crash_report(data, lab, "itunes", "itunescloudd")
    if lab >= 67:
        for tag, name in (("calc", "Calculator"), ("contacts", "Contacts"), ("stocks", "Stocks")):
            yield from crash_report(data, lab, tag, name)
    if lab >= 69:
        samples = rows(data, r"(?m)^Sumire apps id=([1-9][0-9]{0,9}) contacts=([01]) reminders=([01]) "
                       r"contactsd=([01]) dataaccessd=([01]) accountsd=([01]) medialibraryd=([01])[ \t]*$")
        if samples:
            keys = ("contacts", "reminders", "contactsd", "dataaccessd", "accountsd", "medialibraryd")
            counts = [f"{key}={sum(row[i] for row in samples)}" for i, key in enumerate(keys, 1)]
            yield f"V{lab} app samples={len(samples)} " + " ".join(counts)
        for kind, name in re.findall(r"(?m)^(?:OP2 GPU user: )?V69 library unsupported=([1-4]) "
                                     r"([A-Za-z0-9_.-]{1,20})[ \t]*$", data):
            if name in STOCK_ACTORS or name in ("SpringBoard", "backboardd"):
                request = ("source", "source_async", "filters", "pipeline")[int(kind)-1]
                yield f"V{lab} Metal {name} unsupported={request}"
        for tag, name in _FAULTS["KINDS"][10:]:
            yield from crash_report(data, lab, tag, name)
    if lab >= 68:
        for name, sig, _, _, _, frames in _FAULTS["records"](data):
            yield f"V{lab} fault {name} signal={sig} frames={len(frames)+2}"
    if lab >= 53:
        yield from crash_report(data, lab, "sb", "SpringBoard")
    yield from crash_report(data, lab, "pref", "Preferences")


def crash_report(data, lab, tag, process):
    throws = rows(data, r"(?m)^Sumire " + tag + r"throw tick=(\d+) slide=[a-f0-9]+ code=([0-3]) "
                  r"n=(\d+) bt:(?: [a-f0-9]+)*[ \t]*$")
    for tick,code,n in throws:
        yield f"V{lab} {process} throw tick={tick} code={code} reported={n}"
    crashes = re.findall(r"(?m)^Sumire " + tag + r"abort tick=\d+ slide=[0-9a-f]+ pc=[0-9a-f]+ lr=[0-9a-f]+ bt:(?: [0-9a-f]+)*[ \t]*$",data)
    if crashes:
        v = lab if throws or lab >= 51 or "Sumire v50: display lab" in data else 49
        yield f"V{v} {process} abort stacks={len(crashes)}"


def wallpaper_report(data, lab=53):
    """Count decoded pixels separately from a view appearing or a method returning."""
    events = {
        1: ("rows", 0, 128), 2: ("open", 0, 0), 3: ("stills", 0, 128),
        4: ("thumbnail", 0, 2), 5: ("select", 0, 0), 6: ("image", 0, 2),
        7: ("preview_window", 0, 1), 8: ("cancel", 0, 0), 9: ("menu", 0, 0),
        10: ("request", 1, 3), 11: ("returned", 1, 3), 80: ("error", 1, 7),
    }
    if lab == 54:
        events[12] = ("controller", 0, 1)
    for event, value in rows(
            data, r"(?m)^(?:OP2 GPU user: )?V" + str(lab) + r" wallpaper event=([1-9]\d?) value=(0|[1-9]\d{0,2})[ \t]*$"):
        if event not in events:
            continue
        label, low, high = events[event]
        if low <= value <= high:
            yield f"V{lab} wallpaper {label}={value}"


def route_report(data):
    """Keep route values numeric. Attribute only observations inside the sampled period."""
    data = data.replace("\r", "")
    prefix = r"(?m)^(?:OP2 GPU user: )?V47 "
    sessions = sorted(s for s in rows(data, prefix +
        r"session tick=(\d+) level=(\d{1,4}) port=([0-3]) hz=(\d{1,6}) channels=(\d{1,2}) us=(\d+)[ \t]*$")
        if s[1] <= 1001 and s[3] <= 384001 and s[4] <= 65)
    notices = sorted(n for n in rows(data, prefix +
        r"notice tick=(\d+) category=([0-3]) level=(\d{1,4})[ \t]*$") if n[2] <= 1001)
    keys = sorted((int(t),int(i),key) for i,key,t in re.findall(
        r"^Sumire event id=(\d+) key=(e9|ea) down=1 tick=(\d+) off=0[ \t]*$", data, re.M))
    nearby = 0
    for index, (tick, seq, key) in enumerate(keys):
        stop = min(tick+19200000, keys[index+1][0] if index+1 < len(keys) else tick+19200000)
        matches = [(t,cat,level) for t,cat,level in notices if tick <= t < stop]
        if matches:
            nearby += 1
            t, cat, level = matches[0]
            yield (f"V47 near id={seq} key={key} notices={len(matches)} first_ms={(t-tick)/19200:.2f} "
                   f"category={cat} level={level}")
    if sessions:
        last = sessions[-1]
        yield (f"V47 session n={len(sessions)} last_level={last[1]} last_port={last[2]} "
               f"last_hz={last[3]} last_channels={last[4]} slow_us={max(x[5] for x in sessions)}")
        covered = sum(sessions[0][0] <= t < last[0] for t, _, _ in keys)
        yield (f"V47 sampled_span_ms={(last[0]-sessions[0][0])/19200:.1f} keys_inside={covered}/{len(keys)} "
               f"no_port={sum(s[2]==0 for s in sessions)} slow_stop={int(last[5] > 100000)}")
    if notices or sessions:
        yield f"V47 notice n={len(notices)} nearby_volume_keys={nearby} categories=" + ",".join(str(x[1]) for x in notices)
    for state in ("unavailable", "incomplete", "exception"):
        if re.search(prefix + "session " + state + r"[ \t]*$", data):
            yield "V47 session " + state


def phases(data):
    """Keep only active, unbroken intervals with matching cumulative counter pairs.

    Count intervals as output opportunities, not visible frame rate. Never
    attribute a long idle gap or a cross-mode interval to a new setting.
    """
    data = data.replace("\r", "")
    hardware = link_snapshots(data)
    panel = {int(m[1]):(m[2], int(m[3]), int(m[4])) for m in PANEL_RX.finditer(data)}
    modes = [(int(t), tag, int(f), int(s), int(c), int(p or 0), int(r or 0),
              "FGP"[int(tx)]+"OI"[int(use)]+"YX"[int(check)] if tx else "") for
             tag,t,f,s,c,p,r,tx,use,check in re.findall(
                 r"Sumire UI mark=([A-Z0-7]) tick=(\d+) filter=([01]) samples=([01]) prio=[01] copywait=([01])"
                 r"(?: pace=([01]) read=([01]))?(?: tx=([012]) use=([01]) check=([01]))?(?=[ \t]*$)", data, re.M)]
    modes.sort()
    tiles = {r[0]: r[1:] for r in rows(data,
             r"Sumire tiles tick=(\d+) pairs=(\d+) equal=(\d+) triples=(\d+) back=(\d+) quiet=(\d+) "
             r"alt=(\d+) biggest=\d+ cost_us=(\d+)")}
    pace = {r[0]: r[1:] for r in rows(data,
             r"Sumire pace tick=(\d+) limit_us=\d+ min_us=\d+ under60=(\d+) short=(\d+)")}
    if not tiles:
        return
    # The frame record tags the immediately following UI interval. A missing
    # interval is never borrowed across another frame/pixel record.
    frame = re.compile(r"Sumire frames tick=(\d+) id=(\d+) merged=\d+ thin=\d+ held=\d+ replaced=\d+ filter=\d")
    interval = re.compile(r"Sumire UI interval: ms=(\d+) input=(\d+) submitted=(\d+) present=(\d+) "
                          r"kicks=(\d+) off=(\d) volume_ms=\d+ max_gap_us=(\d+)")
    prev = stamp = None
    groups = {}
    details = {}
    for line in data.splitlines():
        if line.startswith(("Sumire tiles tick=", "Sumire pixels tick=", "Sumire frames tick=")):
            stamp = None
        info = frame.search(line)
        if info:
            stamp = int(info[1]), int(info[2])
            continue
        window = interval.search(line)
        if not window or stamp is None:
            continue
        t, i = stamp
        stamp = None
        last, prev = prev, t
        ms, inputs, swaps, present, kicks, off, gap = map(int, window.groups())
        if (not inputs or off or last not in tiles or t not in tiles or t not in pace or last not in pace
                or t <= last or abs((t-last)/19200 - ms) >= 1.1):
            continue
        mode = max((m for m in modes if m[0] <= t), default=(0,"-",0,1,0,0,0,""))
        if mode[0] > last:
            continue
        state = None
        if panel:
            if t not in panel or last not in panel or panel[last][:2] != panel[t][:2]:
                continue
            label, epoch, shown = panel[t]
            if label in "EKLZ" and (shown != int(label!="E") or panel[last][2]!=shown):
                continue
            state = (label,epoch)
        diff = tuple(b-a for a,b in zip(tiles[last]+pace[last], tiles[t]+pace[t]))
        if min(diff) < 0:
            continue
        group_key = (mode,state)
        g = groups.setdefault(group_key, [])
        g.append((i,ms,swaps,kicks,gap,*diff))
        if last in hardware and t in hardware:
            old, new = hardware[last], hardware[t]
            if not all(k in old and k in new and old[k]<=new[k] for k in LINK_TOTALS):
                continue
            if any(old[k]!=new[k] for k in ("tx.mode","usage.pub","verify.enabled")):
                continue
            setting = (new["tx.mode"],new["usage.pub"],new["verify.enabled"])
            if setting[0]>2 or max(setting[1:])>1:
                continue
            code = "FGP"[setting[0]]+"OI"[setting[1]]+"YX"[setting[2]]
            if mode[-1] and code!=mode[-1]:
                continue
            details.setdefault((group_key,code),[]).append([new[k]-old[k] for k in LINK_TOTALS])
    for group_key, group in groups.items():
        mode, state = group_key
        t,tag,f,s,c,p,r,extra = mode
        sums = [sum(col) for col in zip(*group)]
        _,ms,swaps,kicks,_,pairs,equal,triples,back,quiet,alt,cost,under,short = sums
        labels = "AB"[f]+"QS"[s]+"DC"[c]+"VT"[p]+"WU"[r]+extra
        if state:
            labels += f" display={state[0]}/{state[1]}"
        yield (f"phase {tag}@{t} {labels} ids={group[0][0]}..{group[-1][0]} n={len(group)} "
               f"duration_ms={ms} swaps={swaps} kicks={kicks} empty={sum(not a[2] for a in group)} "
               f"max_gap_ms={max(a[4] for a in group)/1000:.1f} equal={equal}/{pairs} "
               f"return={back}/{triples} quiet={quiet} alt={alt} under60={under} short={short} cost_us={cost}")
        for (reference,code), windows in details.items():
            if reference!=group_key:
                continue
            vals = dict(zip(LINK_TOTALS,map(sum,zip(*windows))))
            if state:
                code += f" display={state[0]}/{state[1]}"
            yield (f"panel {tag}@{t} {code} n={len(windows)} "
                   f"busy_before={vals['tx.busy']}/{vals['tx.kicks']} defers={vals['tx.defers']} "
                   f"gpu_busy={vals['traffic.busy']}/{vals['traffic.near']} waits={vals['traffic.waits']} "
                   f"caps={vals['traffic.capped']} wait_ms={vals['traffic.us']/1000:.1f} "
                   f"copy_diff={vals['verify.diff']}/{vals['verify.copied']} "
                   f"late_diff={vals['verify.altered']}/{vals['verify.later']} "
                   f"rough={vals['verify.rough']} probe_ms={vals['verify.cost_us']/1000:.1f} "
                   f"use={vals['usage.inc']}/{vals['usage.dec']} busy_write={vals['usage.busy_write']}")


def report(data, first_id=0, last_id=None, compact=False):
    data = data.replace("\r", "")
    result = []
    width = rows(data, r"Sumire bus: width=(\d+) bytes=(\d+) us=(\d+)")
    for bits, size, us in width:
        if us:
            result.append(f"bus {bits} bit {size} B {us/1000:.2f} ms {size/us:.2f} MB/s")
    for token in ["verified 8-bit", "verified fallback", "RAM trial enabled", "extent mismatch",
                  "first RAM read", "plugin=28 backboardd", "plugin=28 SpringBoard",
                  "plugin=29 backboardd", "plugin=29 SpringBoard",
                  "plugin=30 backboardd", "plugin=30 SpringBoard",
                  "plugin=31 backboardd", "plugin=31 SpringBoard",
                  "plugin=32 backboardd", "plugin=32 SpringBoard",
                  "OP2 eMMC FAIL", "multi-block read failed", "Sumire WLED: transition",
                  "Sumire WLED: off readback=00", "Sumire WLED: on readback=80",
                  "V39 pass dropped", "V39 fmt43", "V40 fmt43", "queue full, event dropped", "panic("]:
        if token in data:
            result.append(f"{token} x{data.count(token)}")
    deaths = Counter(re.findall(r'POSTSIG_FATAL: pid=\d+\[([a-zA-Z0-9_.-]+)\]', data))
    if deaths:
        result.append("POSTSIG_FATAL " + " ".join(f"{k}={n}" for k, n in deaths.most_common(8)))
    metrics = {}
    for part in re.finditer(r"V39 pso (\S+) hit=(\d+) miss=(\d+) fail=(\d+) promoted=(\d+) drop=(\d+)", data):
        metrics[part[1]] = part[0]
    for part in re.finditer(r"V40 mrt (\S+) tmp=\d+ ok=\d+ no43=\d+ other=\d+ begin=\d+ lock=\d+", data):
        metrics["mrt "+part[1]] = part[0]
    result.extend(metrics.values())
    result.extend(power_report(data))
    result.extend(wake_report(data))
    result.extend(io_report(data))
    result.extend(trial_report(data))
    result.extend(gpu_report(data))
    result.extend(link_report(data))
    result.extend(panel_report(data))
    result.extend(sync_report(data))
    result.extend(sweep_report(data))
    result.extend(volume_report(data))
    result.extend(pcm_report(data))
    result.extend(route_report(data))
    result.extend(hud_report(data))
    result.extend(probe_report(data))
    result.extend(render_report(data))
    result.extend(phases(data))
    lab40 = "Sumire IO2:" in data or "Sumire pixels tick=" in data
    markers = rows(data, r"Sumire UI mark=. tick=(\d+) filter=(\d) samples=(\d)")
    events = [
        (int(i), int(k, 16), int(d), int(t), int(o)) for i, k, d, t, o in re.findall(
            r"Sumire event id=(\d+) key=([0-9a-f]+) down=(\d) tick=(\d+) off=(\d)", data)]
    submissions = {i: (t, us) for i, t, us in rows(data,
        r"Sumire submit id=(\d+) swap=\d+ tick=(\d+) dt_us=(\d+)")}
    kicks = {i: (t, us) for i, t, us in rows(data,
        r"Sumire kick id=(\d+) swap=\d+ tick=(\d+) dt_us=(\d+)")}
    releases = {(i, k): t for i, k, d, t, _ in events if not d}
    gaps = rows(data, r"Sumire gap id=(\d+) tick=(\d+) ms=(\d+)")
    beg = dict(rows(data, r"Sumire UI stacks begin (\d+) tick=(\d+)"))
    end = dict(rows(data, r"Sumire UI stacks end (\d+) tick=(\d+)"))
    costs = [(end[k] - v) / 19200 for k, v in beg.items() if k in end and end[k] >= v]
    if costs:
        result.append(f"samples {len(costs)} complete, {len(beg) - len(costs)} incomplete, "
                      f"{sum(costs):.1f} ms total, {max(costs):.1f} ms max")
    frames = rows(data, r"Sumire frames tick=(\d+) id=\d+ merged=(\d+) thin=(\d+) held=(\d+) replaced=(\d+) filter=(\d)")
    if frames:
        _, _, thin, held, replaced, _ = frames[-1]
        result.append(f"frames merged={sum(f[1] for f in frames)} thin={thin} held={held} replaced={replaced}")
    periods = rows(data, r"Sumire UI interval: ms=(\d+) input=(\d+) submitted=(\d+) present=(\d+) kicks=(\d+) off=(\d)")
    active = [p for p in periods if p[1] and not p[5]]
    if active and sum(p[0] for p in active):
        result.append(f"touch windows {len(active)} with {sum(not p[2] for p in active)} empty, "
                      f"{sum(p[2] for p in active)} submissions, {sum(p[4] for p in active)} kicks "
                      f"in {sum(p[0] for p in active) / 1000:.3f} s")
    slow = [(int(t1), int(t2), kind) for kind, t1, t2 in re.findall(
        r'V16 span ([psw]) (\d+) (\d+)', data)]
    slow += [(int(t1), int(t2), 'enc' if stage=='pass' else stage) for stage, t1, t2 in re.findall(
        r'V39 slow \S+ (pass|commit_lock)=(\d+):(\d+)', data)]
    downs = [(i, k, t, o) for i, k, d, t, o in events if d]
    if compact:
        return result
    if downs:
        result.append("id control power filter/samples press_ms submit_ms kick_ms max_gap_sample_ms stacks slow_spans")
    for index, (i, k, t, off) in enumerate(downs):
        control = {0: "touch", 0x30: "power", 0x40: "home", 0xe9: "vol+", 0xea: "vol-"}.get(k, "key")
        if i < first_id or last_id is not None and i > last_id:
            continue
        mode = max((m for m in markers if m[0] <= t), default=(0, 0 if lab40 else 1, 1))
        release = releases.get((i, k))
        duration = f"{(release - t) / 19200:.0f}" if release and release >= t else "?"
        next_id = downs[index + 1][2] if index + 1 < len(downs) else t + 10**12
        last = min(next_id,
                   max(release or t, t) + 3 * 19200000)
        sample_ids = ",".join(str(j) for j, tick in beg.items() if t <= tick < last) or "-"
        maxgap = max((ms for seq, tick, ms in gaps if seq == i and t <= tick < last), default=0)
        spans = Counter(kind for t1, t2, kind in slow if t2 > t and t1 < last)
        def delay(store):
            # The sampler stops after 3 s. A later, correctly tagged swap
            # still counts until the next press, even after a long stall.
            return f"{store[i][1]/1000:.1f}" if i in store and t <= store[i][0] < next_id else "-"
        result.append(f"{i} {control} {'off' if off else 'on'} {mode[1]}/{mode[2]} "
                      f"{duration} {delay(submissions)} {delay(kicks)} {maxgap or '-'} "
                      f"{sample_ids} {','.join(f'{k}={v}' for k,v in spans.items()) or '-'}")
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--first-id", type=int, default=0, help="first row of the input table")
    parser.add_argument("--last-id", type=int, help="last row of the input table")
    parser.add_argument("--compact", action="store_true", help="omit the per-input table")
    args = parser.parse_args()
    print(*report(args.log.read_bytes().decode(errors="replace"),args.first_id,args.last_id,args.compact), sep="\n")
