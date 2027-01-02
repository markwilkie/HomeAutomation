#!/usr/bin/env python3
"""Apply merged image pins on wyse, with a rollback point (issue #39, step 4).

Renovate + reviewer.py only change pins in git. This applies them:

  upgrade.sh --status         what's pinned vs running, for every service it knows
  upgrade.sh <service>        upgrade one service to the pin in git (if it differs)
  upgrade.sh all              every service whose pin differs, low risk first, HA last;
                              stops at the first failure
  upgrade.sh --rollback <s>   go back to the last rollback point (image + data)
  upgrade.sh --drill <s>      test run: same pin, fail on purpose, roll back
  upgrade.sh --weekly         lines for the Sunday email (merged but not running, rollback points)

Per service: git pull the deploy clone, read the pin from the service's setup
script, pull the image (nothing is touched if that fails), record the health
baseline, stop the container, tag the running image rollback/<service>:<stamp>,
copy its data dirs to /mnt/data/upgrade-rollback/<service>-<stamp>/, point the
live compose file's image line at the pin, start it, and check health (container
up and not restarting, Docker healthcheck if the image has one, plus a
service-specific check: HTTP answer, or the HA integration loaded with no more
unavailable entities than before). A failed check restores the old image and
data at once and prints the new container's last log lines.

Only the image line changes: it is the only thing a Renovate PR changes in a
setup script, and re-running the whole script needs sudo or a prompt for some
services (mosquitto, matter-server, zigbee2mqtt).

Rollback points: one per service (the newest), deleted after 14 days.
Runs as mwilkie; files owned by root inside data dirs are copied from a root
alpine container (no passwordless sudo on wyse).

Not handled here (listed by --status with the command to use): OTBR (docker
run + host networking, setup-mg24-production.sh), and images built from a
Dockerfile (claude-helper, the MCP gateways, openmessage, RaceTimes,
kindle-highlights, TripTracker): rebuilding those also deploys whatever else
changed in their repo, so they keep their own deploy scripts.
"""
from __future__ import annotations

import datetime as dt
import json
import re
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.request
from pathlib import Path

HA_REPO = Path.home() / "github/HomeAutomation"
SETUP = HA_REPO / "Wyse5070DebSetup"
APPDATA = Path("/mnt/data/appdata")
ROLLBACK_ROOT = Path("/mnt/data/upgrade-rollback")
STATE_FILE = APPDATA / "renovate/upgrade-state.json"
HA_ENV = APPDATA / "homeassistant/.env"
KEEP_DAYS = 14
REF = re.compile(r"(?<![\w./])([a-z0-9][a-z0-9._/-]*[a-z0-9]):([A-Za-z0-9][A-Za-z0-9._-]*)@(sha256:[a-f0-9]{64})")

# tier: order for "all" (1 = low risk ... 4 = Home Assistant, always last).
# check: ("http", url) | ("ha", domain-or-None) | None (container checks only).
SERVICES = {
    "dashboard":     dict(tier=1, dir="dashboard", svc="dashboard", script="setup-dashboard.sh",
                          data=[], check=("http", "http://localhost:8085/")),
    "trilium":       dict(tier=1, dir="trilium", svc="trilium", script="setup-trilium.sh",
                          data=["trilium/data"], check=("http", "http://localhost:8090/api/health-check")),
    # openwebrx isn't here: it's off by default (shares rtl433's dongle), update it with setup-openwebrx.sh
    "rtl433":        dict(tier=1, dir="rtl433", svc="rtl433", script="setup-rtl433.sh",
                          data=[], check=None),
    "chromium":      dict(tier=1, dir="openmessage", svc="openmessage-chromium", script="setup-openmessage.sh",
                          data=["openmessage/chromium"], check=None),
    "caddy":         dict(tier=2, dir="caddy", svc="caddy", script="setup-caddy.sh",
                          data=["caddy/data", "caddy/config"], check=("http", "http://localhost:2019/config/")),
    "mosquitto":     dict(tier=2, dir="mosquitto", svc="mosquitto", script="setup-mosquitto.sh",
                          data=["mosquitto/config", "mosquitto/data"], check=("ha", "mqtt")),
    "zwave-js-ui":   dict(tier=3, dir="zwavejsui", svc="zwavejsui", script="setup-zwave-js-ui.sh",
                          data=["zwavejsui/store"], check=("ha", "zwave_js")),
    "zigbee2mqtt":   dict(tier=3, dir="zigbee2mqtt", svc="zigbee2mqtt", script="setup-zigbee2mqtt.sh",
                          data=["zigbee2mqtt/data"], check=("ha", "mqtt")),
    "matter-server": dict(tier=3, dir="matter-server", svc="matter-server", script="setup-matter-server.sh",
                          data=["matter-server/data"], check=("ha", "matter")),
    "homeassistant": dict(tier=4, dir="homeassistant", svc="homeassistant", script="setup-homeassistant.sh",
                          data=["homeassistant/config"], check=("ha", None)),
}
# Services upgrade.sh doesn't apply, checked for "merged but not running" in --status/--weekly.
# pulled: compare the running image's digest with the pin, like SERVICES.
# built: a commit after the pin baseline (#39 step 1) that changed a pin line in these files,
#   newer than the running image's build time, means a rebuild is due. "skip" = pins in the
#   same file that belong to another service (chromium) or only to one-off helpers (alpine).
GITHUB = Path.home() / "github"
BASELINE = {"HomeAutomation": "a9db79a2", "kindle-highlights": "aa436ef", "personal-shopper": "7deeb6d",
            "restaurant-finder": "1a2af97", "RaceTimes": "3a6416e", "TripTracker": "c733cd3"}
