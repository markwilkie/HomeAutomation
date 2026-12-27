#!/usr/bin/env bash
#
# weekly_health_check.sh
# Gathers memory/disk/container health for the past week and emails a
# report via the same send_mail.py used by daily-brief-cc (its own
# independent Graph OAuth grant, EMAIL_TO from ../config/.env).
#
# Deliberately NOT a Claude Code CLI job like run.sh: this is a mechanical
# report over deterministic data (sar, disk-usage.log, docker ps) with no
# synthesis or judgment call an LLM would add value to, and it avoids
# depending on the `claude login` session's one-year token (see run.sh's
# header comment on that fragility) for something that should just work.
# send_mail.py's own header makes the same point: "mail delivery isn't
# something to delegate to the model, it's a deterministic last step" --
# the same reasoning applies to the data-gathering and formatting here too.
#
# Data sources (see wyse repo history for how each was set up):
#   - Memory/CPU: sysstat (sar -r, sar -W, sar -q MEM for PSI stall), 10-min
#     samples, ~7 day retention; OOM kills from the kernel journal.
#   - Reboots: journalctl --list-boots, plus whether each predecessor boot
#     logged a clean shutdown.
#   - Disk: /var/log/disk-usage.log (setup-disk-usage-log.sh), 10-min samples.
#   - Containers: docker ps -a / docker inspect for state; restarts from
#     dockerd's journal ("restarting container"), this week only. (RestartCount
#     isn't usable: it starts over whenever dockerd starts -- measured
#     2026-12-22 -- so it's neither cumulative nor this week.)
#
# Usage:
#   ./weekly_health_check.sh            # generates and emails
#   ./weekly_health_check.sh --dry-run  # generates and prints instead

set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")"

ISSUES=0
REPORT_DATE="$(date '+%Y-%m-%d')"

# ---- Memory ------------------------------------------------------------
MEM_NOW="$(free -h | awk '/^Mem:/ {printf "%s used / %s total (%s available)", $3, $2, $7}')"

# %memused is always the 8th-from-last field on a sar -r data line,
# regardless of 12h/24h time format (AM/PM adds a column) -- see this
# script's dev notes if extending. Lines are filtered to those starting
# with a timestamp (HH:MM:SS), excluding each file's own "Average:" row,
# so multiple days' files can be concatenated and re-averaged here.
MEM_STATS="$(
  for f in $(ls -1 /var/log/sysstat/sa[0-9][0-9] 2>/dev/null | tail -7); do
    LC_ALL=C sar -r -f "$f" 2>/dev/null
  done | awk '
    /^[0-9][0-9]:[0-9][0-9]:[0-9][0-9]/ && !/Average/ && !/RESTART/ && NF >= 12 {
      val = $(NF-7)
      if (val ~ /^[0-9.]+$/) {
        sum += val; n++
        if (min == "" || val < min) min = val
        if (val > max) max = val
      }
    }
    END {
      if (n > 0) printf "%.0f %.0f %.0f", min, sum/n, max
      else print "NA NA NA"
    }
  '
)"
MEM_MIN="$(echo "$MEM_STATS" | awk '{print $1}')"
MEM_AVG="$(echo "$MEM_STATS" | awk '{print $2}')"
MEM_MAX="$(echo "$MEM_STATS" | awk '{print $3}')"

# Swap-out is informational only, never flagged. On this 3.7 GB box Linux
# routinely pages idle memory (sleeping MCP gateways, TripTracker) out to
# swap, and the daily brief's 6:30-6:50 run adds a burst most mornings --
# the week of 2026-10-11 had 19 samples >=10 pages/s (max ~0.4 MB/s) with
# 0.14% peak memory stall, no OOM kills and >=870 MB always available.
# Counting swap-out samples was flagging that as "worth a look". The real
# signals are below: memory stall time (PSI), available-memory low and
# OOM kills.
SWAP_ACTIVITY="$(
  for f in $(ls -1 /var/log/sysstat/sa[0-9][0-9] 2>/dev/null | tail -7); do
    LC_ALL=C sar -W -f "$f" 2>/dev/null
  done | awk '
    /^[0-9][0-9]:[0-9][0-9]:[0-9][0-9]/ && !/Average/ && !/RESTART/ && NF >= 3 {
      val = $NF
      if (val ~ /^[0-9.]+$/ && val+0 >= 10) { sum += val; hits++ }
    }
    END { printf "%.0f %d", sum+0, hits+0 }
  '
)"
SWAP_HITS="$(echo "$SWAP_ACTIVITY" | awk '{print $2}')"
SWAP_NOTE="${SWAP_HITS:-0} sample(s) with swap-out >=10 pages/s (informational -- mostly the 6:30 brief run; not a problem on its own)."

