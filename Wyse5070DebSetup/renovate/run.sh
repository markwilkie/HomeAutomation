#!/usr/bin/env bash
# One Renovate pass over the six repos in config.js (issue #39).
# Installed to /mnt/data/appdata/renovate/ by ../setup-renovate.sh; cron runs
# it weekly (Sun 4:23am) once the schedule is enabled (setup-renovate.sh --schedule).
#
# Usage: ./run.sh             normal run: opens/updates PRs and the dashboard issue
#        ./run.sh --dry-run   full dry run: logs what it would do, changes nothing
#
# Token: claude-helper's GitHub CLI login (Mark, 2026-12-14: "use existing
# token"), read at each run so a renewed login is picked up. It is passed in
# the environment only; it never lands in a file here.
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")"

HOSTS_YML="/mnt/data/appdata/claude-helper/home/.config/gh/hosts.yml"
mkdir -p logs
# (Not `$( [ ... ] && echo -dry )`: under set -e a false test there ends a normal run silently.)
SUFFIX=""
if [ "${1:-}" = "--dry-run" ]; then SUFFIX="-dry"; fi
LOG="logs/renovate-$(date +%Y%m%d-%H%M%S)${SUFFIX}.log"

exec 9>.lock
flock -n 9 || { echo "$(date -Is) another run is still going" >> logs/skipped.log; exit 0; }

RENOVATE_TOKEN="$(awk '/^github.com:/{f=1} f && /oauth_token:/{print $2; exit}' "${HOSTS_YML}" 2>/dev/null || true)"
if [ -z "${RENOVATE_TOKEN}" ]; then
  echo "$(date -Is) no GitHub token in ${HOSTS_YML} (claude-helper's gh login lapsed?)" | tee -a "${LOG}" >&2
  exit 1
fi
export RENOVATE_TOKEN

EXTRA=()
if [ "${1:-}" = "--dry-run" ]; then EXTRA=(-e RENOVATE_DRY_RUN=full); fi

status=0
docker compose run --rm "${EXTRA[@]}" renovate > "${LOG}" 2>&1 || status=$?
echo "$(date -Is) renovate exit=${status}" >> "${LOG}"

# Breaking-change review of the open PRs (comments, labels, and merges when
# sources.json "merge" is on). Not in a dry run: there are no new PRs then.
if [ "${1:-}" != "--dry-run" ]; then
  rstatus=0
  venv/bin/python reviewer.py >> "${LOG}" 2>&1 || rstatus=$?
  echo "$(date -Is) reviewer exit=${rstatus}" >> "${LOG}"
  [ "${status}" = 0 ] && status="${rstatus}"
fi

# Keep 30 days of logs.
find logs -name 'renovate-*.log' -mtime +30 -delete
exit "${status}"
