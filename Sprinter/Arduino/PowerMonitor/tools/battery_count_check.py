#!/usr/bin/env python3
"""Check each SOK BMS's charge counter against its own reported current.

The monitor logs a "Status: SOK1=70/-1.10A (curr=1, conn=1), SOK2=..." line to
Papertrail every 10 minutes. This adds up each battery's logged amps and
compares the total with how far its percentage moved.

  PAPERTRAIL_TOKEN=... battery_count_check.py --days 7 --csv log.csv
  battery_count_check.py --csv log.csv --no-fetch --since 2026-12-28T18:00

--csv keeps every line fetched so far (merged, no duplicates), so repeated runs
build a longer history than Papertrail keeps. --since: start after the full
charge (local time of the machine running this, unless it has an offset).

Limits:
- Amps are snapshots 10 min apart, so one battery alone can look wrong when a
  cycling load (fridge) lines up with them. The main test is therefore Bat1
  against Bat2, where that error mostly cancels. The "+/-" covers random
  sampling error and the 1% rounding, not a load that lines up.
- If both counters drift by the same amount, the main test can't see it.
- An error shared by the counter and the reported amps (a bad current sensor)
  can't show up here; it needs an outside measurement such as a shunt.
- Assumes 100 Ah per battery (SK12V100H); see --capacity.
"""
import argparse, csv, json, math, os, re, sys, time, urllib.parse, urllib.request
from datetime import datetime

API = "https://papertrailapp.com/api/v1/events/search.json"
STEP = 600            # firmware STATUS_LOG_TIME, seconds
MAX_GAP = 1.6 * STEP  # longer than this: a gap, not counted
JUMP = 4.0            # % beyond the expected change in one step: counter reset
BAT = r"SOK%d=(-?\d+)/(-?[\d.]+)A \(curr=(\d), conn=(\d)\)"
LINE = re.compile(BAT % 1 + r".*?" + BAT % 2)


def parse(message):
    """-> [(soc, amps, ok), (soc, amps, ok)] or None"""
    m = LINE.search(message)
    if not m:
        return None
    g = m.groups()
    return [(int(g[i]), float(g[i + 1]), g[i + 2] == "1" and g[i + 3] == "1") for i in (0, 4)]


def fetch(token, start):
    rows, max_id = {}, None
    while True:
        q = {"q": '"Status: SOK1"', "limit": 1000, "min_time": int(start)}
        if max_id:
            q["max_id"] = max_id
        req = urllib.request.Request(API + "?" + urllib.parse.urlencode(q),
                                     headers={"X-Papertrail-Token": token})
        with urllib.request.urlopen(req, timeout=60) as r:
            d = json.load(r)
        for e in d.get("events", []):
            t = datetime.fromisoformat(e["received_at"].replace("Z", "+00:00")).timestamp()
            if t >= start and parse(e["message"]):
                rows[str(e["id"])] = (t, e["message"].strip())
        # Pages cover about an hour each and can be empty where the van was offline,
        # so stop on time reached, not on an empty page.
        seen = d.get("min_time_at")
        if d.get("reached_beginning") or not d.get("min_id") or d["min_id"] == max_id or not seen \
                or datetime.fromisoformat(seen.replace("Z", "+00:00")).timestamp() <= start + 1:
            return rows
        max_id = d["min_id"]
        time.sleep(0.5)


def restamp(rows):
    """Lines cached while WiFi was down arrive together; space them out again,
    forward from the last line that arrived on time."""
    out = []
    for i, (t, msg) in enumerate(rows):
        bunched = (i and t - rows[i - 1][0] < STEP / 2) or \
                  (i + 1 < len(rows) and rows[i + 1][0] - t < STEP / 2)
        if bunched and out:
            t = min(t, out[-1][0] + STEP)
        out.append((t, msg))
    return out


def analyse(data, capacity):
    """data: [(t, [(soc, amps, ok), (soc, amps, ok)])]
    -> ([per-battery result], relative result). The relative one is
    (Bat1 percentage - amps) - (Bat2 percentage - amps): both are logged at the
    same moment, so what the snapshots miss of a shared load cancels out."""
    unit = capacity / 100
    acc = [dict(hours=0.0, diff=0.0, sq=0.0, segments=0, open=False) for _ in range(3)]
    for r in acc[:2]:
        r.update(gap_hours=0.0, full_hours=0.0, amp_ah=0.0, soc_ah=0.0, resets=[])

    def add(r, h, diff, noise):
        if not r["open"]:
            r["segments"] += 1
            r["open"] = True
        r["hours"] += h
        r["diff"] += diff
        r["sq"] += (noise * h) ** 2 / 2

    for (t0, p0), (t1, p1) in zip(data, data[1:]):
        h = (t1 - t0) / 3600
        if h <= 0:
            continue
        used = []
        for b in (0, 1):
            r = acc[b]
            (s0, a0, ok0), (s1, a1, ok1) = p0[b], p1[b]
            ah = (a0 + a1) / 2 * h
            change = (s1 - s0) * unit
            if not (ok0 and ok1) or h * 3600 > MAX_GAP:
                r["gap_hours"] += h
            elif max(s0, s1) >= 100 or min(s0, s1) <= 0:
                r["full_hours"] += h      # percentage is pinned, nothing to compare
            elif abs(change - ah) > JUMP * unit:
                r["resets"].append((t1, s0, s1))
            else:
                add(r, h, change - ah, a1 - a0)
                r["amp_ah"] += ah
                r["soc_ah"] += change
                used.append((change - ah, a1 - a0))
                continue
            r["open"] = False
        if len(used) == 2:
            add(acc[2], h, used[0][0] - used[1][0], used[0][1] - used[1][1])
        else:
            acc[2]["open"] = False
    for r, rounding in zip(acc, (0.41, 0.41, 0.58)):   # sd of the 1% steps at both ends
        r["err"] = 2 * math.sqrt(r["sq"] + (rounding * unit) ** 2 * r["segments"])
    return acc[:2], acc[2]


