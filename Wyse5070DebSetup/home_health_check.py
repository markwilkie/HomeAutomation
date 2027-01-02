#!/usr/bin/env python3
"""Home section of the weekly health email: urgent alerts, spa, weather
station, MiniSplit and devices, from Home Assistant.

Prints markdown sections, then a last line FLAGS=<n> (items needing
attention) that weekly_health_check.sh adds to its own count, like
photo_check.py. Standard library only; runs on wyse as mwilkie.

Colours (owner 2026-12-11, homeassistant-config/packages/spa.yaml):
  green  = ideal, red = urgent (HA sends one phone alert per episode),
  yellow = in between: never alerted in HA, reported here.
This report lists every red alert HA sent this week, and flags (bold +
counted) anything yellow, still red, or red with no alert sent. Only
actionable items are flagged; weekly_health_check.sh repeats every flagged
line in a list at the top (owner 2026-12-13). Cleared alerts and OTA
restarts are not actionable.

Grid outages (owner 2026-12-27, history/power-outage-2026-12-20.md): the
house has a generator that powers wyse but not the MiniSplit or the spa.
A stretch where both of those are unavailable AND wyse lost power is a
grid outage; what it causes (wyse reboots, devices offline, the weather
station hunting for a Thread parent, the MiniSplit's restart) is listed
but not flagged. Both conditions are needed so a Thread/OTBR fault (devices
gone, wyse up) still flags. Its windows go out on an OUTAGES= line for
weekly_health_check.sh's reboot check. SmartThings devices are offline on
purpose (left to lapse 2026-12-27, SMARTTHINGS_MIGRATION_PLAN.md): one
unflagged line.

Data: HA REST API (current state, 7 days of history, logbook) with the
token in /mnt/data/appdata/homeassistant/.env; HA's long-term hourly
statistics (read-only from the recorder DB, via docker exec) for hourly
min/mean/max. HA keeps 10 days of detailed history (recorder default).

Thresholds below are marked (fitted) when set from this home's data, or
(guess) when not; re-fit the guesses after a few weeks of reports.

Usage: home_health_check.py            # the sections + OUTAGES and FLAGS lines
"""
import datetime as dt
import json
import statistics
import subprocess
import sys
import urllib.parse
import urllib.request

HA = "http://localhost:8123"
TOKEN_FILE = "/mnt/data/appdata/homeassistant/.env"
DAYS = 7

# --- Thresholds -----------------------------------------------------------
# Spa (pH / ORP bands come from the HA helpers, so they're tuned in one place).
SPA_TREND_PH_PER_DAY = 0.03      # (guess) pH drift worth a note even inside green
SPA_TREND_ORP_PER_DAY = 10       # (guess) mV/day
SPA_CAL_MAX_DAYS = 45            # (guess) PLAN.md gives no recalibration interval
SPA_ELECTRODE_YELLOW_PCT = 80    # (guess) of rated life
SPA_OFFLINE_YELLOW_H = 1.0       # (guess) hours of no pH data in the week
# Weather station
WX_PREDAWN_LOW_V = 3.85          # (guess) battery at dawn; low-battery mode is 3.55 V
WX_BATT_SLOPE_V_PER_DAY = -0.02  # (guess) dawn voltage falling this fast = losing ground
WX_FULL_V = 4.05                 # (fitted) daily max was 4.12-4.15 V Dec 6-11 (full)
WX_RSSI_WEAK = -80               # (guess) dBm
WX_RSSI_WEAK_HOURS = 6           # (guess) hours/week with hourly mean below WX_RSSI_WEAK
WX_OFFLINE_EPISODE_MIN = 30      # (guess)
WX_RESTARTS_YELLOW = 4           # (guess) restarts/week, not counting OTA updates
WX_BAD_RESETS = {"panic", "interrupt watchdog", "task watchdog", "other watchdog", "brownout"}
# MiniSplit
MS_STARTS_HIGH = 3               # (fitted) Nov 20-Dec 11: 12 hours at 3 starts, never 4
MS_STARTS_HIGH_HOURS = 6         # (fitted) worst week had 7 hours at 3 (Nov 21-29)
MS_RSSI_WEAK = -80               # (guess)
MS_OVERRIDES_YELLOW = 3          # (guess) manual overrides/week = schedule not holding
# Devices
BATTERY_YELLOW_PCT = 20          # (guess)
UNAVAILABLE_YELLOW_H = 1.0       # (guess) total hours unavailable this week
# Grid outages
GRID_ONLY = ["climate.mini_split_ac_bridge_thermostat_1", "binary_sensor.spa_readings_live"]
GRID_MIN_H = 0.5                 # (guess) both grid-only devices out at least this long
GRID_MERGE_MIN = 15              # (guess) join pieces split by brief returns / wyse restarts
GRID_RECOVERY_H = 3              # (guess) after the grid returns, devices rejoin (spa took 2.3 h on 2026-12-23)

