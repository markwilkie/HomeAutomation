#!/usr/bin/env bash
# Deploy configuration.yaml / automations.yaml / packages/*.yaml / dashboards/*.yaml and the
# registry (registry/registry.yaml: floors, areas, device/entity settings, default dashboard) to the live Home Assistant on
# wyse from GitHub: pull ~/github/HomeAutomation on wyse, refuse if the live
# file was edited outside this script, back up, copy in from that clone,
# config-check (rolling back on failure), then reload -- or restart with
# --restart. Nothing is copied from this machine: commit and push first.
#
#   ./deploy.sh            deploy changed files, reload YAML via the HA API
#   ./deploy.sh --restart  same, but full container restart (needed for new
#                          entity types/platforms, e.g. a new template block)
#   ./deploy.sh --force    deploy even if the live file has drifted
#   ./deploy.sh --registry-check  show how the live registry differs from
#                          registry/registry.yaml; change nothing
#
# Drift detection: each deploy records the deployed file's sha256 under
# /config/.deployed/; a live file that no longer matches was edited by
# hand on the box. Reload needs HA_TOKEN in /mnt/data/appdata/homeassistant/.env
# (a long-lived access token); without it this falls back to a restart.
set -euo pipefail

HOST="${WYSE_HOST:-mwilkie@192.168.15.30}"
REMOTE_REPO="~/github/HomeAutomation"
REMOTE_DIR="${REMOTE_REPO}/Wyse5070DebSetup/homeassistant-config"
cd "$(dirname "$0")"
# packages/<name>.yaml -> /config/packages/<name>.yaml (configuration.yaml's
# `packages: !include_dir_named packages`). Removing a package here does not
# delete it on the box: delete it there by hand in the same change.
# www/<dir>/* -> /config/www/... (served at /local/; HA only serves /local/
# if /config/www existed at startup, so the first www file needs --restart).
FILES=(configuration.yaml automations.yaml scripts.yaml scenes.yaml packages/*.yaml dashboards/*.yaml www/*/*.svg)
REGISTRY=(registry/registry.yaml registry/apply_registry.py)
RESTART=0
FORCE=0
REGCHECK=0
for arg in "$@"; do
    case "$arg" in
        --restart) RESTART=1 ;;
        --force) FORCE=1 ;;
        --registry-check) REGCHECK=1 ;;
        *) echo "unknown option: $arg" >&2; exit 2 ;;
    esac
done

remote() { ssh "$HOST" "$@"; }
sha() { tr -d '\r' | sha256sum | cut -d' ' -f1; }   # ignore CRLF: Windows checkouts (autocrlf) vs wyse's LF clone
# The token stays on the host: read and used in the same remote shell.
read_token='T=$(sed -n "s/^HA_TOKEN=//p" /mnt/data/appdata/homeassistant/.env 2>/dev/null)'
# registry/registry.yaml -> live floors/areas/devices/entities, via the HA API
# from inside the container. $1 = --check to only report.
apply_registry() {
    remote "docker cp $REMOTE_DIR/registry/registry.yaml homeassistant:/tmp/registry.yaml && docker cp $REMOTE_DIR/registry/apply_registry.py homeassistant:/tmp/apply_registry.py && $read_token && docker exec -e HA_TOKEN=\"\$T\" homeassistant python3 /tmp/apply_registry.py /tmp/registry.yaml ${1:-}"
}

# wyse deploys what's on GitHub, so what's here must be committed and pushed.
if ! git diff --quiet HEAD -- "${FILES[@]}" "${REGISTRY[@]}"; then
    echo "Uncommitted changes to ${FILES[*]} ${REGISTRY[*]} -- commit and push first." >&2
    exit 1
fi
git fetch -q
if ! git merge-base --is-ancestor HEAD '@{u}'; then
    echo "This checkout has commits not on GitHub -- push first." >&2
    exit 1
