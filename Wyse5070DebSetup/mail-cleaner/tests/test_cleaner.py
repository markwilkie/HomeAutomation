"""mail-cleaner's own logic: no network, no model. setup-mail-cleaner.sh runs it before deploying."""

import datetime
import json
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / p) for p in ("mail-cleaner", "daily-brief/azure", "daily-brief/shared")]
import cleaner  # noqa: E402

NOW = datetime.datetime(2027, 2, 10, 17, tzinfo=datetime.timezone.utc)
OK = {"list-unsubscribe-post": "List-Unsubscribe=One-Click", "authentication-results": "spf=pass; dkim=pass",
      "list-unsubscribe": "<mailto:x@y.com>, <https://y.com/u?a=1>"}


@pytest.fixture(autouse=True)
def sandbox(tmp_path, monkeypatch):
    monkeypatch.setattr(cleaner, "STATE_DIR", tmp_path)
    for name, f in (("STATE", "state.json"), ("LEDGER", "ledger.jsonl"), ("PAUSED", "PAUSED")):
        monkeypatch.setattr(cleaner, name, tmp_path / f)


def msg(addr, at="2027-02-09T10:00:00Z", id="m1"):
    return {"id": id, "subject": "Hi", "at": at, "from": addr, "name": "Some Sender"}


def moved(m, state=None):
    return [(x["group"], x["to"]) for x in cleaner.plan([m], state or cleaner.load())]


def test_decided_senders_leave_clutter():
    assert moved(msg("hello@historyfacts.com")) == [("stop", "archive")]
    for addr in ("googleplay-noreply@google.com", "email@email.monarch.com", "auto-confirm@amazon.com", ""):
        assert moved(msg(addr)) == [("rescue", "inbox")]


def test_undecided_bulk_senders_stay_but_people_go_to_the_inbox(monkeypatch):
    monkeypatch.setattr(cleaner, "headers_of", lambda mid, scope: {"list-unsubscribe": "x"} if mid == "shop" else {})
    monkeypatch.setattr(cleaner, "ask_model", lambda *_: [])
    state = cleaner.load()
    mail = [msg("new@shop.com", id="shop"), msg("friend@example.org", id="friend"), msg("weekly@example.com", id="ask")]
    cleaner.suggest(mail, state, "")
    assert [(m["id"], m["to"]) for m in cleaner.plan(mail, state)] == [("friend", "inbox")]
    cleaner.apply([("stop", "new@shop.com")], state)
    assert [(m["id"], m["to"]) for m in cleaner.plan(mail, state)] == [("shop", "archive"), ("friend", "inbox")]


def test_protected_beats_everything():
    state = cleaner.load()
    for addr in ("no-reply@rs.email.nextdoor.com", "jennie@wilkiefamily.net", "director@thirdplacecommons.org"):
        state["rules"][addr] = "stop"
        assert moved(msg(addr), state) == [("rescue", "inbox")]
        assert "protected" in cleaner.apply([("stop", addr)], state)[0]


def test_rules_reject_a_sender_listed_twice(tmp_path):
    f = tmp_path / "r.json"
    f.write_text(json.dumps({**cleaner.RULES, "rescue": {"hello@historyfacts.com": "x"}}))
    with pytest.raises(ValueError, match="historyfacts"):
        cleaner.load_rules(f)


def test_reply_rule_wins():
    state = cleaner.load()
    cleaner.apply(cleaner.parse("keep history facts")[0], state)
    assert moved(msg("hello@historyfacts.com"), state) == [("rescue", "inbox")]


def test_sender_names_and_outlook_addresses():
    state = cleaner.load()
    assert "several senders" in cleaner.apply([("stop", "amazon")], state)[0]
    assert "no sender I know" in cleaner.apply([("stop", "nobody")], state)[0]
    assert state["rules"] == {}
    assert cleaner.resolve("a@b.com<mailto:a@b.com>", state) == ["a@b.com"]


def test_parse():
    assert cleaner.parse("stop XYZ Deals\n- keep a@b.com\nrescue 7\nrescue all\npause\nthanks a lot\n\nFrom: x\nstop y") == (
        [("stop", "XYZ Deals"), ("rescue", "a@b.com"), ("undo", "7"), ("undo", "all"), ("pause", "")], ["thanks a lot"])


