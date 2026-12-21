#!/usr/bin/env bash
#
# setup-container-boot-check.sh
# Deploys container_boot_check.sh (see its header for why and what it does)
# and schedules it in this user's crontab:
#   */5 * * * *  --record   remember which containers are running
#   @reboot      --boot     start any of them Docker didn't bring back
# No sudo needed: this user is in the docker group.
#
# Re-running is safe: it re-copies the script and replaces its own crontab
# lines rather than adding more.
#
# Usage:
#   ./setup-container-boot-check.sh

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
APP_DIR="/mnt/data/appdata/container-boot-check"
LOG="\$HOME/container-boot-check.log"

echo "==> Copying container_boot_check.sh into ${APP_DIR}"
mkdir -p "${APP_DIR}"
cp "${SCRIPT_DIR}/container_boot_check.sh" "${APP_DIR}/"
chmod +x "${APP_DIR}/container_boot_check.sh"

echo "==> Scheduling --record every 5 min and --boot at reboot"
CRON_COMMENT="# container-boot-check: start containers Docker didn't restart after a reboot (setup-container-boot-check.sh)"
{ crontab -l 2>/dev/null | grep -v -e "container_boot_check.sh" -e "^# container-boot-check:" || true
  echo "${CRON_COMMENT}"
  echo "*/5 * * * * ${APP_DIR}/container_boot_check.sh --record"
  echo "@reboot ${APP_DIR}/container_boot_check.sh --boot >> ${LOG} 2>&1"
} | crontab -
crontab -l | grep -A2 "^# container-boot-check:"

echo ""
echo "==> Recording the running containers now"
docker ps --format '{{.Names}}' | sort > "${APP_DIR}/running.txt"
wc -l < "${APP_DIR}/running.txt"

echo ""
echo "==> Dry run of the boot check (what it would start right now):"
"${APP_DIR}/container_boot_check.sh" --boot --dry-run
