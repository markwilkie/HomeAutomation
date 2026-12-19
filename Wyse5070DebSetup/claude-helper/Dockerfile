# claude-helper: one long-lived Claude Code session (Remote Control) on wyse
# for Home Assistant work -- analysis, HA changes through git + deploy.sh,
# notes. No firmware toolchain on purpose: firmware is built and flashed on
# the PC. Built and run by ../setup-claude-helper.sh; notes there.
FROM node:24.24.0-bookworm-slim@sha256:57701ab7c5e907b8a28c043c4ae5dad66156fc2016bc05602f07d688cf2c0202

# Pinned: the image tag is this version, so the previous image is the rollback.
ARG CLAUDE_CODE_VERSION=2.1.337

RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      ca-certificates curl git openssh-client jq less procps sqlite3 tini \
      python3 python3-numpy python3-scipy python3-pandas python3-matplotlib \
      python3-yaml python3-requests python3-aiohttp \
 && curl -fsSL https://cli.github.com/packages/githubcli-archive-keyring.gpg \
      -o /usr/share/keyrings/githubcli-archive-keyring.gpg \
 && echo "deb [arch=$(dpkg --print-architecture) signed-by=/usr/share/keyrings/githubcli-archive-keyring.gpg] https://cli.github.com/packages stable main" \
      > /etc/apt/sources.list.d/github-cli.list \
 && apt-get update && apt-get install -y --no-install-recommends gh \
 && rm -rf /var/lib/apt/lists/*

RUN npm install -g "@anthropic-ai/claude-code@${CLAUDE_CODE_VERSION}" && npm cache clean --force

COPY entrypoint.sh /usr/local/bin/helper-entrypoint
COPY helper-login.sh /usr/local/bin/helper-login
RUN chmod 755 /usr/local/bin/helper-entrypoint /usr/local/bin/helper-login \
 && mkdir -p /work && chown node:node /work

# Updates come from bumping CLAUDE_CODE_VERSION and rebuilding, not in place.
ENV DISABLE_AUTOUPDATER=1 \
    TZ=America/Los_Angeles

# Non-root: Claude Code refuses bypass-permissions mode as root.
USER node
WORKDIR /work
ENTRYPOINT ["/usr/bin/tini", "--", "/usr/local/bin/helper-entrypoint"]