# Red alerts: (label, latch, sensor for the value, unit).
RED_ALERTS = [
    ("Spa pH", "input_boolean.alert_sent_spa_ph", "sensor.spa_ph", ""),
    ("Spa chlorine very low", "input_boolean.alert_sent_spa_orp", "sensor.spa_orp", " mV"),
    ("Spa chlorine too high", "input_boolean.alert_sent_spa_orp_high", "sensor.spa_orp", " mV"),
    ("Chlorinator no power", "input_boolean.alert_sent_spa_fault", None, ""),
    ("Chlorinator shut down (salt over max)", "input_boolean.alert_sent_spa_salt_shutdown", None, ""),
    ("High wind", "input_boolean.alert_sent_weather_high_wind", "sensor.weather_station_wind_gust", " kn"),
    ("Storm", "input_boolean.alert_sent_weather_storm", "sensor.roof_weather_station_sea_level_pressure", " inHg"),
    ("MiniSplit not taking Follow-Me", "input_boolean.alert_sent_minisplit_followme_not_taken",
     "sensor.mini_split_ac_bridge_temperature_1", "F"),
    ("MiniSplit room sensor problem", "input_boolean.alert_sent_minisplit_room_sensor",
     "sensor.0x18690afffe5602f1_temperature", "F"),
    ("Van bed humidity", "input_boolean.alert_sent_van_bed_humidity", "sensor.van_bed_humidity", "%"),
    ("Van battery check red", "input_boolean.alert_sent_van_battery", None, ""),
]
# Alerts without a latch: every logbook "triggered" entry is one alert.
LOGBOOK_ALERTS = [
    ("MiniSplit Follow-Me band safety stop", "automation.minisplit_follow_me_experiment_safety_stop"),
]

NOW = dt.datetime.now(dt.timezone.utc)
START = NOW - dt.timedelta(days=DAYS)
LOCAL = dt.datetime.now().astimezone().tzinfo
flags = 0
out = []
OUTAGES = []   # [(start, end)] grid outages in the window, utc; end = grid back


def flag(text):
    """A line that needs attention: bold and counted."""
    global flags
    flags += 1
    out.append(f"- **{text}**")


def info(text):
    out.append(f"- {text}")


# --- HA access --------------------------------------------------------------
def token():
    for line in open(TOKEN_FILE):
        if line.startswith("HA_TOKEN="):
            return line.split("=", 1)[1].strip()
    raise RuntimeError("no HA_TOKEN in " + TOKEN_FILE)


TOKEN = None


def api(path, data=None):
    req = urllib.request.Request(
        HA + path,
        data=json.dumps(data).encode() if data is not None else None,
        headers={"Authorization": "Bearer " + TOKEN, "Content-Type": "application/json"})
    with urllib.request.urlopen(req, timeout=120) as r:
        body = r.read().decode()
    return body if path == "/api/template" else json.loads(body)


def ts(s):
    return dt.datetime.fromisoformat(s.replace("Z", "+00:00"))


def history(entity_ids, start=START):
    """{entity: [(utc datetime, state), ...]} including the state at `start`."""
    q = urllib.parse.urlencode({
        "filter_entity_id": ",".join(entity_ids), "end_time": NOW.isoformat(),
        "minimal_response": "", "no_attributes": "", "significant_changes_only": "0"})
    res = api(f"/api/history/period/{urllib.parse.quote(start.isoformat())}?{q}")
    hist = {}
    for series in res:
        if not series:
            continue
        eid = series[0]["entity_id"]
        hist[eid] = [(ts(p.get("last_changed") or p["last_updated"]), p["state"]) for p in series]
    return hist


def segments(points, end=NOW):
    """[(start, end, state)] from a history series."""
    segs = []
    for i, (t, s) in enumerate(points):
        t2 = points[i + 1][0] if i + 1 < len(points) else end
        segs.append((max(t, START), t2, s))
    return [x for x in segs if x[1] > x[0]]


def hours(segs, pred):
    return sum((b - a).total_seconds() for a, b, s in segs if pred(s)) / 3600


def num(s):
    try:
        return float(s)
    except (TypeError, ValueError):
        return None


def weighted_median(segs):
    vals = sorted(((num(s), (b - a).total_seconds()) for a, b, s in segs if num(s) is not None))
    total = sum(w for _, w in vals)
    if not total:
        return None
    acc = 0
    for v, w in vals:
        acc += w
        if acc >= total / 2:
            return v


def daily_medians(segs):
    days = {}
    for a, b, s in segs:
        days.setdefault(a.astimezone(LOCAL).date(), []).append((a, b, s))
    return {d: weighted_median(v) for d, v in sorted(days.items())}


def slope_per_day(by_day):
    pts = [((d - min(by_day)).days, v) for d, v in by_day.items() if v is not None]
    if len(pts) < 4:
        return None
    xs, ys = zip(*pts)
    mx, my = statistics.mean(xs), statistics.mean(ys)
    den = sum((x - mx) ** 2 for x in xs)
    return sum((x - mx) * (y - my) for x, y in pts) / den if den else None


def runs(segs, pred, min_minutes):
    """Merged stretches where pred(state) held, at least min_minutes long."""
    found = []
    for a, b, s in segs:
        if not pred(s):
            continue
        if found and found[-1][1] >= a:
            found[-1][1] = b
        else:
            found.append([a, b])
    return [(a, b) for a, b in found if (b - a).total_seconds() >= min_minutes * 60]


def stats_hourly(statistic_ids, days=DAYS):
    """{id: [(local datetime, min, mean, max)]} from HA's long-term statistics."""
    script = r"""
import json, sqlite3, sys, time
c = sqlite3.connect("file:/config/home-assistant_v2.db?mode=ro", uri=True)
since = time.time() - float(sys.argv[1]) * 86400
out = {}
for sid in sys.argv[2:]:
    m = c.execute("select id from statistics_meta where statistic_id=?", (sid,)).fetchone()
    out[sid] = [] if not m else c.execute(
        "select start_ts, min, mean, max from statistics where metadata_id=? and start_ts>=? order by start_ts",
        (m[0], since)).fetchall()
print(json.dumps(out))
"""
    res = subprocess.run(["docker", "exec", "-i", "homeassistant", "python3", "-", str(days), *statistic_ids],
                         input=script, capture_output=True, text=True, timeout=120, check=True)
    return {k: [(dt.datetime.fromtimestamp(r[0], LOCAL), r[1], r[2], r[3]) for r in v]
            for k, v in json.loads(res.stdout).items()}


