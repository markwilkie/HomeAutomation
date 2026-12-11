#!/usr/bin/env bash
# One-time (and after a lapsed login) interactive setup, run from the PC:
#   ssh -t mwilkie@192.168.15.30 docker exec -it claude-helper helper-login
# Every step needs a browser on another device (no browser on wyse).
set -euo pipefail

REPO=/work/HomeAutomation
READY="$HOME/.helper-ready"
rm -f "$READY"   # the entrypoint waits while this runs

echo "== 1/4 GitHub (device code: open the URL it shows on any device)"
if ! gh auth status >/dev/null 2>&1; then
    gh auth login --hostname github.com --git-protocol https --web
fi
gh auth setup-git
# Commit identity: the account's GitHub noreply address (no personal email in
# this container's config).
login=$(gh api user --jq .login)
id=$(gh api user --jq .id)
name=$(gh api user --jq '.name // .login')
git config --global user.name "$name"
git config --global user.email "${id}+${login}@users.noreply.github.com"
git config --global pull.ff only

echo "== 2/4 Clone"
[ -d "$REPO/.git" ] || git clone https://github.com/markwilkie/HomeAutomation.git "$REPO"
git -C "$REPO" pull --ff-only -q

echo "== 3/4 Claude: log in (/login), accept the bypass-permissions warning and"
echo "   trust the folder if asked, then type /exit"
cd "$REPO"
claude --dangerously-skip-permissions

echo "== 4/4 Remote Control: answer y if it asks to enable it; once it shows the"
echo "   session URL press Ctrl-C (the container then runs it for good)"
claude remote-control --name "wyse helper (setup)" --permission-mode bypassPermissions --spawn session || true

touch "$READY"
echo "Done. The container starts Remote Control within 5 minutes; check with"
echo "  docker logs --tail 20 claude-helper"