# Memory stall (PSI) per 10-min sample: %smem = share of time at least one
# task waited on memory, %fmem = share of time all did. Thresholds are
# far above this box's normal (peak 0.14% the week of 2026-10-11).
PSI_STATS="$(
  for f in $(ls -1 /var/log/sysstat/sa[0-9][0-9] 2>/dev/null | tail -7); do
    LC_ALL=C sar -q MEM -f "$f" 2>/dev/null
  done | awk '
    /^[0-9][0-9]:[0-9][0-9]:[0-9][0-9]/ && !/Average/ && !/RESTART/ && $5 ~ /^[0-9.]+$/ {
      if ($5 > ms) { ms = $5; ts = $1 }
      if ($9 > mf) mf = $9
    }
    END { printf "%.2f %.2f %s", ms+0, mf+0, (ts == "" ? "-" : ts) }
  '
)"
PSI_SOME="$(echo "$PSI_STATS" | awk '{print $1}')"
PSI_FULL="$(echo "$PSI_STATS" | awk '{print $2}')"
if awk -v s="$PSI_SOME" -v f="$PSI_FULL" 'BEGIN { exit !(s >= 10 || f >= 2) }'; then
  PSI_NOTE="**peak ${PSI_SOME}% of a 10-min window stalled (full ${PSI_FULL}%) -- real memory pressure.**"
  ISSUES=$((ISSUES + 1))
else
  PSI_NOTE="OK (peak ${PSI_SOME}% of any 10-min window, full ${PSI_FULL}%)."
fi

# Lowest available memory (sar -r kbavail, 3rd field in 24h C locale).
AVAIL_MIN_MB="$(
  for f in $(ls -1 /var/log/sysstat/sa[0-9][0-9] 2>/dev/null | tail -7); do
    LC_ALL=C sar -r -f "$f" 2>/dev/null
  done | awk '
    /^[0-9][0-9]:[0-9][0-9]:[0-9][0-9]/ && !/Average/ && !/RESTART/ && $3 ~ /^[0-9]+$/ {
      if (min == "" || $3 < min) min = $3
    }
    END { if (min == "") print "NA"; else printf "%.0f", min/1024 }
  '
)"
if [ "$AVAIL_MIN_MB" != "NA" ] && [ "$AVAIL_MIN_MB" -lt 300 ]; then
  AVAIL_NOTE="**low point ${AVAIL_MIN_MB} MB available -- close to running out.**"
  ISSUES=$((ISSUES + 1))
else
  AVAIL_NOTE="OK (low point ${AVAIL_MIN_MB} MB available)."
fi

# OOM kills (kernel log; mwilkie has NOPASSWD sudo for journalctl).
OOM_COUNT="$(sudo -n journalctl -k --since "7 days ago" --no-pager -q 2>/dev/null | grep -ciE 'oom-kill|out of memory' || true)"
if [ "${OOM_COUNT:-0}" -gt 0 ]; then
  OOM_NOTE="**${OOM_COUNT} OOM-killer event(s) this week.**"
  ISSUES=$((ISSUES + 1))
else
  OOM_NOTE="None."
fi

# ---- Home: urgent alerts, spa, weather station, MiniSplit, devices ----------
# home_health_check.py (copied here by setup-daily-brief-cc.sh) reads Home
# Assistant and prints markdown sections plus a last FLAGS=<n> line, counted
# here like the other sections. Green/yellow/red rules: its header comment.
# Run before the reboot check: its OUTAGES= line (grid outages, as JSON
# [start, end] pairs) tells that check which unclean reboots were the grid.
HOME_OUT="$(python3 home_health_check.py 2>&1 || true)"
HOME_FLAGS="$(printf '%s\n' "$HOME_OUT" | sed -n 's/^FLAGS=//p' | tail -1)"
OUTAGES_JSON="$(printf '%s\n' "$HOME_OUT" | sed -n 's/^OUTAGES=//p' | tail -1)"
HOME_SECTIONS="$(printf '%s\n' "$HOME_OUT" | grep -v -e '^FLAGS=' -e '^OUTAGES=')"
if ! [[ "${HOME_FLAGS:-}" =~ ^[0-9]+$ ]]; then
  HOME_SECTIONS="## Home
- **home_health_check.py failed:** $(printf '%s' "$HOME_OUT" | tail -3)"
  HOME_FLAGS=1
fi
ISSUES=$((ISSUES + HOME_FLAGS))