def test_one_click_needs_verified_https():
    assert cleaner.one_click_url(OK) == "https://y.com/u?a=1"
    assert cleaner.one_click_url({**OK, "authentication-results": "dkim=fail"}) is None
    assert cleaner.one_click_url({**OK, "list-unsubscribe-post": ""}) is None
    assert cleaner.one_click_url({**OK, "list-unsubscribe": "<http://y.com/u>"}) is None


@pytest.mark.parametrize("url", ["https://192.168.15.30/x", "https://127.0.0.1/", "http://8.8.8.8/", "https://8.8.8.8:8443/"])
def test_unsubscribe_never_reaches_the_home_network(url):
    assert not cleaner.public_host(url)


def test_unsubscribe_once_then_flag_when_ignored(monkeypatch):
    calls = []
    monkeypatch.setattr(cleaner, "headers_of", lambda *_: OK)
    monkeypatch.setattr(cleaner, "post_unsubscribe", lambda url: calls.append(url) or True)
    state = cleaner.load()
    m = {**msg("hello@historyfacts.com"), "group": "stop"}
    jan4 = datetime.datetime(2027, 1, 4, 17, tzinfo=datetime.timezone.utc)
    cleaner.unsubscribe_all([m, m], state, jan4)
    assert len(calls) == 1
    assert cleaner.deadline(jan4).date() == datetime.date(2027, 1, 18)
    assert sum("still sending" in e for e in state["events"]) == 1


def test_amazon_and_nextdoor_are_left_to_mark(monkeypatch):
    monkeypatch.setattr(cleaner, "post_unsubscribe", lambda url: pytest.fail("must not unsubscribe"))
    state = cleaner.load()
    cleaner.unsubscribe_all([{**msg(a), "group": "stop"} for a in cleaner.RULES["manual_unsubscribe"]], state, NOW)
    body = cleaner.report([], state, [])[1]
    assert body.count("settings, so") == 2 and "rule%20store_news%40amazon.com" in body


def test_move_ledger_and_undo(monkeypatch):
    calls = []
    monkeypatch.setattr(cleaner, "graph", lambda method, path, body=None, scope="": calls.append((path, body)) or {})
    state = cleaner.load()
    assert cleaner.make_moves(cleaner.plan([msg("hello@historyfacts.com")], state), NOW) == []
    assert calls[-1] == ("/me/messages/m1/move", {"destinationId": "archive"})
    assert cleaner.undo("1", state) == "Moved 1 email to the Inbox."
    assert calls[-1] == ("/me/messages/m1/move", {"destinationId": "inbox"})
    assert json.loads(cleaner.STATE.read_text())["undone"] == ["m1"]


def fake_mailbox(monkeypatch, clutter, arrives_later=(), stuck=()):
    sent, later = [], list(arrives_later)

    def graph(method, path, body=None, scope=""):
        mid = path.split("/")[3]
        if mid in stuck:
            raise RuntimeError("Graph 500: no")
        clutter[:] = [m for m in clutter if m["id"] != mid]
        if later:
            clutter.append(later.pop())
        return {}

    monkeypatch.setattr(cleaner, "handle_replies", lambda s: None)
    monkeypatch.setattr(cleaner, "suggest", lambda ms, state, scope: state["not_bulk"].extend(m["from"] for m in ms))
    monkeypatch.setattr(cleaner, "unsubscribe_all", lambda *_: None)
    monkeypatch.setattr(cleaner, "list_clutter", lambda scope: list(clutter))
    monkeypatch.setattr(cleaner, "graph", graph)
    monkeypatch.setattr(cleaner, "send", lambda subject, body: sent.append((subject, body)))
    return sent


def test_run_clears_clutter_even_when_mail_arrives_meanwhile(monkeypatch):
    clutter = [msg("hello@historyfacts.com", id="a"), msg("friend@example.org", id="b")]
    sent = fake_mailbox(monkeypatch, clutter, arrives_later=[msg("new@example.org", id="c")])
    cleaner.run(cleaner.load(), dry=False)
    assert clutter == [] and len(cleaner.ledger()) == 3
    monkeypatch.setattr(cleaner, "report_due", lambda now: True)
    cleaner.run(cleaner.load(), dry=False)
    assert "Clutter is empty." in sent[-1][1]


