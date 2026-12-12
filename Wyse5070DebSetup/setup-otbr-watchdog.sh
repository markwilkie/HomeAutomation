#!/usr/bin/env bash
#
# setup-otbr-watchdog.sh
#
# otbr-agent (inside the "otbr" container) can die from an RCP/radio
# communication timeout ("Failed to communicate with RCP - no response from
# RCP during initialization") while its container's PID 1 -- the image's own
# docker_entrypoint.sh wrapper -- stays running. Confirmed on real hardware:
# when this happened, `docker ps` still showed the container "Up", but
# `docker exec otbr ps aux` showed no otbr-agent process at all, and
# `ot-ctl state`/`ot-ctl nat64 state` came back "Connection refused". Docker's
# own `--restart unless-stopped` policy never helps here since it only fires
# when a container's PID 1 exits, which it never does in this failure mode.
#
# Separately, ANY otbr-agent (re)start -- this crash, a plain `docker restart
# otbr`, an image update, or a host reboot -- always re-enables OTBR's own
# broken built-in NAT64 translator by default and forgets the manually-added
# Thread Network Data route (`ot-ctl route add ... sn low`), since both are
# in-process runtime state, not persisted to disk. setup-nat64-jool.sh's own
# systemd unit (nat64-jool.service) only reapplies the Jool override once, at
# host boot -- it does nothing for an otbr-agent restart that happens without
# a host reboot, which is exactly the case above.
#
# This script installs a single watchdog service that, on a loop:
#   1. Checks otbr-agent is actually responsive (`ot-ctl state`, not just
#      "container is Up") and restarts the container if not.
#   2. Checks whether OTBR's own NAT64 has drifted back to Active (from a
#      restart this loop just caused, or one that happened some other way --
#      e.g. someone ran a plain `docker restart otbr` by hand) and reapplies
#      setup-nat64-jool.sh's full config if so.
#   3. Checks the radio's TX power is still TARGET_TXPOWER_DBM and resets it
#      if not. Same problem as NAT64: "ot-ctl txpower" is runtime-only, so
#      any otbr-agent restart (including the image's own s6 supervisor
#      restarting it, which this loop never sees) drops it back to 0 dBm.
#      Raised 0 -> 19 dBm on 2026-10-02 (Sonoff Dongle Plus MG24 supports
#      ~20); MiniSplit's Thread RSSI went from -97..-106 to -65..-72 dBm.
#   4. If restarting the container twice in a row doesn't bring otbr-agent
#      back, the RCP dongle itself is hung (2026-12-12 07:05: every restart
#      failed with "Init() at spinel_driver.cpp: Failure" until the MG24 was
#      physically replugged). It then switches the dongle's USB hub port off
#      for 5 s and on again (sysfs "disable" -- tested 2026-12-12: the dongle
#      drops off the bus and re-enumerates, same as a replug), and starts the
#      container again. Whether the port really cuts power or only the data
#      connection isn't known; if a hang survives it, HA's "Thread network
#      down" red alert (homeassistant-config/packages/thread_network.yaml)
#      asks for a physical replug after 15 min.
#      For a manual test without sudo: touch the file named by
#      USB_RESET_REQUEST_FILE below; the next loop resets the port once.
#
# Diagnostics before restarting: confirmed live (2026-07-16) that the
# original RCP/radio-timeout crash this was built for stopped recurring
# after the USB-autosuspend fix (setup-otbr-usb-power.sh) -- but
# otbr-agent still occasionally goes unresponsive with NO crash line in
# its own log and nothing in dmesg (checked via `docker exec otbr dmesg`,
# which works because the container runs privileged). That means it's
# hanging, not crashing -- and a bare `docker restart` destroys the one
# copy of the evidence (process state, D-Bus status) the moment it fires.
# So now, before restarting, this captures a snapshot -- `ot-ctl state`'s
# actual output (not just its exit code), `ps aux` inside the container,
# service statuses, and the container's own recent log -- to a per-incident
# file, so the next occurrence leaves a trail instead of just "it's better
# now".
#
# Failure history: every otbr exit -- otbr-agent dying on its own (the
# container restarts; Docker brings it back) or this watchdog restarting a
# hung one -- is appended to /mnt/data/appdata/otbr-log-archive/failures.log as
# "<time>	<signature>", where the signature is the kind of failure (exit
# code + otbr-agent's critical reason, via otbr_failure_signature.py). The
# weekly health check reads it to flag exits getting more frequent or
# changing in nature. Exits are recorded within one poll of happening, so
# log rotation can't lose the evidence first.
#
# Usage:
#   ./setup-otbr-watchdog.sh            # install + enable + start the service
#   ./setup-otbr-watchdog.sh --watch    # run the monitoring loop directly
#                                        # (this is what the service actually runs)
#   sudo systemctl status otbr-watchdog.service
#   journalctl -u otbr-watchdog.service -f
#   tail -f /mnt/data/appdata/otbr/watchdog.log          # same log, no sudo needed
#   ls /mnt/data/appdata/otbr/diagnostics/               # per-incident snapshots

