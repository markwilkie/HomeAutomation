#!/usr/bin/env bash
# Saturday "Image updates" email (issue #39): every Renovate PR waiting for
# Mark with the reviewer's risk / what to check / why / value, updates
# Renovate holds for approval, merged pins not yet applied on wyse and open
# rollback points. Sent only when there is something to act on. The Sunday
# health email keeps a one-line count (reviewer.py --summary).
# Installed to /mnt/data/appdata/renovate/ by ../setup-renovate.sh; cron runs it
# Saturdays 7:00, after Renovate's own run at 4:23 the same morning.
#
# Usage: ./updates_email.sh            build and send (skips when nothing waits)
#        ./updates_email.sh --dry-run  build and print, send nothing
set -uo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")"
MAILER_DIR="/mnt/data/appdata/daily-brief-cc/app"   # same Graph sender as the health email

SECTION="$(venv/bin/python reviewer.py --weekly 2>&1)" \
  || SECTION="## Image updates
- **The update reviewer failed to produce its report:** $(printf '%s' "$SECTION" | tail -2)"
UPG="$(timeout 300 ./upgrade.sh --weekly 2>&1)" \
  || UPG="- **upgrade.sh --weekly failed** (run: $(pwd)/upgrade.sh --status)"

# Something to act on: a waiting PR, a held update, a merged pin not yet
# applied, or a reviewer/upgrade problem (all of those are bold or listed).
if printf '%s\n%s\n' "$SECTION" "$UPG" | grep -qE '\*\*|^- Held by Renovate|^- Merged but not running'; then
  ACT=1
else
  ACT=0
fi

DATE="$(date +%Y-%m-%d)"
REPORT="# Image updates -- ${DATE}

${SECTION}

## Applying merged updates
${UPG:-- Nothing merged is waiting to be applied.}

---
_Generated Saturdays 7:00 by wyse (renovate/updates_email.sh) after Renovate's 4:23 run. Each PR's review comment has the release-note quotes. To apply one, merge it, then run the command shown, or ask Claude._"

if [ "${1:-}" = "--dry-run" ]; then
  echo "(would send: $([ "$ACT" = 1 ] && echo yes || echo 'no, nothing to act on'))"
  echo "$REPORT"
elif [ "$ACT" = 1 ]; then
  cd "$MAILER_DIR" && echo "$REPORT" | venv/bin/python send_mail.py --subject "Image updates waiting - ${DATE}"
else
  echo "$(date -Is) nothing waiting, no email" >> logs/updates-email.log
fi