W = "Wyse5070DebSetup/"
OTHERS = {
    "otbr":             dict(kind="pulled", repo="HomeAutomation", files=[W + "setup-mg24-production.sh"],
                             image="openthread/border-router", how="setup-mg24-production.sh (in a Claude session)"),
    "triptracker-db-1": dict(kind="pulled", repo="TripTracker", files=["docker-compose.yml"],
                             image="postgis/postgis", how="TripTracker: git pull, docker compose up -d db"),
    "claude-helper":    dict(kind="built", repo="HomeAutomation", how="setup-claude-helper.sh",
                             files=[W + "claude-helper/Dockerfile", W + "setup-claude-helper.sh"]),
    "openmessage":      dict(kind="built", repo="HomeAutomation", files=[W + "setup-openmessage.sh"],
                             skip=["linuxserver/chromium", "alpine"], how="setup-openmessage.sh"),
    "texts-mcp":        dict(kind="built", repo="HomeAutomation", files=[W + "openmessage/mcp-readonly/Dockerfile"],
                             how="setup-openmessage.sh"),
    "mcp-gateway-monarch":  dict(kind="built", repo="HomeAutomation", files=[W + "setup-mcp-gateway-monarch.sh"],
                                 how="setup-mcp-gateway-monarch.sh"),
    "mcp-gateway-todo":     dict(kind="built", repo="HomeAutomation", files=[W + "setup-mcp-gateway-todo.sh"],
                                 how="setup-mcp-gateway-todo.sh"),
    "mcp-gateway-trilium":  dict(kind="built", repo="HomeAutomation", files=[W + "setup-mcp-gateway-trilium.sh"],
                                 how="setup-mcp-gateway-trilium.sh"),
    "mcp-gateway-whatsapp": dict(kind="built", repo="HomeAutomation", files=[W + "setup-mcp-gateway-whatsapp.sh"],
                                 how="setup-mcp-gateway-whatsapp.sh"),
    "mcp-kindle":       dict(kind="built", repo="kindle-highlights", files=["deploy/Dockerfile"],
                             how="kindle-highlights deploy script"),
    "mcp-gateway-shopper":     dict(kind="built", repo="personal-shopper", files=["deploy/Dockerfile"],
                                    how="personal-shopper deploy script"),
    "mcp-gateway-restaurants": dict(kind="built", repo="restaurant-finder", files=["deploy/Dockerfile"],
                                    how="restaurant-finder deploy script"),
    "racetimes":        dict(kind="built", repo="RaceTimes", files=["Dockerfile"], how="RaceTimes deploy/setup-racetimes.sh"),
    "triptracker-app-1": dict(kind="built", repo="TripTracker", files=["Dockerfile"], how="TripTracker deploy"),
}
GIT_REF = "HEAD"  # --weekly reads what has merged (@{u} after a fetch) without touching the checkouts


def read_file(repo: Path, rel: str) -> str:
    if GIT_REF == "HEAD":
        return (repo / rel).read_text()
    return sh("git", "show", f"{GIT_REF}:{rel}", cwd=repo)


