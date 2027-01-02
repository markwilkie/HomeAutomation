#!/usr/bin/env bash
# Renew (or first approve) the brief's Microsoft sign-in, then run the cleaner once.
set -euo pipefail
/mnt/data/appdata/daily-brief-oai/app/venv/bin/python /mnt/data/appdata/daily-brief-oai/app/graph_login.py
exec "$(dirname "${BASH_SOURCE[0]}")/run.sh"
