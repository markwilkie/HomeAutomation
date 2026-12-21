#!/usr/bin/env bash
#
# container_boot_check.sh
# Starts any container Docker failed to bring back after a reboot.
#
# Why: on 2026-12-20 two power cuts (17:02 and 17:07) rebooted wyse. Both
# times Docker restarted 22 of 23 `restart: unless-stopped` containers but
# not mosquitto, and logged no reason. With no broker, zigbee2mqtt
# crash-looped and the weather station (MQTT over Thread) went silent until
# mosquitto was started by hand. Root cause unknown (guess, unconfirmed:
# Docker's saved state for that container was stale after the unclean
# power-off).
#
# Two modes:
#   --record  (cron, every 5 min) writes the names of the running containers
#             to $STATE. Skipped in the first 15 min after boot, so a
#             container Docker skipped isn't dropped from the list before
#             --boot has run. A container stopped by hand drops off the list
#             within 5 min, so --boot won't undo a deliberate stop.
#   --boot    (cron @reboot) waits for Docker, gives Docker's own restarts
#             time to finish, then `docker start`s every container in $STATE
#             that exists but is exited/created. Containers Docker is already
#             restarting are left alone. Logs what it started.
#
# Installed by setup-container-boot-check.sh.
#
# Usage:
#   ./container_boot_check.sh --record
#   ./container_boot_check.sh --boot [--dry-run]

set -uo pipefail

APP_DIR="/mnt/data/appdata/container-boot-check"
STATE="${APP_DIR}/running.txt"
SETTLE_S="${SETTLE_S:-180}"     # let Docker's own restarts finish first
MIN_UPTIME_S=900                # --record waits this long after boot

ts() { date '+%Y-%m-%d %H:%M:%S'; }
uptime_s() { cut -d. -f1 /proc/uptime; }

record() {
    [ "$(uptime_s)" -lt "$MIN_UPTIME_S" ] && exit 0
    local names
    names=$(docker ps --format '{{.Names}}' 2>/dev/null | sort) || exit 0
    [ -n "$names" ] || exit 0          # docker down or empty: keep last list
    printf '%s\n' "$names" > "${STATE}.tmp" && mv "${STATE}.tmp" "$STATE"
}

boot() {
    local dry=0; [ "${1:-}" = "--dry-run" ] && dry=1
    echo "$(ts) boot check: waiting for Docker"
    for _ in $(seq 1 60); do docker info >/dev/null 2>&1 && break; sleep 5; done
    if ! docker info >/dev/null 2>&1; then echo "$(ts) Docker not up after 5 min, giving up"; exit 1; fi
    [ "$dry" = 1 ] || sleep "$SETTLE_S"
    if [ ! -s "$STATE" ]; then echo "$(ts) no $STATE yet, nothing to check"; exit 0; fi

    local started=0 n status
    while read -r n; do
        [ -n "$n" ] || continue
        status=$(docker inspect "$n" --format '{{.State.Status}}' 2>/dev/null) || {
            echo "$(ts) $n: was running before the reboot, no longer exists (removed?) - skipped"; continue; }
        case "$status" in
            exited|created)
                if [ "$dry" = 1 ]; then echo "$(ts) $n: $status - would start"; continue; fi
                echo "$(ts) $n: Docker did not restart it ($status, exit $(docker inspect "$n" --format '{{.State.ExitCode}}')) - starting"
                if docker start "$n" >/dev/null; then started=$((started+1)); else echo "$(ts) $n: docker start FAILED"; fi
                ;;
        esac
    done < "$STATE"
    echo "$(ts) boot check done: started ${started}"
}

case "${1:-}" in
    --record) record ;;
    --boot)   boot "${2:-}" ;;
    *) echo "usage: $0 --record | --boot [--dry-run]" >&2; exit 2 ;;
esac
