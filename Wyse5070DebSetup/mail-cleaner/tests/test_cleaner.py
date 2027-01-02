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


def msg(addr, at="2027-02-09T10:00:00Z", folder="clutter", id="m1"):
    return {"id": id, "subject": "Hi", "at": at, "from": addr, "name": "Some Sender", "in": folder}


def moved(m, state=None):
    return [(x["group"], x["to"]) for x in cleaner.plan([m], state or cleaner.load(), NOW)]


def test_groups_go_to_the_right_place():
    assert moved(msg("hello@historyfacts.com")) == [("stop", "Bulk")]
    assert moved(msg("googleplay-noreply@google.com")) == [("file", "Receipts")]
    assert moved(msg("email@email.monarch.com")) == [("rescue", "inbox")]
    assert moved(msg("email@email.monarch.com", folder="inbox")) == []
    assert moved(msg("friend@example.org")) == []


def test_expire_only_after_30_days():
    assert moved(msg("auto-confirm@amazon.com")) == []
    assert moved(msg("auto-confirm@amazon.com", at="2027-01-05T10:00:00Z")) == [("expire", "deleteditems")]


def test_protected_beats_everything():
    state = cleaner.load()
    for addr in ("no-reply@rs.email.nextdoor.com", "jennie@wilkiefamily.net", "director@thirdplacecommons.org"):
        state["rules"][addr] = "stop"
        assert moved(msg(addr), state) == []
        assert "protected" in cleaner.apply([("stop", addr)], state)[0]


def test_rules_reject_a_sender_listed_twice(tmp_path):
    f = tmp_path / "r.json"
    f.write_text(json.dumps({**cleaner.RULES, "keep": {"hello@historyfacts.com": "x"}}))
    with pytest.raises(ValueError, match="historyfacts"):
        cleaner.load_rules(f)


def test_reply_rule_wins_and_undone_mail_is_left_alone():
    state = cleaner.load()
    cleaner.apply([("keep", "history facts")], state)
    assert moved(msg("hello@historyfacts.com"), state) == []
    state = cleaner.load()
    state["hands_off"] = ["m1"]
    assert moved(msg("hello@historyfacts.com"), state) == []


def test_sender_names_and_outlook_addresses():
    state = cleaner.load()
    assert "several senders" in cleaner.apply([("stop", "amazon")], state)[0]
    assert "no sender I know" in cleaner.apply([("stop", "nobody")], state)[0]
    assert state["rules"] == {}
    assert cleaner.resolve("a@b.com<mailto:a@b.com>", state) == ["a@b.com"]


def test_parse():
    assert cleaner.parse("stop XYZ Deals\n- keep a@b.com\nundo 7\nundo all\ngo\nthanks a lot\n\nFrom: x\nstop y") == (
        [("stop", "XYZ Deals"), ("keep", "a@b.com"), ("undo", "7"), ("undo", "all"), ("go", "")], ["thanks a lot"])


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
    assert all("Needs your click" in e for e in state["events"]) and len(state["events"]) == 2


def test_move_ledger_and_undo(monkeypatch):
    calls = []
    monkeypatch.setattr(cleaner, "folder_id", lambda name: "ID-" + name)
    monkeypatch.setattr(cleaner, "graph", lambda method, path, body=None, scope="": calls.append((path, body)) or {})
    state = cleaner.load()
    assert cleaner.make_moves(cleaner.plan([msg("hello@historyfacts.com")], state, NOW), NOW) == []
    assert calls[-1] == ("/me/messages/m1/move", {"destinationId": "ID-Bulk"})
    assert cleaner.undo("1", state) == "Put back 1 email."
    assert calls[-1] == ("/me/messages/m1/move", {"destinationId": "clutter"})
    assert json.loads(cleaner.STATE.read_text())["hands_off"] == ["m1"]


def test_over_the_limit_moves_nothing(monkeypatch):
    sent = []
    many = [msg("hello@historyfacts.com", id=f"m{i}") for i in range(101)]
    monkeypatch.setattr(cleaner, "handle_replies", lambda s: None)
    monkeypatch.setattr(cleaner, "list_mail", lambda folder, *_: many if folder == "clutter" else [])
    monkeypatch.setattr(cleaner, "make_moves", lambda *_: pytest.fail("must not move"))
    monkeypatch.setattr(cleaner, "unsubscribe_all", lambda *_: pytest.fail("must not unsubscribe"))
    monkeypatch.setattr(cleaner, "send", lambda s, b: sent.append(b))
    cleaner.run(cleaner.load(), dry=False)
    assert "Reply **go**" in sent[0]


def test_model_can_only_pick_a_group(monkeypatch):
    monkeypatch.setattr(cleaner, "headers_of", lambda *_: {"list-unsubscribe": "x"})
    monkeypatch.setattr(cleaner, "ask_model", lambda s: [{"address": "new@shop.com", "group": "delete everything", "why": "x"}])
    state = cleaner.load()
    cleaner.suggest([msg("new@shop.com")], state, "")
    assert state["asked"]["new@shop.com"]["group"] == "keep" and state["rules"] == {}


def test_report_shows_everything_and_defuses_mail_text():
    state = cleaner.load()
    state["asked"]["a@b.com"] = {"name": "XYZ", "group": "stop", "why": "promos"}
    m = {**msg("hello@historyfacts.com"), "subject": "[click](https://evil.com) <b>", "group": "stop", "to": "Bulk", "n": 4}
    subject, body = cleaner.report([m], state, [])
    assert subject == "Mail cleaner: 1 moved, 1 needs you"
    assert "#4" in body and "Reply `stop a@b.com`" in body
    assert "](https" not in body and "<b>" not in body
