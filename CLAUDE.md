# HomeAutomation

## Environment Map
- `wyse` — Docker host for MCP gateways, Caddy reverse proxy, TripTracker. Secrets live in gitignored `.env` files on the host, NOT in this repo.
- Home Assistant — Tuya + BME280 climate control, Thread border router.
- Network — pfSense (DMZ + port forwarding), DuckDNS for dynamic DNS, Tailscale for private access.
- Thread/Matter — two separate Thread networks exist (OTBR's `WilkieMatterNet`, which HA uses, and the SmartThings Hub's `ST-3011356111`). Commission new Thread devices from wyse with `Wyse5070DebSetup/commission-thread-device.sh`, not the phone — steps in `Wyse5070DebSetup/README.md` "Adding a new Matter-over-Thread device".

Before proposing a networking or deployment change, state which host it runs on and check whether an existing pattern (Caddy site block, docker-compose service) already covers it.

## Firmware builds (ESP-IDF projects)
- Build with the project's `build.ps1`, flash with its `flash.ps1` (MAC-checked; builds first only if something changed, `-NoBuild` writes build/ as-is). Never `idf.py set-target` on an existing project, never switch ESP-IDF installs on an existing `build/`, never put a git hash in `PROJECT_VER` — each forces a full rebuild. Every project's CMakeLists includes `tools/cmake/idf_project_defaults.cmake`; the version is its `version.txt`. Why: `tools/ESP_BUILDS.md`.

## One Checkout
AI sessions work in this checkout (`C:\Users\Administrator\Documents\GitHub\HomeAutomation`), the same place the owner works: edit, commit, build and flash here. Don't create git worktrees or second checkouts (scratchpad included). If it's on a branch other than the one you need, ask before switching.

## Host Access
- `wyse` (hostname `wilkie-home-server`, IP `192.168.15.30`) is directly SSH-reachable as user `mwilkie` via a key already trusted in `~/.ssh/config` — no password prompt. Use it directly (`docker ps`, `docker logs`, `docker exec`, reading `.env`/appdata files, `mosquitto_pub`/`mosquitto_sub` via the `mosquitto` container, etc.) to verify state or diagnose issues, rather than asking the user to paste output.
- Home Assistant, Zigbee2MQTT, and Z-Wave JS UI all run as containers on this host (`homeassistant`, `zigbee2mqtt`, `mosquitto`). Their live state (paired devices, entity registry, recorder history) is queryable by execing into the container rather than guessing from repo config alone — e.g. `docker exec homeassistant python3 -c "..."` against `/config/.storage/*` or `/config/home-assistant_v2.db`, or publishing to `zigbee2mqtt/bridge/request/...` topics via the `mosquitto` container for Zigbee2MQTT bridge commands.

## Networking & DNS Rules
- Public exposure pattern is: DuckDNS hostname → pfSense port forward → Caddy TLS reverse proxy → Docker container. Do not introduce Cloudflare zones or alternate DNS providers.
- Prefer Tailscale for anything that only needs private/device access; only expose publicly when an external service (e.g. Claude connectors, Google OAuth) requires it.
- Never leave placeholder values like `YOURTOKEN` or `example.com` in a command or config — read the real value from the host's `.env` or ask me for it.
- Always echo the exact hostname back to me for confirmation before generating certs or DDNS URLs.

## Deployment Verification
- Never report a service as 'live' until you have: (1) pinned all dependency versions in requirements.txt/package.json, (2) run `docker compose up -d && docker compose logs --tail=50` and shown me the logs, and (3) curled the public endpoint and shown the response.
- If a deploy fails, keep investigating root cause even if I say I'll work around it manually — tell me what you found.
- Every new service, container, MCP server or scheduled job on wyse gets a card on the dashboard (http://192.168.15.30:8085/, source `Wyse5070DebSetup/dashboard/index.html`, deployed by `setup-dashboard.sh`) and a row in `Wyse5070DebSetup/README.md`'s port table, in the same change that adds it — including ones deployed from other repos (personal-shopper, restaurant-finder, RaceTimes). A deploy isn't done until the dashboard is redeployed.
- Containers must survive a reboot: `restart: unless-stopped` in a compose file that a checked-in setup script writes (never a hand-run `docker run`).

## Interactive Steps
You cannot complete interactive OAuth logins, Windows UAC prompts, or TTY-based installers. When a plan requires one, stop and give me a numbered copy-paste block of exactly what to run, then wait for me to confirm before continuing.