PIN_LINE = re.compile(r"@sha256:[a-f0-9]{64}|_VERSION=|PINNED_REF=")
HA_DOMAINS_ALWAYS = ["mqtt", "zwave_js", "matter", "otbr"]  # must be loaded after an HA upgrade
HEALTH_WAIT = {1: 120, 2: 180, 3: 420, 4: 600}               # seconds to wait for healthy, by tier
UNAVAILABLE_SLACK = 2                                        # extra unavailable entities tolerated


def log(msg: str) -> None:
    print(f"{dt.datetime.now():%H:%M:%S} {msg}", flush=True)


def sh(*args: str, check: bool = True, cwd: Path | None = None) -> str:
    r = subprocess.run(args, cwd=cwd, text=True, capture_output=True)
    if check and r.returncode:
        raise RuntimeError(f"{' '.join(args[:4])}... failed: {(r.stderr or r.stdout).strip()[-600:]}")
    return r.stdout.strip()


# ---- pins and what's running ----------------------------------------------------------------------------

def repo_of(image: str) -> str:
    image = image.split("@", 1)[0]
    if ":" in image.rsplit("/", 1)[-1]:
        image = image.rsplit(":", 1)[0]
    return re.sub(r"^(docker\.io/)?(library/)?", "", image)


def compose_file(s: dict) -> Path:
    return APPDATA / s["dir"] / "docker-compose.yml"


def compose_image(s: dict) -> str:
    cfg = json.loads(sh("docker", "compose", "-f", str(compose_file(s)), "config", "--format", "json"))
    return cfg["services"][s["svc"]]["image"]


def pin_for(s: dict) -> str:
    want = repo_of(compose_image(s))
    pins = {m.group(0) for m in REF.finditer(read_file(HA_REPO, W + s["script"])) if repo_of(m.group(0)) == want}
    if len(pins) != 1:
        raise RuntimeError(f"expected one {want} pin in {s['script']}, found {len(pins)}")
    return pins.pop()


def running_image_id(s: dict) -> str | None:
    out = sh("docker", "inspect", "-f", "{{.Image}}", s["svc"], check=False)
    return out or None


def is_current(s: dict, pin: str) -> bool:
    iid = running_image_id(s)
    if not iid:
        return False
    digests = json.loads(sh("docker", "image", "inspect", "-f", "{{json .RepoDigests}}", iid))
    return any(d.endswith(pin.split("@", 1)[1]) for d in digests)


def version_of(ref: str) -> str:
    m = REF.search(ref)
    return m.group(2) if m else ref.rsplit(":", 1)[-1]


def running_version(s: dict) -> str:
    iid = running_image_id(s)
    if not iid:
        return "not running"
    labels = json.loads(sh("docker", "image", "inspect", "-f", "{{json .Config.Labels}}", iid)) or {}
    return labels.get("org.opencontainers.image.version") or version_of(compose_image(s))


# ---- health ----------------------------------------------------------------------------------------------

def ha_token() -> str:
    for line in HA_ENV.read_text().splitlines():
        if line.startswith("HA_TOKEN="):
            return line.split("=", 1)[1].strip()
    raise RuntimeError("no HA_TOKEN in homeassistant/.env")


def ha(path: str, body: dict | None = None):
    req = urllib.request.Request(f"http://localhost:8123{path}", method="POST" if body else "GET",
                                 data=json.dumps(body).encode() if body else None,
                                 headers={"Authorization": f"Bearer {ha_token()}", "Content-Type": "application/json"})
    with urllib.request.urlopen(req, timeout=20) as r:
        raw = r.read().decode()
    return json.loads(raw) if raw.strip()[:1] in "[{" else raw


def ha_snapshot(domain: str | None) -> dict:
    """Loaded state of the relevant config entries and unavailable-entity count."""
    entries = ha("/api/config/config_entries/entry")
    doms = [domain] if domain else HA_DOMAINS_ALWAYS
    states = {d: sorted({e["state"] for e in entries if e["domain"] == d}) for d in doms}
    tmpl = ("{{ integration_entities('%s') | select('is_state','unavailable') | list | count }}" % domain
            if domain else "{{ states | selectattr('state','eq','unavailable') | list | count }}")
    return {"entries": states, "unavailable": int(str(ha("/api/template", {"template": tmpl})).strip())}


def http_ok(url: str) -> bool:
    try:
        with urllib.request.urlopen(url, timeout=10) as r:
            return r.status < 400
    except Exception:
        return False


