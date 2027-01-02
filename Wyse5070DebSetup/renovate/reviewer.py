#!/usr/bin/env python3
"""Breaking-change reviewer for Renovate's image-update PRs (issue #39, step 5).

For every open Renovate PR in the six repos it:
  1. reads which images the PR changes and from/to which version (from the
     PR's diff: repo:version@sha256 pins, Claude Code's version, the
     WhatsApp gateway's upstream tag);
  2. collects the release notes for every version in between (sources.json:
     Home Assistant's blog "Backward-incompatible changes" + patch release
     notes, GitHub releases, a ChangeLog file, or a fixed rule);
  3. collects what wyse actually runs for that image (HA's loaded
     integrations, entities and devices; Zigbee/Z-Wave/Matter devices; the
     setup script or Dockerfile that runs it);
  4. asks Azure OpenAI (the daily brief's deployment) whether anything in
     the notes affects this setup: "affects you", "probably fine" or
     "couldn't tell", with exact quotes;
  5. posts/updates one comment on the PR and a "review: ..." label, and,
     only if sources.json "merge" is on, merges PRs that are "probably fine"
     and don't carry the waits-for-mark label (Renovate's own automerge
     stays off: this is the gate).

Deterministic where it can be: digest-only rebuilds and the rules in
sources.json need no model; HA's notes are filtered to the integrations
loaded on wyse before the model sees them (the filter is stated in the
comment). Everything it decides is kept in reviewer-state.json, which
--weekly turns into the Saturday "Image updates" email (updates_email.sh),
--summary into the Sunday health email (urgent items only).

Usage (installed in /mnt/data/appdata/renovate by setup-renovate.sh):
  reviewer.py                         review open Renovate PRs (run.sh calls this after Renovate)
  reviewer.py --pr OWNER/REPO#N       review one PR, print the comment, change nothing
  reviewer.py --dep IMAGE --from V --to V   review one update, print, change nothing
  reviewer.py --weekly                print the Saturday updates email body (markdown)
  reviewer.py --summary               print the Sunday health email's short section
"""
from __future__ import annotations

import argparse
import csv
import datetime as dt
import html
import json
import os
import re
import sys
import urllib.error
import urllib.request
from pathlib import Path

HERE = Path(__file__).resolve().parent
SOURCES = json.loads((HERE / "sources.json").read_text())
STATE_FILE = HERE / "reviewer-state.json"
REPOS = [
    "markwilkie/HomeAutomation", "markwilkie/kindle-highlights", "markwilkie/personal-shopper",
    "markwilkie/restaurant-finder", "markwilkie/RaceTimes", "markwilkie/TripTracker",
]
GH_HOSTS = Path("/mnt/data/appdata/claude-helper/home/.config/gh/hosts.yml")
AZURE_ENV = Path("/mnt/data/appdata/daily-brief-oai/config/.env")
HA_ENV = Path("/mnt/data/appdata/homeassistant/.env")
HA_URL = "http://localhost:8123"
HA_STORAGE = Path("/mnt/data/appdata/homeassistant/config/.storage")
HA_CONFIG = Path("/mnt/data/appdata/homeassistant/config")
Z2M_DIR = Path("/mnt/data/appdata/zigbee2mqtt/data")
RCP_DIR = Path("/mnt/data/appdata/otbr-rcp-firmware")

MARKER = "<!-- breaking-change-review -->"
WAIT_LABEL = "waits-for-mark"
LABELS = {"affects_you": "review: affects you", "probably_fine": "review: probably fine",
          "couldnt_tell": "review: couldn't tell"}
LABEL_COLORS = {"affects_you": "d73a4a", "probably_fine": "0e8a16", "couldnt_tell": "fbca04"}
WORDS = {"affects_you": "Affects you", "probably_fine": "Probably fine", "couldnt_tell": "Couldn't tell"}
# Bump when review logic changes: every open PR is reviewed again on the next run.
REVIEWER_VERSION = 3
RANK = {"probably_fine": 0, "couldnt_tell": 1, "affects_you": 2}
NOTES_CAP = 240_000       # characters of release notes sent to the model
KEYWORDS = re.compile(r"breaking|incompatib|remov|deprecat|renam|migrat|no longer|must |require|drop|default|config|"
                      r"option|setting|adapter|firmware|ember|ezsp|zstack|security|cve", re.I)
BLOG = re.compile(r"(https://www\.home-assistant\.io)?(/blog/\d{4}/\d\d/\d\d/release-\d+/?)")
REF = re.compile(r"(?<![\w./])([a-z0-9][a-z0-9._/-]*[a-z0-9]):([A-Za-z0-9][A-Za-z0-9._-]*)@(sha256:[a-f0-9]{64})")


def env_file(path: Path) -> dict:
    out = {}
    for line in path.read_text().splitlines():
        if "=" in line and not line.lstrip().startswith("#"):
            k, v = line.split("=", 1)
            out[k.strip()] = v.strip().strip('"').strip("'")
    return out


def gh_token() -> str:
    seen = False
    for line in GH_HOSTS.read_text().splitlines():
        if line.startswith("github.com:"):
            seen = True
        elif seen and "oauth_token:" in line:
            return line.split("oauth_token:", 1)[1].strip()
    raise SystemExit(f"no GitHub token in {GH_HOSTS}")


# ---- HTTP -----------------------------------------------------------------------------------------------

def http(url: str, method: str = "GET", body=None, headers: dict | None = None, timeout: int = 60):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(url, data=data, method=method, headers=headers or {})
    if data is not None:
        req.add_header("Content-Type", "application/json")
    with urllib.request.urlopen(req, timeout=timeout) as r:
        raw = r.read()
        return r.status, raw


_TOKEN = None


def gh(path: str, method: str = "GET", body=None, raw: bool = False):
    global _TOKEN
    _TOKEN = _TOKEN or gh_token()
    url = path if path.startswith("http") else f"https://api.github.com/{path.lstrip('/')}"
    accept = "application/vnd.github.raw" if raw else "application/vnd.github+json"
    hdr = {"Authorization": f"Bearer {_TOKEN}", "Accept": accept,
           "X-GitHub-Api-Version": "2022-11-28", "User-Agent": "wyse-image-reviewer"}
    status, data = http(url, method, body, hdr)
    if raw:
        return data.decode("utf-8", "replace")
    return json.loads(data) if data else None


def gh_pages(path: str, pages: int = 5):
    sep = "&" if "?" in path else "?"
    for p in range(1, pages + 1):
        batch = gh(f"{path}{sep}per_page=100&page={p}")
        if not batch:
            return
        yield from batch
        if len(batch) < 100:
            return


def fetch(url: str) -> str:
    _, data = http(url, headers={"User-Agent": "wyse-image-reviewer"})
    return data.decode("utf-8", "replace")


# ---- Versions ---------------------------------------------------------------------------------------------

