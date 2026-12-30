#!/usr/bin/env python3
"""Apply Mark's and Jennie's reply commands to the brief and the events email.

Runs first thing in run.sh (daily brief) and run_events.sh (events email), so
a reply sent since the last run shapes this one. A reply to a "Daily Brief"
or "Weekend & Ahead" email may hold commands, one per line:

    skip <thing>    (also: no, less)    add to the skip / leave-out list
    more <thing>    (also: add, like)   add to the likes / include list
    done <thing>    (also: handled, drop, remove)  brief only: an item I've
                    dealt with; it leaves the brief until something newer
                    than the reply's send time arrives about it (the entry
                    records the time, 2026-12-30), and the entry itself
                    is deleted after DONE_DAYS (user, 2026-12-03: so the
                    list never grows into a year of old entries)
    undo                                remove your last change
    show                                reply with the current list

For done commands the confirmation also lists the bullets of the brief
replied to that each one hides, from one small low-effort model call that
compares the done items with that brief (user, 2026-12-02; the commands
themselves are still read by code, never a model).

Replies to the events email edit the Trilium note "Events Taste Profile";
replies to the brief edit "Daily Brief Preferences". Only these commands
work: no model reads the reply (user, 2026-11-14 -- predictable, free, and
anything bigger is made directly). Anything else gets a help email; every
change gets a confirmation. Only mail from mark@ / jennie@ that Exchange
marks as sent inside this tenant (X-MS-Exchange-Organization-AuthAs:
Internal) counts, so a spoofed From can't edit anything. Trilium keeps the
previous version of a note as a revision.

State (processed ids, change history for undo): ../state/replies.json.
Ids are Graph immutable ids, which survive a move between folders: normal
ids change, so a reply deleted after it was handled came back under a new
id and was handled twice (2026-12-03). Replies received before the switch
("immutable_since" in the state) count as handled.
Never blocks the email that follows: the run scripts ignore its exit code.

Besides the start of each run, it runs on its own every 10 minutes from 7
to 9am (run_replies.sh, cron) so a confirmation comes back while the
brief is still open (user, 2026-12-03). A lock file keeps two runs from
handling the same reply at once.

Usage: replies.py [--dry-run] [--quiet]
  --dry-run  show what it would do, change nothing
  --quiet    log nothing when there's nothing new (the 10-minute checks)
"""

from __future__ import annotations

import argparse
import asyncio
import contextlib
import datetime
import fcntl
import json
import re
import sys
import time
import urllib.error
import urllib.request
from contextlib import AsyncExitStack

from mcp import ClientSession
from mcp.client.streamable_http import streamable_http_client

import brief  # MCP URLs, log()
import mail  # the one way to find mail (mail_sources.json)

STATE = brief.SCRIPT_DIR.parent / "state" / "replies.json"
LOCK = STATE.with_suffix(".lock")
LOCK_WAIT_S = 120
ALLOWED_SENDERS = {"mark@wilkiefamily.net", "jennie@wilkiefamily.net"}
LOOKBACK_DAYS = 8
DONE_DAYS = 30  # longer than any item stays in the brief (14 days asks, 10 waiting)
DONE_HEADING = "DONE"
MAX_COMMANDS = 10
MAX_THING_CHARS = 80
NOTES = {"events": "Events Taste Profile", "brief": "Daily Brief Preferences"}
# Section headings each command writes under, per note (first match wins).
SECTIONS = {
    "events": {"skip": ["SKIP"], "more": ["LIKE"]},
    "brief": {"skip": ["LEAVE OUT"], "more": ["INCLUDE"], "done": [DONE_HEADING]},
}
FEEDBACK_HEADING = "NOTES / FEEDBACK"
VERBS = {"skip": "skip", "no": "skip", "less": "skip", "more": "more", "add": "more", "like": "more",
         "done": "done", "handled": "done", "drop": "done", "remove": "done"}
# Ends every reply we send. A reply to Mark lands in his own Inbox as
# "RE: Daily Brief", so without this it would be read as a command next run.
MARKER = "(Automated reply from the brief.)"
HELP = """To adjust {what}, reply with commands, one per line or separated by commas:

- **skip** *thing* — leave it out from now on, e.g. “skip ice skating” (also: no, less)
- **more** *thing* — include more of it, e.g. “more breweries” (also: add, like)
- **done** *thing* — you’ve handled it; it leaves the brief and comes off the list after 30 days (daily brief only)
- **undo** — reverse your last change
- **show** — see the current list

Bigger changes are made directly, not by reply."""