def container_ok(name: str) -> tuple[bool, str]:
    out = sh("docker", "inspect", "-f",
             "{{.State.Running}} {{.State.Restarting}} {{.RestartCount}} "
             "{{if .State.Health}}{{.State.Health.Status}}{{else}}none{{end}}", name, check=False)
    if not out:
        return False, "container missing"
    running, restarting, restarts, health = out.split()
    if running != "true" or restarting == "true" or restarts != "0":
        return False, f"running={running} restarting={restarting} restarts={restarts}"
    if health not in ("healthy", "none"):
        return False, f"healthcheck {health}"
    return True, "up"


def wait_healthy(s: dict, before: dict | None) -> tuple[bool, str]:
    deadline = time.time() + HEALTH_WAIT[s["tier"]]
    why = "not checked"
    stable_since = None
    while time.time() < deadline:
        ok, why = container_ok(s["svc"])
        if ok and s["check"]:
            kind, arg = s["check"]
            if kind == "http":
                ok, why = http_ok(arg), f"HTTP {arg}"
            else:
                try:
                    now = ha_snapshot(arg)
                    bad = {d: st for d, st in now["entries"].items() if st != ["loaded"]}
                    extra = now["unavailable"] - (before or now)["unavailable"]
                    ok = not bad and extra <= UNAVAILABLE_SLACK
                    why = f"HA entries {bad or 'loaded'}, unavailable {now['unavailable']} (before {(before or now)['unavailable']})"
                except Exception as exc:
                    ok, why = False, f"HA not answering: {type(exc).__name__}"
        if ok:
            stable_since = stable_since or time.time()
            if time.time() - stable_since >= 30:  # healthy and still up 30 s later
                return True, why
        else:
            stable_since = None
        time.sleep(10)
    return False, why


# ---- rollback points --------------------------------------------------------------------------------------

def alpine() -> str:
    for f in sorted(SETUP.glob("setup-*.sh")):
        for m in REF.finditer(f.read_text()):
            if repo_of(m.group(0)) == "alpine":
                return m.group(0)
    raise RuntimeError("no alpine pin found for the copy helper")


def root_copy(src: Path, dst: Path) -> None:
    """cp -a src/. dst/ as root (data dirs hold root-owned files)."""
    sh("docker", "run", "--rm", "-v", f"{src}:/s:ro", "-v", f"{dst}:/d", alpine(), "cp", "-a", "/s/.", "/d/")


def root_replace(src: Path, dst: Path) -> None:
    """Make dst an exact copy of src (as root)."""
    sh("docker", "run", "--rm", "-v", f"{src}:/s:ro", "-v", f"{dst}:/d", alpine(), "sh", "-c",
       "find /d -mindepth 1 -maxdepth 1 -exec rm -rf {} + && cp -a /s/. /d/")


def root_rm(path: Path) -> None:
    sh("docker", "run", "--rm", "-v", f"{path.parent}:/p", alpine(), "rm", "-rf", f"/p/{path.name}")


def write_compose(f: Path, text: str) -> None:
    """Validate text, then swap it in for compose file f, keeping owner and mode. Done as root:
    mosquitto's folder belongs to uid 1883, so mwilkie can't write there (2027-01-02: the
    upgrade died here with the broker stopped)."""
    with tempfile.TemporaryDirectory() as d:
        new = Path(d) / f.name
        new.write_text(text)
        sh("docker", "compose", "--project-directory", str(f.parent), "-f", str(new), "config", "-q")
        sh("docker", "run", "--rm", "-v", f"{d}:/s:ro", "-v", f"{f.parent}:/d", alpine(), "sh", "-c",
           'cp -p "/d/$0" "/d/$0.new" && cat "/s/$0" > "/d/$0.new" && mv "/d/$0.new" "/d/$0"', f.name)


def set_image(s: dict, image: str) -> None:
    """Point the service's image: line in the live compose file at image."""
    f = compose_file(s)
    lines, out, in_svc = f.read_text().splitlines(keepends=True), [], False
    done = False
    for line in lines:
        m = re.match(r"^  (\S[^:]*):\s*$", line)
        if m:
            in_svc = m.group(1) == s["svc"]
        if in_svc and not done and re.match(r"^\s{4}image:", line):
            line, done = f"    image: {image}\n", True
        out.append(line)
    if not done:
        raise RuntimeError(f"no image: line for {s['svc']} in {f}")
    write_compose(f, "".join(out))