set -euo pipefail

CONTAINER_NAME="otbr"
POLL_INTERVAL_SECONDS=30
RESTART_WAIT_TIMEOUT_SECONDS=60
TARGET_TXPOWER_DBM=19
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SCRIPT_PATH="${SCRIPT_DIR}/$(basename "${BASH_SOURCE[0]}")"
NAT64_JOOL_SCRIPT="${SCRIPT_DIR}/setup-nat64-jool.sh"
# Plain-file mirror of the journal log. The service runs as root (no User=
# in the unit) so journalctl -u otbr-watchdog.service requires root/
# systemd-journal group membership to read -- this file is created with the
# default 644 mode so crash history can be checked without sudo.
LOG_FILE="/mnt/data/appdata/otbr/watchdog.log"
DIAG_DIR="/mnt/data/appdata/otbr/diagnostics"
DIAG_RETENTION_COUNT=20
FAILURE_LOG="/mnt/data/appdata/otbr-log-archive/failures.log"
SIGNATURE_SCRIPT="${SCRIPT_DIR}/otbr_failure_signature.py"
# USB reset of the RCP dongle (step 4 above).
SERIAL_BY_ID_GLOB="/dev/serial/by-id/usb-SONOFF_SONOFF_Dongle_Plus_MG24_*"
FAILED_RESTARTS_BEFORE_USB_RESET=2
USB_PORT_OFF_SECONDS=5
USB_REENUMERATE_TIMEOUT_SECONDS=30
# Last hub port the dongle was seen on, saved while healthy: a hung dongle can
# drop its by-id link, and then its port can't be looked up any more.
USB_PORT_STATE_FILE="/mnt/data/appdata/otbr/rcp-usb-port"
# In a folder the owner can write without sudo (the otbr folder is root's).
USB_RESET_REQUEST_FILE="/mnt/data/appdata/otbr-request-usb-reset"

log() {
    local line="[otbr-watchdog] $(date '+%Y-%m-%d %H:%M:%S') $*"
    echo "${line}"
    echo "${line}" >> "${LOG_FILE}" 2>/dev/null || true
}

otbr_responsive() {
    docker exec "${CONTAINER_NAME}" timeout 5 ot-ctl state > /dev/null 2>&1
}

otbr_nat64_drifted() {
    # "drifted" = OTBR's own translator is Active again, which means it's
    # fighting Jool for the same synthesized addresses -- see setup-mg24.sh
    # for why that combination doesn't work.
    docker exec "${CONTAINER_NAME}" sh -c "ot-ctl nat64 state" 2>/dev/null | grep -q "Active"
}

otbr_txpower_drifted() {
    # ot-ctl prints e.g. "19 dBm" then "Done". An unreadable value counts as
    # not drifted -- an unresponsive agent is the check above's job.
    local current
    current="$(docker exec "${CONTAINER_NAME}" timeout 5 ot-ctl txpower 2>/dev/null | grep -oE '^-?[0-9]+ dBm' | cut -d' ' -f1)" || true
    [ -n "${current}" ] && [ "${current}" != "${TARGET_TXPOWER_DBM}" ]
}

reapply_txpower() {
    log "Radio TX power drifted from ${TARGET_TXPOWER_DBM} dBm -- resetting"
    if docker exec "${CONTAINER_NAME}" timeout 5 ot-ctl txpower "${TARGET_TXPOWER_DBM}" 2>/dev/null | grep -q "Done"; then
        log "TX power set to ${TARGET_TXPOWER_DBM} dBm"
    else
        log "!! Failed to set TX power -- will retry next loop iteration"
    fi
}

