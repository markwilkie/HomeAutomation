#!/usr/bin/env bash
# Reply commands between runs (cron every 10 minutes, 7:00-9:00am), so a
# reply to the brief gets its confirmation within minutes instead of the next
# morning. Logs only when there's a reply to handle. Usage: ./run_replies.sh [--dry-run]
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")"
exec venv/bin/python replies.py --quiet "$@"