def load_state() -> dict:
    return json.loads(STATE_FILE.read_text()) if STATE_FILE.exists() else {"points": {}, "history": []}


def save_state(st: dict) -> None:
    tmp = STATE_FILE.with_suffix(".tmp")
    tmp.write_text(json.dumps(st, indent=1))
    tmp.replace(STATE_FILE)


def drop_point(p: dict) -> None:
    sh("docker", "rmi", p["tag"], check=False)
    d = Path(p["dir"])
    if d.exists():
        root_rm(d)


def prune(st: dict) -> None:
    cutoff = dt.datetime.now() - dt.timedelta(days=KEEP_DAYS)
    for name, p in list(st["points"].items()):
        if dt.datetime.fromisoformat(p["made"]) < cutoff:
            log(f"{name}: rollback point from {p['made'][:10]} is past {KEEP_DAYS} days; deleting")
            drop_point(p)
            del st["points"][name]


# ---- upgrade / rollback ---------------------------------------------------------------------------------

def compose(s: dict, *args: str) -> str:
    return sh("docker", "compose", "-f", str(compose_file(s)), *args)


def restore(s: dict, p: dict) -> tuple[bool, str]:
    compose(s, "stop", s["svc"])
    for rel in s["data"]:
        root_replace(Path(p["dir"]) / rel.replace("/", "__"), APPDATA / rel)
    # The saved compose file names the old image exactly as before; that image is still
    # local (the rollback tag holds it), so nothing is pulled and nothing points at the
    # rollback tag, which is deleted after KEEP_DAYS.
    write_compose(compose_file(s), (Path(p["dir"]) / "docker-compose.yml").read_text())
    compose(s, "up", "-d", s["svc"])
    return wait_healthy(s, None)


def upgrade(name: str, st: dict, drill: bool = False) -> dict:
    """drill=True: full run against the current pin, then fail the health check on purpose (tests rollback)."""
    s = SERVICES[name]
    pin = pin_for(s)
    res = {"service": name, "from": running_version(s), "to": version_of(pin),
           "when": dt.datetime.now().isoformat(timespec="seconds")}
    if is_current(s, pin) and not drill:
        return {**res, "result": "current"}
    log(f"{name}: {res['from']} -> {res['to']}: pulling {pin}")
    sh("docker", "pull", "-q", pin)
    before = ha_snapshot(s["check"][1]) if s["check"] and s["check"][0] == "ha" else None

    stamp = dt.datetime.now().strftime("%Y%m%d-%H%M%S")
    pdir = ROLLBACK_ROOT / f"{name}-{stamp}"
    pdir.mkdir(parents=True)
    old_id = running_image_id(s)
    tag = f"rollback/{name}:{stamp}"
    sh("docker", "tag", old_id, tag)
    shutil.copy2(compose_file(s), pdir / "docker-compose.yml")
    point = {"tag": tag, "dir": str(pdir), "made": dt.datetime.now().isoformat(timespec="seconds"),
             "from": res["from"], "to": res["to"], "image_id": old_id, "pin": pin}
    (pdir / "meta.json").write_text(json.dumps(point, indent=1))

    log(f"{name}: stopping, snapshotting {', '.join(s['data']) or '(no data dirs)'}")
    compose(s, "stop", s["svc"])
    try:
        for rel in s["data"]:
            dst = pdir / rel.replace("/", "__")
            dst.mkdir()
            root_copy(APPDATA / rel, dst)
    except Exception:
        compose(s, "up", "-d", s["svc"])  # compose still names the old image: back as it was
        sh("docker", "rmi", tag, check=False)
        root_rm(pdir)
        raise
    old = st["points"].get(name)
    st["points"][name] = point
    save_state(st)
    if old:
        drop_point(old)  # one rollback point per service

    log(f"{name}: starting {res['to']}")
    try:
        set_image(s, pin)
        compose(s, "up", "-d", s["svc"])
        ok, why = wait_healthy(s, before)
        if drill:
            log(f"{name}: drill: health was {'ok' if ok else 'NOT ok'} ({why}); failing on purpose")
            ok, why = False, f"drill (real check: {why})"
    except Exception as exc:
        ok, why = False, f"{type(exc).__name__}: {exc}"
    if ok:
        log(f"{name}: healthy ({why})")
        return {**res, "result": "upgraded", "detail": why}
    logs = subprocess.run(["docker", "logs", "--tail", "40", s["svc"]], text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT).stdout
    log(f"{name}: NOT healthy ({why}); rolling back to {res['from']}")
    rok, rwhy = restore(s, point)
    log(f"{name}: rollback {'healthy' if rok else 'ALSO NOT HEALTHY'} ({rwhy})")
    return {**res, "result": "rolled_back" if rok else "rollback_failed", "detail": why,
            "rollback": rwhy, "logs": logs[-4000:]}