# --- Graph -------------------------------------------------------------------

def graph_token() -> str:
    return mail.graph_token(("Mail.Read", "Mail.Send"))  # Send: the confirmation replies


def graph(method: str, path: str, body: dict | None = None) -> dict:
    req = urllib.request.Request(
        "https://graph.microsoft.com/v1.0" + path,
        method=method,
        data=json.dumps(body).encode() if body is not None else None,
        headers={
            "Authorization": f"Bearer {graph_token()}",
            "Content-Type": "application/json",
            "Prefer": mail.PREFER_IMMUTABLE,
        },
    )
    try:
        with urllib.request.urlopen(req, timeout=30) as resp:
            raw = resp.read()
            return json.loads(raw) if raw else {}
    except urllib.error.HTTPError as exc:
        raise RuntimeError(f"Graph {exc.code}: {exc.read().decode('utf-8', 'replace')[:300]}") from exc


def reply(message_id: str, text: str) -> None:
    """`text` is Markdown. Sent as HTML: Outlook treats the comment as HTML,
    so plain text lost every line break (2026-12-02: one unreadable run-on
    paragraph)."""
    graph("POST", f"/me/messages/{message_id}/reply", {"comment": to_html(text)})


def to_html(text: str) -> str:
    import markdown  # deployed venv (send_mail.py uses it too)

    body = markdown.markdown(text, extensions=["extra", "sane_lists"])
    return (f'<div style="font-family:Segoe UI,Helvetica,Arial,sans-serif;font-size:14px;line-height:1.5">'
            f'{body}<p style="font-size:12px;color:#888">{MARKER}</p></div>')


def kind_of(subject: str) -> str | None:
    s = (subject or "").lower()
    if not s.startswith(("re:", "re ")):
        return None
    if "weekend & ahead" in s or "weekend &amp; ahead" in s:
        return "events"
    if "daily brief" in s:
        return "brief"
    return None


def new_replies(done: set[str], since: str = "") -> list[dict]:
    """Replies in every folder (mail.find), so one read and deleted before the
    run still counts. `since`: ISO time; anything received at or before it
    was handled before ids were immutable."""
    hits = mail.find(days=LOOKBACK_DAYS, select="id,subject,from,receivedDateTime", immutable_ids=True)
    return sorted((m for m in hits if m["id"] not in done and kind_of(m.get("subject"))
                   and m["receivedDateTime"] > since),
                  key=lambda m: m["receivedDateTime"])