wait_for_otbr_responsive() {
    local waited=0
    while [ "${waited}" -lt "${RESTART_WAIT_TIMEOUT_SECONDS}" ]; do
        if otbr_responsive; then
            return 0
        fi
        sleep 3
        waited=$((waited + 3))
    done
    return 1
}

capture_diagnostics() {
    # The whole point of this function is to run right as otbr-agent is
    # confirmed unresponsive, so several of these (ot-ctl state, service
    # status) are *expected* to fail or time out -- that's the diagnostic
    # signal, not an error. Under this script's global `set -e`, even a
    # guarded `cmd || true` on a command substitution assignment
    # (`x="$(cmd)" || true`) doesn't reliably preserve cmd's real exit
    # status for logging, so instead of guarding each line individually,
    # errexit is turned off for this whole function and restored on the
    # way out -- nothing in here may ever be able to abort the watchdog
    # before it reaches `docker restart` below.
    set +e
    mkdir -p "${DIAG_DIR}" 2>/dev/null
    local diag_file="${DIAG_DIR}/unresponsive-$(date '+%Y%m%d-%H%M%S').log"

    {
        echo "=== $(date '+%Y-%m-%d %H:%M:%S') otbr-agent unresponsive -- pre-restart snapshot ==="
        echo ""
        echo "--- ot-ctl state (the actual failing health check, with real output this time) ---"
        docker exec "${CONTAINER_NAME}" timeout 5 ot-ctl state 2>&1
        echo "exit code: $?"
        echo ""
        echo "--- ps aux inside container (is otbr-agent process even there?) ---"
        docker exec "${CONTAINER_NAME}" ps aux 2>&1
        echo ""
        echo "--- service statuses ---"
        docker exec "${CONTAINER_NAME}" sudo service otbr-agent status 2>&1
        docker exec "${CONTAINER_NAME}" sudo service dbus status 2>&1
        echo ""
        echo "--- docker stats (container CPU/mem at time of detection) ---"
        docker stats "${CONTAINER_NAME}" --no-stream 2>&1
        echo ""
        echo "--- host load/memory ---"
        uptime 2>&1
        free -h 2>&1
        echo ""
        echo "--- last 40 lines of the container's own log ---"
        docker logs "${CONTAINER_NAME}" --tail 40 2>&1
    } > "${diag_file}" 2>&1

    # Retention: keep the newest DIAG_RETENTION_COUNT snapshots.
    local old
    while IFS= read -r old; do
        rm -f "${old}"
    done < <(ls -1t "${DIAG_DIR}"/unresponsive-*.log 2>/dev/null | tail -n "+$((DIAG_RETENTION_COUNT + 1))")
    set -e

    log "Captured pre-restart diagnostics -> ${diag_file}"
}

container_started_at() {
    docker inspect --format '{{.State.StartedAt}}' "${CONTAINER_NAME}" 2>/dev/null || true
}

record_failure() {
    printf '%s	%s
' "$1" "$2" >> "${FAILURE_LOG}" 2>/dev/null || true
    log "Recorded otbr failure: $2"
}

record_exits_between() {
    # The container restarted without this watchdog doing it: find the
    # exit(s) between the start we last saw ($1) and the new one ($2) in
    # the container's own log, which still holds the pre-exit lines.
    local exits line
    exits="$(docker logs -t --tail 20000 "${CONTAINER_NAME}" 2>&1         | python3 "${SIGNATURE_SCRIPT}" --before "$2"         | awk -v after="${1:0:19}" 'substr($1, 1, 19) > after')" || true
    while IFS=$'\t' read -r when signature; do
        # Not `[ ] && ...`: with nothing to record (a requested stop or
        # recreate) that leaves a false status, which set -e treats as fatal.
        if [ -n "${when}" ]; then
            record_failure "${when}" "${signature}"
        fi
    done <<< "${exits}"
}

reapply_jool() {
    log "Reapplying Jool NAT64 override"
    if "${NAT64_JOOL_SCRIPT}"; then
        log "Jool override reapplied successfully"
    else
        log "!! setup-nat64-jool.sh failed -- will retry next loop iteration"
    fi
}