def vnum(v: str):
    """Numeric part of a tag or version ('v2026.07.0' -> (2026, 7, 0); '3.12.16-slim' -> (3, 12, 16))."""
    m = re.match(r"^[A-Za-z@/_-]*?v?(\d+(?:\.\d+)*)", v or "")
    return tuple(int(x) for x in m.group(1).split(".")) if m else None


def is_pre(tag: str) -> bool:
    return bool(re.search(r"(alpha|beta|rc|dev|nightly|canary|next|preview)", tag, re.I))


def cmp(a, b) -> int:
    n = max(len(a), len(b))
    a, b = a + (0,) * (n - len(a)), b + (0,) * (n - len(b))
    return (a > b) - (a < b)


def update_type(old: str, new: str) -> str:
    if old == new:
        return "digest"
    a, b = vnum(old), vnum(new)
    if not a or not b:
        return "unknown"
    if a[0] != b[0]:
        return "major"
    if a[1:2] != b[1:2]:
        return "minor"
    return "patch"


# ---- What the PR changes --------------------------------------------------------------------------------

def changes_from_patch(patch: str) -> list[dict]:
    old, new = {}, {}
    special = [
        (re.compile(r'CLAUDE_CODE_VERSION[=]"?([0-9][^"\s]*)'), "@anthropic-ai/claude-code"),
        (re.compile(r'PINNED_REF="(v[^"]+)"'), "Sealjay/mcp-whatsapp"),
    ]
    unread = []
    for line in patch.splitlines():
        if line[:1] not in "+-" or line[:3] in ("+++", "---"):
            continue
        side = old if line[0] == "-" else new
        found = False
        for dep, ver, digest in REF.findall(line):
            side.setdefault(dep, (ver, digest))
            found = True
        for rx, dep in special:
            m = rx.search(line)
            if m:
                side.setdefault(dep, (m.group(1), ""))
                found = True
        # A changed pin line it can't read must not let the rest of the PR pass as reviewed.
        if line[0] == "+" and not found and re.search(r"sha256:[a-f0-9]{64}|_VERSION=|PINNED_REF=", line):
            unread.append(line[1:].strip()[:160])
    out = []
    for dep, (nv, nd) in new.items():
        if dep in old:
            ov, od = old[dep]
            if (ov, od) != (nv, nd):
                out.append({"dep": dep, "from": ov, "to": nv, "type": update_type(ov, nv)})
        else:
            unread.append(f"{dep}:{nv} (no matching old line)")
    for u in unread:
        out.append({"dep": "(unread line)", "from": "?", "to": u, "type": "unread"})
    return out


# ---- Release notes ----------------------------------------------------------------------------------------

def html_text(s: str) -> str:
    s = re.sub(r"<(script|style)[^>]*>.*?</\1>", "", s, flags=re.S)
    s = re.sub(r"<summary[^>]*>", "\n### ", s)
    s = re.sub(r"<li[^>]*>", "\n- ", s)
    s = re.sub(r"<(p|br|h[1-6]|div|tr)[^>]*>", "\n", s)
    s = html.unescape(re.sub(r"<[^>]+>", "", s))
    s = re.sub(r"[ \t]+", " ", s)
    s = re.sub(r"\n\s*\n+", "\n", s)
    return re.sub(r"### \s*\n\s*", "### ", s).strip()


def shrink(body: str, terms: list[str]) -> tuple[str, bool]:
    low_terms = [t.lower() for t in terms if t and len(t) > 2]
    keep = [ln for ln in body.splitlines()
            if ln.lstrip().startswith("#") or KEYWORDS.search(ln) or any(t in ln.lower() for t in low_terms)]
    return "\n".join(keep), True


def github_notes(repo: str, old: str, new: str, terms: list[str]) -> tuple[str, str]:
    lo, hi = vnum(old), vnum(new)
    picked = []
    for rel in gh_pages(f"repos/{repo}/releases"):
        tag = rel.get("tag_name", "")
        v = vnum(tag)
        if rel.get("prerelease") or rel.get("draft") or is_pre(tag) or not v:
            continue
        if cmp(v, lo) > 0 and cmp(v, hi) <= 0:
            picked.append((v, tag, rel.get("body") or ""))
        if cmp(v, lo) <= 0 and picked:
            break
    if not picked:
        return "", f"no GitHub releases of {repo} found between {old} and {new}"
    picked.sort()
    bodies = {tag: body for _, tag, body in picked}
    filtered = []
    # Only filter when everything wouldn't fit, biggest release first (first test: filtering
    # every long release made the model refuse to clear Zigbee2MQTT and Claude Code).
    while sum(len(b) for b in bodies.values()) > NOTES_CAP:
        tag = max((t for t in bodies if t not in filtered), key=lambda t: len(bodies[t]), default=None)
        if tag is None:
            break
        bodies[tag], cut = shrink(bodies[tag], terms)
        filtered.append(tag)
    parts = [f"## {repo} {tag}\n{bodies[tag].strip() or '(empty release notes)'}" for _, tag, _ in picked]
    cov = f"GitHub releases of {repo}: {', '.join(t for _, t, _ in picked)}"
    if filtered:
        cov += (f". Long notes ({', '.join(filtered)}) were filtered to headings, lines with breaking/config/"
                f"migration keywords and lines naming your devices")
    return "\n\n".join(parts), cov


def changelog_notes(url: str, old: str, new: str) -> tuple[str, str]:
    text = fetch(url)
    def pos(ver):
        v = ".".join(map(str, vnum(ver)))
        m = re.search(rf"(?m)^\s*(?:#+\s*)?(?:\*\*)?\[?v?{re.escape(v)}\b", text)
        return m.start() if m else -1
    a, b = pos(new), pos(old)
    if a < 0 or b < 0 or b <= a:
        return "", f"couldn't find {old} and {new} in {url}"
    return text[a:b].strip(), f"{url}, from {new} back to {old}"


def ha_components() -> set[str]:
    tok = env_file(HA_ENV)["HA_TOKEN"]
    _, data = http(f"{HA_URL}/api/config", headers={"Authorization": f"Bearer {tok}"})
    comps = set()
    for c in json.loads(data)["components"]:
        comps.update(c.split("."))
    for e in json.loads((HA_STORAGE / "core.config_entries").read_text())["data"]["entries"]:
        comps.add(e["domain"])
    return comps