# ---- Reboots -------------------------------------------------------------
# A boot whose predecessor's journal ends without a clean-shutdown marker
# means the box lost power or hard-hung. 2026-10-09 had two (04:10, 05:41)
# with the ISP modem restarting at the same moments (public IP changed
# each time) -- i.e. power blips, not software.
# A reboot whose previous run stopped inside a grid outage that
# home_health_check.py found (MiniSplit + spa off too) is the grid, with
# the generator coming and going (owner 2026-12-27): listed, not flagged.
in_outage() {  # $1 = ISO time; true if inside one of OUTAGES_JSON's windows
  python3 -c 'import json, sys, datetime as d
t = d.datetime.fromisoformat(sys.argv[1])
slack = d.timedelta(minutes=5)  # the window can start at this very stop (journal times are whole seconds)
sys.exit(0 if any(d.datetime.fromisoformat(a) - slack <= t <= d.datetime.fromisoformat(b)
                  for a, b in json.loads(sys.argv[2] or "[]")) else 1)' "$1" "${OUTAGES_JSON:-[]}" 2>/dev/null
}
GRID_REBOOTS=0
WEEK_AGO_EPOCH="$(date -d '7 days ago' +%s)"
REBOOT_LINES=""
UNCLEAN=0
BOOTS_THIS_WEEK=0
while read -r IDX _ _ SDATE STIME _ _ EDATE ETIME _; do
  [[ "$IDX" =~ ^-?[0-9]+$ ]] || continue
  [ "$(date -d "$SDATE $STIME" +%s)" -ge "$WEEK_AGO_EPOCH" ] || continue
  BOOTS_THIS_WEEK=$((BOOTS_THIS_WEEK + 1))
  PREV=$((IDX - 1))
  if ! sudo -n journalctl -b "$PREV" -n 40 --no-pager -q 2>/dev/null \
      | grep -qE 'Journal stopped|systemd-shutdown|Reached target.*(Shutdown|Power-Off|Reboot)'; then
    PREV_END="$(sudo -n journalctl -b "$PREV" -n 1 --no-pager -q -o short-iso 2>/dev/null | awk '{print $1}')"
    if [ -n "$PREV_END" ] && in_outage "$PREV_END"; then
      GRID_REBOOTS=$((GRID_REBOOTS + 1))
      WHY="grid outage"
    else
      UNCLEAN=$((UNCLEAN + 1))
      WHY="power loss or hang"
    fi
    REBOOT_LINES="${REBOOT_LINES}- Booted ${SDATE} ${STIME}; previous run stopped ${PREV_END:-?} with no clean shutdown (${WHY})
"
  fi
done < <(sudo -n journalctl --list-boots --no-pager -q 2>/dev/null)
if [ "$UNCLEAN" -gt 0 ]; then
  REBOOT_NOTE="**${UNCLEAN} unexpected reboot(s) this week.** If your public IP / modem also reset at the same time, it was a power blip -- a small UPS would ride these out."
  ISSUES=$((ISSUES + 1))
elif [ "$GRID_REBOOTS" -gt 0 ]; then
  REBOOT_NOTE="No unexpected reboots: ${GRID_REBOOTS} during the grid outage (see Power), ${BOOTS_THIS_WEEK} boot(s) this week."
else
  REBOOT_NOTE="No unexpected reboots (${BOOTS_THIS_WEEK} boot(s) this week, all after clean shutdowns)."
fi
[ "$UNCLEAN" -gt 0 ] && [ "$GRID_REBOOTS" -gt 0 ] && REBOOT_NOTE="${REBOOT_NOTE} (${GRID_REBOOTS} more during the grid outage, not counted.)"

# ---- Disk ----------------------------------------------------------------
DISK_LOG="/var/log/disk-usage.log"
DISK_NOW="$(df -h / | awk 'NR==2 {print $3" used / "$2" total ("$4" available, "$5" used)"}')"
if [ -f "$DISK_LOG" ] && [ -s "$DISK_LOG" ]; then
  # logrotate rotates this log weekly at Sunday ~00:30, hours before this
  # report's Sunday 7am run, so the live file alone only ever held today
  # (the trend compared today with today until 2026-10-11). Read last
  # week's rotated file too and take the first sample from >=7 days ago.
  WEEK_AGO="$(date -d '7 days ago' '+%Y-%m-%d %H:%M:%S')"
  DISK_WEEK_AGO_LINE="$(
    { zcat -f "${DISK_LOG}.1.gz" 2>/dev/null || true; cat "$DISK_LOG"; } \
      | awk -v cutoff="$WEEK_AGO" '($1" "$2) >= cutoff { print; exit }'
  )"
  DISK_WEEK_AGO_PCT="$(echo "$DISK_WEEK_AGO_LINE" | grep -oE 'pct=[0-9]+%' | grep -oE '[0-9]+')"
  DISK_WEEK_AGO_DATE="$(echo "$DISK_WEEK_AGO_LINE" | awk '{print $1}')"
  DISK_NOW_PCT="$(df -h / | awk 'NR==2 {print $5}' | tr -d '%')"
  if [ -n "${DISK_WEEK_AGO_PCT:-}" ]; then
    DISK_DELTA=$((DISK_NOW_PCT - DISK_WEEK_AGO_PCT))
    DISK_TREND="${DISK_NOW_PCT}% now vs ${DISK_WEEK_AGO_PCT}% on ${DISK_WEEK_AGO_DATE} (change: ${DISK_DELTA} pts)"
  else
    DISK_TREND="not enough history yet to show a trend"
  fi