rcp_usb_port_from_link() {
    # Hub-port sysfs folder of the dongle, from its by-id link:
    # by-id -> /dev/ttyUSB1 -> .../1-1/1-1.1/1-1.1:1.0/ttyUSB1 -> device 1-1.1
    # -> port 1 of hub 1-1 -> /sys/bus/usb/devices/1-1:1.0/1-1-port1.
    # A device on a root port (e.g. "1-6") -> /sys/bus/usb/devices/1-0:1.0/usb1-port6.
    local link tty devpath name hub n port
    link="$(ls -d ${SERIAL_BY_ID_GLOB} 2>/dev/null | head -n1)"
    [ -n "${link}" ] && [ -L "${link}" ] || return 1
    tty="$(basename "$(readlink -f "${link}")")"
    devpath="$(readlink -f "/sys/class/tty/${tty}/device" 2>/dev/null)" || return 1
    name="$(basename "$(dirname "$(dirname "${devpath}")")")"
    case "${name}" in
        *.*) hub="${name%.*}"; n="${name##*.}"; port="/sys/bus/usb/devices/${hub}:1.0/${hub}-port${n}" ;;
        *-*) hub="${name%%-*}"; n="${name#*-}"; port="/sys/bus/usb/devices/${hub}-0:1.0/usb${hub}-port${n}" ;;
        *) return 1 ;;
    esac
    [ -e "${port}/disable" ] || return 1
    echo "${port}"
}

remember_rcp_usb_port() {
    # Called while otbr is healthy; cheap enough to run every loop.
    local port
    port="$(rcp_usb_port_from_link)" || return 0
    if [ "$(cat "${USB_PORT_STATE_FILE}" 2>/dev/null)" != "${port}" ]; then
        echo "${port}" > "${USB_PORT_STATE_FILE}" 2>/dev/null || true
        log "RCP dongle is on USB port ${port}"
    fi
}

reset_rcp_usb() {
    # Like capture_diagnostics: nothing in here may abort the watchdog.
    set +e
    local port waited link
    port="$(rcp_usb_port_from_link)"
    [ -n "${port}" ] || port="$(cat "${USB_PORT_STATE_FILE}" 2>/dev/null)"
    if [ -z "${port}" ] || [ ! -e "${port}/disable" ]; then
        log "!! Can't find the RCP dongle's USB port -- skipping the USB reset (replug it by hand)"
        set -e
        return 1
    fi
    log "Resetting the RCP dongle: USB port ${port} off ${USB_PORT_OFF_SECONDS}s, then on"
    record_failure "$(date -u '+%Y-%m-%dT%H:%M:%SZ')" "watchdog USB reset of the RCP dongle"
    # Stopped first so Docker's restart policy doesn't start it mid-replug.
    docker stop "${CONTAINER_NAME}" > /dev/null 2>&1
    echo 1 > "${port}/disable"
    sleep "${USB_PORT_OFF_SECONDS}"
    echo 0 > "${port}/disable"
    waited=0
    link=""
    while [ "${waited}" -lt "${USB_REENUMERATE_TIMEOUT_SECONDS}" ]; do
        link="$(ls -d ${SERIAL_BY_ID_GLOB} 2>/dev/null | head -n1)"
        [ -n "${link}" ] && [ -L "${link}" ] && break
        link=""
        sleep 1
        waited=$((waited + 1))
    done
    if [ -n "${link}" ]; then
        log "RCP dongle back after ${waited}s (${link} -> $(readlink "${link}"))"
    else
        log "!! RCP dongle did not come back within ${USB_REENUMERATE_TIMEOUT_SECONDS}s -- starting otbr anyway"
    fi
    docker start "${CONTAINER_NAME}" > /dev/null 2>&1
    set -e
    return 0
}

after_usb_reset() {
    if wait_for_otbr_responsive; then
        log "otbr-agent responsive again after the USB reset"
        reapply_jool
    else
        log "!! otbr-agent still unresponsive after the USB reset -- HA will ask for a physical replug if this lasts"
    fi
}