def ha_notes(old: str, new: str, comps: set[str]) -> tuple[str, str, set[str]]:
    lo, hi = vnum(old), vnum(new)
    rels = []
    for rel in gh_pages("repos/home-assistant/core/releases", pages=3):
        v = vnum(rel["tag_name"])
        if rel.get("prerelease") or is_pre(rel["tag_name"]) or not v:
            continue
        if cmp(v, lo) > 0 and cmp(v, hi) <= 0:
            rels.append((v, rel["tag_name"], rel.get("body") or ""))
    if not rels:
        return "", f"no Home Assistant releases found between {old} and {new}", set()
    rels.sort()
    parts, hit_domains, dropped, cov = [], set(), 0, []
    for v, tag, body in rels:
        if len(v) >= 3 and v[2] == 0:
            m = BLOG.search(body)
            if not m:  # fall back to the changelog page, which links its release post
                try:
                    m = BLOG.search(fetch(f"https://www.home-assistant.io/changelogs/core-{v[0]}.{v[1]}/"))
                except urllib.error.URLError:
                    m = None
            if not m:
                parts.append(f"## {tag}: blog post link not found in the GitHub release")
                cov.append(f"{tag} (no blog link)")
                continue
            url = "https://www.home-assistant.io" + m.group(2)
            page = fetch(url)
            i = page.find("<h2>Backward-incompatible changes")
            j = page.find("<h2>", i + 10)
            if i < 0:
                parts.append(f"## {tag}: no 'Backward-incompatible changes' section in {url}")
                cov.append(f"{tag} (section not found)")
                continue
            blocks = re.split(r"(?=<details)", page[i:j])
            kept = [html_text(blocks[0])[:1500]]
            for blk in blocks[1:]:
                doms = set(re.findall(r"/integrations/([a-z0-9_]+)", blk))
                if not doms or doms & comps:
                    kept.append(html_text(blk))
                    hit_domains |= doms & comps
                else:
                    dropped += 1
            parts.append(f"## Home Assistant {tag}: Backward-incompatible changes ({url})\n" + "\n".join(kept))
            cov.append(f"{tag} blog")
        else:
            keep = []
            for ln in body.splitlines():
                doms = set(re.findall(r"\[([a-z0-9_]+) docs\]", ln))
                if (not doms and ln.strip()) or doms & comps:
                    keep.append(ln)
                    hit_domains |= doms & comps
            parts.append(f"## Home Assistant {tag} (patch release; only lines for integrations you run)\n" + "\n".join(keep))
            cov.append(tag)
    cov_s = (f"Home Assistant {', '.join(cov)}. Breaking-change entries for integrations not loaded on wyse were "
             f"left out ({dropped} entries); entries without an integration link were kept")
    return "\n\n".join(parts), cov_s, hit_domains


# ---- What wyse runs ---------------------------------------------------------------------------------------

def _devices_by_domain() -> dict[str, list[str]]:
    entries = {e["entry_id"]: e["domain"]
               for e in json.loads((HA_STORAGE / "core.config_entries").read_text())["data"]["entries"]}
    out: dict[str, list[str]] = {}
    for d in json.loads((HA_STORAGE / "core.device_registry").read_text())["data"]["devices"]:
        desc = " ".join(x for x in [d.get("manufacturer"), d.get("model"), d.get("model_id"),
                                    f"fw {d['sw_version']}" if d.get("sw_version") else None] if x)
        ids = d.get("config_entries") or [d.get("config_entry_id") or d.get("primary_config_entry")]
        for eid in [i for i in ids if i]:
            out.setdefault(entries.get(eid, "?"), []).append(f"{d.get('name_by_user') or d.get('name')}: {desc}")
    return out


def _yaml_redacted(path: Path) -> str:
    out, skip = [], None
    for line in path.read_text().splitlines():
        ind = len(line) - len(line.lstrip())
        if skip is not None:
            if line.strip() and ind <= skip:
                skip = None
            else:
                continue
        if re.match(r"\s*(network_key|pan_id|ext_pan_id|password|auth_token|secret|token|key)\s*:", line):
            out.append(line.split(":", 1)[0] + ": <redacted>")
            skip = ind
            continue
        out.append(line)
    return "\n".join(out)


def service_versions() -> str:
    import subprocess
    def sh(*cmd):
        try:
            return subprocess.run(cmd, capture_output=True, text=True, timeout=30).stdout.strip()
        except (OSError, subprocess.TimeoutExpired):
            return ""
    out = []
    for c in ("zwavejsui", "zigbee2mqtt", "matter-server", "otbr", "mosquitto"):
        img = sh("docker", "inspect", "-f", "{{.Config.Image}}", c)
        if img:
            out.append(f"{c} {img.split('@')[0]}")
    zs = sh("docker", "exec", "zwavejsui", "sh", "-c",
            "grep -m1 '\"version\"' /usr/src/app/node_modules/@zwave-js/server/package.json")
    zj = sh("docker", "exec", "zwavejsui", "sh", "-c",
            "grep -m1 '\"version\"' /usr/src/app/node_modules/zwave-js/package.json")
    v = lambda t: re.sub(r'[^0-9.]', '', t.split(":", 1)[-1]) if t else "unknown"
    out.append(f"Z-Wave JS UI bundles zwave-js-server {v(zs)} and zwave-js driver {v(zj)}; Home Assistant's zwave_js "
               f"integration connects to that server")
    return "; ".join(out)


def usage(kinds: list[str], files: dict[str, str], ha_domains: set[str] | None = None,
          comps: set[str] | None = None) -> tuple[str, list[str]]:
    """Text describing what wyse runs for this image, and terms (device models etc.) for filtering notes."""
    parts, terms = [], []
    devs = None
    if {"ha", "zigbee", "zwave", "matter"} & set(kinds):
        devs = _devices_by_domain()
    if "ha" in kinds:
        comps = comps or ha_components()
        parts.append("Home Assistant integrations loaded on wyse:\n" + ", ".join(sorted(comps)))
        parts.append("Services Home Assistant talks to, as running now: " + service_versions())
        reg = json.loads((HA_STORAGE / "core.entity_registry").read_text())["data"]["entities"]
        cfg_text = ""
        for p in list(HA_CONFIG.rglob("*.yaml"))[:400] + list(HA_STORAGE.glob("lovelace*")):
            try:
                cfg_text += p.read_text(errors="replace")
            except OSError:
                pass
        for dom in sorted(ha_domains or []):
            ents = [e["entity_id"] for e in reg if e.get("platform") == dom]
            used = [e for e in ents if e in cfg_text]
            parts.append(f"Integration {dom}: {len(ents)} entities"
                         + (f" ({', '.join(ents[:25])}{' …' if len(ents) > 25 else ''})" if ents else "")
                         + (f"; referenced in automations/templates/dashboards: {', '.join(used[:25])}" if used else
                            "; none referenced in automations/templates/dashboards")
                         + (f"; devices: {'; '.join(devs.get(dom, [])[:15])}" if devs and devs.get(dom) else ""))
    if "zigbee" in kinds:
        models = []
        for line in (Z2M_DIR / "database.db").read_text().splitlines():
            try:
                d = json.loads(line)
            except ValueError:
                continue
            if d.get("type") != "Coordinator":
                models.append(f"{d.get('manufName', '?')} {d.get('modelId', '?')}")
        terms += [m.split(" ", 1)[-1] for m in models] + [m.split(" ", 1)[0] for m in models]
        parts.append("Zigbee2MQTT configuration.yaml (secrets redacted):\n" + _yaml_redacted(Z2M_DIR / "configuration.yaml"))
        parts.append("Zigbee devices (manufacturer modelId): " + "; ".join(sorted(set(models))))
        parts.append("As seen by Home Assistant (MQTT): " + "; ".join((devs or {}).get("mqtt", [])[:60]))
    for kind, dom in (("zwave", "zwave_js"), ("matter", "matter")):
        if kind in kinds:
            lst = (devs or {}).get(dom, [])
            parts.append(f"{kind} devices in Home Assistant ({len(lst)}): " + "; ".join(lst[:60]))
            terms += [x.split(": ", 1)[-1] for x in lst]
    if "otbr" in kinds:
        fw = sorted(p.name for p in (RCP_DIR / "official").glob("*")) if (RCP_DIR / "official").exists() else []
        parts.append("OTBR: Sonoff MG24 dongle as RCP over USB; RCP firmware files on wyse: " + ", ".join(fw[:20])
                     + ". Home Assistant uses it through its otbr and thread integrations; Matter devices join over Thread.")
        terms += ["RCP", "spinel", "TREL", "NAT64", "DHCPv6", "backbone", "web"]
    if files:
        for name, text in files.items():
            parts.append(f"File that pins this image ({name}):\n{text[:20000]}")
    return "\n\n".join(parts), terms


