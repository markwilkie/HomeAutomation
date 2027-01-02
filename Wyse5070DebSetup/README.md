# wilkie-home-server — service endpoints

Host: `wilkie-home-server` (`192.168.15.30`), Debian 12, Wyse 5070 thin client.
Every service below runs in its own Docker container (`network_mode: host`
unless noted), so ports map directly onto the host IP.

There are **four separate radio dongles**, each with its own admin UI. It's
easy to mix these up since they're all just "the web UI on some port" —
this table exists specifically so that doesn't happen:

| Port | Service | Web UI? | Radio / dongle | Container |
|---|---|---|---|---|
| **8123** | Home Assistant | Yes — main dashboard | (none — the hub) | `homeassistant` |
| **8080** | OTBR (Thread Border Router) | Yes — Thread network status/topology | SONOFF Dongle Plus MG24 (`usb-SONOFF_SONOFF_Dongle_Plus_MG24_...`) | `otbr` |
| **8099** | Zigbee2MQTT | Yes — Zigbee pairing, device list, logs | SONOFF Zigbee 3.0 USB Dongle Plus V2 (`usb-Itead_Sonoff_Zigbee_3.0...`) | `zigbee2mqtt` |
| **8091** | Z-Wave JS UI | Yes — Z-Wave pairing, device list, logs | Aeotec Z-Stick Gen5 (`usb-0658_0200-if00`) | `zwavejsui` |
| (none) | rtl_433 (wireless sensors on 433/315/915 MHz → MQTT `rtl_433/...`) | No — `docker logs rtl433` shows what it hears | Nooelec NESDR SMArt v5 (USB `0bda:2838`, not a serial device) | `rtl433` |
| **8073** | OpenWebRX+ (SDR receiver) | **Off by default** (shares the dongle with rtl_433). Tune and listen, 100 kHz–1.75 GHz; Settings login is in `/mnt/data/appdata/openwebrx/.env` | Same NESDR as rtl_433 | `openwebrx` |
| 5580 | Matter Server | No — WebSocket only, for HA's Matter integration | (Thread, via OTBR's border routing — no dongle of its own) | `matter-server` |
| 3000 | Z-Wave JS server | No — WebSocket only, for HA's Z-Wave JS integration | Aeotec Z-Stick Gen5 (same dongle as :8091, different port) | `zwavejsui` |
| 80, 443 | Caddy | No — reverse proxy, the only internet-facing entry point (see "Internet-facing entry point: Caddy") | (none) | `caddy` |
| 1883 | Mosquitto (MQTT) | No — broker only | (none) | `mosquitto` |
| 9001 | Mosquitto (MQTT over WebSockets) | No — broker only | (none) | `mosquitto` |
| **8090** | Trilium Notes | Yes — notes, migrated from Evernote | (none) | `trilium` |
| **8085** | Dashboard | Yes — quick links to every service below + top-level repo docs | (none) | `dashboard` |
| 8095 | RaceTimes | Yes, but via Caddy only: **https://mayhem-racing.duckdns.org/** (public, basic auth); the port is bound to 127.0.0.1. Mayhem's ORC time owed/received per boat — separate repo [markwilkie/RaceTimes](https://github.com/markwilkie/RaceTimes), deployed and documented there | (none) | `racetimes` |
| 8600 | MCP gateway: Microsoft To Do | No — Streamable HTTP, `/mcp` path, 127.0.0.1-only | (none) | `mcp-gateway-todo` |
| 8601 | MCP gateway: Trilium | No — Streamable HTTP, `/mcp` path, 127.0.0.1-only | (none) | `mcp-gateway-trilium` |
| 8602 | MCP gateway: Monarch Money | No — Streamable HTTP, `/mcp` path, 127.0.0.1-only | (none) | `mcp-gateway-monarch` |
| 8603 | MCP gateway: Spotify | **Not running** — `setup-mcp-gateway-spotify.sh` was started (2026-09-04, upstream cloned) but never finished; the Caddy `/spotify/` route points at nothing. claude.ai uses Spotify's own connector instead | (none) | (none) |
| 8604 | MCP server: Personal Shopper | No — Streamable HTTP, `/mcp` path, 127.0.0.1-only. Own repo [markwilkie/personal-shopper](https://github.com/markwilkie/personal-shopper) (tools, skill and deploy documented there) | (none) | `mcp-gateway-shopper` |
| 8605 | MCP server: Restaurant Finder | No — Streamable HTTP, `/mcp` path, 127.0.0.1-only. Own repo [markwilkie/restaurant-finder](https://github.com/markwilkie/restaurant-finder) (tools, skill and deploy documented there) | (none) | `mcp-gateway-restaurants` |
| 8606 | MCP server: WhatsApp | No — Streamable HTTP, `/mcp` path, 127.0.0.1-only (host networking). [Sealjay/mcp-whatsapp](https://github.com/Sealjay/mcp-whatsapp) v0.6.0 linked to my personal account as a Linked Device; `setup-mcp-gateway-whatsapp.sh` has the pairing steps (`/pair` via SSH tunnel; re-pair ~every 20 days). Used by the daily brief and claude.ai | (none) | `mcp-gateway-whatsapp` |
| 7007 | OpenMessage (texts: SMS + RCS) | Web UI + API + MCP, 127.0.0.1-only, not on Caddy. [MaxGhenis/openmessage](https://github.com/MaxGhenis/openmessage) at a455f63 plus local patches (incl. libgm fix for blank conversation IDs, 2026-12-03), paired with my phone's Google Messages; archive for the daily brief (trial, 2026-10-28). It can send, so only the read-only proxy (8607) may front it. `setup-openmessage.sh` has the sign-in, pairing and backfill steps | (none) | `openmessage` |
| 8607 | MCP server: Texts (read-only) | No — Streamable HTTP, `/mcp` path, 127.0.0.1-only; claude.ai via Caddy `/texts/`. Proxy in front of OpenMessage that only passes read tools and, while anything's broken, starts every answer with the exact fix steps (`openmessage/mcp-readonly/`, deployed by `setup-openmessage.sh`) | (none) | `texts-mcp` |
| 8608 | MCP server: Kindle highlights | No — Streamable HTTP, `/mcp` path, 127.0.0.1-only; claude.ai via Caddy `/kindle/`. Read-only search/browse over my Kindle highlights and notes; nightly Kindle Notebook sync by cron (3:40am, `~/kindle-sync.log`). Own repo [markwilkie/kindle-highlights](https://github.com/markwilkie/kindle-highlights) (tools, skill, Amazon sign-in and deploy documented there) | (none) | `mcp-kindle` |
| 3001 | Chromium for OpenMessage | Web desktop, 127.0.0.1-only (SSH tunnel) — stays signed in to my Google account so OpenMessage can refresh its cookies; sign in once via `setup-openmessage.sh`'s steps | (none) | `openmessage-chromium` |

Scheduled jobs (no port):

| When | Job | Runs from |
|---|---|---|
| 6:00am daily | Monarch account refresh, ahead of the brief | crontab → `/mnt/data/appdata/daily-brief-oai/app/monarch_refresh.py` (source `daily-brief/azure/`) |
| 6:30am daily | Daily brief (see "daily-brief-oai" below) | crontab → `/mnt/data/appdata/daily-brief-oai/app/run.sh` (source `daily-brief/azure/`) |
| Thu 5:00am, Sat 5:00am | "Weekend & Ahead" events email to Mark and Jennie (Thursday full search; Saturday refresh with the Nextdoor digest). Prompt `daily-brief-cc/events.md`, taste from the Trilium note "Events Taste Profile" | crontab → `/mnt/data/appdata/daily-brief-oai/app/run_events.sh` (source `daily-brief/azure/`) |
| Every 10 min, 7:00–9:00am | Reply commands to the brief and events email (skip / more / done / undo / show), so the confirmation comes back within minutes; logs only when a reply is handled. Also runs at the start of every brief and events run | crontab → `/mnt/data/appdata/daily-brief-oai/app/run_replies.sh` (source `daily-brief/azure/`) |
| 9:15am daily (replies every 10 min, 9:08am–9:58pm) | Mail cleaner: empties the Clutter folder, unwanted senders to Archive, wanted ones to the Inbox, "skim" ones to Archive with a one-line summary in the report, undecided ones stay until Mark answers it; stopped senders still mailing after 10 business days go in one Outlook rule (`/mnt/data/appdata/mail-cleaner/config/mail_rules.json`, private so not in this repo; example in `mail-cleaner/`), one-click unsubscribes, and emails every move; reply to change rules or rescue mail. Never deletes or touches other folders. Shares daily-brief-oai's venv and Microsoft sign-in (`Mail.ReadWrite` and `MailboxSettings.ReadWrite` added) | crontab → `/mnt/data/appdata/mail-cleaner/app/run.sh` (`setup-mail-cleaner.sh`, also `--rollback` / `--remove`); log `~/mail-cleaner.log`. Sundays 10:10pm `archive.sh` copies its rules, decisions and ledger to the NAS (`home/Backups/mail-cleaner`, kept a year) |
| Sun 7:00am | Weekly health check email: the home first (urgent HA alerts sent that week, then spa, weather station, MiniSplit and devices: anything yellow or still red, from `home_health_check.py`), then host health, whether the brief's Claude fallback is still logged in and the week's brief/events token use | crontab → `weekly_health_check.sh` + `home_health_check.py` (deployed under daily-brief-cc by `setup-daily-brief-cc.sh`) |
| On change + every 10 min | Van PowerMonitor health checks: the board POSTs over HTTPS to Caddy `/van/<VAN_TOKEN>/checks` -> HA webhook `van_powermonitor_checks` -> MQTT `van/powermonitor/checks` (HA `sensor.van_battery_checks`: red = one phone alert, yellow = Sunday email). Nothing when the van is offline (HA only hears it on trips). The Papertrail relay (`setup-van-checks.sh`) was retired 2027-01-02 (`--remove`; re-run the script to restore). Checks: `Sprinter/Arduino/PowerMonitor/PLAN.md` "Health checks" | Caddy (`setup-caddy.sh`) + `homeassistant-config/packages/van_power_checks.yaml` |
| 3:15am daily | Home Assistant config backup (local disk) | systemd `homeassistant-backup.timer` (`setup-homeassistant-backup.sh`) |
| 3:00am daily | TripTracker database backup | crontab → `~/github/TripTracker/scripts/backup.sh` |
| 1:00am daily | Lightroom edit saver: full-size JPEG of every edited or Pick photo → `\\192.168.15.10\photo\Xt5\Edited` (status on the dashboard card; daily brief warns on problems and 3 days before the 14-day Lightroom sign-in expires — renew with `lightroom/Renew-LightroomSignIn.ps1` on the PC) | crontab → `setup-photo-sync.sh --run-edits`; log `~/photo-sync.log` |
| 2:00am daily | Photo backup: `\\192.168.15.10\photo\Xt5` → work OneDrive `Backups/Photos/Xt5` (deleted/replaced files kept 90 days in `Backups/Photos/_deleted`) | crontab → `setup-photo-sync.sh --run-backup`; log `~/photo-sync.log` |
| Every 5 min | Email Mark when anyone else logs in to RaceTimes | crontab → `/mnt/data/appdata/racetimes/racetimes-login-alert.sh` (installed by RaceTimes' `deploy/setup-racetimes.sh`); log `~/racetimes-login-alert.log` |
| Sat 4:23am | Image updates: Renovate opens PRs for the pinned Docker images in HomeAutomation, kindle-highlights, personal-shopper, restaurant-finder, RaceTimes and TripTracker; `reviewer.py` then labels each PR from the release notes vs what wyse runs (affects you / probably fine / couldn't tell, plus what's worth having) and, when `renovate/sources.json` `merge` is on, merges routine ones. HA, radio stack and majors wait for Mark. Plan: issue #39 | crontab → `/mnt/data/appdata/renovate/run.sh` (`setup-renovate.sh --schedule`); logs `/mnt/data/appdata/renovate/logs/` |
| Sat 7:00am | Image updates email: every Renovate PR waiting for Mark with the reviewer's risk, what to check, why and value; updates Renovate holds for approval; merged pins not yet applied and open rollback points. Sent only when something waits. The Sunday health email shows image updates only when one is urgent (or the reviewer is broken) | crontab → `/mnt/data/appdata/renovate/updates_email.sh` (`setup-renovate.sh --schedule`); log `/mnt/data/appdata/renovate/logs/updates-email.log` |
| At boot (+ every 5 min) | Start any container Docker didn't restart after a reboot (2026-12-20: mosquitto skipped after two power cuts, reason not logged). Every 5 min it records the running containers (not in the first 15 min after boot); at boot, after 3 min for Docker's own restarts, it starts those still exited. Stopped-by-hand containers drop off the list, so stay stopped. Then it recreates (compose, no rebuild) any running container attached to no network or whose ports aren't in effect (2026-12-22: Docker ran the shopper gateway with no network after the reboot, so the connector 502'd for 10 days; a restart didn't fix it, a recreate did); `--check-ports` does that part on demand | crontab → `/mnt/data/appdata/container-boot-check/container_boot_check.sh` (`setup-container-boot-check.sh`); log `~/container-boot-check.log` |
| 4:00am daily | Kill stale ad-hoc processes (orphaned `ssh … bash -c` loops/watchers older than 24h) | crontab → `cleanup_stale_processes.sh` (`setup-stale-process-cleanup.sh`); log `~/stale-process-cleanup.log` |

## Quick-links dashboard

**http://192.168.15.30:8085/** — a static "quick links" landing page
(`setup-dashboard.sh`, source in `dashboard/index.html`) linking to every
browsable service in the table above plus this repo's top-level
README/CLAUDE.md docs on GitHub. LAN/Tailscale only, same as everything
else in this table except the Caddy-fronted MCP gateways below and
RaceTimes (`mayhem-racing.duckdns.org`) — not in
the Caddyfile, not reachable via `wilkiefamily.duckdns.org`.

## The four dongle admin UIs, side by side

These are the ones actually worth telling apart at a glance — each manages a
completely different wireless network, with completely separate paired
devices:

- **http://192.168.15.30:8080/** — **OTBR** — Thread mesh (the MiniSplit
  bridge and anything else on Thread). Shows Thread topology, node roles,
  NAT64 state. As of 2026-08-08 this runs `openthread/border-router`, the
  OpenThread project's actual versioned production image (see
  `setup-mg24-production.sh`) — `openthread/otbr` (used previously, still
  the image `setup-mg24.sh` deploys) turned out to be their CI test image,
  published only as a continuously-rebuilt `latest` tag with no release
  channel at all. Internally the production container serves the web UI on
  port 8082 (moved off its own default of 8080, which collided with the
  external forward below); a systemd unit (`otbr-web-forward.service`,
  installed by `setup-mg24-production.sh`) forwards host port 8080 ->
  `127.0.0.1:8082` so it's reachable from the LAN. Rollback path and full
  migration notes: `IMAGE=openthread/otbr:pre-thread14-20260721
  ./setup-mg24.sh`.
- **http://192.168.15.30:8099/** — **Zigbee2MQTT** — Zigbee mesh. Pairing
  ("Permit join"), device list, per-device diagnostics. Bridges to Home
  Assistant over MQTT, not Matter.
- **http://192.168.15.30:8091/** — **Z-Wave JS UI** — Z-Wave mesh. Pairing,
  device list, network health/logs. Home Assistant talks to this one
  directly over the websocket on :3000 (its own separate "Z-Wave JS"
  integration), not MQTT.
- **rtl_433** (no web UI) — normally has the NESDR SMArt v5 (added
  2026-12-30). Decodes wireless sensors on 433.92, 315 and 915 MHz, 60 s on
  each in turn, and publishes them to MQTT under `rtl_433/`. No Home Assistant
  auto-discovery on purpose (neighbors, passing cars): see `setup-rtl433.sh`.
- **http://192.168.15.30:8073/** — **OpenWebRX+** — general radio receiver on
  the same dongle, so **off by default**. Switch to it with
  `docker stop rtl433 && docker start openwebrx`, and back with
  `docker stop openwebrx && docker start rtl433`. Pick a profile (FM, NOAA weather, aircraft, marine, ham, 315/433
  MHz sensors, ADS-B, AM/shortwave). One tuner: everyone connected shares the
  same slice of spectrum, and other SDR programs can't use the dongle while
  it's in use. The container shows `unhealthy` when the dongle is off the USB
  bus. Setup and driver notes: `setup-openwebrx.sh`.
  - **USB port matters** [measured 2026-12-30, kernel log]: on port `1-6.2`
    (behind the 2-port hub) the dongle gave USB errors and dropped off the bus
    on every use; moved to `1-3` it ran clean. Why that port fails is unknown.

### Zigbee temp/humidity sensors (SONOFF SNZB-02P) — reporting is factory-coarse by default

Out of the box, a newly-paired SNZB-02P only sends a temperature update on a
full 1.0°C change (or once per hour regardless). This is Z2M's built-in
default reporting config (`min 10s / max 3600s / change 100` raw units,
i.e. 1.0°C) — nothing in `configuration.yaml`'s `devices:` block controls
it, and there's no schema key for it. It has to be pushed to the physical
device's Zigbee cluster directly, after pairing, while the device happens to
be awake (it's a battery/sleepy end device, so the bind can time out if sent
between check-ins — retry right after you see it report).

`minisplit_followme_temp` (`0x18690afffe5602f1`) has had this tightened to
0.1°C so it's responsive enough to drive the MiniSplit follow-me
automations (see `automations.yaml`). Any *new* SNZB-02P — including
`Upstairs Hallway` (`0x70d07efffea47190`), tightened 2026-09-09 — needs the
same treatment manually. To do it: SSH to `192.168.15.30`, then publish to
the `zigbee2mqtt` bridge over the `mosquitto` container:

```
mosquitto_pub -h localhost -p 1883 -u mwilkie -P <password from setup-mosquitto.sh> \
  -t 'zigbee2mqtt/bridge/request/device/reporting/configure' \
  -f reporting_payload.json
```

where `reporting_payload.json` is:

```json
{
  "id": "<friendly_name>",
  "endpoint": "1",
  "cluster": "msTemperatureMeasurement",
  "attribute": "measuredValue",
  "minimum_report_interval": 10,
  "maximum_report_interval": 3600,
  "reportable_change": 10
}
```

Watch `docker logs zigbee2mqtt` for `Configured reporting for '<name>',
'msTemperatureMeasurement.measuredValue'` to confirm it landed — a bind
timeout just means it missed the device's wake window, retry. Humidity
(`msRelativeHumidity`) is left at the 1.0% factory default on both sensors
today; there's been no need to tighten it yet, but the same request shape
works with `"cluster": "msRelativeHumidity"` if that changes.

This configuration lives only on the physical device's firmware (and Z2M's
local cache of it) — there's no YAML record. A factory reset or re-pair
silently reverts it to the 1.0°C default with nothing in git to catch the
drift, so re-check `configured_reportings` in `zigbee2mqtt/bridge/devices`
after any re-pairing.

## Adding a new Matter-over-Thread device

**Don't commission Thread devices from the phone.** There are two separate
Thread networks in the house, OTBR's `WilkieMatterNet` (the one Home
Assistant uses) and the SmartThings Hub's `ST-3011356111`. The HA Companion
app hands the Bluetooth step to Google Play Services, which gives the device
whichever network *Google* prefers. On 2026-10-02 that was the SmartThings
one, and after clearing Play Services' data the phone stopped commissioning
at all ("Failed to generate credentials"). Full investigation:
`../ThreadRouter/CLAUDE.md`.

Instead, commission from wyse itself. `matter-server` has its own Bluetooth
radio and joins the device straight to OTBR's network and into HA.

1. **Power the device and put it in pairing mode.** A brand-new device is
   already in pairing mode. For a previously-paired one, factory-reset it
   (for one of our own ESP32 boards: `idf.py -p <COMx> erase-flash` then
   `idf.py -p <COMx> flash`). It needs to be within Bluetooth range of
   wyse; the same room works.
2. **Get its pairing code.** Use the 11-digit "manual pairing code" on the
   label or box, or the `MT:...` string encoded in its QR code. Our own
   ESP32 boards print both on the serial console at boot (`Manual pairing
   code: [...]`). ThreadRouter's is `34970112332`.
3. **Update wyse's repo checkout** so it has the current script:
   ```
   ssh mwilkie@192.168.15.30 git -C github/HomeAutomation pull
   ```
4. **Check prerequisites** (OTBR up, matter-server Bluetooth enabled,
   OTBR's network loaded into matter-server):
   ```
   ssh mwilkie@192.168.15.30 github/HomeAutomation/Wyse5070DebSetup/commission-thread-device.sh --check
   ```
   Expect `Prerequisites OK.`
5. **Commission:**
   ```
   ssh mwilkie@192.168.15.30 github/HomeAutomation/Wyse5070DebSetup/commission-thread-device.sh 34970112332
   ```
   This takes 1-2 minutes. On success it prints the Matter node ID, the
   device's name once HA has added it, and OTBR's router/child tables.
6. **Verify it's on the right network.** The device should show up in
   OTBR's child table, or its router table after about 2 minutes if it's
   router-capable. The script prints OTBR's partition as e.g. `758061476
   (0x2d2f19a4)`. If you can see the device's own logs, they must show
   `Partition ID 0x2d2f19a4`. `0x4d6f48d3` means it joined the SmartThings
   network.
7. **Rename/assign an area in HA** under Settings -> Devices & services ->
   Matter, same as any other device.

If step 5 fails partway, the device's pairing window may have closed; power
cycle it and rerun. The script exits non-zero with matter-server's error
code on failure.

## Non-browsable endpoints

`ws://192.168.15.30:5580/ws` (Matter Server) and
`ws://192.168.15.30:3000` (Z-Wave JS server) are not meant to be opened in a
browser — they're the raw protocol endpoints Home Assistant's own Matter and
Z-Wave JS integrations connect to (Settings -> Devices & Services -> Add
Integration -> "Matter" / "Z-Wave JS", pointing at the `ws://` URL above).
Visiting them directly in a browser will just show a WebSocket handshake
error, not a UI.

## Background services (no endpoint at all)

- `claude-helper` (container) — one long-lived Claude Code session, reached
  through Remote Control (claude.ai/code or the Claude app, "wyse helper";
  outbound only, no port). Home Assistant helper: analysis, HA changes via
  git + deploy.sh, notes; no firmware toolchain. SSHes back to mwilkie@wyse
  with its own key. One-time / lapsed login:
  `ssh -t 192.168.15.30 docker exec -it claude-helper helper-login`. See
  `setup-claude-helper.sh`.
- `nat64-jool.service` — one-shot at boot, configures Jool NAT64 for the
  Thread network. See `setup-nat64-jool.sh`.
- `otbr-watchdog.service` — polls otbr-agent every 30s and restarts it on
  crash. Log: `/mnt/data/appdata/otbr/watchdog.log` (plain-text mirror of the
  journal, world-readable, no `sudo` needed to `tail -f` it). Also records
  every otbr exit, with its signature (e.g. `exit=6 RadioSpinelNoResponse
  (after RCP framing error)`), to `/mnt/data/appdata/otbr-log-archive/failures.log`
  as it happens; the weekly health check flags exits getting more frequent
  or a new signature. Saved pre-rotation container logs are in the same folder.

## Scheduled jobs (cron, not a container)

- **daily-brief-cc** (disabled 2026-10-09 to conserve Claude plan usage;
  kept for rollback, and its `weekly_health_check.sh` -- which uses no
  model -- still runs from here Sundays at 7am) — pulls from `mcp-gateway-todo`/`-trilium`/
  `-monarch` on `127.0.0.1` (no token needed -- it runs on this same host)
  plus Claude Code CLI's built-in web search, generated by **Claude Code
  CLI authenticated with a Pro/Max subscription token** (`claude
  setup-token`, stored as `CLAUDE_CODE_OAUTH_TOKEN` -- not a metered API
  key), then emails the result via Microsoft Graph (`me/sendMail`) using
  its own independent OAuth grant against the same Azure App Registration
  the Microsoft To Do MCP gateway uses (see `graph_login.py`) -- not SMTP.
  Deployed by `setup-daily-brief-cc.sh` to
  `/mnt/data/appdata/daily-brief-cc/{app,config}`; runs via crontab
  (`run.sh` at 6:30am; a companion `monarch_refresh.sh` at 6am, since
  Monarch's account sync takes a few minutes of lead time). Runs on this
  host specifically so it never depends on Claude's own cloud-scheduled
  jobs, which run in Anthropic's sandbox and have no path to these
  gateways' `127.0.0.1`-only bindings. **Important:** invokes `claude`
  *without* `--bare` -- `--bare` forces API-key-only auth and explicitly
  disables OAuth token auth, which defeats the entire point of this
  project (confirmed by testing, not just docs). The Node.js/npm this
  needs is nvm-managed (`~/.nvm`), not the apt `nodejs` package (whose
  `npm` requires enabling corepack separately) -- `run.sh` and
  `monarch_refresh.sh` both source `~/.nvm/nvm.sh` since cron doesn't load
  `.bashrc`. Log: `~/daily-brief-cc.log`. Secrets and the actual brief
  prompt live in `config/.env` / `app/prompt.md` /
  `config/graph_token_cache.json`, never committed. See the script's
  header comment for one-time setup.
- **daily-brief-oai** (active; sole brief since 2026-10-09, after a
  side-by-side trial from 2026-10-08) — same
  `prompt.md` and `send_mail.py` as daily-brief-cc (both from `daily-brief/`,
  see "Source layout" below), generated by **Azure OpenAI** (`gpt-6.1-sol`
  on `mark-9211-resource`, Responses API + hosted web search) so it's paid
  from the Visual Studio subscription's monthly Azure credit (spending limit
  on, so never a card) instead of drawing down the Claude plan's usage
  limits. The claude.ai connectors don't exist outside Claude, so
  `brief.py` provides tools with the same names: Google Calendar from
  secret iCal URLs (`config/calendars.json`), Outlook via its own Graph
  grant with `Mail.Read` added. Runs at 6:30am, subject "Daily Brief
  (OpenAI)", after `monarch_refresh.py` at 6am (calls Monarch's
  `refresh_accounts` directly -- daily-brief-cc's version spent a Claude
  Code run on that one call). Log: `~/daily-brief-oai.log`, including
  per-turn token usage. Rollback to the Claude brief: remove the `run.sh` line from the
  daily-brief-oai crontab block and add the line `setup-daily-brief-cc.sh`
  prints (both scripts install their own schedules).
  Since 2026-11-14 the brief has no event searches of its own; its "🎉 Events
  today" section is copied by `todays_events.py` from the saved events emails, which are in
  the weekly **"Weekend & Ahead"** email (`run_events.sh` → `brief.py
  --events full|refresh` with `events.md`): Thursday 5:00am deep search,
  Saturday 5am refresh of Thursday's email (kept in `state/`) with the
  Nextdoor digest, cancellations and weather. Events are picked by the
  Trilium note "Events Taste Profile"; calendar links are written as
  `gcal:` short forms and expanded by `gcal_links.py`. Falls back to
  daily-brief-cc's `run.sh` with the same prompt.
  Replies: `replies.py` runs first in both `run.sh` and `run_events.sh`.
  A reply from Mark or Jennie (sent from inside the tenant) to a "Daily
  Brief" or "Weekend & Ahead" email can hold commands, one per line:
  `skip <thing>`, `more <thing>`, `undo`, `show`. They edit the Trilium
  note "Daily Brief Preferences" or "Events Taste Profile" (never the
  prompt); no model reads replies. Anything else gets a help email; every
  change gets a confirmation. State in `state/replies.json`.
  Mail lookups: everything finds mail through one mechanism. Folders and
  known senders live in `daily-brief/shared/mail_sources.json`; `mail.py` (the
  brief's email tool, the USPS mail backstop, replies, and a CLI for the
  email-lookup skill) checks Inbox, Deleted Items, Archive and Clutter;
  `mail_guide.py` turns the same file into a "Where to find mail" section
  appended to both deployed prompts, so the Claude fallback follows it too.
- **Source layout** (one folder since 2026-11-14): `daily-brief/prompts/`
  (`prompt.md`, `events.md`, `azure_notes.md`), `daily-brief/shared/` (used
  by both deploys: `jobs.json`, `send_mail.py`, `gcal_links.py`,
  `mail_sources.json`, `mail_guide.py`), `daily-brief/tests/` (pytest, run
  by both setup scripts before anything is copied; a failure deploys nothing),
  `daily-brief/azure/` (the active brief, deployed by
  `setup-daily-brief-oai.sh` to `/mnt/data/appdata/daily-brief-oai`) and
  `daily-brief/claude/` (the fallback, deployed by `setup-daily-brief-cc.sh`
  to `/mnt/data/appdata/daily-brief-cc`). **One runner:** `azure/run.py
  brief|events` does every job the same way (replies, prompt, Azure run,
  Claude fallback, calendar links, footer, send, usage log in
  `state/usage.csv`), configured in `shared/jobs.json` (each job's prompt
  files, subjects, footer, recipients); `run.sh` / `run_events.sh` are the
  crontab's thin wrappers. The original Anthropic-API
  version (disabled 2026-09-22) was removed from the repo then; it's in git
  history, and its files under `/mnt/data/appdata/daily-brief/` are untouched.

## On-demand services (no port, no daemon)

- **microsoft-todo-mcp** — `microsoft-todo-mcp:latest` Docker image, built by
  `setup-microsoft-todo-mcp.sh`. Not a running container — it's a stdio MCP
  server that Claude Desktop spawns fresh (`docker run --rm -i`) over SSH per
  session, so there's nothing to see in `docker ps` between calls. Config/
  tokens (secrets, never committed) live in
  `/mnt/data/appdata/microsoft-todo-mcp/config/`.
  **Windows client gotcha:** Claude Desktop's `mcpServers` config must invoke
  Git for Windows' `ssh.exe`, not `System32\OpenSSH\ssh.exe` — the native one
  dies silently under Electron's spawn (~100ms, never reaches this box). See
  the fix (a `.bat` wrapper) in `setup-microsoft-todo-mcp.sh`'s header
  comment.

## Remote-reachable MCP gateways (for Claude mobile, via Caddy)

`microsoft-todo-mcp` and `triliumnext-mcp` (see "On-demand services" above)
are both **stdio**-transport MCP servers, spawned locally per-session by
Claude Desktop — there's nothing for a remote client like Claude mobile to
connect to. `mcp-gateway-todo`, `mcp-gateway-trilium`, and
`mcp-gateway-monarch` are always-on Docker containers that wrap upstream
stdio MCP servers (Microsoft To Do, Trilium, and
[robcerda/monarch-mcp-server](https://github.com/robcerda/monarch-mcp-server)
respectively) with [`supergateway`](https://github.com/supercorp-ai/supergateway)
to expose them over Streamable HTTP instead, without modifying any
upstream server's code.

All three gateways bind to `127.0.0.1` only — not reachable from the LAN or
WAN, only from Caddy running on this same host, which is expected to be the
thing enforcing access control in front of them (`supergateway`'s HTTP
server mode has no built-in inbound auth of its own).

The Microsoft To Do gateway uses its **own, separate OAuth grant** — not the
one `microsoft-todo-mcp`/Claude Desktop uses — since two independent
long-running consumers refreshing from the same `tokens.json` would race
and invalidate each other's access token. Desktop's existing config is
untouched by either gateway. The Monarch gateway's one-time login has to
run *inside* its own container too (needs the Python version the upstream
package requires, and needs an environment with no OS keyring so the
session token falls back to a plaintext file the container can read). See
each script's header comment for the one-time setup needed before first
run.

## Internet-facing entry point: Caddy

`setup-caddy.sh` deploys Caddy (Docker, `network_mode: host`) as the only
thing this host exposes to the internet — automatic Let's Encrypt TLS for
`wilkiefamily.duckdns.org`, reverse-proxying by path to the MCP gateways
above (`/todo/*` → `mcp-gateway-todo`, `/trilium/*` →
`mcp-gateway-trilium`, `/monarch/*` → `mcp-gateway-monarch`, `/shopper/*` →
`mcp-gateway-shopper`, `/restaurants/*` → `mcp-gateway-restaurants`). Requires
ports 80 and 443 forwarded from pfSense to this host (`192.168.15.30`) —
80 for Let's Encrypt's renewal challenge, not just 443.

Since none of the gateways authenticate inbound requests on their own,
Caddy gates every path on a static token (auto-generated on first run into
`/mnt/data/appdata/caddy/.env`, never committed) — embedded as a URL path
segment rather than a header, since Claude's custom-connector UI only
offers a single URL field (plus optional OAuth client ID/secret), with no
way to attach a custom header. External URLs (see `setup-caddy.sh`'s
output for the actual token):

- `https://wilkiefamily.duckdns.org/todo/<token>/mcp`
- `https://wilkiefamily.duckdns.org/trilium/<token>/mcp`
- `https://wilkiefamily.duckdns.org/monarch/<token>/mcp`
- `https://wilkiefamily.duckdns.org/shopper/<token>/mcp` (Personal Shopper, 8604)
- `https://wilkiefamily.duckdns.org/restaurants/<token>/mcp` (Restaurant Finder, 8605)
- `https://wilkiefamily.duckdns.org/whatsapp/<token>/mcp` (WhatsApp, 8606; forwards `/mcp` only, never `/pair`)
- `/spotify/<token>/mcp` is routed to 8603, but nothing is listening there (see the port table)

Personal Shopper and Restaurant Finder are our own Python MCP servers (not
`supergateway` wrappers), each deployed from its own repo by its
`deploy/seed-wyse.ps1` / `setup-mcp-gateway-*.sh`, and each paired with a
claude.ai **skill** (`skill/SKILL.md` in its repo) that teaches the chat how
to use it. The dashboard's "MCP servers & skills" section lists them all.

The Caddyfile also carries a second site, `mayhem-racing.duckdns.org`
(RaceTimes, basic auth), in a block between `# BEGIN racetimes` /
`# END racetimes` markers that RaceTimes' own `racetimes-users.sh`
regenerates. `setup-caddy.sh` rewrites the file but keeps any such marked
block, so re-running it doesn't take RaceTimes offline. That container is
also firewalled off from the LAN and this host by `racetimes-egress.service`
(iptables `RT-EGRESS` / `DOCKER-USER` / `INPUT` rules) — see the RaceTimes
README before touching those chains.

## Setup scripts, for reference

Each service above is deployed by the correspondingly-named script in this
directory (`setup-homeassistant.sh`, `setup-mg24.sh` for OTBR,
`setup-zigbee2mqtt.sh`, `setup-zwave-js-ui.sh`, `setup-rtl433.sh`, `setup-openwebrx.sh`, `setup-matter-server.sh`,
`setup-mosquitto.sh`, `setup-trilium.sh`, `setup-mcp-gateway-todo.sh`,
`setup-mcp-gateway-trilium.sh`, `setup-mcp-gateway-monarch.sh`,
`setup-caddy.sh`, `setup-dashboard.sh`, `setup-daily-brief-oai.sh`,
`setup-daily-brief-cc.sh`).
Re-running any of them is safe/idempotent and will recreate that one
container (or, for the daily-brief scripts, that one venv) with current
settings.

**Image pins (2026-12-13, issue #39):** every image these scripts run or build
from is pinned as `repo:version@sha256:digest` -- no `:latest`/`:stable`.
The pins were taken from the running containers (version label + digest
[measured]; Matter = 1.2.8, matched by digest), so re-running a script uses
the image already on wyse and pulls nothing. One-off: the first re-run of
each script after this change recreates its container once, because the
image reference string changed (same image). Base images in `FROM` lines
(node 22.23.2, node 24.24.0, python 3.12.14) match the version inside the
running images, but their digest is the registry's current build of that
version [not verified to be the exact build used], so they only matter on a
rebuild. Images built from an upstream repo (WhatsApp gateway `v0.6.0`,
OpenMessage `a455f63`) are pinned by that ref; their base images are
upstream's. Updates come through Renovate (#39), never a pull.

**Applying updates (`/mnt/data/appdata/renovate/upgrade.sh`, #39 step 4):**
Renovate PRs only change pins in git. The reviewer merges routine ones
(`renovate/sources.json` `merge`, on since 2026-12-14); HA, the radio stack and
majors wait for Mark. Nothing on wyse changes until an upgrade is applied:
`upgrade.sh --status` (pinned vs running), `upgrade.sh <service>` or
`upgrade.sh all` (low risk first, HA last, stops at the first failure),
`upgrade.sh --rollback <service>`. Each upgrade tags the running image
`rollback/<service>:<stamp>`, copies its data dirs to
`/mnt/data/upgrade-rollback/`, swaps the live compose image line, and checks
health (container, healthcheck, HTTP or the HA integration loaded with no new
unavailable entities); on failure it restores image and data at once. One
rollback point per service, kept 14 days. Covers dashboard, Trilium, chromium,
Caddy, mosquitto, Z-Wave JS UI, Zigbee2MQTT, Matter and HA. OTBR and
Dockerfile-built images (claude-helper, MCP gateways, openmessage, RaceTimes,
kindle-highlights, TripTracker) are applied with their own setup/deploy
scripts. Rollback drill on Trilium 2026-12-14 [measured]: ~1.5 min down,
image + data restored, healthy.

Container logs rotate (5 x 20MB each; otbr 10 x 30MB): `setup-docker-log-rotation.sh` sets
that as Docker's default in `/etc/docker/daemon.json` and recreates the
compose-managed containers; `setup-mg24-production.sh` sets it on otbr's own
`docker run`.
