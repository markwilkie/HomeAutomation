#!/usr/bin/env bash
#
# setup-caddy.sh
# Deploys Caddy as the single internet-facing entry point on
# wilkie-home-server, terminating TLS (automatic Let's Encrypt via
# wilkiefamily.duckdns.org) and reverse-proxying by path to the MCP
# gateways deployed by setup-mcp-gateway-todo.sh / setup-mcp-gateway-trilium.sh
# / setup-mcp-gateway-monarch.sh / setup-mcp-gateway-spotify.sh, and the
# Personal Shopper MCP server (personal-shopper repo,
# deploy/setup-mcp-gateway-shopper.sh, port 8604), and the Restaurant Finder
# MCP server (restaurant-finder repo, deploy/setup-mcp-gateway-restaurants.sh,
# port 8605), WhatsApp (setup-mcp-gateway-whatsapp.sh, port 8606), and texts
# (setup-openmessage.sh's read-only texts-mcp, port 8607), and Kindle highlights
# (kindle-highlights repo, deploy/setup-kindle-highlights.sh, port 8608), and the
# Sprinter van boards (/van/<VAN_TOKEN>/: PowerMonitor checks -> HA webhook,
# TripDisplay positions -> TripTracker :8000).
#
# Runs via Docker (network_mode: host, matching this repo's convention for
# most services) rather than an OS package install -- this host's operator
# account doesn't have passwordless sudo, and host networking is required
# anyway so Caddy can reach the gateways on 127.0.0.1:8600-8607
# (which are deliberately bound to the host's loopback only, not reachable
# via container-to-container networking or a bridge).
#
# Auth: supergateway's HTTP server mode has no inbound authentication of
# its own, and these gateways would otherwise expose read/write access to
# personal notes (Trilium), tasks (Microsoft To Do), and financial data
# (Monarch Money) to anyone who finds the URL. A static token (generated
# below, stored only in .env, never committed) gates every path -- embedded
# as a URL path segment rather than a header, because Claude's
# custom-connector UI only exposes a single
# "Remote MCP server URL" field (plus optional OAuth client ID/secret) --
# there's nowhere to attach a custom header from that form. Same trade-off
# as an iCal share link or webhook URL: still TLS-encrypted in transit, but
# more likely than a header to end up in a log line or browser history
# somewhere along the way.
#
# Ports 80 and 443 must be forwarded from pfSense to this host's IP
# (192.168.15.30) -- see the repo README / pfSense port-forward rules.
# Port 80 is required for Let's Encrypt's HTTP-01 renewal challenge, not
# just 443.
#
# Usage:
#   ./setup-caddy.sh

set -euo pipefail

APPDATA_ROOT="/mnt/data/appdata/caddy"
CONTAINER_NAME="caddy"
DOMAIN="wilkiefamily.duckdns.org"

echo "==> Creating directory structure under ${APPDATA_ROOT}"
mkdir -p "${APPDATA_ROOT}/data" "${APPDATA_ROOT}/config"

# ---- Auth token: generate once, keep stable across re-runs -----------------
ENV_FILE="${APPDATA_ROOT}/.env"
if [ ! -f "${ENV_FILE}" ]; then
  echo "==> Generating MCP_AUTH_TOKEN (first run only)"
  echo "MCP_AUTH_TOKEN=$(openssl rand -hex 32)" > "${ENV_FILE}"
  chmod 600 "${ENV_FILE}"
else
  echo "==> Reusing existing MCP_AUTH_TOKEN from ${ENV_FILE}"
fi
# Van boards (Sprinter PowerMonitor + TripDisplay) get their own token, so a
# leaked van URL never opens the MCP gateways. Added to an existing .env once.
if ! grep -q '^VAN_TOKEN=' "${ENV_FILE}"; then
  echo "==> Generating VAN_TOKEN (first run only)"
  echo "VAN_TOKEN=$(openssl rand -hex 32)" >> "${ENV_FILE}"
fi

# ---- Caddyfile --------------------------------------------------------
CADDYFILE="${APPDATA_ROOT}/Caddyfile"
# Site blocks other repos manage live between "# BEGIN <name>" / "# END <name>"
# markers (RaceTimes: mayhem-racing.duckdns.org, written by its
# deploy/racetimes-users.sh). Keep them across this rewrite, or re-running
# this script would silently take those sites offline.
FOREIGN_BLOCKS=""
if [ -f "${CADDYFILE}" ]; then
  FOREIGN_BLOCKS=$(awk '/^# BEGIN /{keep=1} keep{print} /^# END /{keep=0}' "${CADDYFILE}")
