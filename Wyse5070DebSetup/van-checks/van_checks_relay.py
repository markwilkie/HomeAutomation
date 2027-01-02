#!/usr/bin/env python3
"""
van_checks_relay.py - PowerMonitor health checks from Papertrail to MQTT, every 10 min.

The van's PowerMonitor (Sprinter/Arduino/PowerMonitor, PLAN.md "Health checks") compares
the SOK batteries, the SmartShunt and the Renogy charger and logs to Papertrail:
  Check: worst=<green|yellow|red> active=<id>:<level>,...   (on every change, and every 10 min)
  Check: <id> <level> <fault> | <evidence>                  (on a change, and every 10 min for each active one)
The van can't reach the home MQTT broker, but it is online on trips (owner, 2027-01-01),
so this reads Papertrail and publishes the latest state (not retained: after an HA restart an old red must not come back as new) to
  van/powermonitor/checks  {"worst": "...", "active": {"id": "level"}, "detail": {"id": "fault"},
                            "evidence": {"id": "why"}, "logged": "<UTC time of the line>"}
HA (homeassistant-config/packages/van_power_checks.yaml) turns red into one phone alert per
episode; home_health_check.py reports yellow in the Sunday email.

Nothing in the last 30 min (van not online, normal between trips): publishes nothing, and HA's
expire_after shows the sensor unavailable.

Needs: ~/.config/powermonitor/.env with PAPERTRAIL_TOKEN, and the "vanchecks" MQTT user
(setup-mosquitto.sh). Run by cron from setup-van-checks.sh.
"""
import datetime as dt
import json
import os
import re
import subprocess
import sys
import time
import urllib.parse
import urllib.request

TOPIC = "van/powermonitor/checks"
LOOKBACK_S = 1800
SOURCE = "batterymonitor"   # Papertrail system name of the van board


def env_value(path, key):
    with open(os.path.expanduser(path)) as f:
        for line in f:
            if line.startswith(key + "="):
                return line.split("=", 1)[1].strip().strip('"')
    raise SystemExit("%s not in %s" % (key, path))


def search(token, query, since):
    events, min_id = [], None
    for _ in range(10):   # Pages of up to 1000 events, newest last
        q = {"q": query, "min_time": int(since), "limit": 1000}
        if min_id: q["min_id"] = min_id
        req = urllib.request.Request("https://papertrailapp.com/api/v1/events/search.json?" + urllib.parse.urlencode(q),
                                     headers={"X-Papertrail-Token": token})
        data = json.load(urllib.request.urlopen(req, timeout=30))
        page = [e for e in data.get("events", []) if e.get("source_name") == SOURCE]
        events += page
        if not data.get("reached_end", True) and data.get("events"):
            min_id = data["events"][-1]["id"]
        else:
            break
    return events


def clean(msg):
    return re.sub(r"\x1b\[[0-9;]*m", "", msg)


def main():
    token = env_value("~/.config/powermonitor/.env", "PAPERTRAIL_TOKEN")
    events = search(token, '"Check:"', time.time() - LOOKBACK_S)
    summary, detail, evidence = None, {}, {}
    for e in events:
        m = clean(e["message"])
        s = re.search(r"Check: worst=(\w+) active=(\S+)", m)
        if s:
            summary = (e["received_at"], s.group(1), s.group(2))
            continue
        c = re.search(r"Check: (\w+) (yellow|red|green) (.+)$", m)
        if c:
            fault, _, why = c.group(3).partition(" | ")
            green = c.group(2) == "green"
            detail[c.group(1)] = "" if green else fault.strip()
            evidence[c.group(1)] = "" if green else why.strip()
    if not summary:
        print("%s no Check line in the last %d min (van offline?)" % (dt.datetime.now().isoformat(timespec="seconds"), LOOKBACK_S // 60))
        return
    logged, worst, active_s = summary
    active = {} if active_s == "none" else dict(a.split(":", 1) for a in active_s.split(",") if ":" in a)
    payload = json.dumps({"worst": worst, "active": active,
                          "detail": {k: detail.get(k, "") for k in active},
                          "evidence": {k: evidence.get(k, "") for k in active}, "logged": logged})
    pw = subprocess.run(["docker", "exec", "mosquitto", "sh", "-c",
                         "sed -n 's/^VANCHECKS_MQTT_PASSWORD=//p' /mosquitto/config/users.env"],
                        capture_output=True, text=True, check=True).stdout.strip()
    if not pw:
        raise SystemExit("no vanchecks MQTT user: run ./setup-mosquitto.sh --users-only")
    subprocess.run(["docker", "exec", "mosquitto", "mosquitto_pub", "-h", "localhost", "-u", "vanchecks", "-P", pw,
                    "-t", TOPIC, "-m", payload], check=True)
    print("%s published %s" % (dt.datetime.now().isoformat(timespec="seconds"), payload))


if __name__ == "__main__":
    try:
        main()
    except Exception as e:
        print("%s error: %s" % (dt.datetime.now().isoformat(timespec="seconds"), e), file=sys.stderr)
        sys.exit(1)