def usage_fingerprint() -> str:
    """Hash of what wyse runs (integrations, devices). A reviewed PR is reviewed again when this changes,
    so adding an integration or device after a "probably fine" can't leave a stale verdict."""
    import hashlib
    h = hashlib.sha256()
    try:
        # Only what can change a verdict: loaded integrations and each device's make/model.
        # Not firmware versions, names or Zigbee last-seen data, which change all the time
        # and would re-review every open PR nightly (Mark, 2026-12-14).
        h.update(",".join(sorted(ha_components())).encode())
        makes = set()
        for d in json.loads((HA_STORAGE / "core.device_registry").read_text())["data"]["devices"]:
            makes.add(f"{d.get('manufacturer')}|{d.get('model')}|{d.get('model_id')}")
        for line in (Z2M_DIR / "database.db").read_text().splitlines():
            try:
                z = json.loads(line)
            except ValueError:
                continue
            makes.add(f"z2m|{z.get('manufName')}|{z.get('modelId')}")
        h.update(json.dumps(sorted(makes)).encode())
    except (OSError, urllib.error.URLError, KeyError, ValueError) as exc:
        return f"unavailable:{type(exc).__name__}"
    return h.hexdigest()[:16]


def live_facts(src: dict) -> str:
    """Measured values from the running container (sources.json "container" and "probe"), so "may fail
    if X" in release notes can be settled. 2027-01-02: PR #43 was put on hold over limits that
    claude-helper is nowhere near. No environment values are included, only what "probe" prints."""
    import subprocess
    name = src.get("container")
    if not name:
        return ""

    def sh(*cmd):
        try:
            r = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
        except (OSError, subprocess.TimeoutExpired) as exc:
            return f"(couldn't read: {type(exc).__name__})"
        return r.stdout.strip() if r.returncode == 0 else f"(couldn't read: exit {r.returncode})"

    def host(path):
        try:
            return Path(path).read_text().strip()
        except OSError as exc:
            return f"(couldn't read: {type(exc).__name__})"
    out = [f"Live values, measured now in the running {name} container on wyse:",
           "state: " + sh("docker", "inspect", "-f", "running={{.State.Running}}, memory cap {{.HostConfig.Memory}} "
                          "bytes (0 = none)", name),
           "memory in use: " + sh("docker", "stats", "--no-stream", "--format", "{{.MemUsage}}", name),
           "process limits (ulimit -a): " + "; ".join(
               " ".join(ln.split()) for ln in sh("docker", "exec", name, "sh", "-c", "ulimit -a").splitlines()),
           "host " + host("/proc/meminfo").splitlines()[0],
           "host vm.overcommit_memory: " + host("/proc/sys/vm/overcommit_memory")]
    for label, cmd in src.get("probe", {}).items():
        out.append(f"{label}: " + sh("docker", "exec", name, "sh", "-c", cmd))
    return "\n".join(out)


SECRET_LINE = re.compile(r"(?i)(token|password|passwd|secret|api[_-]?key|auth)(\S*\s*[:= ]\s*)\S+")


def configured_files(src: dict) -> dict[str, str]:
    """sources.json "files": live config on wyse and files in its deploy clones (~/github/<repo>/...).
    Secret-looking values are masked."""
    out = {}
    for name in src.get("files", []):
        path = Path(os.path.expanduser(name))
        try:
            text = path.read_text(errors="replace")
        except OSError as exc:
            out[name] = f"(couldn't read: {exc})"
            continue
        out[name] = SECRET_LINE.sub(lambda m: m.group(1) + m.group(2) + "<redacted>", text)
    return out


# ---- Model ------------------------------------------------------------------------------------------------

PROMPT = """You review one Docker image update for a single home server ("wyse") before it is merged.
You get: the update (image, from-version, to-version), the release notes for every version in between
(sometimes pre-filtered; the filter is described under "Coverage"), and a description of what this
server actually runs and how.

Decide whether anything in those notes affects THIS setup:
- "affects_you": at least one item plausibly breaks, removes, renames or changes the behaviour of something
  this setup uses (an integration, entity, attribute, device, config option, file, port, command) or needs
  an action before/after upgrading. Include each such item.
- "probably_fine": the notes cover every version and nothing in them touches what this setup uses.
- "couldnt_tell": notes are missing or cut for some version, or too vague to judge against this setup.

Only use "affects_you" for an item that needs an action or breaks/changes something this setup relies on.
Ordinary fixes and improvements in a subsystem this setup uses are not "affects_you": mention them in the
summary instead. Gaps in version numbers usually mean no release was published for that number; only treat
notes as missing when Coverage says so.

"Live values" (when given) are measurements from the running service. Use them to settle conditional notes
("needs at least X", "may fail if Y"): if they show the condition is met or doesn't apply, leave the item out
of the findings and say in the summary that it was checked, with the value.

Give each finding an "impact":
- "breaks": what this server runs (its files, versions or live values) SHOWS that something in use will stop
  working unless the owner acts first. Name that evidence in "affects".
- "may_break": it could break, but the information given doesn't settle it. "action" says what to check.
- "changes": nothing breaks; behaviour or a default is different afterwards.

Also list "worth_having": up to 5 improvements, fixes or new features in these notes that are relevant to
THIS setup (they fix a problem with, or add something useful for, an integration/device/option it uses).
Skip generic items and things for hardware or integrations it doesn't have. They don't change the verdict.

Rules: quote notes verbatim (short, the key sentence); never invent items; ignore new features and fixes
unless they change existing behaviour this setup relies on. Name the specific integration/device/option
from the usage that is hit. Write plain English for the owner. Keep the summary to one or two sentences."""