fi
echo "==> Writing ${CADDYFILE}"
tee "${CADDYFILE}" > /dev/null <<EOF
${DOMAIN} {
	handle_path /todo/{\$MCP_AUTH_TOKEN}/* {
		reverse_proxy 127.0.0.1:8600
	}

	handle_path /trilium/{\$MCP_AUTH_TOKEN}/* {
		reverse_proxy 127.0.0.1:8601
	}

	handle_path /monarch/{\$MCP_AUTH_TOKEN}/* {
		reverse_proxy 127.0.0.1:8602
	}

	handle_path /spotify/{\$MCP_AUTH_TOKEN}/* {
		reverse_proxy 127.0.0.1:8603
	}

	handle_path /shopper/{\$MCP_AUTH_TOKEN}/* {
		reverse_proxy 127.0.0.1:8604
	}

	handle_path /restaurants/{\$MCP_AUTH_TOKEN}/* {
		reverse_proxy 127.0.0.1:8605
	}

	# Kindle highlights (read-only MCP server; allows this public Host itself).
	handle_path /kindle/{\$MCP_AUTH_TOKEN}/* {
		reverse_proxy 127.0.0.1:8608
	}

	# MCP only: the same port also serves WhatsApp's /pair (device linking)
	# page, which must never be reachable from outside. It also rejects any
	# Host but its own loopback address (DNS-rebinding guard).
	handle_path /whatsapp/{\$MCP_AUTH_TOKEN}/* {
		handle /mcp {
			reverse_proxy 127.0.0.1:8606 {
				header_up Host 127.0.0.1:8606
			}
		}
		handle {
			respond "Not found" 404
		}
	}

	# Texts (SMS + RCS): the read-only proxy, never OpenMessage itself (7007
	# can send). MCP only; the proxy also rejects any Host but loopback.
	handle_path /texts/{\$MCP_AUTH_TOKEN}/* {
		handle /mcp {
			reverse_proxy 127.0.0.1:8607 {
				header_up Host 127.0.0.1:8607
			}
		}
		handle {
			respond "Not found" 404
		}
	}

	# Sprinter van boards over the van's cellular WiFi (no Tailscale on the
	# GL-X750). Only two endpoints; anything else under the token is 404.
	#   /checks: PowerMonitor health checks -> HA webhook (local_only; Caddy is
	#     127.0.0.1). HA has no trusted_proxies, so drop X-Forwarded-For or it 400s.
	#   /api/v1/positions*: TripDisplay GPS points -> TripTracker (device key checked there).
	handle_path /van/{\$VAN_TOKEN}/* {
		handle /checks {
			rewrite * /api/webhook/van_powermonitor_checks
			reverse_proxy 127.0.0.1:8123 {
				header_up -X-Forwarded-For
			}
		}
		handle /api/v1/positions* {
			reverse_proxy 127.0.0.1:8000
		}
		handle {
			respond "Not found" 404
		}
	}

	handle {
		respond "Not found" 404
	}
}
EOF
if [ -n "${FOREIGN_BLOCKS}" ]; then
  echo "==> Keeping site blocks managed elsewhere: $(grep -c '^# BEGIN ' <<<"${FOREIGN_BLOCKS}")"
  printf '\n%s\n' "${FOREIGN_BLOCKS}" >> "${CADDYFILE}"
fi

# ---- docker-compose.yml ------------------------------------------------
# RaceTimes makes this folder (owned by its app user) on deploy; made here too so the
# mount never creates it root-owned, which would stop the app writing sheets.
RACETIMES_SHARE="/mnt/data/appdata/racetimes/data/share"
if [ ! -d "${RACETIMES_SHARE}" ]; then
  docker run --rm -v "$(dirname "${RACETIMES_SHARE}"):/d" alpine:3.25.1@sha256:deacde40308b959536d03736c06b3d40e090189155a25fe244ec5c606cf9dc2e sh -c     "mkdir -p /d/share /d/share-meta && chown 1001:1001 /d/share /d/share-meta"
fi
COMPOSE_FILE="${APPDATA_ROOT}/docker-compose.yml"
echo "==> Writing ${COMPOSE_FILE}"
tee "${COMPOSE_FILE}" > /dev/null <<EOF
services:
  ${CONTAINER_NAME}:
    image: caddy:2.11.4-alpine@sha256:5f5c8640aae01df9654968d946d8f1a56c497f1dd5c5cda4cf95ab7c14d58648
    container_name: ${CONTAINER_NAME}
    restart: unless-stopped
    network_mode: host
    env_file:
      - ${ENV_FILE}
    volumes:
      - ${CADDYFILE}:/etc/caddy/Caddyfile:ro
      - ${APPDATA_ROOT}/data:/data
      - ${APPDATA_ROOT}/config:/config
      # RaceTimes' shared race sheets, served at /s/<token> without a login (RaceTimes deploy/racetimes-users.sh)
      - ${RACETIMES_SHARE}:/srv/racetimes-share:ro
EOF

echo "==> Starting Caddy"
cd "${APPDATA_ROOT}"
docker compose up -d --force-recreate

echo ""
echo "==> Container status:"
docker ps --filter "name=${CONTAINER_NAME}"

echo ""
echo "==> Recent logs:"
docker logs "${CONTAINER_NAME}" --tail 30

echo ""
TOKEN=$(grep MCP_AUTH_TOKEN "${ENV_FILE}" | cut -d= -f2)
echo "==> Done."
echo "    https://${DOMAIN}/todo/${TOKEN}/mcp"
echo "    https://${DOMAIN}/trilium/${TOKEN}/mcp"
echo "    https://${DOMAIN}/monarch/${TOKEN}/mcp"
echo "    https://${DOMAIN}/spotify/${TOKEN}/mcp"
echo "    https://${DOMAIN}/shopper/${TOKEN}/mcp"
echo "    https://${DOMAIN}/restaurants/${TOKEN}/mcp"
echo "    https://${DOMAIN}/whatsapp/${TOKEN}/mcp"
echo "    https://${DOMAIN}/texts/${TOKEN}/mcp"
echo "    https://${DOMAIN}/kindle/${TOKEN}/mcp"
echo "    van boards: https://${DOMAIN}/van/$(grep VAN_TOKEN ${ENV_FILE} | cut -d= -f2)/{checks,api/v1/positions}"
echo ""
echo "    Requires ports 80 + 443 forwarded from pfSense to 192.168.15.30."