def unavailable_hours():
    """{entity: hours unavailable in the window, not counting grid outages (+ recovery)},
    from the recorder (all entities)."""
    script = r"""
import json, sqlite3, sys, time
c = sqlite3.connect("file:/config/home-assistant_v2.db?mode=ro", uri=True)
now = time.time(); since = now - float(sys.argv[1]) * 86400
skip = json.loads(sys.argv[2])
rows = c.execute('''
  with s as (
    select m.entity_id e, st.state v, st.last_updated_ts t,
           lead(st.last_updated_ts, 1, ?) over (partition by st.metadata_id order by st.last_updated_ts) t2
    from states st join states_meta m on m.metadata_id = st.metadata_id)
  select e, max(t, ?), min(t2, ?) from s
  where v = 'unavailable' and t2 > ?''', (now, since, now, since)).fetchall()
out = {}
for e, a, b in rows:
    sec = b - a
    for sa, sb in skip:
        sec -= max(0, min(b, sb) - max(a, sa))
    out[e] = out.get(e, 0) + max(sec, 0) / 3600.0
print(json.dumps(out))
"""
    grace = dt.timedelta(hours=GRID_RECOVERY_H)
    skip = json.dumps([(a.timestamp(), (b + grace).timestamp()) for a, b in OUTAGES])
    res = subprocess.run(["docker", "exec", "-i", "homeassistant", "python3", "-", str(DAYS), skip],
                         input=script, capture_output=True, text=True, timeout=300, check=True)
    return json.loads(res.stdout)


def when(t):
    return t.astimezone(LOCAL).strftime("%a %b %-d %H:%M")


def dur(h):
    return f"{h * 60:.0f} min" if h < 1 else f"{h:.1f} h"


def in_outage(t, grace_h=GRID_RECOVERY_H):
    """t falls in a grid outage or the recovery time after it."""
    return any(a <= t <= b + dt.timedelta(hours=grace_h) for a, b in OUTAGES)


def outside_outage_h(a, b, grace_h=GRID_RECOVERY_H):
    """Hours of [a, b) not covered by a grid outage (+ recovery)."""
    sec = (b - a).total_seconds()
    for oa, ob in OUTAGES:
        ob = ob + dt.timedelta(hours=grace_h)
        lo, hi = max(a, oa), min(b, ob)
        if hi > lo:
            sec -= (hi - lo).total_seconds()
    return max(sec, 0) / 3600


def wyse_down():
    """[(stopped, booted)] utc: gaps between wyse's boots, from the journal."""
    res = subprocess.run(["sudo", "-n", "journalctl", "--list-boots", "--no-pager", "-q", "-o", "json"],
                         capture_output=True, text=True, timeout=60, check=True)
    boots = sorted(json.loads(res.stdout), key=lambda b: b["index"])
    t = lambda us: dt.datetime.fromtimestamp(us / 1e6, dt.timezone.utc)
    return [(t(p["last_entry"]), t(c["first_entry"])) for p, c in zip(boots, boots[1:])]


def find_grid_outages():
    """Grid outages overlapping the window (see the header)."""
    hist = history(GRID_ONLY)
    per = [runs(segments(hist.get(e, [])), lambda s: s == "unavailable", 0) for e in GRID_ONLY]
    both = per[0]
    for other in per[1:]:
        both = [(max(a, c), min(b, d)) for a, b in both for c, d in other if min(b, d) > max(a, c)]
    gaps = [(a, b) for a, b in wyse_down() if b >= START]
    pieces = sorted([(a, b, "dev") for a, b in both] + [(a, b, "wyse") for a, b in gaps])
    merged = []
    for a, b, k in pieces:
        if merged and a <= merged[-1][1] + dt.timedelta(minutes=GRID_MERGE_MIN):
            m = merged[-1]
            m[1] = max(m[1], b)
            m[2].add(k)
            if k == "dev":
                m[3] += (b - a).total_seconds() / 3600
        else:
            merged.append([a, b, {k}, (b - a).total_seconds() / 3600 if k == "dev" else 0])
    return [(a, b) for a, b, kinds, dev_h in merged if kinds == {"dev", "wyse"} and dev_h >= GRID_MIN_H]


def section_power(states):
    out.append("")
    out.append("## Power")
    if not OUTAGES:
        info("No grid outage this week.")
        return
    for a, b in OUTAGES:
        info(f"Grid outage: {when(a)} to {when(b)} ({dur((b - a).total_seconds() / 3600)}). MiniSplit and spa "
             "were off; wyse ran when the generator did.")
    info(f"What it caused (wyse reboots, devices offline, weather-station signal, MiniSplit restart, "
         f"up to {GRID_RECOVERY_H} h after the grid returned) is listed below but not flagged.")


