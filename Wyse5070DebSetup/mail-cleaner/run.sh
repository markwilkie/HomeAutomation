#!/usr/bin/env bash
# Cron wrapper: cleaner.py in daily-brief-oai's venv. Usage: run.sh [--dry-run | --replies | --undo N|all]
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")"
exec /mnt/data/appdata/daily-brief-oai/app/venv/bin/python cleaner.py "$@"