def manual_rollback(name: str, st: dict) -> dict:
    s, p = SERVICES[name], st["points"].get(name)
    if not p:
        raise SystemExit(f"{name}: no rollback point (kept {KEEP_DAYS} days after an upgrade)")
    log(f"{name}: rolling back to {p['from']} (point {p['made']}); current data kept in {p['dir']}/replaced-*")
    for rel in s["data"]:
        keep = Path(p["dir"]) / f"replaced-{rel.replace('/', '__')}"
        keep.mkdir(exist_ok=True)
        root_copy(APPDATA / rel, keep)
    ok, why = restore(s, p)
    return {"service": name, "from": p["to"], "to": p["from"], "when": dt.datetime.now().isoformat(timespec="seconds"),
            "result": "rolled_back" if ok else "rollback_failed", "detail": why}


def image_created(iid: str) -> dt.datetime:
    raw = sh("docker", "image", "inspect", "-f", "{{.Created}}", iid)  # e.g. 2026-12-13T08:06:02.33-08:00
    return dt.datetime.fromisoformat(re.sub(r"\.\d+", "", raw).replace("Z", "+00:00"))


def other_pending(name: str, o: dict) -> str | None:
    """Why a service upgrade.sh doesn't apply is behind its pin, or None if it isn't."""
    repo = GITHUB / o["repo"]
    iid = sh("docker", "inspect", "-f", "{{.Image}}", name, check=False)
    if not iid:
        return None  # not running here: nothing to apply
    if o["kind"] == "pulled":
        text = "".join(read_file(repo, f) for f in o["files"])
        pins = {m.group(0) for m in REF.finditer(text) if repo_of(m.group(0)) == o["image"]}
        digests = json.loads(sh("docker", "image", "inspect", "-f", "{{json .RepoDigests}}", iid))
        if pins and not any(d.endswith(p.split("@", 1)[1]) for p in pins for d in digests):
            return f"pinned {', '.join(sorted(version_of(p) for p in pins))}, running image differs"
        return None
    built = image_created(iid)
    log_out = sh("git", "log", "--format=%H%x09%cI%x09%s", f"{BASELINE[o['repo']]}..{GIT_REF}", "--", *o["files"], cwd=repo)
    due = []
    for line in log_out.splitlines():
        h, when, subj = line.split("\t", 2)
        if dt.datetime.fromisoformat(when) <= built:
            continue
        diff = sh("git", "show", "-U0", "--format=", h, "--", *o["files"], cwd=repo)
        added = [l for l in diff.splitlines() if l.startswith("+") and not l.startswith("+++") and PIN_LINE.search(l)]
        added = [l for l in added if not any(k in l for k in o.get("skip", []))]
        if added:
            due.append(f"{subj} ({when[:10]})")
    return f"rebuild due: {'; '.join(due)}" if due else None


def other_rows() -> list[tuple[str, str, str]]:
    rows = []
    for name, o in OTHERS.items():
        try:
            why = other_pending(name, o)
        except Exception as exc:
            why = f"couldn't check: {type(exc).__name__}: {str(exc)[:120]}"
        if why:
            rows.append((name, why, o["how"]))
    return rows