# --- Sections -----------------------------------------------------------------
def section_urgent(states):
    head = len(out)
    out.append("")  # heading filled in below, once we know if any are still active
    latches = [a[1] for a in RED_ALERTS]
    values = sorted({a[2] for a in RED_ALERTS if a[2]})
    hist = history(latches + values)
    sent_any = False
    for label, latch, sensor, unit in RED_ALERTS:
        pts = hist.get(latch, [])
        sends = [t for i, (t, s) in enumerate(pts) if s == "on" and t >= START
                 and (i == 0 or pts[i - 1][1] != "on")]
        active = states.get(latch, {}).get("state") == "on"
        if not sends and not active:
            continue
        sent_any = True
        detail = []
        for t in sends:
            v = None
            for t2, s2 in hist.get(sensor, []):
                if t2 <= t and num(s2) is not None:
                    v = s2
            detail.append(when(t) + (f" ({v}{unit})" if v else ""))
        text = f"{label}: alerted {len(sends)}x" + (f" -- {', '.join(detail)}" if detail else "")
        if active:
            flag(text + "; STILL ACTIVE (not yet 6 h out of red)")
        else:
            info(text + "; cleared")
    lb = api(f"/api/logbook/{urllib.parse.quote(START.isoformat())}?" +
             urllib.parse.urlencode({"end_time": NOW.isoformat()}))
    for label, eid in LOGBOOK_ALERTS:
        times = [ts(e["when"]) for e in lb if e.get("entity_id") == eid]
        if times:
            sent_any = True
            flag(f"{label}: {len(times)}x -- {', '.join(when(t) for t in times)}")
    if not sent_any:
        info("None this week.")
    # Cleared alerts are history, not action items (owner 2026-12-13): say so in the heading.
    active_any = any(l.startswith("- **") for l in out[head + 1:])
    out[head] = ("## Phone alerts this week -- some STILL ACTIVE" if active_any else
                 "## Phone alerts this week -- all cleared, nothing to do" if sent_any else
                 "## Phone alerts this week")
    return hist


def check_red_without_alert(states, latch_hist):
    """Red long enough to alert, but the alert's latch never turned on."""
    h = lambda e: float(states[e]["state"])
    try:
        ph_lo, ph_hi = h("input_number.spa_ph_low"), h("input_number.spa_ph_high")
        orp_lo, orp_hi = h("input_number.spa_orp_urgent_mv"), h("input_number.spa_orp_high_mv")
        gust, pres = h("input_number.weather_high_wind_alert_gust"), h("input_number.weather_storm_alert_pressure")
    except (KeyError, ValueError):
        return
    checks = [
        ("Spa pH red", "sensor.spa_ph", lambda v: v < ph_lo or v > ph_hi, 30, "input_boolean.alert_sent_spa_ph"),
        ("Spa chlorine very low", "sensor.spa_orp", lambda v: v < orp_lo, 180, "input_boolean.alert_sent_spa_orp"),
        ("High wind", "sensor.weather_station_wind_gust", lambda v: v > gust, 0, "input_boolean.alert_sent_weather_high_wind"),
        ("Storm (low pressure)", "sensor.roof_weather_station_sea_level_pressure", lambda v: v < pres, 0, "input_boolean.alert_sent_weather_storm"),
    ]
    # Chlorine-too-high is left out: its 24 h Boost/MPS skip can't be re-checked here reliably.
    hist = history([c[1] for c in checks])
    for label, sensor, red, minutes, latch in checks:
        lpts = latch_hist.get(latch, [])
        if not lpts:
            continue
        born = lpts[0][0]   # latches exist since 2026-12-11: only check after that
        segs = [s for s in segments(hist.get(sensor, [])) if s[0] >= born]
        for a, b in runs(segs, lambda s: num(s) is not None and red(num(s)), minutes):
            alerted = any(s == "on" and t <= b + dt.timedelta(minutes=5) and
                          (i + 1 >= len(lpts) or lpts[i + 1][0] >= a)
                          for i, (t, s) in enumerate(lpts))
            if not alerted:
                flag(f"{label}: red from {when(a)} to {when(b)} but HA sent no alert -- check the automation")


def band(states, lo, hi):
    return num(states.get(lo, {}).get("state")), num(states.get(hi, {}).get("state"))