def test_stuck_mail_is_reported(monkeypatch):
    clutter = [msg("friend@example.org", id="a")]
    sent = fake_mailbox(monkeypatch, clutter, stuck=["a"])
    cleaner.run(cleaner.load(), dry=False)
    assert "1 STUCK" in sent[0][0] and "Couldn't move" in sent[0][1]


def test_model_can_only_pick_a_group(monkeypatch):
    monkeypatch.setattr(cleaner, "headers_of", lambda *_: {"list-unsubscribe": "x"})
    monkeypatch.setattr(cleaner, "ask_model", lambda *_: [{"address": "new@shop.com", "group": "delete everything", "why": "x"}])
    state = cleaner.load()
    cleaner.suggest([msg("new@shop.com")], state, "")
    assert state["asked"]["new@shop.com"]["group"] == "rescue" and state["rules"] == {}


def test_report_shows_everything_and_defuses_mail_text():
    state = cleaner.load()
    state["asked"]["a@b.com"] = {"name": "XYZ", "group": "stop", "why": "promos"}
    m = {**msg("hello@historyfacts.com"), "subject": "[click](https://evil.com) <b>", "group": "stop", "to": "archive", "n": 4}
    subject, body = cleaner.report([m], state, [])
    assert subject == "Mail cleaner: 1 to decide, 1 sorted"
    assert "#4 " in body and all(f"body={g}%20a%40b.com" in body for g in ("stop", "skim", "rescue", "rule"))
    assert "https://evil" not in body and "&lt;b&gt;" in body


def test_skim_is_archived_summarized_and_never_unsubscribed(monkeypatch):
    monkeypatch.setattr(cleaner, "graph", lambda *a, **k: {"body": {"content": "Fly for 12k https://x.com/track"}})
    monkeypatch.setattr(cleaner, "ask_model", lambda items, prompt: [{"n": 0, "gist": "12k points to Hawaii [x](https://e.com)"}, {"n": 9}])
    monkeypatch.setattr(cleaner, "post_unsubscribe", lambda url: pytest.fail("must not unsubscribe"))
    state = cleaner.load()
    moves = cleaner.plan([msg("deals@example.com")], state)
    assert [(m["group"], m["to"]) for m in moves] == [("skim", "archive")]
    cleaner.unsubscribe_all(moves, state, NOW)
    cleaner.add_gists(moves, "")
    subject, body = cleaner.report([{**moves[0], "n": 7}], state, [])
    assert "1 to skim" in subject and "12k points to Hawaii" in body and "https://e.com" not in body and "rescue%207" in body


def write_ledger(*entries):
    cleaner.LEDGER.write_text("".join(json.dumps(e) + "\n" for e in entries))


def test_rescue_sender_brings_back_its_archived_mail(monkeypatch):
    now = datetime.datetime.now(datetime.timezone.utc)
    recent, old = (now - datetime.timedelta(days=2)).isoformat(), (now - datetime.timedelta(days=60)).isoformat()
    entry = {"n": 1, "run": "r", "from": "hello@historyfacts.com", "to": "archive", "group": "stop"}
    write_ledger({**entry, "id": "here", "at": recent}, {**entry, "id": "old", "at": old},
                 {**entry, "id": "binned", "at": recent}, {**entry, "id": "other", "at": recent, "from": "x@y.com"})
    moved_back = []

    def graph(method, path, body=None, scope=""):
        if method == "POST":
            moved_back.append(path.split("/")[3])
        return {"id": "ARCH", "parentFolderId": "DELETED" if "binned" in path else "ARCH"}

    monkeypatch.setattr(cleaner, "graph", graph)
    state = cleaner.load()
    state["unsubscribed"]["hello@historyfacts.com"] = {"at": recent, "ok": True}
    said = cleaner.apply([("rescue", "history facts")], state)[0]
    assert moved_back == ["here"] and "1 archived email moved back" in said and "sign up again" in said
    assert state["rules"]["hello@historyfacts.com"] == "rescue" and state["unsubscribed"] == {}