def weekly() -> str:
    """Lines for the Sunday email: merged but not running, and open rollback points."""
    global GIT_REF
    for repo in BASELINE:
        subprocess.run(["git", "fetch", "-q"], cwd=GITHUB / repo, capture_output=True)
    GIT_REF = "@{u}"
    st, out, pending = load_state(), [], []
    for name, s in sorted(SERVICES.items(), key=lambda kv: (kv[1]["tier"], kv[0])):
        try:
            pin = pin_for(s)
            if not is_current(s, pin):
                pending.append(f"  - {name}: running {running_version(s)}, pinned {version_of(pin)} (upgrade.sh {name})")
        except Exception as exc:
            pending.append(f"  - {name}: couldn't check ({type(exc).__name__}: {str(exc)[:120]})")
    for name, why, how in other_rows():
        pending.append(f"  - {name}: {why} (apply with {how})")
    if pending:
        out.append(f"- Merged but not running on wyse yet ({len(pending)}): apply with the command shown, or ask Claude")
        out += pending
    else:
        out.append("- Everything merged is running on wyse.")
    pts = sorted(st["points"].items())
    if pts:
        out.append("- Rollback available (`upgrade.sh --rollback <service>`): " + ", ".join(
            f"{n} to {p['from']} until {(dt.datetime.fromisoformat(p['made']) + dt.timedelta(days=KEEP_DAYS)):%b %d}"
            for n, p in pts))
    bad = [h for h in st.get("history", []) if h["result"] in ("rolled_back", "rollback_failed", "failed")
           and dt.datetime.fromisoformat(h["when"]) > dt.datetime.now() - dt.timedelta(days=7)
           and "drill" not in h.get("detail", "")]
    for h in bad:
        out.append(f"- **upgrade.sh {h['service']} {h['result'].replace('_', ' ')} on {h['when'][:10]}**: {h.get('detail', '')[:200]}")
    return "\n".join(out)


def status() -> int:
    st = load_state()
    print(f"{'service':14} {'running':22} {'pinned':22} state")
    for name, s in sorted(SERVICES.items(), key=lambda kv: (kv[1]["tier"], kv[0])):
        try:
            pin = pin_for(s)
            state = "current" if is_current(s, pin) else "PENDING"
            row = (running_version(s), version_of(pin))
        except Exception as exc:
            state, row = f"error: {exc}", ("?", "?")
        p = st["points"].get(name)
        if p:
            state += f" (rollback to {p['from']} until {(dt.datetime.fromisoformat(p['made']) + dt.timedelta(days=KEEP_DAYS)):%b %d})"
        print(f"{name:14} {row[0]:22} {row[1]:22} {state}")
    rows = other_rows()
    print("\nNot applied by upgrade.sh, behind their pin:" if rows else "\nNot applied by upgrade.sh: all match their pins.")
    for name, why, how in rows:
        print(f"  {name}: {why} -> {how}")
    return 0


def main(argv: list[str]) -> int:
    if not argv or argv[0] in ("-h", "--help"):
        print(__doc__)
        return 0
    if argv[0] == "--status":
        return status()
    if argv[0] == "--weekly":
        print(weekly())
        return 0
    sh("git", "pull", "--ff-only", "-q", cwd=HA_REPO)
    st = load_state()
    prune(st)
    if argv[0] == "--rollback":
        targets, fn = argv[1:2], manual_rollback
    elif argv[0] == "--drill":
        targets, fn = argv[1:2], lambda n, st: upgrade(n, st, drill=True)
    elif argv[0] == "all":
        targets = [n for n, _ in sorted(SERVICES.items(), key=lambda kv: (kv[1]["tier"], kv[0]))]
        fn = upgrade
    else:
        targets, fn = argv[:1], upgrade
    for t in targets:
        if t not in SERVICES:
            raise SystemExit(f"unknown service {t}; known: {', '.join(SERVICES)}")
    results, failed = [], False
    for t in targets:
        try:
            r = fn(t, st)
        except Exception as exc:  # pull failure etc.: nothing was stopped unless a point exists
            r = {"service": t, "result": "failed", "detail": f"{type(exc).__name__}: {exc}",
                 "when": dt.datetime.now().isoformat(timespec="seconds")}
        results.append(r)
        if r["result"] != "current":
            st["history"] = (st.get("history", []) + [{k: v for k, v in r.items() if k != "logs"}])[-200:]
        save_state(st)
        if r["result"] not in ("current", "upgraded"):
            failed = fn is upgrade
            if failed and len(targets) > 1:
                log("stopping: later services are left as they are")
                break
    print("\n## Result")
    for r in results:
        line = f"- {r['service']}: {r['result']}"
        if r.get("from"):
            line += f" ({r['from']} -> {r['to']})"
        if r.get("detail") and r["result"] != "current":
            line += f": {r['detail']}"
        print(line)
        if r.get("logs"):
            print("  last log lines of the failed version:\n    " + "\n    ".join(r["logs"].splitlines()[-15:]))
    skipped = [t for t in targets if t not in {r["service"] for r in results}]
    if skipped:
        print(f"- not tried (stopped at first failure): {', '.join(skipped)}")
    return 1 if failed or any(r["result"] in ("failed", "rollback_failed") for r in results) else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
