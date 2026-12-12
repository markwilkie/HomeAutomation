#!/usr/bin/env bash
# Keeps `claude remote-control` running in /work/HomeAutomation. Several
# conversations at once (separate contexts for separate investigations),
# all in the same clone; --capacity 4 keeps them inside the memory cap.
# Until the
# one-time login (helper-login) has been done it only waits and says so in
# the container log; it never prompts, since nobody is at this terminal.
set -uo pipefail

REPO=/work/HomeAutomation
READY="$HOME/.helper-ready"

# Config as code: settings and instructions come from the repo (mounted
# read-only at /etc/claude-helper) and are copied in at every start.
mkdir -p "$HOME/.claude"
cp /etc/claude-helper/settings.json "$HOME/.claude/settings.json"
cp /etc/claude-helper/CLAUDE.md "$HOME/.claude/CLAUDE.md"

while true; do
    if [ ! -f "$READY" ]; then
        echo "[$(date -Iseconds)] not set up yet -- run: ssh -t mwilkie@192.168.15.30 docker exec -it claude-helper helper-login"
        sleep 300
        continue
    fi
    if ! claude auth status 2>/dev/null | grep -q '"loggedIn": true'; then
        echo "[$(date -Iseconds)] Claude login lapsed -- run: ssh -t mwilkie@192.168.15.30 docker exec -it claude-helper helper-login"
        sleep 300
        continue
    fi
    cd "$REPO" || { echo "[$(date -Iseconds)] $REPO missing -- run helper-login"; sleep 300; continue; }
    echo "[$(date -Iseconds)] starting remote-control"
    claude remote-control --name "wyse helper" --permission-mode bypassPermissions --spawn same-dir --capacity 4
    echo "[$(date -Iseconds)] remote-control exited ($?); restarting in 60 s"
    sleep 60
done