def section_spa(states):
    out.append("")
    out.append("## Spa")
    ents = ["sensor.spa_ph", "sensor.spa_orp", "binary_sensor.smarterspa_salt_low",
            "binary_sensor.smarterspa_salt_high", "binary_sensor.smarterspa_generating"]
    hist = history(ents)
    for name, eid, lo_e, hi_e, red_lo_e, red_hi_e, unit, per_day, fmt in (
            ("pH", "sensor.spa_ph", "input_number.spa_ph_target_low", "input_number.spa_ph_target_high",
             "input_number.spa_ph_low", "input_number.spa_ph_high", "", SPA_TREND_PH_PER_DAY, "{:.2f}"),
            ("Chlorine (ORP)", "sensor.spa_orp", "input_number.spa_orp_low_mv", "input_number.spa_orp_target_high_mv",
             "input_number.spa_orp_urgent_mv", "input_number.spa_orp_high_mv", " mV", SPA_TREND_ORP_PER_DAY, "{:.0f}")):
        segs = segments(hist.get(eid, []))
        lo, hi = band(states, lo_e, hi_e)
        rlo, rhi = band(states, red_lo_e, red_hi_e)
        med = weighted_median(segs)
        if med is None or lo is None:
            flag(f"{name}: no readings this week")
            continue
        g = hours(segs, lambda s: num(s) is not None and lo <= num(s) <= hi)
        r = hours(segs, lambda s: num(s) is not None and (num(s) < rlo or num(s) > rhi))
        tot = hours(segs, lambda s: num(s) is not None) or 1
        now_v = states.get(eid, {}).get("state")
        line = (f"{name}: now {now_v}{unit}, week median {fmt.format(med)}{unit}; green {lo:g}-{hi:g}{unit}. "
                f"Time green {g / tot:.0%}, yellow {(tot - g - r) / tot:.0%}, red {r / tot:.0%}")
        slope = slope_per_day(daily_medians(segs))
        trend = f"; drifting {'up' if slope > 0 else 'down'} {abs(slope):.2g}{unit}/day" \
            if slope is not None and abs(slope) >= per_day else ""
        if med < lo or med > hi:
            fix = {"pH": "add pH down" if med > hi else "add pH up",
                   "Chlorine (ORP)": "raise the chlorinator output / boost" if med < lo else "lower the chlorinator output"}[name]
            flag(f"{line}{trend}. Mostly {'above' if med > hi else 'below'} green: {fix}.")
        elif trend:
            flag(f"{line}{trend} (still green; heading out).")
        else:
            info(line + ".")
        off = sum(outside_outage_h(a, b) for a, b, s in segs if num(s) is None)
        if name == "pH" and off >= SPA_OFFLINE_YELLOW_H:
            flag(f"Spa Monitor: no pH reading for {dur(off)} this week")
        vals = [num(s) for a, b, s in segs if num(s) is not None]
        if len(vals) > 50 and statistics.pstdev(vals) < (0.005 if name == "pH" else 1):
            flag(f"{name}: reading hasn't moved all week ({vals[-1]}) -- probe or monitor stuck?")
    for eid, what, fix in (("binary_sensor.smarterspa_salt_low", "salt low (red light)", "add salt"),
                           ("binary_sensor.smarterspa_salt_high", "salt high (yellow light)", "dilute: drain some water")):
        h = hours(segments(hist.get(eid, [])), lambda s: s == "on")
        if h > 0:
            flag(f"Chlorinator showed {what} for {dur(h)} this week: {fix}.")
    gen = hours(segments(hist.get("binary_sensor.smarterspa_generating", [])), lambda s: s == "on")
    info(f"Chlorinator generated {gen:.1f} h this week ({gen / DAYS:.1f} h/day). Salt low / high: none."
         if not any(hours(segments(hist.get(e, [])), lambda s: s == "on") for e in
                    ("binary_sensor.smarterspa_salt_low", "binary_sensor.smarterspa_salt_high"))
         else f"Chlorinator generated {gen:.1f} h this week ({gen / DAYS:.1f} h/day).")
    for eid, what in (("input_datetime.spa_last_ph_calibration", "pH"),
                      ("input_datetime.spa_last_orp_calibration", "ORP")):
        s = states.get(eid, {}).get("state")
        try:
            age = (dt.datetime.now() - dt.datetime.fromisoformat(s)).days
        except (TypeError, ValueError):
            flag(f"{what} calibration date unknown")
            continue
        (flag if age > SPA_CAL_MAX_DAYS else info)(
            f"{what} last calibrated {age} days ago" + (f" (over {SPA_CAL_MAX_DAYS}): recalibrate" if age > SPA_CAL_MAX_DAYS else ""))
    life = num(states.get("sensor.spa_electrode_life_used", {}).get("state"))
    if life is not None:
        (flag if life >= SPA_ELECTRODE_YELLOW_PCT else info)(
            f"Electrode life used {life:.0f}%" + (": plan a replacement" if life >= SPA_ELECTRODE_YELLOW_PCT else ""))


