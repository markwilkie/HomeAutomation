#!/usr/bin/env bash
#
# setup-mail-cleaner.sh
# Deploys mail-cleaner/ (see cleaner.py's header) to /mnt/data/appdata/mail-cleaner.
# It borrows daily-brief-oai's venv, mail.py and Microsoft sign-in, so run
# setup-daily-brief-oai.sh first. The sign-in needs Mail.ReadWrite and
# MailboxSettings.ReadWrite (one Outlook rule): approve once with
#   /mnt/data/appdata/mail-cleaner/app/login.sh
#
# The sender rules are private (this repo is public): config/mail_rules.json on
# wyse only, same shape as mail-cleaner/mail_rules.example.json.
#
# Rollback: ./setup-mail-cleaner.sh --rollback   (the previously deployed copy)
# Remove:   ./setup-mail-cleaner.sh --remove     (schedule only; state and ledger stay)
# Archive:  app/archive.sh, Sundays 10:10pm: rules, state and ledger to the NAS (restore: see its header)
# Undo moves: app/run.sh --undo all | --undo N   Off switch: touch state/PAUSED

set -euo pipefail

ROOT="/mnt/data/appdata/mail-cleaner"
BRIEF_APP="/mnt/data/appdata/daily-brief-oai/app"
SRC="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/mail-cleaner"

other_cron() { crontab -l 2>/dev/null | grep -v -e "mail-cleaner/app/" -e "^# mail-cleaner" || true; }

case "${1:-}" in
  --remove) other_cron | crontab -; echo "==> Schedule removed."; exit 0 ;;
  --rollback)
    [ -d "${ROOT}/app.prev" ] || { echo "!! No previous copy to roll back to."; exit 1; }
    rm -rf "${ROOT}/app.bad"; mv "${ROOT}/app" "${ROOT}/app.bad"; mv "${ROOT}/app.prev" "${ROOT}/app"
    echo "==> Rolled back (the replaced copy is in app.bad)."; exit 0 ;;
esac

[ -f "${ROOT}/config/mail_rules.json" ] || { echo "!! Missing ${ROOT}/config/mail_rules.json -- see the header."; exit 1; }

echo "==> Running tests"
(cd "${SRC}" && "${BRIEF_APP}/venv/bin/python" -B -m pytest -q -p no:cacheprovider tests) \
  || { echo "!! Tests failed -- nothing was deployed."; exit 1; }

echo "==> Copying into ${ROOT}/app"
mkdir -p "${ROOT}/state"; chmod 700 "${ROOT}/state"
rm -rf "${ROOT}/app.new"; mkdir "${ROOT}/app.new"
cp "${SRC}/cleaner.py" "${SRC}/run.sh" "${SRC}/login.sh" "${SRC}/archive.sh" "${ROOT}/app.new/"
chmod +x "${ROOT}"/app.new/*.sh
if [ -d "${ROOT}/app" ]; then rm -rf "${ROOT}/app.prev"; mv "${ROOT}/app" "${ROOT}/app.prev"; fi
mv "${ROOT}/app.new" "${ROOT}/app"

# After the brief (6:30) and its last reply check (9:00), which share the sign-in's token file.
echo "==> Schedule"
{ other_cron
  echo "# mail-cleaner (setup-mail-cleaner.sh): clean + report 9:15am, replies every 10 min 9:08am-9:58pm"
  echo "15 9 * * * ${ROOT}/app/run.sh >> \$HOME/mail-cleaner.log 2>&1"
  echo "8-58/10 9-21 * * * ${ROOT}/app/run.sh --replies >> \$HOME/mail-cleaner.log 2>&1"
  echo "10 22 * * 0 ${ROOT}/app/archive.sh >> \$HOME/mail-cleaner.log 2>&1"
} | crontab -
crontab -l | grep "mail-cleaner"
echo "==> Done. Test: ${ROOT}/app/run.sh --dry-run"