else
  DISK_TREND="no history yet (log just started)"
fi
if [ "${DISK_NOW_PCT:-0}" -ge 85 ]; then
  ISSUES=$((ISSUES + 1))
  DISK_FLAG="**${DISK_NOW_PCT}% used -- getting tight.**"
else
  DISK_FLAG="OK."
fi

# ---- Containers ------------------------------------------------------------
# otbr's exits are expected (see the otbr section below), so a running otbr
# isn't flagged for its restarts here -- only if it's not running.
# Restarts in the first BOOT_GRACE_MIN minutes after wyse boots aren't
# flagged: services that need the network exit until DNS answers, and
# Docker retries them (mcp-gateway-whatsapp, 3x per boot in the Dec 20-22
# outage: "lookup web.whatsapp.com on 192.168.15.1:53 ... i/o timeout").
BOOT_GRACE_MIN=10
DOCKER_RESTARTS="$(sudo -n journalctl -u docker --since "7 days ago" --no-pager -q -o short-unix 2>/dev/null \
  | grep 'msg="restarting container"' | sed -n 's/^\([0-9]*\)\..* container=\([0-9a-f]*\) .*/\1 \2/p' || true)"
BOOT_STARTS="$(sudo -n journalctl --list-boots --no-pager -q -o json 2>/dev/null \
  | python3 -c 'import json, sys; print(" ".join(str(b["first_entry"] // 1000000) for b in json.load(sys.stdin)))' 2>/dev/null || true)"
