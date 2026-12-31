#!/usr/bin/env bash
#
# setup-openwebrx.sh
# Idempotent deployment script for OpenWebRX+ via Docker Compose, using the
# Nooelec NESDR SMArt v5 (RTL2832U/R820T2, 0bda:2838): a general-purpose
# receiver, 100 kHz - 1.75 GHz, tuned from a web page. Receive only.
#
# LAN/Tailscale only: not in the Caddyfile. Listening needs no login;
# Settings needs the admin login in APPDATA_ROOT/.env (generated here once).
#
# OFF by default since 2026-12-30: rtl_433 (setup-rtl433.sh) normally has the
# dongle, and only one of them can run. Running this script switches to
# OpenWebRX+; that script's header has the one-line switch commands.
#
# One dongle = one tuner: everyone connected shares the same ~2.4 MHz slice
# of spectrum, and nothing else (rtl_433, ADS-B, ...) can use it while
# OpenWebRX+ has it open. It lets go when nobody is listening.
#
# Differences from the other dongle scripts:
# - Not a serial device, so there is no /dev/serial/by-id path. The USB bus is
#   bind-mounted (upstream's recommendation) so a replug needs no restart.
# - A missing dongle is a warning, not an error, for the same reason. The
#   container shows "unhealthy" while the dongle is off the bus.
# - Upstream's optional "autoheal" companion is left out: it needs the Docker
#   socket, and restarting the container can't fix an absent dongle.
#
# The kernel's DVB-T driver (dvb_usb_rtl28xxu) claims the dongle on plug-in.
# The rtl-sdr library detaches it by itself [measured 2026-12-30], but
# upstream recommends blacklisting it. Needs your sudo password, once:
#   echo 'blacklist dvb_usb_rtl28xxu' | sudo tee /etc/modprobe.d/rtl-sdr.conf
#   sudo modprobe -r dvb_usb_rtl28xxu
#
# Usage:
#   ./setup-openwebrx.sh
#
# Re-running is safe: it recreates the container but keeps the settings
# (APPDATA_ROOT/var) and the admin password. The starting profiles below are
# only written when there is no settings.json yet; after that, edit them in the UI.
#
# Remove: cd /mnt/data/appdata/openwebrx && docker compose down

set -euo pipefail

# ---- Config you may want to tweak -----------------------------------------
APPDATA_ROOT="/mnt/data/appdata/openwebrx"
CONTAINER_NAME="openwebrx"
# "softmbe" = the standard image plus digital voice (DMR, D-Star, YSF).
IMAGE="slechev/openwebrxplus-softmbe:1.2.135@sha256:c2452fe6dc85f5b245a64a9be36f75740823c01059afd90cb9f0ff8a8bdcb9a3"
WEB_UI_PORT="8073"
USB_ID="0bda:2838"
# -----------------------------------------------------------------------------

echo "==> Looking for the NESDR (${USB_ID}) on USB"
if lsusb -d "${USB_ID}"; then
  DONGLE="found"
else
  DONGLE="NOT FOUND"
  echo "!! Not on the USB bus. Carrying on: it's picked up when plugged in."
fi

echo "==> Creating directory structure under ${APPDATA_ROOT}"
mkdir -p "${APPDATA_ROOT}/etc" "${APPDATA_ROOT}/var"

ENV_FILE="${APPDATA_ROOT}/.env"
if [ ! -f "${ENV_FILE}" ]; then
  echo "==> Generating the admin password in ${ENV_FILE}"
  ( umask 077; echo "OPENWEBRX_ADMIN_PASSWORD=$(openssl rand -hex 12)" > "${ENV_FILE}" )
fi

# ---- Starting settings (first run only) --------------------------------
if [ ! -f "${APPDATA_ROOT}/var/settings.json" ]; then
  echo "==> Writing starting settings (this dongle, US bands)"
  # Map centre comes from Home Assistant, rounded to ~1 km, so it isn't in git.
  GPS="$(docker exec homeassistant python3 -c '
import json
d = json.load(open("/config/.storage/core.config"))["data"]
print(round(d["latitude"], 2), round(d["longitude"], 2))' 2>/dev/null || true)"
  GPS="${GPS}" python3 - "${APPDATA_ROOT}/var/settings.json" <<'PY'
import json, os, sys

def p(name, center, start, mod, step, rate=2400000, **kw):
    return dict(name=name, center_freq=center, samp_rate=rate, start_freq=start,
                start_mod=mod, tuning_step=str(step), **kw)

