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
# The helper's role file goes in /work (a parent of the repo, so Claude loads
# it); ~/.claude/CLAUDE.md is the shared one from claude-config.
cp /etc/claude-helper/CLAUDE.md /work/CLAUDE.md

# Shared rules, skills and memory (private repo markwilkie/claude-config, same
# as the PC). Needs the GitHub login from helper-login, so it runs in the loop.
CFG=/work/claude-config
link_shared() {
    if [ -d "$CFG/.git" ]; then
        bash "$CFG/sync.sh" pull
    else
        git clone -q https://github.com/markwilkie/claude-config.git "$CFG" || return 1
    fi
    ln -sfn "$CFG/CLAUDE.md" "$HOME/.claude/CLAUDE.md"
    local mem="$HOME/.claude/projects/-work-HomeAutomation/memory"
    mkdir -p "$(dirname "$mem")"
    if [ -d "$mem" ] && [ ! -L "$mem" ]; then
        rmdir "$mem" 2>/dev/null || mv "$mem" "$mem.pre-claude-config.$(date +%s)"
    fi
    ln -sfn "$CFG/memory" "$mem"
    bash "$CFG/link-skills.sh"
}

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
    link_shared || echo "[$(date -Iseconds)] claude-config clone/pull failed; continuing without shared config"
    cd "$REPO" || { echo "[$(date -Iseconds)] $REPO missing -- run helper-login"; sleep 300; continue; }
    echo "[$(date -Iseconds)] starting remote-control"
    claude remote-control --name "wyse helper" --permission-mode bypassPermissions --spawn same-dir --capacity 4
    echo "[$(date -Iseconds)] remote-control exited ($?); restarting in 60 s"
    sleep 60
done