def section_weather(states):
    out.append("")
    out.append("## Weather station")
    st = stats_hourly(["sensor.weather_station_battery_voltage", "sensor.weather_station_thread_parent_rssi"])
    days = {}
    for t, mn, me, mx in st["sensor.weather_station_battery_voltage"]:
        d = days.setdefault(t.date(), {"dawn": [], "max": []})
        d["max"].append(mx)
        if 4 <= t.hour < 8:
            d["dawn"].append(mn)
    dawn = {d: min(v["dawn"]) for d, v in days.items() if v["dawn"]}
    if not dawn:
        flag("Battery: no readings this week")
    else:
        series = " -> ".join(f"{v:.2f}" for v in dawn.values())
        slope = slope_per_day(dawn)
        last = list(dawn.values())[-1]
        not_full = [d for d, v in days.items() if v["max"] and max(v["max"]) < WX_FULL_V]
        line = f"Battery at dawn, daily: {series} V"
        if last < WX_PREDAWN_LOW_V:
            flag(f"{line}. Low: {last:.2f} V (low-battery mode starts at 3.55 V)")
        elif slope is not None and slope <= WX_BATT_SLOPE_V_PER_DAY:
            flag(f"{line}. Falling {abs(slope) * 1000:.0f} mV/day: not keeping up (panel, charger or cold cutoff?)")
        else:
            info(line + ". Steady.")
        if len(not_full) >= 2:
            flag(f"Battery never reached full ({WX_FULL_V} V) on {len(not_full)} days: "
                 + ", ".join(d.strftime("%a") for d in not_full))
    hist = history(["binary_sensor.weather_station_low_battery_mode", "binary_sensor.weather_station_charging_enabled",
                    "binary_sensor.weather_station_online", "sensor.weather_station_thread_rloc16",
                    "sensor.weather_station_uptime", "sensor.weather_station_last_reset",
                    "sensor.weather_station_wind_speed", "sensor.weather_station_uv_sensor_1",
                    "sensor.weather_station_uv_sensor_2", "sensor.weather_station_uv_sensor_3",
                    "sensor.weather_station_temperature", "sensor.weather_station_humidity",
                    "sensor.weather_station_firmware"])
    lb = hours(segments(hist.get("binary_sensor.weather_station_low_battery_mode", [])), lambda s: s == "on")
    if lb > 0:
        flag(f"Low-battery mode for {dur(lb)} this week (reports slowed to hourly)")
    blocked = hours(segments(hist.get("binary_sensor.weather_station_charging_enabled", [])), lambda s: s == "off")
    info(f"Charging blocked by the cold cutoff (air below 4 C) for {blocked:.0f} h this week.")
    rs = st["sensor.weather_station_thread_parent_rssi"]
    if rs:
        # Hours in a grid outage don't count: the station is on its battery and hunts
        # for a parent while the grid-powered Thread routers are off (2026-12-20: 11 of
        # its 12 weak hours).
        hour = dt.timedelta(hours=1)
        normal = [r for r in rs if outside_outage_h(r[0], r[0] + hour) > 0]
        n_out = len(rs) - len(normal)
        means = [me for _, _, me, _ in normal if me is not None]
        rloc = [(t, s) for t, s in hist.get("sensor.weather_station_thread_rloc16", [])
                if s not in ("unavailable", "unknown")]
        changes = sum(1 for (_, a), (t, b) in zip(rloc, rloc[1:]) if a != b and not in_outage(t))
        if means:
            weak = sum(1 for m in means if m < WX_RSSI_WEAK)
            worst = min(mn for _, mn, _, _ in normal if mn is not None)
            line = (f"Signal (Thread parent RSSI): median {statistics.median(means):.0f} dBm, worst {worst:.0f}; "
                    f"{weak} h below {WX_RSSI_WEAK}; {changes} parent change(s)"
                    + (f" (not counting {n_out} h of grid outage)" if n_out else ""))
            (flag if weak >= WX_RSSI_WEAK_HOURS else info)(line + ("" if weak < WX_RSSI_WEAK_HOURS else " -- weak link"))
        else:
            info(f"Signal (Thread parent RSSI): only grid-outage hours this week ({n_out} h), not judged.")
    off_runs = runs(segments(hist.get("binary_sensor.weather_station_online", [])), lambda s: s != "on",
                    WX_OFFLINE_EPISODE_MIN)
    if off_runs:
        flag(f"Stopped reporting {len(off_runs)}x for {WX_OFFLINE_EPISODE_MIN}+ min: "
             + ", ".join(f"{when(a)} ({dur((b - a).total_seconds() / 3600)})" for a, b in off_runs))
    else:
        info(f"Reporting: no gaps of {WX_OFFLINE_EPISODE_MIN}+ min.")
    # A restart = uptime going down. (last_boot is computed from uptime, so it
    # shifts a little on every report and can't be counted.)
    up = [(t, num(v)) for t, v in hist.get("sensor.weather_station_uptime", []) if num(v) is not None]
    restarts = [t for (t0, u0), (t, u) in zip(up, up[1:]) if u < u0 and t >= START]
    reset_pts = [(t, v) for t, v in hist.get("sensor.weather_station_last_reset", [])
                 if v not in ("unavailable", "unknown")]
    reasons = []
    for t in restarts:
        r = [v for t2, v in reset_pts if t2 <= t + dt.timedelta(minutes=10)]
        reasons.append((t, r[-1] if r else "?"))
    # A restart within 15 min of a firmware version change is that OTA update: expected,
    # not listed one by one (owner 2026-12-13). Only the other restarts can be flagged.
    fw = [(t, v) for t, v in hist.get("sensor.weather_station_firmware", [])
          if v not in ("unavailable", "unknown")]
    fw_changes = [(t, a, b) for (_, a), (t, b) in zip(fw, fw[1:]) if a != b]
    is_ota = lambda t: any(abs((tc - t).total_seconds()) <= 900 for tc, _, _ in fw_changes)
    ota = [x for x in reasons if is_ota(x[0])]
    grid = [x for x in reasons if not is_ota(x[0]) and in_outage(x[0])]
    other = [x for x in reasons if not is_ota(x[0]) and not in_outage(x[0])]
    bad = [x for x in other if x[1] in WX_BAD_RESETS]
    fw_now = states.get("sensor.weather_station_firmware", {}).get("state")
    week_fw = [(a, b) for t, a, b in fw_changes if t >= START]
    upd = "firmware updates" + (f" {week_fw[0][0]} -> {week_fw[-1][1]}" if week_fw else "")
    expected = ", ".join(x for x in (f"{len(ota)} {upd}" if ota else "",
                                     f"{len(grid)} during the grid outage" if grid else "") if x)
    if not reasons:
        text = "Restarts: 0"
    elif not other:
        text = f"Restarts: {len(reasons)}, all expected ({expected})"
    else:
        text = (f"Restarts: {len(reasons)}" + (f" -- expected: {expected}" if expected else "") +
                f"; {len(other)} unexpected: " + ", ".join(f"{when(t)} {r}" for t, r in other))
    many = len(other) >= WX_RESTARTS_YELLOW
    (flag if bad or many else info)(text + (" -- crash/power restarts" if bad else "") +
                                    (" -- more than usual" if many and not bad else "") +
                                    f". Firmware {fw_now}.")
    stuck = []
    w = [num(s) for _, s in hist.get("sensor.weather_station_wind_speed", []) if num(s) is not None]
    if w and max(w) == 0:
        stuck.append("wind speed 0 all week (anemometer?)")
    for e, what in (("sensor.weather_station_temperature", "temperature"), ("sensor.weather_station_humidity", "humidity")):
        v = [num(s) for _, s in hist.get(e, []) if num(s) is not None]
        if len(v) > 20 and max(v) - min(v) < 0.5:
            stuck.append(f"{what} hasn't changed")
    uv = {i: max([num(s) for _, s in hist.get(f"sensor.weather_station_uv_sensor_{i}", []) if num(s) is not None] or [0])
          for i in (1, 2, 3)}
    if max(uv.values()) >= 1 and min(uv.values()) < 0.2 * max(uv.values()):
        stuck.append("UV sensors disagree (week max " + "/".join(f"{v:.1f}" for v in uv.values()) + ")")
    if stuck:
        flag("Sensors: " + "; ".join(stuck))
    else:
        info("Sensors: wind, temperature, humidity and UV all moving and agreeing.")