def test_outlook_rule_follows_the_stopped_senders(monkeypatch):
    calls = []
    monkeypatch.setattr(cleaner, "graph", lambda method, path, body=None, scope="": calls.append((method, path, body)) or {"id": "R1"})
    state = cleaner.load()
    addr = "hello@historyfacts.com"
    state["unsubscribed"][addr] = {"at": "2027-01-04T17:00:00+00:00", "ok": False}
    cleaner.check_net(msg(addr, at="2027-01-10T10:00:00Z"), state, NOW)
    cleaner.sync_net(state)
    assert calls == []  # not past the deadline
    cleaner.check_net(msg(addr), state, NOW)
    cleaner.sync_net(state)
    assert calls[-1][0] == "POST" and calls[-1][2]["conditions"]["fromAddresses"] == [{"emailAddress": {"address": addr}}]
    n = len(calls)
    cleaner.sync_net(state)
    assert len(calls) == n  # unchanged: no call
    state["rules"][addr] = "skim"
    cleaner.sync_net(state)
    assert calls[-1][:2] == ("DELETE", "/me/mailFolders/inbox/messageRules/R1") and state["net_rule"] == {}


def test_reply_rule_acts_at_once(monkeypatch):
    calls, sent = [], []
    addr = "weekly@example.com"
    monkeypatch.setattr(cleaner.mail, "find", lambda **k: [{"id": "r1", "subject": "RE: Mail cleaner", "receivedDateTime": "2027-01-02T18:00:00Z"}])
    monkeypatch.setattr(cleaner.replies, "read_reply", lambda i: (True, "mark@wilkiefamily.net", f"rule {addr}\n\nGet Outlook for Android"))
    monkeypatch.setattr(cleaner.replies, "graph", lambda method, path, body: sent.append(body["comment"]))
    monkeypatch.setattr(cleaner, "list_clutter", lambda scope: [msg(addr), msg("other@example.org", id="m2")])
    monkeypatch.setattr(cleaner, "post_unsubscribe", lambda url: pytest.fail("rule must not unsubscribe"))
    monkeypatch.setattr(cleaner, "graph", lambda method, path, body=None, scope="": calls.append((method, path, body)) or {"id": "R1"})
    state = cleaner.load()
    cleaner.handle_replies(state)
    made = next(b for m, p, b in calls if p.endswith("/messageRules"))
    assert made["conditions"]["fromAddresses"][0]["emailAddress"]["address"] == addr
    assert [p for m, p, b in calls if p.endswith("/move")] == ["/me/messages/m1/move"]
    assert addr in state["net"] and "Outlook rule now archives it" in sent[0] and "1 waiting email moved" in sent[0]
    n = len(calls)
    cleaner.handle_replies(state)
    assert len(calls) == n  # the same reply is never handled twice


def test_report_has_no_wide_text():
    state = cleaner.load()
    state["asked"]["a.very.long.address.that.breaks.phones@mail.example.com"] = {"name": "Long", "group": "skim", "why": "x"}
    body = cleaner.report([], state, [])[1]
    import re
    assert "a.very.long" not in re.sub(r"<[^>]+>", "", body)


def test_only_splits_a_sender_by_subject(monkeypatch):
    spec = {"from": ["news@town.com"], "keep": ["weekend events you"]}
    monkeypatch.setitem(cleaner.RULES, "only", {"Town": spec})
    state = cleaner.load()
    mail = [{**msg("news@town.com", id="a"), "subject": "Weekend events you'll love"},
            {**msg("news@town.com", id="b"), "subject": "Top story: Seattle weekend events: Get your game on"}]
    assert [(m["id"], m["to"]) for m in cleaner.plan(mail, state)] == [("a", "inbox"), ("b", "archive")]
    assert "sorted by subject" in cleaner.apply([("rescue", "news@town.com")], state)[0] and state["rules"] == {}
    calls = []
    monkeypatch.setattr(cleaner, "graph", lambda method, path, body=None, scope="": calls.append((method, body)) or {"id": "R9"})
    cleaner.sync_only(state)
    assert calls[-1][1]["exceptions"] == {"subjectContains": ["weekend events you"]}
    n = len(calls)
    cleaner.sync_only(state)
    assert len(calls) == n
    monkeypatch.setitem(cleaner.RULES, "only", {})
    cleaner.sync_only(state)
    assert calls[-1][0] == "DELETE" and state["only_rules"] == {}