HF = dict(direct_sampling=2)  # below ~25 MHz this dongle bypasses its tuner (Q branch)
profiles = {
    "fm":       p("FM broadcast", 98000000, 98100000, "wfm", 100000),
    "noaa":     p("NOAA weather radio", 162400000, 162550000, "nfm", 25000, 1024000),
    "airband":  p("Aircraft voice", 119500000, 119900000, "am", 25000),
    "marine":   p("Marine VHF", 156800000, 156800000, "nfm", 25000),
    "2m":       p("2m ham", 146000000, 146520000, "nfm", 5000),
    "70cm":     p("70cm ham", 443000000, 443000000, "nfm", 5000),
    "ism315":   p("315 MHz sensors", 315000000, 315000000, "ism", 25000, 1024000),
    "ism433":   p("433 MHz sensors", 433920000, 433920000, "ism", 25000, 1024000),
    "adsb1090": p("Aircraft positions (ADS-B)", 1090000000, 1090000000, "adsb", 25000),
    "am":       p("AM broadcast", 1000000, 1000000, "am", 10000, 1024000, **HF),
    "40m":      p("40m ham", 7150000, 7200000, "lsb", 500, 1024000, **HF),
    "20m":      p("20m ham", 14175000, 14200000, "usb", 500, 1024000, **HF),
}
settings = dict(
    version=8,
    receiver_name="wyse SDR", receiver_location="Home", receiver_country="US",
    receiver_admin="", photo_title="", photo_desc="",
    wfm_deemphasis_tau=75e-6, wfm_rds_rbds=True,  # US FM
    bandplan_region=2, map_type="leaflet",        # OpenStreetMap: no Google key
    sdrs=dict(nesdr=dict(name="NESDR SMArt v5", type="rtl_sdr", rf_gain="auto", profiles=profiles)),
)
gps = os.environ.get("GPS", "").split()
if len(gps) == 2:
    settings["receiver_gps"] = dict(lat=float(gps[0]), lon=float(gps[1]))
json.dump(settings, open(sys.argv[1], "w"), indent=2)
PY
fi

# ---- docker-compose.yml ------------------------------------------------
COMPOSE_FILE="${APPDATA_ROOT}/docker-compose.yml"
echo "==> Writing ${COMPOSE_FILE}"
tee "${COMPOSE_FILE}" > /dev/null <<EOF
services:
  ${CONTAINER_NAME}:
    image: ${IMAGE}
    container_name: ${CONTAINER_NAME}
    restart: unless-stopped
    ports:
      - "${WEB_UI_PORT}:8073"
    environment:
      TZ: America/Los_Angeles
      OPENWEBRX_ADMIN_USER: admin
      OPENWEBRX_ADMIN_PASSWORD: \${OPENWEBRX_ADMIN_PASSWORD}
      HEALTHCHECK_USB_0BDA_2838: "1"
    device_cgroup_rules:
      - "c 189:* rw"
    volumes:
      - /dev/bus/usb:/dev/bus/usb
      - ${APPDATA_ROOT}/etc:/etc/openwebrx
      - ${APPDATA_ROOT}/var:/var/lib/openwebrx
    tmpfs:
      - /tmp:mode=1777
EOF

# ---- Bring it up ---------------------------------------------------------
if [ "$(docker inspect -f '{{.State.Running}}' rtl433 2>/dev/null)" = "true" ]; then
  echo "==> Stopping rtl_433 (it shares the dongle)"
  docker stop rtl433 > /dev/null
fi
echo "==> Starting OpenWebRX+ via docker compose"
cd "${APPDATA_ROOT}"
docker compose up -d --force-recreate

echo "==> Waiting for the web page"
for _ in $(seq 30); do
  curl -fsS -o /dev/null "http://localhost:${WEB_UI_PORT}/status.json" 2>/dev/null && break
  sleep 2
done

echo ""
echo "==> Container status:"
docker ps --filter "name=${CONTAINER_NAME}"

echo ""
echo "==> Recent logs:"
docker logs "${CONTAINER_NAME}" --tail 30

echo ""
curl -fsS -o /dev/null "http://localhost:${WEB_UI_PORT}/status.json" || { echo "!! Web page not answering"; exit 1; }
echo "==> Done."
echo "    Container: ${CONTAINER_NAME}"
echo "    Dongle:    ${DONGLE}"
echo "    Settings:  ${APPDATA_ROOT}/var"
echo ""
echo "    Web UI: http://$(hostname -I | awk '{print $1}'):${WEB_UI_PORT}"
echo "    Settings login: admin, password in ${ENV_FILE}"
echo ""
echo "    Back to sensors: docker stop ${CONTAINER_NAME} && docker start rtl433"
echo ""
echo "    Check status any time with:"
echo "      docker ps --filter name=${CONTAINER_NAME}"
echo "      docker logs ${CONTAINER_NAME} --tail 30"
