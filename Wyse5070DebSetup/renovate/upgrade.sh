#!/usr/bin/env bash
# Apply merged image pins with a rollback point (issue #39 step 4). See upgrade.py.
# Installed to /mnt/data/appdata/renovate/ by ../setup-renovate.sh.
#   ./upgrade.sh --status | <service> | all | --rollback <service>
set -euo pipefail
DIR="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "${DIR}/logs"
LOG="${DIR}/logs/upgrade-$(date +%Y%m%d-%H%M%S).log"
if [ "${1:-}" = "--status" ] || [ "${1:-}" = "--weekly" ] || [ "${1:-}" = "--help" ] || [ -z "${1:-}" ]; then
  exec python3 "${DIR}/upgrade.py" "$@"
fi
exec 9>"${DIR}/.upgrade.lock"
flock -n 9 || { echo "another upgrade is running"; exit 1; }
python3 "${DIR}/upgrade.py" "$@" 2>&1 | tee "${LOG}"
exit "${PIPESTATUS[0]}"
