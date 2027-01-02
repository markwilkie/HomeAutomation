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
#             restarting are left alone. Logs what it started. Then runs
#             --check-ports.
#   --check-ports  recreates (docker compose up -d --force-recreate
#             --no-build, from the compose folder Docker recorded) any running
#             container that is attached to no network, or has port bindings in
#             its config but none in effect. A plain restart doesn't fix it.
#             Why (measured 2027-01-02): after the 2026-12-22 04:00 reboot,
#             Docker logged "Removing stale sandbox" for mcp-gateway-shopper and
#             then ran it attached to no network, so none of its ports existed
#             and the Personal Shopper connector was down (Caddy 502) for 10
#             days. `docker restart` left it the same; recreating fixed it. Why
#             Docker lost the network isn't known (its Tailscale-address port
#             came up 2 min after the container started: a guess, unconfirmed).
#
# Installed by setup-container-boot-check.sh.
#
# Usage:
#   ./container_boot_check.sh --record
#   ./container_boot_check.sh --boot [--dry-run]
#   ./container_boot_check.sh --check-ports [--dry-run]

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
    check_ports "$([ "$dry" = 1 ] && echo --dry-run)"
}

check_ports() {
    local dry=0; [ "${1:-}" = "--dry-run" ] && dry=1
    local n nets want have dir svc fixed=0
    for n in $(docker ps --format '{{.Names}}'); do
        nets=$(docker inspect "$n" --format '{{range $k, $v := .NetworkSettings.Networks}}{{$k}} {{end}}')
        want=$(docker inspect "$n" --format '{{range $p, $b := .HostConfig.PortBindings}}{{range $b}}x{{end}}{{end}}')
        have=$(docker inspect "$n" --format '{{range $p, $b := .NetworkSettings.Ports}}{{range $b}}x{{end}}{{end}}')
        if [ -n "$nets" ] && { [ -z "$want" ] || [ -n "$have" ]; }; then continue; fi
        echo "$(ts) $n: networks [${nets}], configured ports $([ -n "$want" ] && echo yes || echo none), in effect $([ -n "$have" ] && echo yes || echo none)"
        dir=$(docker inspect "$n" --format '{{index .Config.Labels "com.docker.compose.project.working_dir"}}')
        svc=$(docker inspect "$n" --format '{{index .Config.Labels "com.docker.compose.service"}}')
        if [ -z "$dir" ] || [ -z "$svc" ]; then echo "$(ts) $n: not from compose, fix by hand"; continue; fi
        [ "$dry" = 1 ] && { echo "$(ts) $n: would recreate ($dir, $svc)"; continue; }
        if (cd "$dir" && docker compose up -d --force-recreate --no-build "$svc" >/dev/null 2>&1); then
            sleep 5
            echo "$(ts) $n: recreated; networks [$(docker inspect "$n" --format '{{range $k, $v := .NetworkSettings.Networks}}{{$k}} {{end}}')], ports $(docker port "$n" | tr '\n' ' ')"
            fixed=$((fixed+1))
        else
            echo "$(ts) $n: recreate FAILED"
        fi
    done
    echo "$(ts) network/port check done: recreated ${fixed}"
}

case "${1:-}" in
    --record) record ;;
    --boot)   boot "${2:-}" ;;
    --check-ports) check_ports "${2:-}" ;;
    *) echo "usage: $0 --record | --boot [--dry-run] | --check-ports [--dry-run]" >&2; exit 2 ;;
esac