SCHEMA = {
    "type": "object", "additionalProperties": False,
    "required": ["verdict", "summary", "findings", "worth_having"],
    "properties": {
        "verdict": {"type": "string", "enum": ["affects_you", "probably_fine", "couldnt_tell"]},
        "summary": {"type": "string"},
        "findings": {"type": "array", "items": {
            "type": "object", "additionalProperties": False,
            "required": ["version", "quote", "impact", "affects", "action"],
            "properties": {"version": {"type": "string"}, "quote": {"type": "string"},
                           "impact": {"type": "string", "enum": ["breaks", "may_break", "changes"]},
                           "affects": {"type": "string"}, "action": {"type": "string"}}}},
        "worth_having": {"type": "array", "items": {
            "type": "object", "additionalProperties": False,
            "required": ["version", "quote", "why"],
            "properties": {"version": {"type": "string"}, "quote": {"type": "string"},
                           "why": {"type": "string"}}}},
    },
}


# Tokens this process spent; appended to the daily brief's usage.csv (same Azure
# deployment) so the Sunday health email's token section includes the reviews.
USAGE_CSV = Path("/mnt/data/appdata/daily-brief-oai/state/usage.csv")
SPENT = {"calls": 0, "input": 0, "cached": 0, "output": 0, "chars": 0}


def record_usage() -> None:
    if not SPENT["calls"]:
        return
    new = not USAGE_CSV.exists()
    with USAGE_CSV.open("a", newline="") as f:
        w = csv.writer(f)
        if new:
            w.writerow(["date", "job", "input", "cached", "output", "searches", "chars"])
        w.writerow([dt.date.today().isoformat(), "image-review", SPENT["input"], SPENT["cached"],
                    SPENT["output"], 0, SPENT["chars"]])


def ask_model(change: dict, notes: str, coverage: str, use: str) -> dict:
    from openai import OpenAI
    env = env_file(AZURE_ENV)
    client = OpenAI(base_url=env["AZURE_OPENAI_BASE_URL"], api_key=env["AZURE_OPENAI_API_KEY"])
    cut = len(notes) > NOTES_CAP
    if cut:
        notes = notes[:NOTES_CAP]
        coverage += f". NOTES CUT at {NOTES_CAP} characters: later versions are missing"
    text = (f"# Update\nImage: {change['dep']}\nFrom: {change['from']}\nTo: {change['to']}\nType: {change['type']}\n\n"
            f"# Coverage\n{coverage}\n\n# What this server runs\n{use}\n\n# Release notes\n{notes}")
    resp = client.responses.create(
        model=env.get("AZURE_OPENAI_DEPLOYMENT", "gpt-6.1-sol"), reasoning={"effort": "medium"},
        instructions=PROMPT, input=text, max_output_tokens=6000,
        text={"format": {"type": "json_schema", "name": "review", "schema": SCHEMA, "strict": True}})
    u = resp.usage
    SPENT["calls"] += 1
    if u:
        SPENT["input"] += u.input_tokens
        SPENT["cached"] += getattr(u.input_tokens_details, "cached_tokens", 0) or 0
        SPENT["output"] += u.output_tokens
    SPENT["chars"] += len(PROMPT) + len(text)
    out = json.loads(resp.output_text)
    if cut and out["verdict"] == "probably_fine":
        out["verdict"] = "couldnt_tell"
        out["summary"] += " (Notes were cut, so not every version was read.)"
    return out


BRIEF_VERSION = 3  # bump when BRIEF_PROMPT changes: rewrites every open PR's email lines (cheap, no notes)
BRIEF_PROMPT = """You turn the detailed review of one image-update PR into four short lines for the owner's
Sunday email. You get the PR title and, per image in it, the verdict, summary, findings (with the action
each needs) and worth_having items. Use only what is in the review; never add facts.

- action: what the owner should do, one imperative sentence (e.g. "Merge and apply", "Apply after the Z-Wave
  JS UI update (#51)", "Hold: update playwright in requirements.txt in the same change"). Mention a needed
  before/after step only if the review names one.
  Say "Hold" only when a finding's impact is "breaks". For "may_break", say what to check first
  ("Check X, then apply"). If only one image in the PR needs it, name that image.
- risk: one of
  high: something this setup uses breaks or stops working unless the owner acts first (an incompatible
    version requirement, a removed option or integration that is in use, a build that fails, a pinned
    dependency that must change in the same commit). Needs a finding whose impact is "breaks".
  medium: nothing is shown to break, but something "may_break" and is unchecked, there is a behaviour
    change to check afterwards or a precaution
    worth taking (a backup before a one-way migration, re-testing a feature, a default that changed).
  low: nothing in the review touches this setup, or only fixes and improvements.
  Routine precautions (a backup, a smoke test) never make a PR high on their own.
- why: the one or two facts behind that risk, one sentence, naming the device/integration/file.
- value: the single most useful improvement for this setup, one sentence; "Routine fixes only" if none.
Plain English, no quotes from the notes, each line under 30 words."""

BRIEF_SCHEMA = {
    "type": "object", "additionalProperties": False, "required": ["action", "risk", "why", "value"],
    "properties": {"action": {"type": "string"}, "risk": {"type": "string", "enum": ["low", "medium", "high"]},
                   "why": {"type": "string"}, "value": {"type": "string"}},
}


def cap_risk(brief: dict, results: list[dict]) -> dict:
    """High risk and "Hold" need a finding shown to break something; the model alone can't decide that."""
    if any(f.get("impact") == "breaks" for r in results for f in r.get("findings", [])):
        return brief
    out = dict(brief)
    if out["risk"] == "high":
        out["risk"] = "medium"
    out["action"] = re.sub(r"^hold( until)?\b[:,.]?\s*", "Check first: ", out["action"], flags=re.I)
    return out


def pr_brief(title: str, results: list[dict]) -> dict:
    """Action / risk / why / value for the Sunday email, from the stored review (no release notes)."""
    if not any(r.get("how") == "model" for r in results):  # rule-only: no model call needed
        fine = all(r["verdict"] == "probably_fine" for r in results)
        return {"action": "Merge and apply" if fine else "Look at it before merging",
                "risk": "low" if fine else "medium",
                "why": " ".join(dict.fromkeys(r["summary"] for r in results)) or "No image versions found.",
                "value": "Base-image security and bug-fix rebuilds" if fine else "Unknown"}
    from openai import OpenAI
    env = env_file(AZURE_ENV)
    client = OpenAI(base_url=env["AZURE_OPENAI_BASE_URL"], api_key=env["AZURE_OPENAI_API_KEY"])
    keep = ("dep", "from", "to", "type", "verdict", "summary", "findings", "worth_having")
    text = f"# PR\n{title}\n\n# Review\n" + json.dumps([{k: r.get(k) for k in keep} for r in results], indent=1)
    resp = client.responses.create(
        model=env.get("AZURE_OPENAI_DEPLOYMENT", "gpt-6.1-sol"), reasoning={"effort": "low"},
        instructions=BRIEF_PROMPT, input=text, max_output_tokens=2000,
        text={"format": {"type": "json_schema", "name": "brief", "schema": BRIEF_SCHEMA, "strict": True}})
    u = resp.usage
    SPENT["calls"] += 1
    if u:
        SPENT["input"] += u.input_tokens
        SPENT["cached"] += getattr(u.input_tokens_details, "cached_tokens", 0) or 0
        SPENT["output"] += u.output_tokens
    SPENT["chars"] += len(BRIEF_PROMPT) + len(text)
    return cap_risk(json.loads(resp.output_text), results)