def section_minisplit(states):
    out.append("")
    out.append("## MiniSplit")
    st = stats_hourly(["sensor.minisplit_compressor_starts_last_hour"])["sensor.minisplit_compressor_starts_last_hour"]
    mx = [m for _, _, _, m in st if m is not None]
    if mx:
        high = sum(1 for m in mx if m >= MS_STARTS_HIGH)
        line = f"Compressor starts: most in an hour {max(mx):.0f}; {high} h with {MS_STARTS_HIGH}+"
        if max(mx) > MS_STARTS_HIGH or high > MS_STARTS_HIGH_HOURS:
            flag(line + f" -- short-cycling (normal is up to 2/h, 3 now and then)")
        else:
            info(line + " (normal).")
    else:
        flag("Compressor starts: no data this week")
    hist = history(["sensor.minisplit_outage_status", "sensor.minisplit_thread_rssi"])
    outs = [(t, s) for t, s in hist.get("sensor.minisplit_outage_status", [])
            if t >= START and s not in ("Clear", "unavailable", "unknown")]
    grid = [x for x in outs if in_outage(x[0])]     # the unit restarting when the grid returns
    outs = [x for x in outs if not in_outage(x[0])]
    note = f" ({len(grid)} more as the grid came back, not counted)" if grid else ""
    if outs:
        flag(f"Outages: {len(outs)} -- " + ", ".join(f"{when(t)} {s}" for t, s in outs) + note)
    else:
        info("Outages: none" + note + ".")
    segs = segments(hist.get("sensor.minisplit_thread_rssi", []))
    med = weighted_median(segs)
    if med is not None:
        weak = hours(segs, lambda s: num(s) is not None and num(s) < MS_RSSI_WEAK)
        worst = min(num(s) for _, _, s in segs if num(s) is not None)
        line = f"Signal (Thread RSSI): median {med:.0f} dBm, worst {worst:.0f}; {dur(weak)} below {MS_RSSI_WEAK}"
        (flag if weak >= WX_RSSI_WEAK_HOURS else info)(line)
    try:
        csv = subprocess.run(["docker", "exec", "homeassistant", "cat", "/config/minisplit/overrides.csv"],
                             capture_output=True, text=True, timeout=30, check=True).stdout
        recent = [l for l in csv.splitlines() if l[:4].isdigit() and
                  dt.datetime.fromisoformat(l.split(",")[0]).astimezone() >= START]
        (flag if len(recent) >= MS_OVERRIDES_YELLOW else info)(
            f"Manual overrides: {len(recent)} this week" +
            (" -- the schedule isn't giving the temperature you want" if len(recent) >= MS_OVERRIDES_YELLOW else "."))
    except (subprocess.SubprocessError, ValueError):
        flag("Manual overrides: couldn't read overrides.csv")


def section_van(states):
    """Van PowerMonitor health checks (Sprinter/Arduino/PowerMonitor/PLAN.md "Health checks").
    HA only hears the van on trips (owner 2027-01-01): no data is normal, never a problem."""
    out.append("")
    out.append("## Van batteries")
    eid = "sensor.van_battery_checks"
    q = urllib.parse.urlencode({"filter_entity_id": eid, "end_time": NOW.isoformat(),
                                "significant_changes_only": "0"})
    res = api(f"/api/history/period/{urllib.parse.quote(START.isoformat())}?{q}")
    pts = res[0] if res and res[0] else []
    segs = []
    for i, p in enumerate(pts):
        a = max(ts(p.get("last_changed") or p["last_updated"]), START)
        b = ts(pts[i + 1].get("last_changed") or pts[i + 1]["last_updated"]) if i + 1 < len(pts) else NOW
        if b > a:
            segs.append((a, b, p["state"], p.get("attributes", {})))
    online = sum((b - a).total_seconds() for a, b, s, _ in segs if s in ("green", "yellow", "red")) / 3600
    if online == 0:
        info("Van not heard this week (no trip): no battery checks to report.")
        return
    seen = {"yellow": {}, "red": {}}
    for a, b, s, attrs in segs:
        for cid, lvl in (attrs.get("active") or {}).items():
            if lvl in seen:
                h = seen[lvl].get(cid, (0, "", ""))[0] + (b - a).total_seconds() / 3600
                prev = seen[lvl].get(cid, (0, "", ""))
                seen[lvl][cid] = (h, (attrs.get("detail") or {}).get(cid) or prev[1],
                                  (attrs.get("evidence") or {}).get(cid) or prev[2])
    def listing(d):   # "Bat2 bad connection (3h): gave 18% of a 9.1 A load, ..." - the fault, then why
        return "; ".join(f"{fault or cid} ({dur(h)})" + (f": {why}" if why else "")
                         for cid, (h, fault, why) in sorted(d.items(), key=lambda x: -x[1][0]))
    if seen["red"]:
        flag("Red checks (phone alert sent, see above): " + listing(seen["red"]))
    if seen["yellow"]:
        flag("Worth a look: " + listing(seen["yellow"]) + " -- tap the warning triangle on the PowerMonitor for the latest")
    if not seen["red"] and not seen["yellow"]:
        info(f"All checks green while online ({dur(online)} this week).")
    else:
        info(f"Online {dur(online)} this week.")


