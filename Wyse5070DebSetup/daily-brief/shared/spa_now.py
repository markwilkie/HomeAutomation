"""Current spa pH and chlorine from Home Assistant, for the daily brief.

The brief's only other spa source is Sunday's weekly health email, so it kept
telling me to fix "pH 8.05" for days after the reading was back in range
(user, 2027-01-02). The colours are Home Assistant's own (green / yellow / red,
from the helpers in homeassistant-config/packages/spa.yaml), so the target
range is tuned in one place.

  python3 spa_now.py   -> print the current lines
"""
from __future__ import annotations

import json
import sys
import urllib.request

HA = "http://localhost:8123"
TOKEN_FILE = "/mnt/data/appdata/homeassistant/.env"  # same file home_health_check.py reads
# (label, value, colour, live source, unit). The value sensor holds its last
# reading while the spa monitor is offline; the live source doesn't.
READINGS = [
    ("pH", "sensor.spa_ph", "sensor.spa_ph_level", "sensor.spa_ph_all", ""),
    ("chlorine (ORP)", "sensor.spa_orp", "sensor.spa_chlorine_level", "sensor.spa_orp_all", " mV"),
]


def _is_number(s) -> bool:
    try:
        float(s)
    except (TypeError, ValueError):
        return False
    return True


def reading_lines(states: dict[str, str]) -> list[str]:
    out = []
    for label, value, level, live, unit in READINGS:
        v, colour = states.get(value), states.get(level)
        if _is_number(v) and _is_number(states.get(live)) and colour in ("green", "yellow", "red"):
            out.append(f"{label} {v}{unit} = {colour}")
        else:
            out.append(f"{label} = no current reading")
    return out


def fetch() -> dict[str, str]:
    with open(TOKEN_FILE, encoding="utf-8") as f:
        token = next(ln.split("=", 1)[1].strip() for ln in f if ln.startswith("HA_TOKEN="))
    req = urllib.request.Request(f"{HA}/api/states", headers={"Authorization": f"Bearer {token}"})
    with urllib.request.urlopen(req, timeout=20) as r:
        return {s["entity_id"]: s["state"] for s in json.loads(r.read().decode("utf-8"))}


def brief_text() -> str:
    """Prefetch text for the brief's user message. prompt.md ("How long items
    stay") says how to use it."""
    try:
        lines = reading_lines(fetch())
    except Exception as e:
        print(f"WARN: spa readings fetch failed: {type(e).__name__}: {e}", file=sys.stderr)
        lines = [f"{r[0]} = no current reading" for r in READINGS]
    return " Spa now (live from Home Assistant): " + "; ".join(lines) + "."


if __name__ == "__main__":
    print("\n".join(reading_lines(fetch())))