# ---- One update -------------------------------------------------------------------------------------------

def review_change(change: dict, files: dict[str, str]) -> dict:
    dep, typ = change["dep"], change["type"]
    src = SOURCES["deps"].get(dep)
    base = {"dep": dep, "from": change["from"], "to": change["to"], "type": typ, "findings": [], "coverage": ""}
    if typ == "unread":
        return {**base, "verdict": "couldnt_tell", "how": "rule",
                "summary": "The reviewer couldn't read this changed line, so the PR isn't cleared."}
    if typ == "digest":
        return {**base, "verdict": "probably_fine", "how": "rule",
                "summary": "Same version, rebuilt image (usually base-OS security patches)."}
    if not src:
        return {**base, "verdict": "couldnt_tell", "how": "rule",
                "summary": f"No release-note source configured for {dep} (add it to renovate/sources.json)."}
    if src["notes"] == "rule":
        if not src.get("rule_types") or typ in src["rule_types"]:
            return {**base, "verdict": "probably_fine", "how": "rule", "summary": src["why"].capitalize() + "."}
        return {**base, "verdict": "couldnt_tell", "how": "rule",
                "summary": f"A {typ} update of {dep}: no release notes are read for it, so it needs a look."}
    files = {**configured_files(src), **files}
    comps = ha_components() if src["notes"] == "ha" else None
    try:
        if src["notes"] == "ha":
            notes, cov, doms = ha_notes(change["from"], change["to"], comps)
            use, _ = usage(src.get("usage", []), files, doms, comps)
        else:
            use, terms = usage(src.get("usage", []), files)
            if src["notes"] == "github":
                notes, cov = github_notes(src["repo"], change["from"], change["to"], terms)
            else:
                notes, cov = changelog_notes(src["url"], change["from"], change["to"])
    except (urllib.error.URLError, OSError, KeyError, ValueError) as exc:
        return {**base, "verdict": "couldnt_tell", "how": "error",
                "summary": f"Couldn't collect notes or usage: {type(exc).__name__}: {exc}"}
    live = live_facts(src)
    if live:
        use += "\n\n" + live
    base["coverage"] = cov
    if not notes:
        return {**base, "verdict": "couldnt_tell", "how": "rule", "summary": cov.capitalize() + "."}
    try:
        out = ask_model(change, notes, cov, use)
    except Exception as exc:  # model/network failure must not stop the other PRs
        return {**base, "verdict": "couldnt_tell", "how": "error",
                "summary": f"Model call failed: {type(exc).__name__}: {str(exc)[:200]}"}
    return {**base, **out, "how": "model"}


def pr_verdict(results: list[dict]) -> str:
    return max((r["verdict"] for r in results), key=RANK.get) if results else "couldnt_tell"


def comment_body(results: list[dict], verdict: str, sha: str, merge_note: str) -> str:
    lines = [MARKER, f"### Breaking-change review: **{WORDS[verdict]}**", ""]
    if not results:
        lines.append("Couldn't work out which image versions this PR changes.")
    for r in results:
        lines.append(f"**{r['dep']}** `{r['from']}` → `{r['to']}` ({r['type']}): **{WORDS[r['verdict']]}**. {r['summary']}")
        for f in r.get("findings", []):
            tag = {"breaks": "**Breaks.** ", "may_break": "Might break, not confirmed. "}.get(f.get("impact"), "")
            lines.append(f"- {f['version']}: > {f['quote']}  \n  {tag}Affects: {f['affects']}. Action: {f['action']}")
        if r.get("worth_having"):
            lines.append("  \n*Worth having for this setup:*")
            for w in r["worth_having"]:
                lines.append(f"- {w['version']}: > {w['quote']}  \n  {w['why']}")
        if r.get("coverage"):
            lines.append(f"<sub>Notes read: {r['coverage']}.</sub>")
        lines.append("")
    when = dt.datetime.now().astimezone().strftime("%Y-%m-%d %H:%M")
    how = "model + rules" if any(r.get("how") == "model" for r in results) else "rules only"
    lines.append(f"<sub>reviewer.py on wyse ({how}), {when}, commit {sha[:7]}. {merge_note}</sub>")
    return "\n".join(lines)


# ---- PRs ----------------------------------------------------------------------------------------------------

def load_state() -> dict:
    return json.loads(STATE_FILE.read_text()) if STATE_FILE.exists() else {"prs": {}}


def save_state(st: dict) -> None:
    tmp = STATE_FILE.with_suffix(".tmp")
    tmp.write_text(json.dumps(st, indent=1))
    tmp.replace(STATE_FILE)


def pr_files(repo: str, num: int, base: str) -> tuple[str, dict[str, str]]:
    patch, files = "", {}
    for f in gh_pages(f"repos/{repo}/pulls/{num}/files"):
        patch += f.get("patch", "") + "\n"
        try:
            files[f["filename"]] = gh(f"repos/{repo}/contents/{f['filename']}?ref={base}", raw=True)
        except urllib.error.HTTPError:
            pass
    return patch, files


def set_labels(repo: str, num: int, current: list[str], verdict: str) -> None:
    want = LABELS[verdict]
    for v, name in LABELS.items():
        if name in current and name != want:
            gh(f"repos/{repo}/issues/{num}/labels/{urllib.request.quote(name)}", "DELETE")
    if want not in current:
        try:
            gh(f"repos/{repo}/labels", "POST", {"name": want, "color": LABEL_COLORS[verdict]})
        except urllib.error.HTTPError:
            pass  # already exists
        gh(f"repos/{repo}/issues/{num}/labels", "POST", {"labels": [want]})


def upsert_comment(repo: str, num: int, body: str) -> None:
    for c in gh_pages(f"repos/{repo}/issues/{num}/comments"):
        if MARKER in (c.get("body") or ""):
            gh(f"repos/{repo}/issues/comments/{c['id']}", "PATCH", {"body": body})
            return
    gh(f"repos/{repo}/issues/{num}/comments", "POST", {"body": body})