fi
remote "git -C $REMOTE_REPO pull -q --ff-only"
for f in "${FILES[@]}" "${REGISTRY[@]}"; do
    if [[ "$(remote "cat $REMOTE_DIR/$f" | sha)" != "$(sha < "$f")" ]]; then
        echo "$f: wyse's clone doesn't match this checkout after pulling (local branch behind GitHub?)." >&2
        exit 1
    fi
done

if [[ $REGCHECK -eq 1 ]]; then
    apply_registry --check
    exit $?
fi

stamp=$(date +%Y%m%d-%H%M%S)
changed=()
for f in "${FILES[@]}"; do
    local_sha=$(sha < "$f")
    if ! remote "docker exec homeassistant test -f /config/$f"; then
        echo "$f: new"
        changed+=("$f")
        continue
    fi
    live_sha=$(remote "docker exec homeassistant cat /config/$f" | sha)
    if [[ "$live_sha" == "$local_sha" ]]; then
        echo "$f: unchanged"
        continue
    fi
    recorded=$(remote "docker exec homeassistant cat /config/.deployed/$f.sha256 2>/dev/null || true")
    if [[ -z "$recorded" ]]; then
        recorded=$(git show "HEAD:./$f" 2>/dev/null | sha || true)
    fi
    if [[ "$live_sha" != "$recorded" && $FORCE -eq 0 ]]; then
        echo "$f: live copy was edited on the box since the last deploy -- diff (live vs local):" >&2
        diff <(remote "docker exec homeassistant cat /config/$f") "$f" >&2 || true
        echo "Pull those edits into this repo first, or rerun with --force." >&2
        exit 1
    fi
    changed+=("$f")
done

if [[ ${#changed[@]} -eq 0 ]]; then
    echo "No YAML changes."
    apply_registry
    exit 0
fi

for f in "${changed[@]}"; do
    if remote "docker exec homeassistant test -f /config/$f"; then
        remote "docker exec homeassistant cp /config/$f /config/$f.bak-$stamp"
        note="backup: $f.bak-$stamp"
    else
        remote "docker exec homeassistant mkdir -p /config/$(dirname "$f")"
        note="new file"
    fi
    remote "docker cp $REMOTE_DIR/$f homeassistant:/config/$f"
    echo "$f: deployed ($note)"
done

# check_config exits 0 even on "Incorrect config" (an invalid platform just
# gets dropped -- "Successful config (partial)"), so judge by its output too.
# Found 2026-10-06 when a bad statistics sensor deployed without rollback.
check_out=$(remote "docker exec homeassistant python3 -m homeassistant --script check_config -c /config" 2>&1)
check_rc=$?
echo "$check_out"
if [[ $check_rc -ne 0 ]] || grep -qE "Incorrect config|Invalid config|partial\)" <<<"$check_out"; then
    echo "Config check FAILED -- rolling back." >&2
    for f in "${changed[@]}"; do
        # no backup = the file was new: remove it again
        remote "docker exec homeassistant sh -c 'if [ -f /config/$f.bak-$stamp ]; then cp /config/$f.bak-$stamp /config/$f; else rm -f /config/$f; fi'"
    done
    exit 1
fi

for f in "${changed[@]}"; do
    remote "docker exec homeassistant sh -c 'mkdir -p /config/.deployed/$(dirname "$f") && sha256sum /config/$f | cut -d\" \" -f1 > /config/.deployed/$f.sha256'"
done

if [[ $RESTART -eq 0 ]] && remote "$read_token; test -n \"\$T\""; then
    remote "$read_token; curl -sf -X POST -H \"Authorization: Bearer \$T\" -H 'Content-Type: application/json' \
        http://localhost:8123/api/services/homeassistant/reload_all >/dev/null"
    echo "Reloaded YAML (homeassistant.reload_all)."
else
    [[ $RESTART -eq 0 ]] && echo "No HA_TOKEN on the host -- restarting instead of reloading."
    remote "docker restart homeassistant >/dev/null; until docker exec homeassistant python3 -c \
        \"import urllib.request; urllib.request.urlopen('http://localhost:8123/manifest.json', timeout=3)\" \
        2>/dev/null; do sleep 5; done"
    echo "Home Assistant restarted."
fi

apply_registry
