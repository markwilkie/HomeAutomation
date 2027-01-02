#!/usr/bin/env bash
# Weekly dated copy of mail-cleaner's rules, decisions and ledger to the NAS
# (mwilkie's private home folder, over photo-sync's rclone remote "nas").
# Each copy is complete; the live ledger is never trimmed, since "rescue N" needs it.
# Copies older than KEEP_DAYS are pruned, only after a new one is read back intact.
#
# Restore, on wyse:
#   ~/bin/rclone lsf nas:home/Backups/mail-cleaner/
#   ~/bin/rclone cat nas:home/Backups/mail-cleaner/<file> | tar xz -C /mnt/data/appdata/mail-cleaner
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."

RCLONE="$HOME/bin/rclone"
DEST="${ARCHIVE_DEST:-nas:home/Backups/mail-cleaner}"
KEEP_DAYS=365
NAME="mail-cleaner-$(date +%Y%m%d-%H%M%S).tar.gz"
TMP="$(mktemp -d)"

log() { echo "$(date '+%Y-%m-%d %H:%M') mail-cleaner archive: $*"; }
finish() {
  local rc=$?
  rm -rf "${TMP}"
  [ "${rc}" -eq 0 ] && return
  log "FAILED (exit ${rc})"
  (cd app && /mnt/data/appdata/daily-brief-oai/app/venv/bin/python -c 'import cleaner
cleaner.send_failure("The weekly copy of the mail cleaner files to the NAS failed. Cleaning mail is not affected.\n\nLog: `~/mail-cleaner.log` on wyse.")') \
    || log "couldn't send the failure email"
}
trap finish EXIT

exec 9>>state/lock
flock -w 300 9  # not while a run is writing
tar czf "${TMP}/${NAME}" --exclude=state/lock config state
flock -u 9

"${RCLONE}" copyto "${TMP}/${NAME}" "${DEST}/${NAME}"
"${RCLONE}" cat "${DEST}/${NAME}" | cmp - "${TMP}/${NAME}"
"${RCLONE}" delete --min-age "${KEEP_DAYS}d" --include "mail-cleaner-*.tar.gz" "${DEST}"
log "saved ${NAME} ($(stat -c %s "${TMP}/${NAME}") bytes)"
