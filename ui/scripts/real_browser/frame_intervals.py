"""Read the isolated frame_log after process exit, never a live writer."""
from collections import Counter
import json
import time

FREEZE_US = 1_000_000
# Invar throttles a sustained shortage to one report per second per surface.
REPEAT_MS = 1000
FAILURES = {2: "encode_failed", 3: "image_failed", 4: "resize_failed", 5: "restart_failed"}


def boundary():
    # Lease timestamps use uptime, diagnostic rows use UTC. Never subtract
    # wall-clock samples to measure a frame interval.
    return time.clock_gettime_ns(time.CLOCK_UPTIME_RAW) // 1000, time.time_ns() // 1000


def check(profile, drag=None, *, require_drag=False):
    frames, events, errors = [], [], []
    for path in (profile / "Diagnostics" / "v1").glob("remote-*.jsonl"):
        for line in path.read_text(encoding="utf8").splitlines():
            try:
                row = json.loads(line)
            except ValueError:
                row = None
            if not (isinstance(row, list) and len(row) == 5 and all(type(n) is int for n in row)):
                errors.append(f"Malformed remote frame log in {path.name}")
                continue
            utc, sid, kind, detail, us = row
            if kind == 0:
                frames.append((detail, sid, us))
            else:
                events.append(row)

    if drag is not None:
        (start, wall_start), (end, wall_end) = drag
        samples = []
        last = 0
        # Sort across midnight/rotation by sequence, never by time.
        for expected, (seq, sid, us) in enumerate(sorted(frames), 1):
            if seq != expected or not 0 < sid < 32 or us <= 0 or us < last:
                errors.append(f"Missing or invalid sidebar completion at {expected}: {seq}, {sid}, {us}")
            if start <= us <= end:
                samples.append((sid, us))
            last = us
        # Include both edges. Invar intentionally sleeps between cases.
        times = [start, *(us for _, us in samples), end]
        longest = max(b - a for a, b in zip(times, times[1:]))
        print(f"Sidebar drag: {len(samples)} lease returns, duration_us={end-start}, max_gap_us={longest}", flush=True)
        if len(samples) < 2 or samples[0] == samples[-1] or len({sid for sid, _ in samples}) != 1:
            errors.append(f"Expected consecutive frames from one sidebar during drag, got {len(samples)}")
        if longest >= FREEZE_US:
            errors.append(f"Sidebar froze for {longest} us during drag")
    elif require_drag:
        errors.append("Missing sidebar drag interval")

    counts = Counter()
    previous = {}
    for utc, sid, kind, detail, us in sorted(events):
        if kind != 1:
            name = FAILURES.get(kind, f"unknown_kind_{kind}")
            counts[name] += 1
            message = f"{name} at {utc}: surface={sid}, result={detail}"
            print(message, flush=True)
            errors.append(message)
            continue
        # The report timestamp is truncated to milliseconds. Include any
        # overlap, even if the shortage began during the drag and reported later.
        reported = utc * 1000
        overlap = drag is not None and reported - us <= wall_end and reported + 999 >= wall_start
        repeat = sid in previous and utc - previous[sid] <= REPEAT_MS
        previous[sid] = utc
        counts["starvation"] += 1
        counts["during_drag"] += int(overlap)
        counts["severe"] += int(us >= FREEZE_US)
        counts["repeated"] += int(repeat)
        message = f"Slot starvation at {utc}: surface={sid}, slots={detail}, elapsed_us={us}"
        print(f"{message}, during_drag={overlap}, repeated={repeat}", flush=True)
        if overlap or repeat or us >= FREEZE_US:
            errors.append(message)
    if events or drag is not None or errors:
        worst = max((e[4] for e in events if e[2] == 1), default=0)
        print(f"Remote diagnostics: events={len(events)}, worst_starvation_us={worst}, counts={dict(counts)}",
              flush=True)
    if errors:
        raise AssertionError("\n".join(errors))
