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
#   --check-ports  restarts any running container that has port bindings in
#             its config but none in effect, once the addresses they bind to
#             exist (waits up to 10 min for each).
#             Why (measured 2027-01-02): after the 2026-12-22 04:00 reboot,
#             mcp-gateway-shopper started at 04:00:05 bound to the Tailscale
#             address, which only appeared at 04:02:06. Docker ran it with no
#             ports at all (its 127.0.0.1:8604 too), so the Personal Shopper
#             connector was down (Caddy 502) for 10 days.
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
    local n want have ips ip ok fixed=0
    for n in $(docker ps --format '{{.Names}}'); do
        want=$(docker inspect "$n" --format '{{range $p, $b := .HostConfig.PortBindings}}{{range $b}}x{{end}}{{end}}')
        have=$(docker inspect "$n" --format '{{range $p, $b := .NetworkSettings.Ports}}{{range $b}}x{{end}}{{end}}')
        [ -n "$want" ] && [ -z "$have" ] || continue
        ips=$(docker inspect "$n" --format '{{range $p, $b := .HostConfig.PortBindings}}{{range $b}}{{.HostIp}} {{end}}{{end}}')
        echo "$(ts) $n: configured ports not in effect (binds: ${ips:-all addresses})"
        [ "$dry" = 1 ] && { echo "$(ts) $n: would restart"; continue; }
        for ip in $ips; do
            case "$ip" in ""|0.0.0.0|::|127.0.0.1) continue ;; esac
            ok=0
            for _ in $(seq 1 120); do
                # Not grep -q: with pipefail, ip dies of SIGPIPE and the test always fails
                ip -o addr | grep -F " ${ip}/" >/dev/null && { ok=1; break; }
                sleep 5
            done
            [ "$ok" = 1 ] || echo "$(ts) $n: ${ip} still not on any interface after 10 min"
        done
        if docker restart "$n" >/dev/null; then
            have=$(docker inspect "$n" --format '{{range $p, $b := .NetworkSettings.Ports}}{{range $b}}x{{end}}{{end}}')
            echo "$(ts) $n: restarted, ports now $([ -n "$have" ] && echo "in effect" || echo "STILL MISSING")"
            fixed=$((fixed+1))
        else
            echo "$(ts) $n: docker restart FAILED"
        fi
    done
    echo "$(ts) port check done: restarted ${fixed}"
}

case "${1:-}" in
    --record) record ;;
    --boot)   boot "${2:-}" ;;
    --check-ports) check_ports "${2:-}" ;;
    *) echo "usage: $0 --record | --boot [--dry-run] | --check-ports [--dry-run]" >&2; exit 2 ;;
esac
