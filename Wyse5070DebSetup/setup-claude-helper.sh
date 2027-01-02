#!/usr/bin/env bash
#
# setup-claude-helper.sh
# One long-lived Claude Code session on wyse, reached from claude.ai/code or
# the Claude app through Remote Control (outbound only: no port, no Caddy).
# It is Mark's Home Assistant helper: analysis, HA changes through git +
# deploy.sh and the HA API, notes. Not firmware: no ESP-IDF in the image
# (Mark, 2026-12-11: "all the things I've been doing here, but without
# compiling firmware").
#
# Deliberately not locked down beyond that (Mark, 2026-12-11): it runs in
# bypass-permissions mode with the same reach a PC session has -- SSH to
# mwilkie@wyse (its own key, added to ~/.ssh/authorized_keys below), so
# docker, the HA token in /mnt/data/appdata/homeassistant/.env and deploy.sh
# work exactly as from the PC. Container gains: a pinned, repeatable install
# (image tag = Claude Code version, previous tag kept for rollback), its own
# Claude Code separate from the daily brief's nvm one, a memory cap so a
# runaway session can't starve Home Assistant.
#
# Files (claude-helper/): Dockerfile, entrypoint.sh (keeps remote-control
# running; waits until set up), helper-login.sh (one-time interactive
# setup), settings.json + CLAUDE.md (copied into ~/.claude at every start;
# mounted read-only from wyse's ~/github/HomeAutomation, so `git pull` there
# and restart the container to apply changes).
#
# Data: ${APPDATA_ROOT}/home = the container's $HOME (Claude login, memory,
# sessions, gh login, SSH key); ${APPDATA_ROOT}/work = its own clone of
# HomeAutomation. Not backed up off this disk: what matters is in git.
#
# First run, then whenever Claude or GitHub login lapses (the container log
# and the weekly health check say so):
#   ssh -t mwilkie@192.168.15.30 docker exec -it claude-helper helper-login
#
# Upgrade Claude Code: change CLAUDE_CODE_VERSION below, re-run. Rollback: set
# it back to the previous version (its image is still there), re-run.
#
# Usage (on wyse, from ~/github/HomeAutomation after git pull):
#   ./Wyse5070DebSetup/setup-claude-helper.sh

set -euo pipefail

# ---- Config you may want to tweak -----------------------------------------
CLAUDE_CODE_VERSION="2.1.358"
APPDATA_ROOT="/mnt/data/appdata/claude-helper"
CONTAINER_NAME="claude-helper"
MEM_LIMIT="2g"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC_DIR="${SCRIPT_DIR}/claude-helper"
WYSE_IP="192.168.15.30"
# -----------------------------------------------------------------------------

if [ "$(id -u)" != "1000" ]; then
  echo "Run as mwilkie (uid 1000): the container's user is uid 1000 too." >&2
  exit 1
fi

echo "==> Directories under ${APPDATA_ROOT}"
mkdir -p "${APPDATA_ROOT}/home/.ssh" "${APPDATA_ROOT}/work"
chmod 700 "${APPDATA_ROOT}/home/.ssh"

echo "==> SSH key for the container -> mwilkie@wyse"
KEY="${APPDATA_ROOT}/home/.ssh/id_ed25519"
[ -f "$KEY" ] || ssh-keygen -q -t ed25519 -N "" -C "claude-helper" -f "$KEY"
touch ~/.ssh/authorized_keys
grep -qF "$(cut -d' ' -f2 "$KEY.pub")" ~/.ssh/authorized_keys || cat "$KEY.pub" >> ~/.ssh/authorized_keys
cat > "${APPDATA_ROOT}/home/.ssh/config" <<EOF
Host wyse ${WYSE_IP}
  HostName ${WYSE_IP}
  User mwilkie
  IdentityFile ~/.ssh/id_ed25519
  ServerAliveInterval 30
EOF
ssh-keyscan -q -t ed25519 "${WYSE_IP}" > "${APPDATA_ROOT}/home/.ssh/known_hosts"
chmod 600 "${APPDATA_ROOT}/home/.ssh/config" "${APPDATA_ROOT}/home/.ssh/known_hosts"

echo "==> Building claude-helper:${CLAUDE_CODE_VERSION}"
docker build --build-arg "CLAUDE_CODE_VERSION=${CLAUDE_CODE_VERSION}" \
  -t "claude-helper:${CLAUDE_CODE_VERSION}" "${SRC_DIR}"

COMPOSE_FILE="${APPDATA_ROOT}/docker-compose.yml"
echo "==> Writing ${COMPOSE_FILE}"
cat > "${COMPOSE_FILE}" <<EOF
services:
  claude-helper:
    image: claude-helper:${CLAUDE_CODE_VERSION}
    container_name: ${CONTAINER_NAME}
    hostname: wyse                 # Remote Control names the environment after the hostname
    restart: unless-stopped
    tty: true
    stdin_open: true
    mem_limit: ${MEM_LIMIT}
    environment:
      TZ: America/Los_Angeles
      # Per conversation. Claude Code 2.1.349 raised the default from 20 to 32+, which four
      # conversations under MEM_LIMIT can't hold (2026-12 review of PR #43).
      CLAUDE_CODE_MAX_CONCURRENT_SUBAGENTS: "4"
    volumes:
      - ${APPDATA_ROOT}/home:/home/node
      - ${APPDATA_ROOT}/work:/work
      - ${SRC_DIR}:/etc/claude-helper:ro
EOF

echo "==> Starting"
cd "${APPDATA_ROOT}"
docker compose up -d --force-recreate
sleep 5
docker ps --filter "name=${CONTAINER_NAME}"
echo ""
docker logs --tail 10 "${CONTAINER_NAME}"
echo ""
echo "==> Done. Images kept for rollback:"
docker images claude-helper --format '  {{.Repository}}:{{.Tag}}  {{.CreatedSince}}'
echo ""
echo "    If not set up yet (log says so), from the PC:"
echo "      ssh -t mwilkie@${WYSE_IP} docker exec -it ${CONTAINER_NAME} helper-login"