watch_loop() {
    log "Starting otbr watchdog (poll every ${POLL_INTERVAL_SECONDS}s)"
    local last_started current_started failed_restarts=0
    last_started="$(container_started_at)"
    while true; do
        if [ -e "${USB_RESET_REQUEST_FILE}" ]; then
            rm -f "${USB_RESET_REQUEST_FILE}"
            log "USB reset requested by hand (${USB_RESET_REQUEST_FILE})"
            reset_rcp_usb && after_usb_reset || true
            last_started="$(container_started_at)"
        fi
        current_started="$(container_started_at)"
        if [ -n "${last_started}" ] && [ -n "${current_started}" ] && [ "${current_started}" != "${last_started}" ]; then
            log "otbr container restarted (now started ${current_started})"
            record_exits_between "${last_started}" "${current_started}"
            # Let it finish starting before judging it unresponsive below.
            wait_for_otbr_responsive || true
        fi
        [ -n "${current_started}" ] && last_started="${current_started}"

        if ! otbr_responsive; then
            log "otbr-agent unresponsive (container may be 'Up' but the daemon is dead) -- restarting container"
            capture_diagnostics
            record_failure "$(date -u '+%Y-%m-%dT%H:%M:%SZ')" "watchdog restart: otbr-agent unresponsive"
            docker restart "${CONTAINER_NAME}" > /dev/null
            last_started="$(container_started_at)"
            if wait_for_otbr_responsive; then
                log "otbr-agent responsive again after restart"
                failed_restarts=0
                reapply_jool
            else
                failed_restarts=$((failed_restarts + 1))
                log "!! otbr-agent still unresponsive ${RESTART_WAIT_TIMEOUT_SECONDS}s after restart (${failed_restarts} in a row) -- will retry next loop iteration"
                if [ "${failed_restarts}" -ge "${FAILED_RESTARTS_BEFORE_USB_RESET}" ]; then
                    failed_restarts=0
                    reset_rcp_usb && after_usb_reset || true
                    last_started="$(container_started_at)"
                fi
            fi
        elif otbr_nat64_drifted; then
            log "OTBR's own NAT64 translator is Active (drifted back on since the last check)"
            reapply_jool
        fi
        if otbr_txpower_drifted; then
            reapply_txpower
        fi
        if otbr_responsive; then
            failed_restarts=0
            remember_rcp_usb_port
        fi
        sleep "${POLL_INTERVAL_SECONDS}"
    done
}

if [ "${1:-}" = "--watch" ]; then
    watch_loop
    exit 0
fi

# ---- Install systemd service ------------------------------------------------
SERVICE_FILE="/etc/systemd/system/otbr-watchdog.service"
echo "==> Installing otbr-watchdog.service"
sudo tee "${SERVICE_FILE}" > /dev/null <<EOF
[Unit]
Description=Watch otbr-agent for RCP/radio crashes and reapply the Jool NAT64 override after any restart
After=docker.service
# Deliberately NOT "Requires=docker.service" -- confirmed on real hardware
# that Requires= causes a plain "systemctl stop docker.service" (e.g. for
# host maintenance, like setup-containerd-storage.sh) to cascade-stop this
# watchdog too, and unlike a crash, nothing then restarts it once docker
# comes back -- NAT64 silently drifted to Active/Active for the entire time
# the watchdog was down and unnoticed. After= alone keeps this service
# running through a docker stop/start; its own polling loop already
# tolerates docker being transiently unavailable (a failed docker exec is
# treated the same as otbr being unresponsive, retried next cycle) and
# self-heals once docker is back for real.
#
# NOTE ON THIS HEREDOC: it's intentionally unquoted (<<EOF, not <<'EOF') so
# ${SCRIPT_PATH} below expands -- which also means backticks ANYWHERE in
# this block trigger real command substitution. Confirmed the hard way: an
# earlier draft of the comment above quoted a systemctl command in
# backticks, and bash actually ran that command while writing this file (it
# failed harmlessly only because it lacked a real sudo TTY). Do not put
# backticks anywhere in this heredoc, including in comments -- use plain
# quotes instead.

[Service]
Type=simple
ExecStart=${SCRIPT_PATH} --watch
Restart=always
RestartSec=10

[Install]
WantedBy=multi-user.target
EOF

sudo systemctl daemon-reload
sudo systemctl enable otbr-watchdog.service > /dev/null 2>&1
sudo systemctl restart otbr-watchdog.service

echo ""
echo "==> Done. Check status any time with:"
echo "      sudo systemctl status otbr-watchdog.service"
echo "      journalctl -u otbr-watchdog.service -f"