def load_state(now: datetime.datetime) -> dict:
    """The state, switched to immutable ids on first use: the old ids can't be
    matched any more, so they're dropped and everything received until now
    counts as handled."""
    state = json.loads(STATE.read_text()) if STATE.exists() else {"done": [], "history": []}
    if state.get("id_type") != "immutable":
        state.update(id_type="immutable", done=[],
                     immutable_since=now.astimezone(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"))
    return state


@contextlib.contextmanager
def locked():
    """True once this run holds the lock (waits up to LOCK_WAIT_S), else False."""
    LOCK.parent.mkdir(parents=True, exist_ok=True)
    with open(LOCK, "w") as f:
        deadline = time.monotonic() + LOCK_WAIT_S
        while True:
            try:
                fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB)
                break
            except BlockingIOError:
                if time.monotonic() > deadline:
                    yield False
                    return
                time.sleep(2)
        try:
            yield True
        finally:
            fcntl.flock(f, fcntl.LOCK_UN)


def read_reply(message_id: str) -> tuple[bool, str, str]:
    """(trusted, sender, the reply's own new text)."""
    m = graph("GET", f"/me/messages/{message_id}?$select=from,uniqueBody,internetMessageHeaders")
    sender = ((m.get("from") or {}).get("emailAddress") or {}).get("address", "").lower()
    headers = {h["name"].lower(): h["value"] for h in m.get("internetMessageHeaders") or []}
    internal = headers.get("x-ms-exchange-organization-authas", "").lower() == "internal"
    text = ((m.get("uniqueBody") or {}).get("content") or "").strip()
    return sender in ALLOWED_SENDERS and internal, sender, text


# --- Commands ----------------------------------------------------------------

_SIGNATURE = re.compile(r"^(sent from|get outlook|-- ?$|__+$|from:|on .+ wrote:)", re.I)


_COMMAND_SPLIT = re.compile(
    r"\s*[,;]\s*(?:and\s+)?(?=(?:please\s+)?(?:" + "|".join(sorted(VERBS) + ["undo", "show"]) + r")\b)", re.I)


def parse(text: str) -> tuple[list[tuple[str, str]], list[str]]:
    """([(command, thing)], lines not understood). Stops at a signature or quote."""
    commands, unknown = [], []
    segments = []
    for raw in text.splitlines():
        line = raw.strip().strip("•*-").strip()
        if not line:
            continue
        if _SIGNATURE.match(line) or line.startswith(">"):
            break
        # Several commands on one line, split at a comma or semicolon that is
        # followed by a command word: "done jennie dental plan, done geico".
        # A comma inside a thing stays ("skip wine, beer and cider bars").
        segments += [s.strip() for s in _COMMAND_SPLIT.split(line) if s.strip()]
    for line in segments:
        words = re.sub(r"^please[, ]+", "", line, flags=re.I).rstrip(".!").split(None, 1)
        verb = words[0].lower().rstrip(":,") if words else ""
        if verb in ("undo", "show") and len(words) == 1:
            commands.append((verb, ""))
        elif verb in VERBS and len(words) == 2 and 0 < len(words[1].strip()) <= MAX_THING_CHARS:
            commands.append((VERBS[verb], words[1].strip().strip('"“”')))
        else:
            unknown.append(line)
    return commands[:MAX_COMMANDS], unknown


def insert_under(note: str, headings: list[str], line: str) -> str:
    """Add `line` as the last bullet of the first section whose heading starts
    with one of `headings`; an empty "- " placeholder bullet is replaced."""
    lines = note.split("\n")
    start = next((i for i, l in enumerate(lines) if any(l.strip().upper().startswith(h) for h in headings)), None)
    if start is None:
        return note.rstrip("\n") + f"\n\n{headings[0]}\n{line}\n"
    end = start + 1
    while end < len(lines) and lines[end].strip().startswith("-"):
        end += 1
    if end - 1 > start and lines[end - 1].strip() == "-":
        lines[end - 1] = line
    else:
        lines.insert(end, line)
    return "\n".join(lines)


def remove_lines(note: str, removed: list[str]) -> str:
    lines = note.split("\n")
    for r in removed:
        if r in lines:
            lines.remove(r)
    return "\n".join(lines)


async def trilium_note(session: ClientSession, title: str) -> tuple[str, str, str]:
    """(note id, content, blobId) of the note with this exact title."""
    found = json.loads(await brief.call_mcp(session, "search_notes", {"searchCriteria": [
        {"type": "noteProperty", "property": "title", "op": "=", "value": title, "logic": "AND"}], "limit": 10}))
    match = next((n for n in found if n.get("title") == title), None)
    if not match:
        raise RuntimeError(f"Trilium note {title!r} not found")
    note = json.loads(await brief.call_mcp(session, "get_note", {"noteId": match["noteId"]}))
    return match["noteId"], note.get("content", ""), note["blobId"]


# "- 2026-12-30 14:05 thing (Mark)": the time the reply was sent, Pacific, so
# the brief shows anything newer than that moment (user, 2026-12-30). Entries
# from before then have only the date.
_DONE_ENTRY = re.compile(r"^- (\d{4}-\d{2}-\d{2})(?: \d{2}:\d{2})? ")


def _done_section(lines: list[str]) -> tuple[int, int] | None:
    """(heading index, end) of the DONE section, or None."""
    start = next((i for i, l in enumerate(lines) if l.strip().upper().startswith(DONE_HEADING)), None)
    if start is None:
        return None
    end = start + 1
    while end < len(lines) and lines[end].strip().startswith("-"):
        end += 1
    return start, end


def done_things(note: str) -> list[str]:
    """The things in DONE, lowercased, without date or who."""
    lines = note.split("\n")
    sec = _done_section(lines)
    if not sec:
        return []
    return [_DONE_ENTRY.sub("", l.strip()).rsplit(" (", 1)[0].strip().lower()
            for l in lines[sec[0] + 1:sec[1]] if _DONE_ENTRY.match(l.strip())]


def prune_done(note: str, today: datetime.date) -> tuple[str, int]:
    """Delete DONE entries older than DONE_DAYS. (new note, entries removed)"""
    lines = note.split("\n")
    sec = _done_section(lines)
    if not sec:
        return note, 0
    cutoff = (today - datetime.timedelta(days=DONE_DAYS)).isoformat()
    keep, removed = [], 0
    for l in lines[sec[0] + 1:sec[1]]:
        m = _DONE_ENTRY.match(l.strip())
        if m and m.group(1) < cutoff:
            removed += 1
        else:
            keep.append(l)
    if not removed:
        return note, 0
    return "\n".join(lines[:sec[0] + 1] + (keep or ["-"]) + lines[sec[1]:]), removed


DONE_MATCH_PROMPT = """Below is a personal daily brief email, then items the reader marked done.
The next brief will leave out every item that matches a done item by what it is
about (not exact words). For each done item, list the brief's bullets it would
hide, quoted exactly but cut to about 120 characters. A short done item like
"enterprise" means the bullet(s) about it in this brief, not every future
message from Enterprise. So also give "entry": a specific name for just what
those bullets are about (who, and the particular ask, question or problem), in
under 12 words, that would not hide other news from the same sender or about
the same subject, e.g. "enterprise" for a bullet about adding a rental driver
-> "Enterprise: the add-a-rental-driver / GEICO coverage question". If none
match, give an empty list, "entry": "", and suggest a few words that would
match the bullet they most likely meant, or "" if nothing in the brief is close.
Answer JSON only:
{"items": [{"done": "<done item as given>", "hides": ["<bullet>"], "entry": "<specific name or empty>", "suggest": "<words or empty>"}]}"""


def brief_replied_to(message_id: str) -> str:
    """The reply's full text: my commands plus the quoted brief under them."""
    m = graph("GET", f"/me/messages/{message_id}?$select=body")
    return ((m.get("body") or {}).get("content") or "")[:30000]


def match_done(things: list[str], brief_text: str) -> list[dict]:
    from openai import OpenAI  # deployed venv; tests stub this function

    client = OpenAI(base_url=brief.os.environ["AZURE_OPENAI_BASE_URL"], api_key=brief.os.environ["AZURE_OPENAI_API_KEY"])
    r = client.responses.create(
        model=brief.MODEL, reasoning={"effort": "low"}, max_output_tokens=2000, instructions=DONE_MATCH_PROMPT,
        input=f"BRIEF:\n\n{brief_text}\n\nDONE ITEMS:\n" + "\n".join(f"- {t}" for t in things))
    text = (r.output_text or "").strip().removeprefix("```json").removeprefix("```").removesuffix("```").strip()
    brief.log(f"replies: done preview usage={r.usage and (r.usage.input_tokens, r.usage.output_tokens)}")
    return json.loads(text).get("items") or []


def done_matches(things: list[str], brief_text: str) -> dict | None:
    """The model's reading of each done item against the brief replied to,
    keyed by the item lowercased; None without brief text or if it failed."""
    if not things or not brief_text.strip():
        return None
    try:
        return {(i.get("done") or "").strip().lower(): i for i in match_done(things, brief_text)}
    except Exception as exc:  # the done still goes in, as typed
        brief.log(f"replies: done preview failed: {type(exc).__name__}: {exc}")
        return None


def specific_done(thing: str, items: dict | None) -> str:
    """What to store for "done <thing>": the model's specific name for the
    bullet it matched ("done enterprise" -> "Enterprise: the
    add-a-rental-driver question"), so later news from the same sender still
    shows (2026-12-19). As typed when nothing matched or there's no answer."""
    item = (items or {}).get(thing.strip().lower()) or {}
    entry = " ".join((item.get("entry") or "").split())
    return entry if entry and item.get("hides") else thing


def done_section(things: list[str], brief_text: str, items: dict | None = None,
                 said_as: dict | None = None) -> str:
    """The Markdown confirmation for done items: one line, then one bullet
    each with what it hides in the brief replied to. Without the model's
    answer (no brief text, or the call failed) it just lists them. said_as
    maps a stored entry back to what was typed, when they differ."""
    if not things:
        return ""
    said_as = said_as or {}
    when = "They leave the brief from tomorrow and come off the list after 30 days."
    if items is None:
        items = done_matches(things, brief_text)
    if items is None:
        return f"Marked done. {when}\n\n" + "\n".join(f"- **{t}**" for t in things)
    rows, matched = [], 0
    for thing in things:
        typed = said_as.get(thing, thing)
        item = items.get(typed.strip().lower()) or {}
        hides = [h for h in item.get("hides") or [] if h]
        if hides:
            matched += 1
            stored = f" (saved as \u201c{thing}\u201d, so other news about it still shows)" if typed != thing else ""
            rows.append(f"- **{typed}**{stored} hides " + " and ".join(f"\u201c{h}\u201d" for h in hides))
        else:
            suggest = (item.get("suggest") or "").strip()
            rows.append(f"- **{thing}** matches nothing in that brief"
                        + (f". To hide what you probably meant, reply \u201cdone {suggest}\u201d" if suggest else ""))
    n = len(things)
    if matched == n:
        lead = ("Marked done. It matched a bullet in the brief you replied to." if n == 1 else
                f"Marked done. {'Both' if n == 2 else 'All ' + str(n)} matched a bullet in the brief you replied to.")
    else:
        lead = f"Marked done. {matched} of {n} matched a bullet in the brief you replied to."
    return f"{lead} {when}\n\n" + "\n".join(rows)


def apply(which: str, who: str, note: str, commands: list[tuple[str, str]], history: list[dict],
          sent: datetime.datetime | None = None):
    """Returns (new note, lines for the reply, added lines for history, show requested).
    `sent`: when the reply was sent (default now); done entries carry it to the minute."""
    sent = (sent or datetime.datetime.now(datetime.timezone.utc)).astimezone(brief.TZ)
    today = sent.date().isoformat()
    said, added, show = [], [], False
    for cmd, thing in commands:
        if cmd == "show":
            show = True
        elif cmd == "undo":
            last = next((h for h in reversed(history) if h["who"] == who and h["note"] == which and not h.get("undone")), None)
            if not last:
                said.append("Nothing of yours to undo.")
                continue
            note = remove_lines(note, last["lines"])
            last["undone"] = True
            said.append("Undone: " + "; ".join(last["summary"]))
        elif cmd == "done":
            if which != "brief":
                said.append(f"“done” only works on the daily brief, so nothing changed for: {thing}. Use “skip” here.")
                continue
            if thing.lower() in done_things(note):
                said.append(f"Already marked done: {thing}")
                continue
            entry = f"- {today} {sent:%H:%M} {thing} ({who})"
            note = insert_under(note, SECTIONS[which]["done"], entry)
            added.append({"rule": entry, "feedback": None, "done": thing, "said": f"Marked done: {thing}"})
            said.append(added[-1]["said"])
        else:
            rule = f"- {thing}"
            if rule.lower() in (l.strip().lower() for l in note.split("\n")):
                said.append(f"Already there: {thing}")
                continue
            label = "skip" if cmd == "skip" else "more"
            note = insert_under(note, SECTIONS[which][cmd], rule)
            feedback = f"- {today} {who}: {label} {thing}"
            note = insert_under(note, [FEEDBACK_HEADING], feedback)
            added.append({"rule": rule, "feedback": feedback, "said": f"{'Added to skips' if cmd == 'skip' else 'Added to likes'}: {thing}"})
            said.append(added[-1]["said"])
    return note, said, added, show


async def main(dry_run: bool, quiet: bool = False) -> None:
    with locked() as got_it:
        if not got_it:
            brief.log(f"replies: another run held the lock for {LOCK_WAIT_S}s; skipped")
            return
        await _main(dry_run, quiet)


def save_state(state: dict) -> None:
    STATE.parent.mkdir(parents=True, exist_ok=True)
    STATE.write_text(json.dumps(state, indent=1))


async def _main(dry_run: bool, quiet: bool) -> None:
    switching = STATE.exists() and json.loads(STATE.read_text()).get("id_type") != "immutable"
    state = load_state(datetime.datetime.now(datetime.timezone.utc))
    if switching:
        brief.log(f"replies: switched to immutable ids; replies before {state['immutable_since']} count as handled")
        if not dry_run:
            save_state(state)
    done = set(state["done"])
    replies = new_replies(done, state.get("immutable_since", ""))
    if not replies and not quiet:
        brief.log("replies: none new")
    async with AsyncExitStack() as stack:
        read, write = await stack.enter_async_context(streamable_http_client(brief.MCP_SERVERS["trilium"]))
        session = await stack.enter_async_context(ClientSession(read, write))
        await session.initialize()
        await expire_done(session, dry_run)
        for m in replies:
            which = kind_of(m["subject"])
            what = "the events email" if which == "events" else "the daily brief"
            try:
                trusted, sender, text = read_reply(m["id"])
                if not trusted:
                    brief.log(f"replies: skipped {m['subject']!r} from {sender or '?'} (not Mark/Jennie from inside the tenant)")
                elif MARKER in text or not text:
                    pass  # our own reply, or empty
                else:
                    who = "Jennie" if sender.startswith("jennie") else "Mark"
                    commands, unknown = parse(text)
                    brief.log(f"replies: {who} on {which}: {commands or 'no commands'}; not understood: {unknown}")
                    if dry_run:
                        pass
                    elif not commands:
                        reply(m["id"], "I only understand a few commands, so nothing was changed.\n\n" + HELP.format(what=what))
                    else:
                        # "done enterprise": store what it meant in that brief, not the bare word
                        typed_done = [t for c, t in commands if c == "done"] if which == "brief" else []
                        brief_text = brief_replied_to(m["id"]) if typed_done else ""
                        matches = done_matches(typed_done, brief_text)
                        said_as = {}
                        for i, (c, t) in enumerate(commands):
                            if c == "done" and which == "brief":
                                entry = specific_done(t, matches)
                                said_as[entry] = t
                                commands[i] = (c, entry)
                        note_id, note, blob = await trilium_note(session, NOTES[which])
                        sent = datetime.datetime.fromisoformat(m["receivedDateTime"].replace("Z", "+00:00"))
                        new_note, said, added, show = apply(which, who, note, commands, state["history"], sent)
                        if new_note != note:
                            await brief.call_mcp(session, "update_note", {
                                "noteId": note_id, "content": new_note, "expectedHash": blob, "mode": "overwrite"})
                        if added:
                            state["history"].append({"who": who, "note": which, "at": m["receivedDateTime"],
                                                     "lines": [x for a in added for x in (a["rule"], a["feedback"]) if x],
                                                     "summary": [a["said"] for a in added]})
                            state["history"] = state["history"][-50:]
                        done_things_added = [a["done"] for a in added if a.get("done")]
                        parts = []
                        if done_things_added:
                            parts.append(done_section(done_things_added, brief_text, matches, said_as))
                        other = [s for s in said if not s.startswith("Marked done: ")]
                        if other:
                            parts.append("\n".join(f"- {s}" for s in other))
                        if show:
                            parts.append(f"Current list (Trilium note \u201c{NOTES[which]}\u201d):\n\n```\n{new_note.strip()}\n```")
                        if unknown:
                            parts.append("Not understood, so ignored: " + " / ".join(f"\u201c{u}\u201d" for u in unknown[:5])
                                         + "\n\n" + HELP.format(what=what))
                        body = "\n\n".join(parts)
                        reply(m["id"], body.strip())
            except Exception as exc:  # one bad reply mustn't stop the rest, or the email after
                brief.log(f"replies: error on {m['subject']!r}: {type(exc).__name__}: {exc}")
                continue
            if not dry_run:
                done.add(m["id"])
                state["done"] = sorted(done)
                save_state(state)


async def expire_done(session: ClientSession, dry_run: bool) -> None:
    """Every run, replies or not: drop DONE entries past DONE_DAYS."""
    try:
        note_id, note, blob = await trilium_note(session, NOTES["brief"])
        new_note, removed = prune_done(note, datetime.datetime.now(brief.TZ).date())
        if removed:
            brief.log(f"replies: {removed} done entr{'y' if removed == 1 else 'ies'} past {DONE_DAYS} days removed"
                      + (" (dry run, not saved)" if dry_run else ""))
            if not dry_run:
                await brief.call_mcp(session, "update_note", {
                    "noteId": note_id, "content": new_note, "expectedHash": blob, "mode": "overwrite"})
    except Exception as exc:  # never blocks the replies or the email
        brief.log(f"replies: couldn't expire done entries: {type(exc).__name__}: {exc}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--dry-run", action="store_true")
    parser.add_argument("--quiet", action="store_true")
    args = parser.parse_args()
    asyncio.run(main(args.dry_run, args.quiet))
    sys.exit(0)