CONTAINER_LINES=""
CONTAINER_TOTAL=0
CONTAINER_FLAGGED=0
while IFS='|' read -r NAME STATUS ID; do
  [ -z "$NAME" ] && continue
  CONTAINER_TOTAL=$((CONTAINER_TOTAL + 1))
  [ "$NAME" = "otbr" ] && [ "$STATUS" = "running" ] && continue
  # This week's restarts of this container: "<at boot> <other>"
  read -r AT_BOOT OTHER < <(printf '%s\n' "$DOCKER_RESTARTS" | awk -v id="$ID" -v boots="$BOOT_STARTS" -v g="$BOOT_GRACE_MIN" '
    BEGIN { n = split(boots, b, " ") }
    $2 == id { near = 0; for (i = 1; i <= n; i++) if ($1 >= b[i] && $1 - b[i] <= g * 60) near = 1
               if (near) nb++; else no++ }
    END { printf "%d %d\n", nb, no }')
  if [ "$STATUS" != "running" ] || [ "${OTHER:-0}" -gt 0 ]; then
    CONTAINER_FLAGGED=$((CONTAINER_FLAGGED + 1))
    CONTAINER_LINES="${CONTAINER_LINES}- **${NAME}**: status=${STATUS}, ${OTHER:-0} restart(s) this week$( [ "${AT_BOOT:-0}" -gt 0 ] && echo " (+${AT_BOOT} right after wyse booted)")
"
  elif [ "${AT_BOOT:-0}" -gt 0 ]; then
    CONTAINER_LINES="${CONTAINER_LINES}- ${NAME}: ${AT_BOOT} restart(s), all within ${BOOT_GRACE_MIN} min of wyse booting (waiting for the network) -- fine
"
  fi
done < <(docker ps -a --no-trunc --format '{{.Names}}|{{.State}}|{{.ID}}')
if [ "$CONTAINER_FLAGGED" -gt 0 ]; then
  ISSUES=$((ISSUES + 1))
fi
CONTAINER_BLOCK="$(printf '%s' "$CONTAINER_LINES" | sed '/^$/d')"
[ "$CONTAINER_FLAGGED" -eq 0 ] && CONTAINER_BLOCK="${CONTAINER_BLOCK:+${CONTAINER_BLOCK}
}- All running, no unexplained restarts this week (otbr's are covered below)."

# ---- otbr exits ------------------------------------------------------------
# otbr exiting is known (the MG24 radio stops answering after a serial
# framing error; Docker restarts it), so it's flagged only on a spike or a
# change in nature. Source: failures.log, appended by otbr-watchdog as each
# exit happens ("<UTC time>\t<signature>"). The week is the 7 days before
# this run; days are local.
#   - Spike week, either of (both need >= OTBR_RATE_FLOOR exits):
#     a) more than double the average of the previous 4 weeks (a jump), or
#     b) more than double the MEDIAN week of the previous 12 weeks (stays
#        high: (a) alone went quiet the week after a jump, because the jump
#        raised its own average -- 2026-12-06 flagged 49, the next week's
#        ~44-51 wasn't). The median ignores past spike weeks.
#   - Spike day: a day with >= 8 exits and >= 3x the median day of the
#     previous 28 days (min 1).
#   - Change in nature: a signature this week never seen before. Entries
#     whose reason is unknown (log unreadable) can't count as new.
#   Backtest, Sundays Sep 6-Dec 6 2026 (fitted): flags Sep 6, Sep 13, Nov 22,
#   Nov 29, Dec 6 (49 vs 20.2, same as that email), and Dec 11 (51); the quiet
#   weeks Sep 20-Nov 15 (8-18 exits) are not flagged.
# OTBR_AS_OF=<ISO time> runs it as of that moment (backtesting).
OTBR_FAILURE_LOG="/mnt/data/appdata/otbr-log-archive/failures.log"
OTBR_RATE_FLOOR=5
OTBR_LINES="$(python3 - "$OTBR_FAILURE_LOG" "$OTBR_RATE_FLOOR" <<'EOF'
import os
import statistics
import sys
from collections import Counter
from datetime import datetime, timedelta, timezone

path, floor = sys.argv[1], int(sys.argv[2])
try:
    rows = [line.rstrip("\n").split("\t", 1) for line in open(path) if line[:1].isdigit()]
except OSError:
    print(f"- **failures.log missing ({path}) -- is otbr-watchdog running?**")
    print("FLAGS=1")
    sys.exit()
now = datetime.fromisoformat(os.environ["OTBR_AS_OF"]) if os.environ.get("OTBR_AS_OF") else datetime.now(timezone.utc)
when = lambda r: datetime.strptime(r[0], "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=timezone.utc)
rows = [r for r in rows if when(r) < now]
start = now - timedelta(days=7)
week = [r for r in rows if when(r) >= start]
before = [r for r in rows if when(r) < start]
weeks_back = lambda k: sum(1 for r in before if start - timedelta(days=7 * k) <= when(r) < start - timedelta(days=7 * (k - 1)))
avg4 = sum(weeks_back(k) for k in range(1, 5)) / 4
med12 = statistics.median(weeks_back(k) for k in range(1, 13))
day = lambda r: when(r).astimezone().date()
daily = Counter(day(r) for r in rows)
first_day = start.astimezone().date()
med_day = max(1, statistics.median(daily.get(first_day - timedelta(days=i), 0) for i in range(1, 29)))
flags = 0

fmt = lambda d: d.astimezone().strftime("%a %b %-d %H:%M")
n = len(week)
line = (f"Exits {fmt(start)} to {fmt(now)}: {n} (previous 4 weeks {avg4:.1f}/week; "
        f"typical week over the previous 12: {med12:g})")
why = []
if n >= floor and n > 2 * avg4:
    why.append(f"over double the last 4 weeks' {avg4:.1f}/week")
if n >= floor and n > 2 * med12:
    why.append(f"over double the typical week ({med12:g})")
if why:
    print(f"- **Spike: {line} -- {'; '.join(why)}.**")
    flags += 1
else:
    print(f"- {line}.")
bad = sorted((d, c) for d, c in daily.items()
             if first_day <= d <= now.astimezone().date() and c >= 8 and c >= 3 * med_day)
if bad:
    print("- **Spike days: " + ", ".join(f"{d:%a %b %-d} {c}" for d, c in bad) +
          f" (a usual day lately: {med_day:g}).**")
    flags += 1

seen = {sig for _, sig in before}
for sig, c in Counter(sig for _, sig in week).most_common():
    if sig not in seen and "reason unknown" not in sig:
        print(f"- **New kind of exit: {c} x {sig}** (never seen before this week)")
        flags += 1
    else:
        print(f"- {c} x {sig}")
print(f"FLAGS={flags}")
EOF
)"
OTBR_FLAGS="$(printf '%s\n' "$OTBR_LINES" | sed -n 's/^FLAGS=//p')"
OTBR_LINES="$(printf '%s\n' "$OTBR_LINES" | grep -v '^FLAGS=')"
if [ "${OTBR_FLAGS:-0}" -gt 0 ]; then
  ISSUES=$((ISSUES + 1))
fi

# ---- Daily brief ----------------------------------------------------------
# The Claude fallback only runs when the Azure run fails, so a lapsed
# `claude login` would go unnoticed until the day it's needed. `claude auth
# status` checks it without a model call. Same auth as run.sh: the persisted
# login, not the token in .env.
export NVM_DIR="$HOME/.nvm"
# shellcheck disable=SC1091
[ -s "$NVM_DIR/nvm.sh" ] && \. "$NVM_DIR/nvm.sh"
if (unset CLAUDE_CODE_OAUTH_TOKEN; timeout 60 claude auth status 2>/dev/null) | grep -q '"loggedIn": true'; then
  CLAUDE_NOTE="logged in"
else
  CLAUDE_NOTE="**NOT logged in** -- fix: ssh -t mwilkie@192.168.15.30, then export NVM_DIR=\$HOME/.nvm && . \"\$NVM_DIR/nvm.sh\" && claude login"
  ISSUES=$((ISSUES + 1))
fi
# claude-helper (setup-claude-helper.sh): the Remote Control session needs a
# live Claude login; the container only waits and logs when it lapses.
if ! docker ps --format '{{.Names}}' | grep -qx claude-helper; then
  HELPER_NOTE="**not running** -- fix: cd /mnt/data/appdata/claude-helper && docker compose up -d"
  ISSUES=$((ISSUES + 1))
elif docker exec claude-helper claude auth status 2>/dev/null | grep -q '"loggedIn": true'; then
  HELPER_NOTE="running, logged in"
else
  HELPER_NOTE="**NOT logged in** -- fix: ssh -t mwilkie@192.168.15.30 docker exec -it claude-helper helper-login"
  ISSUES=$((ISSUES + 1))
fi
# Tokens and web searches per job this week (daily-brief run.py and
# renovate/reviewer.py append a row per run; job "image-review" is the reviewer).
USAGE_LINES="$(python3 - /mnt/data/appdata/daily-brief-oai/state/usage.csv <<'PYEOF'
import csv, datetime, sys
from collections import defaultdict
since = (datetime.date.today() - datetime.timedelta(days=7)).isoformat()
totals = defaultdict(lambda: [0, 0, 0, 0, 0])
try:
    with open(sys.argv[1], newline="") as f:
        for row in csv.DictReader(f):
            if row["date"] >= since:
                t = totals[row["job"]]
                t[0] += 1
                for i, k in enumerate(("input", "cached", "output", "searches"), 1):
                    t[i] += int(row[k] or 0)
except FileNotFoundError:
    pass
if not totals:
    print("- No runs logged this week (usage.csv starts 2026-11-15).")
def n(x):
    return f"{x / 1e6:.2f}M" if x >= 1e6 else f"{x / 1e3:.0f}k"
for job, (runs, inp, cached, out, searches) in sorted(totals.items()):
    web = f", {searches} web searches" if searches else ""
    print(f"- {job}: {runs} run(s), {n(inp)} input tokens ({cached / max(inp, 1):.0%} cached), "
          f"{n(out)} output{web}; per run {n(inp / runs)} in")
PYEOF
)"