def review_prs(only: str | None = None, write: bool = True) -> int:
    st = load_state()
    merge_on = bool(SOURCES.get("merge"))
    fp = usage_fingerprint()
    failures = 0
    for repo in REPOS:
        if only and not only.startswith(repo + "#"):
            continue
        for pr in gh_pages(f"repos/{repo}/pulls?state=open"):
            if not pr["head"]["ref"].startswith("renovate/"):
                continue
            num, sha, key = pr["number"], pr["head"]["sha"], f"{repo}#{pr['number']}"
            if only and key != only:
                continue
            labels = [l["name"] for l in pr.get("labels", [])]
            prev = st["prs"].get(key, {})
            try:
                fresh = (prev.get("sha") == sha and prev.get("fp") == fp and not fp.startswith("unavailable")
                         and prev.get("rv") == REVIEWER_VERSION)
                if fresh and prev.get("verdict") and write:
                    verdict, results = prev["verdict"], prev["results"]
                else:
                    patch, files = pr_files(repo, num, pr["base"]["ref"])
                    results = [review_change(c, files) for c in changes_from_patch(patch)]
                    verdict = pr_verdict(results)
                waits = WAIT_LABEL in labels
                will_merge = merge_on and verdict == "probably_fine" and not waits and not fp.startswith("unavailable")
                conflict = will_merge and gh(f"repos/{repo}/pulls/{num}").get("mergeable") is False
                will_merge = will_merge and not conflict
                note = ("Waits for Mark (label waits-for-mark)." if waits else
                        "Conflicts with an earlier merge: merges after Renovate rebases it (next run)." if conflict else
                        "Merging now." if will_merge else
                        "Merge is off (renovate/sources.json)." if not merge_on else "Not merged: needs a look.")
                body = comment_body(results, verdict, sha, note)
                if not write:
                    print(f"=== {key}: {pr['title']}\n{body}\n")
                    continue
                if not fresh:
                    upsert_comment(repo, num, body)
                    set_labels(repo, num, labels, verdict)
                brief = prev.get("brief") if fresh and prev.get("bv") == BRIEF_VERSION else None
                if not brief:
                    try:
                        brief = pr_brief(pr["title"], results)
                    except Exception as exc:  # the email falls back to the summary
                        print(f"{key}: brief failed: {type(exc).__name__}: {exc}", file=sys.stderr)
                rec = {"sha": sha, "fp": fp, "rv": REVIEWER_VERSION, "verdict": verdict, "results": results, "title": pr["title"],
                       "brief": brief, "bv": BRIEF_VERSION,
                       "url": pr["html_url"], "waits": waits, "opened": pr["created_at"],
                       "reviewed": prev.get("reviewed") if fresh else dt.datetime.now(dt.timezone.utc).isoformat()}
                if will_merge:
                    gh(f"repos/{repo}/pulls/{num}/merge", "PUT", {"sha": sha, "merge_method": "squash"})
                    try:
                        gh(f"repos/{repo}/git/refs/heads/{pr['head']['ref']}", "DELETE")
                    except urllib.error.HTTPError:
                        pass
                    rec["merged"] = dt.datetime.now(dt.timezone.utc).isoformat()
                st["prs"][key] = rec
            except Exception as exc:  # one PR's failure must not stop the rest
                failures += 1
                print(f"{key}: {type(exc).__name__}: {exc}", file=sys.stderr)
                st.setdefault("errors", {})[key] = f"{dt.datetime.now().isoformat()} {type(exc).__name__}: {str(exc)[:300]}"
    if write:
        st["last_run"] = dt.datetime.now(dt.timezone.utc).isoformat()
        st["last_failures"] = failures
        save_state(st)
    return failures


# ---- Sunday email ------------------------------------------------------------------------------------------

def short_title(t: str) -> str:
    t = re.sub(r"^(chore\(deps\): )?update ", "", t, flags=re.I)
    t = re.sub(r" docker tag| \(patch\)|^dependency ", "", t, flags=re.I)
    return re.sub(r"^(?:ghcr\.io/|mcr\.microsoft\.com/)?(?:[\w.-]+/)*([\w.-]+) to ", r"\1 to ", t)


def collect() -> dict:
    """What the update emails report: reviewer problems, open PRs (sorted, most
    risky first), PRs merged by the reviewer this week, updates Renovate holds
    for approval (from each repo's Dependency Dashboard issue)."""
    st = load_state()
    now = dt.datetime.now(dt.timezone.utc)
    week_ago = now - dt.timedelta(days=7)
    problems = []
    last = st.get("last_run")
    if not last or dt.datetime.fromisoformat(last) < now - dt.timedelta(days=8):  # weekly run
        problems.append(f"Reviewer hasn't run since {last or 'ever'} (check /mnt/data/appdata/renovate/logs)")
    elif st.get("last_failures"):
        problems.append(f"Reviewer: {st['last_failures']} PR(s) failed in the last run (see reviewer-state.json errors)")
    waiting, pending = [], []
    for repo in REPOS:
        for pr in gh_pages(f"repos/{repo}/pulls?state=open"):
            if pr["head"]["ref"].startswith("renovate/"):
                key = f"{repo}#{pr['number']}"
                rec = st["prs"].get(key, {})
                risk = {"high": 3, "medium": 2, "low": 1}.get((rec.get("brief") or {}).get("risk"), 2)
                waiting.append((risk * 10 + RANK.get(rec.get("verdict"), 1), key, pr, rec))
        # Renovate's dashboard issue lists updates it holds for approval (majors,
        # Python minors): a checkbox per branch, no PR until it's ticked.
        for issue in gh_pages(f"repos/{repo}/issues?state=open"):
            body = issue.get("body") or ""
            if "pull_request" in issue or "approve-branch=" not in body:
                continue
            for m in re.finditer(r"<!-- approve-branch=[^>]*-->\s*(.+)", body):
                pending.append((repo, short_title(m.group(1).strip()), issue["html_url"]))
    waiting.sort(key=lambda x: (-x[0], x[1]))
    merged = [r for r in st["prs"].values() if r.get("merged") and dt.datetime.fromisoformat(r["merged"]) > week_ago]
    return {"problems": problems, "waiting": waiting, "pending": pending, "merged": merged}


HEADLINE_PROMPT = """You write the "Bottom line" at the top of the owner's weekly image-update email for his
home server (wyse). You get every update waiting for him: its PR, the reviewer's risk/action/why/value, the
review's findings and worth-having items (with release-note quotes), and who can reach the affected service
("exposure"). Network fact: only ports 80/443 are forwarded from the internet, to Caddy; everything else is
reachable from the home network only. You also get the majors Renovate holds for approval.

Sort the updates into:
- urgent: a fix for a security hole that someone on the INTERNET could use against this setup (per exposure),
  or something on wyse that is broken now or stops working soon unless updated. Not urgent just because an
  update is risky or a release note says "security". Usually empty.
- important: a security fix reachable only from the home network, a fix for a problem this setup actually has
  (named in the review), or an update another important one depends on.
- everything else: ONE sentence under 25 words for the whole group (e.g. "Routine: no security fixes or
  breakage; apply when convenient, Z-Wave JS UI before Home Assistant."). Don't list items one by one.

Each urgent/important item: "Name (#PR): reason", under 18 words, plain English, saying who can reach it.
Describe a security problem only in the words of the quotes (don't upgrade "potentially serious" to "code
execution"). Use only the facts given; if exposure is unknown, say so. No item may appear in two lists."""

HEADLINE_SCHEMA = {
    "type": "object", "additionalProperties": False, "required": ["urgent", "important", "routine"],
    "properties": {"urgent": {"type": "array", "items": {"type": "string"}},
                   "important": {"type": "array", "items": {"type": "string"}},
                   "routine": {"type": "string"}},
}


