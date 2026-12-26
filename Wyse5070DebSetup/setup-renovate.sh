#!/usr/bin/env bash
#
# setup-renovate.sh
# Renovate, self-hosted on wyse: opens PRs that move the image pins in six
# repos (HomeAutomation, kindle-highlights, personal-shopper,
# restaurant-finder, RaceTimes, TripTracker). Plan and rules: issue #39;
# the rules themselves are in renovate/config.js.
#
# Not a long-running container: run.sh starts a one-shot `docker compose
# run --rm` from cron, so there's no restart policy and no port.
# Merging a Renovate PR only changes a pin in git; nothing on wyse changes
# until an upgrade is applied on purpose.
#
# Files (/mnt/data/appdata/renovate): docker-compose.yml (written below),
# config.js + run.sh + reviewer.py + sources.json + upgrade.sh/.py (copied from renovate/
# in this repo), venv/ (the reviewer's Python), reviewer-state.json, cache/
# (Renovate's clones and registry cache), logs/ (one log per run, 30 days).
#
# Token: claude-helper's GitHub CLI login, read by run.sh at each run.
#
# Usage (on wyse, from ~/github/HomeAutomation after git pull):
#   ./Wyse5070DebSetup/setup-renovate.sh             # install/update files, no schedule
#   ./Wyse5070DebSetup/setup-renovate.sh --schedule  # same, plus the cron lines (Sat 4:23am run, Sat 7:00 email)
#   /mnt/data/appdata/renovate/run.sh --dry-run      # what it would do, changes nothing
#   /mnt/data/appdata/renovate/updates_email.sh --dry-run  # print the Saturday email
#
# Rollback: remove the cron lines (crontab -e, "renovate/"); nothing
# else runs on its own. Renovate updates its own image pin below like any other.

set -euo pipefail

APPDATA_ROOT="/mnt/data/appdata/renovate"
IMAGE="renovate/renovate:45.54.4@sha256:c9d00aff77ff86fa1660b6b3eadee6e34615da03761286c9a70a9675bb680256"
CRON_LINE="23 4 * * 6 ${APPDATA_ROOT}/run.sh >/dev/null 2>&1"
EMAIL_CRON_LINE="0 7 * * 6 ${APPDATA_ROOT}/updates_email.sh >> ${APPDATA_ROOT}/logs/updates-email.log 2>&1"
# Weekly (Mark, 2026-12-14: upgrades are applied by hand, so a faster cadence
# only adds PR churn and model calls). Saturday 4:23, a few hours before the
# Saturday 7:00 "Image updates" email, so it shows that morning's PRs (moved
# from Sunday 2026-12-16 when the updates got their own email; the Sunday
# health email shows only urgent ones).
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

mkdir -p "${APPDATA_ROOT}/cache" "${APPDATA_ROOT}/logs"
install -m 0644 "${SCRIPT_DIR}/renovate/config.js" "${APPDATA_ROOT}/config.js"
install -m 0755 "${SCRIPT_DIR}/renovate/run.sh" "${APPDATA_ROOT}/run.sh"
install -m 0755 "${SCRIPT_DIR}/renovate/reviewer.py" "${APPDATA_ROOT}/reviewer.py"
install -m 0644 "${SCRIPT_DIR}/renovate/sources.json" "${APPDATA_ROOT}/sources.json"
install -m 0755 "${SCRIPT_DIR}/renovate/upgrade.py" "${APPDATA_ROOT}/upgrade.py"
install -m 0755 "${SCRIPT_DIR}/renovate/upgrade.sh" "${APPDATA_ROOT}/upgrade.sh"
install -m 0755 "${SCRIPT_DIR}/renovate/updates_email.sh" "${APPDATA_ROOT}/updates_email.sh"

# Breaking-change reviewer's own venv (Azure OpenAI client, pinned like the daily brief's).
if [ ! -x "${APPDATA_ROOT}/venv/bin/python" ]; then
  python3 -m venv "${APPDATA_ROOT}/venv"
fi
"${APPDATA_ROOT}/venv/bin/pip" install -q "openai==3.26.1"

cat > "${APPDATA_ROOT}/docker-compose.yml" <<EOF
services:
  renovate:
    image: ${IMAGE}
    environment:
      - RENOVATE_TOKEN
      - RENOVATE_CONFIG_FILE=/config/config.js
      - RENOVATE_BASE_DIR=/cache
      - LOG_LEVEL=info
    volumes:
      - ./config.js:/config/config.js:ro
      - ./cache:/cache
EOF

echo "==> Pulling ${IMAGE}"
docker pull -q "${IMAGE}"

# The cache must be writable by the image's own user.
RUN_UID="$(docker run --rm --entrypoint id "${IMAGE}" -u)"
if [ "$(stat -c %u "${APPDATA_ROOT}/cache")" != "${RUN_UID}" ]; then
  # No passwordless sudo for chown on wyse: do it from a root container.
  docker run --rm --user 0 --entrypoint chown -v "${APPDATA_ROOT}/cache:/c" "${IMAGE}" -R "${RUN_UID}" /c
fi

if [ "${1:-}" = "--schedule" ]; then
  ( crontab -l 2>/dev/null | grep -v -e "${APPDATA_ROOT}/run.sh" -e "${APPDATA_ROOT}/updates_email.sh"
    echo "${CRON_LINE}"; echo "${EMAIL_CRON_LINE}" ) | crontab -
  echo "==> Scheduled: ${CRON_LINE}"
  echo "==>            ${EMAIL_CRON_LINE}"
else
  echo "==> Not scheduled (pass --schedule to add the weekly cron line)."
fi

echo "==> Done. Dry run: ${APPDATA_ROOT}/run.sh --dry-run; logs in ${APPDATA_ROOT}/logs/"
