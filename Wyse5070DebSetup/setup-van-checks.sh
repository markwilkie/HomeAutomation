#!/usr/bin/env bash
#
# setup-van-checks.sh -- RETIRED 2027-01-02 (owner): the board now POSTs its checks straight
# to HA over HTTPS (setup-caddy.sh /van/<VAN_TOKEN>/checks, van_power_checks.yaml webhook).
# Removed from crontab with --remove; files kept so re-running this script restores it.
#
# Every 10 minutes, relay the van PowerMonitor's health checks from Papertrail to MQTT
# (van/powermonitor/checks), for HA's red phone alert and the Sunday email's yellow list.
# How it works: van-checks/van_checks_relay.py; the checks themselves:
# Sprinter/Arduino/PowerMonitor/PLAN.md "Health checks".
#
# The van is online on trips and offline while parked, so most runs while parked find
# nothing and publish nothing (HA then shows the sensor unavailable).
#
# No sudo: runs as mwilkie from crontab (docker group for `docker exec mosquitto`).
# Needs ~/.config/powermonitor/.env with PAPERTRAIL_TOKEN (already there).
# Re-running is safe.
#
#   ./setup-van-checks.sh          # install/refresh: MQTT user, script, crontab, one run now
#   ./setup-van-checks.sh --run    # run the relay once (what cron calls)
#   ./setup-van-checks.sh --remove # take it out of crontab (the relay files stay)

set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
APP_DIR="/mnt/data/appdata/van-checks"
LOG="${HOME}/van-checks.log"

if [ "${1:-}" == "--remove" ]; then
  { crontab -l 2>/dev/null | grep -v -e "setup-van-checks.sh" -e "^# van-checks:" || true; } | crontab -
  echo "==> van-checks removed from crontab:"; crontab -l | grep -c "setup-van-checks.sh" || true
  exit 0
fi

if [ "${1:-}" == "--run" ]; then
  # Keep the log short: the last 2000 lines
  if [ -f "${LOG}" ] && [ "$(wc -l < "${LOG}")" -gt 4000 ]; then
    tail -n 2000 "${LOG}" > "${LOG}.tmp" && mv "${LOG}.tmp" "${LOG}"
  fi
  exec python3 "${APP_DIR}/van_checks_relay.py" >> "${LOG}" 2>&1
fi

echo "==> MQTT user 'vanchecks' (no-op if it exists)"
"${HERE}/setup-mosquitto.sh" --users-only

echo "==> Installing the relay in ${APP_DIR}"
mkdir -p "${APP_DIR}"
install -m 755 "${HERE}/van-checks/van_checks_relay.py" "${APP_DIR}/van_checks_relay.py"
install -m 755 "${HERE}/setup-van-checks.sh" "${APP_DIR}/setup-van-checks.sh"

echo "==> crontab: every 10 min"
{ crontab -l 2>/dev/null | grep -v -e "setup-van-checks.sh" -e "^# van-checks:" || true
  echo "# van-checks: van PowerMonitor checks, Papertrail -> MQTT (HomeAutomation/Wyse5070DebSetup/setup-van-checks.sh)"
  echo "*/10 * * * * ${APP_DIR}/setup-van-checks.sh --run"
} | crontab -
crontab -l | grep -A1 "^# van-checks:"

echo "==> One run now"
python3 "${APP_DIR}/van_checks_relay.py" | tee -a "${LOG}"
echo "==> Done. Log: ${LOG}"