def headline(c: dict) -> list[str]:
    """Bottom line for the top of the email: urgent / important / routine. One model call,
    reused while the waiting PRs, their reviews and the exposure facts are unchanged."""
    items = []
    for _, key, pr, rec in c["waiting"]:
        # Sorted: a set's order changes between runs, which changed the hash below, so the
        # cached headline was never reused and each run asked the model again -- and its
        # urgent list could flip (2026-12-27: Caddy #43 urgent in one run, gone the next).
        deps = sorted({r["dep"] for r in rec.get("results", [])})
        items.append({
            "pr": f"#{pr['number']}" + ("" if key.startswith("markwilkie/HomeAutomation#") else f" ({key.split('/')[1]})")
                  + f": {short_title(pr['title'])}",
            "brief": rec.get("brief"),
            "results": [{k: r.get(k) for k in ("dep", "from", "to", "verdict", "summary", "findings", "worth_having")}
                        for r in rec.get("results", [])],
            "exposure": {d: SOURCES["deps"].get(d, {}).get("exposure", "unknown") for d in deps}})
    held = [f"{r.split('/')[1]}: {t}" for r, t, _ in c["pending"]]
    if not items and not held:
        return ["- Nothing waiting."]
    text = json.dumps({"waiting": items, "held_for_approval": held}, indent=1)
    import hashlib
    h = hashlib.sha256((HEADLINE_PROMPT + text).encode()).hexdigest()[:16]
    st = load_state()
    out = (st.get("headline") or {}).get("out") if (st.get("headline") or {}).get("hash") == h else None
    if out is None:
        from openai import OpenAI
        env = env_file(AZURE_ENV)
        client = OpenAI(base_url=env["AZURE_OPENAI_BASE_URL"], api_key=env["AZURE_OPENAI_API_KEY"])
        resp = client.responses.create(
            model=env.get("AZURE_OPENAI_DEPLOYMENT", "gpt-6.1-sol"), reasoning={"effort": "medium"},
            instructions=HEADLINE_PROMPT, input=text, max_output_tokens=3000,
            text={"format": {"type": "json_schema", "name": "headline", "schema": HEADLINE_SCHEMA, "strict": True}})
        u = resp.usage
        SPENT["calls"] += 1
        if u:
            SPENT["input"] += u.input_tokens
            SPENT["cached"] += getattr(u.input_tokens_details, "cached_tokens", 0) or 0
            SPENT["output"] += u.output_tokens
        SPENT["chars"] += len(HEADLINE_PROMPT) + len(text)
        out = json.loads(resp.output_text)
        st["headline"] = {"hash": h, "out": out, "made": dt.datetime.now(dt.timezone.utc).isoformat()}
        save_state(st)
    lines = []
    if out["urgent"]:
        lines += [f"- **Urgent: {u}**" for u in out["urgent"]]
    else:
        lines.append("- **Urgent:** nothing.")
    if out["important"]:
        lines.append("- **Important, not urgent:**")
        lines += [f"  - {i}" for i in out["important"]]
    lines.append(f"- **Everything else:** {out['routine']}")
    return lines


def weekly(c: dict | None = None) -> str:
    """The Saturday "Image updates" email body (markdown)."""
    c = c or collect()
    lines = ["## Bottom line"]
    try:
        lines += headline(c)
    except Exception as exc:  # the rest of the email still goes out
        lines.append(f"- (Couldn't write the bottom line: {type(exc).__name__}: {str(exc)[:150]})")
    lines += ["", "## Image updates (Renovate + breaking-change review)"]
    lines += [f"- **{p}**" for p in c["problems"]]
    waiting = c["waiting"]
    if waiting:
        aff = sum(1 for w in waiting if w[3].get("verdict") == "affects_you")
        lines.append(f"- **{len(waiting)} update(s) waiting for you** ({aff} affect you): merge the PR on GitHub, "
                     "or ask Claude. Details and release-note quotes are in each PR's review comment.")
        for _, key, pr, rec in waiting:
            b = rec.get("brief")
            name = f"{key.split('/')[1]}: {short_title(pr['title'])}"
            if b:
                lines.append(f"  - [{name}]({pr['html_url']}): Risk {b['risk']}. {b['action']}.".replace("..", "."))
                lines.append(f"    - Why: {b['why']}")
                lines.append(f"    - Value: {b['value']}")
            else:
                v = WORDS.get(rec.get("verdict"), "Not reviewed yet")
                summ = rec["results"][0]["summary"] if len(rec.get("results") or []) == 1 else ""
                lines.append(f"  - [{name}]({pr['html_url']}): {v}. {summ}".rstrip())
    else:
        lines.append("- No PRs waiting.")
    if c["pending"]:
        lines.append(f"- Held by Renovate for approval ({len(c['pending'])}): no PR or review until you tick it "
                     "on the dashboard issue")
        for repo, title, url in c["pending"]:
            lines.append(f"  - [{repo.split('/')[1]}: {title}]({url})")
    merged = c["merged"]
    lines.append(f"- Merged on their own this week: {len(merged)}" + (":" if merged else "."))
    for r in merged:
        lines.append(f"  - [{r['title']}]({r['url']})")
    lines.append("- Merged pins change git only; nothing on wyse moves until an upgrade is applied.")
    return "\n".join(lines)


def summary(c: dict | None = None) -> str:
    """The Sunday health email's "Image updates" section: only urgent items
    (the Saturday email's bottom-line "urgent" list) and a broken reviewer,
    since that would hide urgent ones. Empty output = no section (owner
    2026-12-20: drop it from the health email unless urgent)."""
    c = c or collect()
    lines = [f"- **{p}**" for p in c["problems"]]
    if c["waiting"] or c["pending"]:
        try:
            urgent = [l for l in headline(c) if l.startswith("- **Urgent: ")]
        except Exception as exc:
            urgent = [f"- **Couldn't check image updates for urgent ones: {type(exc).__name__}** "
                      "(see the Saturday \"Image updates\" email)"]
        lines += urgent
    if not lines:
        return ""
    return "\n".join(["## Image updates"] + lines + ["- Full list in the Saturday \"Image updates\" email."])


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--pr")
    ap.add_argument("--dep")
    ap.add_argument("--from", dest="frm")
    ap.add_argument("--to")
    ap.add_argument("--weekly", action="store_true")
    ap.add_argument("--summary", action="store_true")
    a = ap.parse_args()
    if a.weekly:
        print(weekly())
        return 0
    if a.summary:
        print(summary())
        return 0
    if a.dep:
        ch = {"dep": a.dep, "from": a.frm, "to": a.to, "type": update_type(a.frm, a.to)}
        r = review_change(ch, {})
        print(comment_body([r], r["verdict"], "0000000", "(manual check, nothing posted)"))
        return 0
    if a.pr:
        return 1 if review_prs(only=a.pr, write=False) else 0
    return 1 if review_prs() else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    finally:
        record_usage()