# ---- Claude usage ------------------------------------------------------------
# 1. Plan limits, account-wide (every install: PC, claude-helper, shopper):
#    the same numbers as Claude Code's /usage, read from api.anthropic.com
#    /api/oauth/usage with claude-helper's login (undocumented endpoint; if it
#    changes or the token is stale the line says so). One reading, at run time.
# 2. Tokens this week on wyse, per source: claude-helper and wyse-host session
#    transcripts (~/.claude/projects/**/*.jsonl, one row per API reply, deduped
#    by message id) and personal-shopper's usage_log. PC sessions aren't
#    visible from here; they are in the plan % only.
# Flag: weekly plan use >= CLAUDE_WEEK_FLAG % (default 80).
CLAUDE_WEEK_FLAG="${CLAUDE_WEEK_FLAG:-80}"
CLAUDE_LINES="$(python3 - "$CLAUDE_WEEK_FLAG" <<'PYEOF'
import glob, json, os, sqlite3, sys, time, urllib.request
from collections import defaultdict
from datetime import datetime, timedelta, timezone

flag_at = float(sys.argv[1])
flags = 0
now = datetime.now(timezone.utc)
since = now - timedelta(days=7)
def n(x):
    return f"{x / 1e6:.1f}M" if x >= 1e6 else f"{x / 1e3:.0f}k"
def local(iso):
    try:
        return datetime.fromisoformat(iso).astimezone().strftime("%a %-d %b %-I %p")
    except Exception:
        return iso