def section_devices(states):
    out.append("")
    out.append("## Devices")
    names = json.loads(api("/api/template", {"template": """{% set ns = namespace(d={}) %}
{%- for s in states if s.entity_id.split('.')[0] in ['sensor','binary_sensor','light','switch','cover','lock','climate','fan','update'] -%}
{%- set n = device_attr(s.entity_id, 'name_by_user') or device_attr(s.entity_id, 'name') -%}
{%- if n %}{% set ns.d = dict(ns.d, **{s.entity_id: n}) %}{% endif -%}
{%- endfor %}{{ ns.d | tojson }}"""}))
    low = []
    for eid, s in states.items():
        a = s.get("attributes", {})
        if a.get("device_class") == "battery" and a.get("unit_of_measurement") == "%" and num(s["state"]) is not None:
            if num(s["state"]) < BATTERY_YELLOW_PCT and not eid.startswith("sensor.pixel_"):
                low.append((num(s["state"]), names.get(eid, a.get("friendly_name", eid))))
    # Van sensors only say OK or low, no percentage.
    low_flag = sorted(s["attributes"].get("friendly_name", eid) for eid, s in states.items()
                      if eid.startswith("binary_sensor.van_") and eid.endswith("_battery_low") and s["state"] == "on")
    if low or low_flag:
        flag("Low batteries: " + ", ".join([f"{n} {v:.0f}%" for v, n in sorted(low)] + low_flag))
    else:
        info(f"Batteries: all at {BATTERY_YELLOW_PCT}% or more.")
    unav = unavailable_hours()
    # From the entity registry: integration_entities() is empty while the integration fails to load.
    reg = subprocess.run(["docker", "exec", "homeassistant", "python3", "-c",
                          "import json; print(json.dumps([e['entity_id'] for e in json.load(open("
                          "'/config/.storage/core.entity_registry'))['data']['entities'] "
                          "if e['platform'] == 'smartthings']))"],
                         capture_output=True, text=True, timeout=60, check=True)
    st_ents = set(json.loads(reg.stdout))
    st_off = sorted({names[e] for e in st_ents if e in names and states.get(e, {}).get("state") == "unavailable"})
    by_dev = {}
    for eid, h in unav.items():
        # The van driving away is not a fault (packages/van_sensors.yaml).
        if eid in names and eid not in st_ents and not names[eid].startswith("Van"):   # Van, Van PowerMonitor
            by_dev[names[eid]] = max(by_dev.get(names[eid], 0), h)
    all_week = sorted(n for n, h in by_dev.items() if h >= DAYS * 24 - 1)
    this_week = sorted(((n, h) for n, h in by_dev.items() if UNAVAILABLE_YELLOW_H <= h < DAYS * 24 - 1),
                       key=lambda x: -x[1])
    if this_week:
        flag("Offline this week: " + ", ".join(f"{n} ({dur(h)})" for n, h in this_week))
    else:
        info(f"No device went offline for {dur(UNAVAILABLE_YELLOW_H)}+ this week"
             + (" (outside the grid outage)." if OUTAGES else "."))
    if all_week:
        info(f"Offline all week ({len(all_week)}, not counted -- known dead?): " + ", ".join(all_week))
    if st_off:
        info(f"SmartThings: {len(st_off)} devices offline, expected -- left to lapse until each is moved "
             "(SMARTTHINGS_MIGRATION_PLAN.md): " + ", ".join(st_off))


def main():
    global TOKEN
    try:
        TOKEN = token()
        states = {s["entity_id"]: s for s in api("/api/states")}
    except Exception as e:  # HA down is itself the finding
        print("## Home Assistant\n- **Couldn't read Home Assistant: " + str(e)[:200] + "**\nFLAGS=1")
        return
    global OUTAGES
    try:
        OUTAGES = find_grid_outages()
    except Exception as e:
        flag(f"Grid-outage check failed to run ({type(e).__name__}: {str(e)[:150]}); outage effects may be flagged")
    urgent_block = []
    for name, fn in (("urgent", None), ("power", section_power), ("spa", section_spa), ("weather", section_weather),
                     ("minisplit", section_minisplit), ("van", section_van), ("devices", section_devices)):
        try:
            if name == "urgent":
                latch_hist = section_urgent(states)
                check_red_without_alert(states, latch_hist)
                urgent_block = out[:]
                del out[:]
            else:
                fn(states)
        except Exception as e:
            flag(f"{name} check failed to run: {type(e).__name__}: {str(e)[:200]}")
    # Nothing to do in the alerts block -> it goes last, so the email opens on real items.
    if any(l.startswith("- **") for l in urgent_block):
        lines = urgent_block + out
    else:
        lines = out[1:] + [""] + urgent_block   # out[0] is the blank line before ## Spa
    print("\n".join(lines))
    print("OUTAGES=" + json.dumps([(a.isoformat(), b.isoformat()) for a, b in OUTAGES]))
    print(f"FLAGS={flags}")


if __name__ == "__main__":
    main()