def verdict(bats, rel, capacity):
    floor = 0.05 * capacity   # a load in step with the snapshots faked 3 Ah in simulation
    if rel["hours"] < 48:
        return "NOT ENOUGH DATA: want at least 48 h with both batteries compared"
    if abs(rel["diff"]) <= max(rel["err"], floor):
        return "COUNTERS AGREE: neither drifts from its own amps more than the other"
    off = [abs(r["diff"]) for r in bats]
    b = off.index(max(off))
    same_way = bats[0]["diff"] * bats[1]["diff"] > 0
    if (off[b] - off[1 - b] < max(rel["err"], floor) or off[b] <= bats[b]["err"]
            or (same_way and off[1 - b] > bats[1 - b]["err"])):
        return "COUNTERS DISAGREE, but can't tell which one is wrong"
    way = "high" if bats[b]["diff"] > 0 else "low"
    return f"COUNTERS DISAGREE: Bat{b + 1} is the likelier one, drifting {way}"


def report(rows, capacity):
    fmt = lambda t: datetime.fromtimestamp(t).strftime("%m-%d %H:%M")
    print(f"{len(rows)} lines, {fmt(rows[0][0])} to {fmt(rows[-1][0])}")
    data = [(t, parse(m)) for t, m in rows]
    bats, rel = analyse(data, capacity)
    for b, r in enumerate(bats):
        print(f"\nBat{b + 1}: {data[0][1][b][0]}% -> {data[-1][1][b][0]}%")
        print(f"  compared {r['hours']:.1f} h; skipped {r['gap_hours']:.1f} h of gaps, "
              f"{r['full_hours']:.1f} h pinned at 100% or 0%")
        print(f"  change by percentage {r['soc_ah']:+.1f} Ah, by its amps {r['amp_ah']:+.1f} Ah, "
              f"difference {r['diff']:+.1f} +/- {r['err']:.1f} Ah")
        for t, a, c in r["resets"]:
            print(f"  counter jumped {a}% -> {c}% at {fmt(t)} (left out)")
    both = [(p[0][1], p[1][1]) for _, p in data if p[0][2] and p[1][2]]
    if both:
        a1, a2 = (sum(x) / len(both) for x in zip(*both))
        print(f"\nAverage amps, same moments: Bat1 {a1:+.2f}, Bat2 {a2:+.2f}")
    for b in (0, 1):
        busy = [p for _, p in data if p[b][2] and p[1 - b][2] and p[1 - b][1] < 0]
        zero = sum(p[b][1] == 0 for p in busy)
        steps = [abs(p[b][1]) for _, p in data if p[b][1]]
        if busy and steps:
            print(f"Bat{b + 1} reads exactly 0 A in {zero} of {len(busy)} readings while the other "
                  f"discharges; smallest non-zero reading {min(steps):.2f} A")
            if zero > 0.25 * len(busy):
                print(f"  -> Bat{b + 1} likely misses small loads, so its percentage reads high "
                      "even if it matches its amps")
    if rel["hours"]:
        print(f"Bat1 vs Bat2 (main test): {rel['diff']:+.1f} +/- {rel['err']:.1f} Ah over "
              f"{rel['hours']:.1f} h, {rel['diff'] / rel['hours'] * 24 * 100 / capacity:+.2f} % per day")
    result = verdict(bats, rel, capacity)
    print(result)
    return result, bats, rel


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--days", type=float, default=7)
    ap.add_argument("--csv")
    ap.add_argument("--no-fetch", action="store_true")
    ap.add_argument("--since")
    ap.add_argument("--capacity", type=float, default=100)
    a = ap.parse_args()
    rows = {}
    if a.csv and os.path.exists(a.csv):
        with open(a.csv, newline="") as f:
            rows = {i: (float(t), m) for i, t, m in csv.reader(f)}
    if not a.no_fetch:
        token = os.environ.get("PAPERTRAIL_TOKEN") or sys.exit("PAPERTRAIL_TOKEN is not set")
        rows.update(fetch(token, time.time() - a.days * 86400))
    if a.csv and rows:
        with open(a.csv + ".tmp", "w", newline="") as f:
            csv.writer(f).writerows((i, t, m) for i, (t, m) in sorted(rows.items(), key=lambda x: x[1][0]))
        os.replace(a.csv + ".tmp", a.csv)
    ordered = restamp([v for _, v in sorted(rows.items(), key=lambda x: (x[1][0], int(x[0])))])
    if a.since:
        start = datetime.fromisoformat(a.since).timestamp()
        ordered = [r for r in ordered if r[0] >= start]
    if len(ordered) < 2:
        sys.exit("No status lines found")
    report(ordered, a.capacity)


if __name__ == "__main__":
    main()