# 1. Plan limits
cred = "/mnt/data/appdata/claude-helper/home/.claude/.credentials.json"
try:
    tok = json.load(open(cred))["claudeAiOauth"]
    req = urllib.request.Request("https://api.anthropic.com/api/oauth/usage", headers={
        "Authorization": "Bearer " + tok["accessToken"], "anthropic-beta": "oauth-2025-04-20",
        "User-Agent": "claude-code"})
    u = json.load(urllib.request.urlopen(req, timeout=20))
    wk, fh = u.get("seven_day") or {}, u.get("five_hour") or {}
    week = wk.get("utilization")
    line = (f"- Plan (all installs, incl. PC): **{week:.0f}% of the weekly limit used**" if week is not None and week >= flag_at
            else f"- Plan (all installs, incl. PC): {week:.0f}% of the weekly limit used" if week is not None
            else "- Plan: weekly figure missing from the reply")
    if week is not None and week >= flag_at:
        flags += 1
    if wk.get("resets_at"):
        line += f" (resets {local(wk['resets_at'])})"
    if fh.get("utilization") is not None:
        line += f"; current 5-hour window {fh['utilization']:.0f}%"
    print(line)
except Exception as e:
    print(f"- Plan %: couldn't read ({type(e).__name__}; claude-helper logged out, or the endpoint changed)")

# 2. Tokens from session transcripts
def transcripts(root, label):
    seen, per_model, sessions = set(), defaultdict(lambda: [0, 0, 0, 0, 0]), set()
    cutoff = time.time() - 8 * 86400
    for f in glob.glob(os.path.join(root, "**", "*.jsonl"), recursive=True):
        if os.path.getmtime(f) < cutoff:
            continue
        try:
            fh = open(f, encoding="utf-8", errors="replace")
        except OSError:
            continue
        for raw in fh:
            if '"usage"' not in raw:
                continue
            try:
                d = json.loads(raw)
                m = d.get("message") or {}
                us = m.get("usage")
                ts = datetime.fromisoformat(d["timestamp"].replace("Z", "+00:00"))
            except Exception:
                continue
            if not us or ts < since:
                continue
            key = m.get("id") or d.get("uuid")
            if key in seen:
                continue
            seen.add(key)
            sessions.add(d.get("sessionId"))
            t = per_model[m.get("model") or "?"]
            t[0] += 1
            t[1] += us.get("input_tokens", 0) or 0
            t[2] += us.get("cache_creation_input_tokens", 0) or 0
            t[3] += us.get("cache_read_input_tokens", 0) or 0
            t[4] += us.get("output_tokens", 0) or 0
    return label, len(sessions), per_model

def show(label, sessions, per_model, unit="session"):
    per_model = {k: v for k, v in per_model.items() if not k.startswith("<")}
    if not per_model:
        print(f"- {label}: no Claude use this week")
        return
    parts = []
    for model, (replies, inp, cw, cr, out) in sorted(per_model.items(), key=lambda kv: -sum(kv[1][1:4])):
        total_in = inp + cw + cr
        parts.append(f"{model.replace('claude-', '')}: {n(total_in)} in ({cr / max(total_in, 1):.0%} cache reads), "
                     f"{n(out)} out, {replies} replies")
    head = f"- {label}: {sessions} {unit}{'s' if sessions != 1 else ''}; " if sessions is not None else f"- {label}: "
    print(head + "; ".join(parts))

for root, label in (("/mnt/data/appdata/claude-helper/home/.claude/projects", "claude-helper"),
                    (os.path.expanduser("~/.claude/projects"), "wyse host (claude CLI)")):
    if os.path.isdir(root):
        show(*transcripts(root, label))

# personal-shopper (Agent SDK on the plan)
db = "/mnt/data/appdata/mcp-gateway-shopper/data/shopper.db"
try:
    c = sqlite3.connect(f"file:{db}?mode=ro", uri=True)
    rows = c.execute("""select model, count(*), sum(input_tokens), sum(cache_write_tokens),
                               sum(cached_input_tokens), sum(output_tokens), count(distinct job_id)
                        from usage_log where provider = 'claude' and ts >= ? group by model""",
                     (since.isoformat(),)).fetchall()
    jobs = sum(r[6] for r in rows)
    show("personal-shopper", jobs if rows else None,
         {r[0]: [r[1], r[2] or 0, r[3] or 0, r[4] or 0, r[5] or 0] for r in rows}, unit="job")
except Exception as e:
    print(f"- personal-shopper: couldn't read usage_log ({type(e).__name__})")
print("- PC sessions: not visible from wyse (counted in the plan % above)")
print(f"FLAGS={flags}")
PYEOF
)"
CLAUDE_FLAGS="$(printf '%s\n' "$CLAUDE_LINES" | sed -n 's/^FLAGS=//p' | tail -1)"
CLAUDE_LINES="$(printf '%s\n' "$CLAUDE_LINES" | grep -v '^FLAGS=')"
ISSUES=$((ISSUES + ${CLAUDE_FLAGS:-0}))

# ---- Compose report ------------------------------------------------------
if [ "$ISSUES" -eq 0 ]; then
  STATUS_LINE="**Status: OK** -- nothing needs attention"
else
  STATUS_LINE="**Status: NEEDS ATTENTION** (${ISSUES} item(s) flagged below)"
fi

# Photo workflow (setup-photo-sync.sh): one line, always -- photo_check.py is copied here with shared/*.py
PHOTOS_LINE="$(python3 photo_check.py --weekly 2>/dev/null || echo 'Photos: check failed to run')"

# ---- Image updates (Renovate + breaking-change reviewer, issue #39) ---------
# Only when something is urgent (or the reviewer is broken, which would hide
# urgent items): reviewer.py --summary prints nothing otherwise. Everything
# else -- waiting PRs, held updates, pins not yet applied -- is only in the
# Saturday "Image updates" email (renovate/updates_email.sh). Owner
# 2026-12-16: email size; 2026-12-20: drop the section unless urgent.
RENOVATE_DIR="/mnt/data/appdata/renovate"
IMAGE_SECTION=""
if [ -f "${RENOVATE_DIR}/reviewer-state.json" ]; then
  IMAGE_SECTION="$("${RENOVATE_DIR}/venv/bin/python" "${RENOVATE_DIR}/reviewer.py" --summary 2>/dev/null)" \
    || IMAGE_SECTION="## Image updates
- **The update reviewer failed to produce its report** (run: ${RENOVATE_DIR}/venv/bin/python ${RENOVATE_DIR}/reviewer.py --summary)"
fi

BODY="$(cat <<EOF
${HOME_SECTIONS}

## Memory
- Now: ${MEM_NOW}
- Past week: min ${MEM_MIN}% / avg ${MEM_AVG}% / max ${MEM_MAX}% used
- Memory stall: ${PSI_NOTE}
- Available memory: ${AVAIL_NOTE}
- OOM kills: ${OOM_NOTE}
- Swap activity: ${SWAP_NOTE}

## Reboots
- ${REBOOT_NOTE}
$( [ -n "$REBOOT_LINES" ] && printf '%s' "$REBOOT_LINES" )

## Disk (/)
- Now: ${DISK_NOW}
- Trend: ${DISK_TREND}
- ${DISK_FLAG}

## Photos
- ${PHOTOS_LINE}

## Containers
- ${CONTAINER_TOTAL} total, ${CONTAINER_FLAGGED} flagged
${CONTAINER_BLOCK}

${IMAGE_SECTION}

## otbr (Thread border router) exits
${OTBR_LINES}

## Daily brief, events email and image reviews (Azure OpenAI)
- Claude fallback: ${CLAUDE_NOTE}
${USAGE_LINES}

## Claude helper (Remote Control)
- ${HELPER_NOTE}

## Claude usage (plan limits and tokens, last 7 days)
${CLAUDE_LINES}

---
_Generated automatically every Sunday 7:00 AM from wilkie-home-server. Sources: Home Assistant (history, logbook, statistics), sysstat, disk-usage.log, docker, otbr failures.log. **Bold** = needs attention (all listed at the top)._
EOF
)"

# Every flagged (bold) line again at the top, prefixed with its section, so the
# owner doesn't have to hunt for bold below (owner 2026-12-13). Only actionable
# items are bold; cleared alerts and OTA restarts are not.
ATTENTION="$(printf '%s\n' "$BODY" | python3 -c '
import re, sys
sec = ""
for line in sys.stdin:
    line = line.rstrip("\n")
    if line.startswith("## "):
        sec = re.sub(r"\s*\(.*\)$", "", line[3:]).split(" -- ")[0]
    elif line.startswith("- ") and "**" in line:
        text = line[2:].replace("**", "").strip()
        print(f"- {sec}: {text}" if sec else f"- {text}")
')"
if [ -n "$ATTENTION" ]; then
  N_ATT="$(printf '%s\n' "$ATTENTION" | grep -c '^- ')"
  STATUS_LINE="**Status: NEEDS ATTENTION** -- ${N_ATT} item(s):

${ATTENTION}"
elif [ "$ISSUES" -gt 0 ]; then
  STATUS_LINE="**Status: NEEDS ATTENTION** (${ISSUES} item(s) flagged below)"
fi

REPORT="# Weekly Health Report (home + wyse) -- ${REPORT_DATE}

${STATUS_LINE}

${BODY}"

if [ "${1:-}" = "--dry-run" ]; then
  echo "$REPORT"
else
  echo "$REPORT" | venv/bin/python send_mail.py --subject "Weekly Wyse Health Report - ${REPORT_DATE}"
fi
