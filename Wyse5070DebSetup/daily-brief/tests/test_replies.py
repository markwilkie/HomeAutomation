import datetime
import json

import replies

EVENTS_NOTE = """Events Taste Profile.

LIKE
- Live music
- Breweries

SKIP
- Kids' events

NOTES / FEEDBACK (add lines as we go)
-
"""

BRIEF_NOTE = """Daily Brief Preferences.

INCLUDE / MORE OF
-

LEAVE OUT / LESS OF
-

NOTES / FEEDBACK (dated, newest last)
-
"""


def test_parse_commands_synonyms_and_politeness():
    cmds, unknown = replies.parse('Please skip ice skating\nmore breweries.\nLess: wine bars\nadd "jazz"\nshow\nundo')
    assert cmds == [("skip", "ice skating"), ("more", "breweries"), ("skip", "wine bars"),
                    ("more", "jazz"), ("show", ""), ("undo", "")]
    assert unknown == []


def test_parse_stops_at_signature_and_quotes():
    cmds, unknown = replies.parse("skip trivia\n\nSent from my iPhone\nskip everything")
    assert cmds == [("skip", "trivia")] and unknown == []
    cmds, _ = replies.parse("more jazz\n> skip quoted")
    assert cmds == [("more", "jazz")]


def test_parse_reports_free_text_and_limits():
    cmds, unknown = replies.parse("we hate kid stuff\nskip " + "x" * 200)
    assert cmds == [] and unknown == ["we hate kid stuff", "skip " + "x" * 200]
    many = "\n".join(f"skip thing {i}" for i in range(20))
    assert len(replies.parse(many)[0]) == replies.MAX_COMMANDS


def test_apply_adds_under_the_right_sections_and_logs_feedback():
    note, said, added, show = replies.apply("events", "Jennie", EVENTS_NOTE,
                                            [("skip", "ice skating"), ("more", "jazz")], [])
    lines = note.split("\n")
    assert lines.index("- ice skating") == lines.index("- Kids' events") + 1
    assert lines.index("- jazz") == lines.index("- Breweries") + 1
    assert any(l.endswith("Jennie: skip ice skating") for l in lines)
    assert "-" not in [l.strip() for l in lines]  # the empty feedback placeholder was used
    assert said == ["Added to skips: ice skating", "Added to likes: jazz"] and not show


def test_apply_fills_placeholders_in_the_brief_note():
    note, _, _, _ = replies.apply("brief", "Mark", BRIEF_NOTE, [("skip", "Monarch reconnects")], [])
    lines = note.split("\n")
    assert lines[lines.index("LEAVE OUT / LESS OF") + 1] == "- Monarch reconnects"
    assert lines[lines.index("INCLUDE / MORE OF") + 1].strip() == "-"  # placeholder untouched


def test_apply_already_there_and_undo():
    history = []
    note, said, added, _ = replies.apply("events", "Mark", EVENTS_NOTE, [("more", "breweries")], history)
    assert said == ["Already there: breweries"] and not added and note == EVENTS_NOTE
    note, _, added, _ = replies.apply("events", "Mark", EVENTS_NOTE, [("skip", "trivia")], history)
    history.append({"who": "Mark", "note": "events", "summary": [a["said"] for a in added],
                    "lines": [x for a in added for x in (a["rule"], a["feedback"])]})
    undone, said, _, _ = replies.apply("events", "Mark", note, [("undo", "")], history)
    assert "- trivia" not in undone and said[0].startswith("Undone:")
    _, said, _, _ = replies.apply("events", "Jennie", undone, [("undo", "")], history)
    assert said == ["Nothing of yours to undo."]


def test_kind_of_routes_by_subject():
    assert replies.kind_of("RE: Daily Brief (OpenAI)") == "brief"
    assert replies.kind_of("Re: Weekend & Ahead: Thu Nov 19") == "events"
    assert replies.kind_of("Daily Brief (OpenAI)") is None  # not a reply
    assert replies.kind_of("Re: dinner") is None


def test_parse_done_and_synonyms():
    cmds, unknown = replies.parse("done Jennie dental plan\nhandled: Tom call\ndrop Ces RSVP\nremove Google refund")
    assert cmds == [("done", "Jennie dental plan"), ("done", "Tom call"), ("done", "Ces RSVP"),
                    ("done", "Google refund")] and unknown == []


def test_done_adds_a_dated_entry_without_feedback_and_undoes():
    history = []
    # sent 22:05 UTC on Dec 30 = 14:05 Pacific: the reply's send time, not the run's
    sent = replies.datetime.datetime(2026, 12, 30, 22, 5, tzinfo=replies.datetime.timezone.utc)
    note, said, added, _ = replies.apply("brief", "Mark", BRIEF_NOTE, [("done", "Jennie dental plan")], history, sent)
    lines = note.split("\n")
    assert lines[lines.index("DONE") + 1] == "- 2026-12-30 14:05 Jennie dental plan (Mark)"
    assert not any("Mark: " in l for l in lines)  # no feedback line: nothing to pile up
    assert said[0].startswith("Marked done: Jennie dental plan")
    _, said, _, _ = replies.apply("brief", "Jennie", note, [("done", "jennie dental plan")], history)
    assert said == ["Already marked done: jennie dental plan"]
    history.append({"who": "Mark", "note": "brief", "summary": [a["said"] for a in added],
                    "lines": [x for a in added for x in (a["rule"], a["feedback"]) if x]})
    undone, said, _, _ = replies.apply("brief", "Mark", note, [("undo", "")], history)
    assert "Jennie dental plan" not in undone and said[0].startswith("Undone:")


def test_done_is_brief_only():
    note, said, added, _ = replies.apply("events", "Mark", EVENTS_NOTE, [("done", "jazz night")], [])
    assert note == EVENTS_NOTE and not added and "only works on the daily brief" in said[0]


def test_prune_done_drops_entries_past_30_days_only():
    note = BRIEF_NOTE + "\nDONE\n- 2026-10-01 old thing (Mark)\n- 2026-11-03 edge thing (Jennie)\n- 2026-11-20 09:41 recent thing (Mark)\n"
    today = replies.datetime.date(2026, 12, 3)
    new, removed = replies.prune_done(note, today)
    assert removed == 1
    assert "old thing" not in new and "edge thing" in new and "recent thing" in new  # exactly 30 days stays
    assert "LEAVE OUT / LESS OF" in new and new.count("\n-\n") == note.count("\n-\n")  # rest untouched
    emptied, removed = replies.prune_done(new, replies.datetime.date(2027, 3, 1))
    assert removed == 2 and emptied.split("\n")[emptied.split("\n").index("DONE") + 1] == "-"
    assert replies.prune_done(BRIEF_NOTE, today) == (BRIEF_NOTE, 0)


def test_done_things_reads_entries_with_and_without_a_time():
    note = BRIEF_NOTE + "\nDONE\n- 2026-12-03 Jennie dental plan (Mark)\n- 2026-12-30 14:05 front door battery (Jennie)\n"
    assert replies.done_things(note) == ["jennie dental plan", "front door battery"]
    sent = replies.datetime.datetime(2026, 12, 31, 3, 0, tzinfo=replies.datetime.timezone.utc)
    _, said, _, _ = replies.apply("brief", "Mark", note, [("done", "Front door battery")], [], sent)
    assert said == ["Already marked done: Front door battery"]


def test_parse_several_commands_on_one_line():
    cmds, unknown = replies.parse("done jennie dental plan, done geico")
    assert cmds == [("done", "jennie dental plan"), ("done", "geico")] and unknown == []
    cmds, _ = replies.parse("skip wine, beer and cider bars; more jazz, and show")
    assert cmds == [("skip", "wine, beer and cider bars"), ("more", "jazz"), ("show", "")]


def test_done_section_reads_like_a_short_list(monkeypatch):
    monkeypatch.setattr(replies, "match_done", lambda things, text: [
        {"done": "Jennie dental", "hides": ["Jennie \u2014 discuss removing her from your dental plan"], "suggest": ""},
        {"done": "geico easy estimate", "hides": ["GEICO \u2014 complete Easy Estimate inspection"], "suggest": ""}])
    out = replies.done_section(["Jennie dental", "geico easy estimate"], "brief text")
    lead, rows = out.split("\n\n")
    assert lead.startswith("Marked done. Both matched a bullet in the brief you replied to.")
    assert rows.split("\n") == [
        "- **Jennie dental** hides \u201cJennie \u2014 discuss removing her from your dental plan\u201d",
        "- **geico easy estimate** hides \u201cGEICO \u2014 complete Easy Estimate inspection\u201d"]
    html = replies.to_html(out)
    assert html.count("<li>") == 2 and "<strong>Jennie dental</strong>" in html and replies.MARKER in html


def test_done_section_misses_and_model_failure(monkeypatch):
    monkeypatch.setattr(replies, "match_done", lambda things, text: [
        {"done": "geico", "hides": [], "suggest": "GEICO Easy Estimate"}])
    out = replies.done_section(["geico", "tyrone"], "brief text")
    assert out.startswith("Marked done. 0 of 2 matched")
    assert "- **geico** matches nothing in that brief. To hide what you probably meant, reply \u201cdone GEICO Easy Estimate\u201d" in out
    assert "- **tyrone** matches nothing in that brief" in out

    def boom(things, text):
        raise RuntimeError("model down")
    monkeypatch.setattr(replies, "match_done", boom)
    assert replies.done_section(["Jennie dental"], "brief text") == (
        "Marked done. They leave the brief from tomorrow and come off the list after 30 days.\n\n- **Jennie dental**")
    assert replies.done_section([], "brief text") == ""


def test_help_renders_as_a_list():
    html = replies.to_html(replies.HELP.format(what="the daily brief"))
    assert html.count("<li>") == 5 and "<strong>done</strong>" in html


def test_done_records_the_thing_for_the_preview():
    _, _, added, _ = replies.apply("brief", "Mark", BRIEF_NOTE, [("done", "Jennie dental"), ("skip", "ads")], [])
    assert [a.get("done") for a in added] == ["Jennie dental", None]


def test_switch_to_immutable_ids_drops_old_ids_and_sets_cutoff(tmp_path, monkeypatch):
    monkeypatch.setattr(replies, "STATE", tmp_path / "replies.json")
    replies.STATE.write_text(json.dumps({"done": ["old-folder-id"], "history": [{"who": "Mark"}]}))
    now = datetime.datetime(2026, 12, 3, 20, 0, tzinfo=datetime.timezone.utc)
    state = replies.load_state(now)
    assert state["id_type"] == "immutable" and state["done"] == []
    assert state["immutable_since"] == "2026-12-03T20:00:00Z"
    assert state["history"] == [{"who": "Mark"}]  # undo still works
    replies.STATE.write_text(json.dumps({**state, "done": ["imm-1"]}))
    assert replies.load_state(now + datetime.timedelta(days=1))["done"] == ["imm-1"]  # only once


def test_new_replies_uses_immutable_ids_and_skips_before_cutoff(monkeypatch):
    seen = {}

    def find(**kw):
        seen.update(kw)
        return [{"id": "a", "subject": "RE: Daily Brief (OpenAI)", "receivedDateTime": "2026-12-02T16:28:57Z"},
                {"id": "b", "subject": "RE: Daily Brief (OpenAI)", "receivedDateTime": "2026-12-04T14:00:00Z"},
                {"id": "c", "subject": "RE: Daily Brief (OpenAI)", "receivedDateTime": "2026-12-04T15:00:00Z"},
                {"id": "d", "subject": "Lunch?", "receivedDateTime": "2026-12-04T15:00:00Z"}]
    monkeypatch.setattr(replies.mail, "find", find)
    got = replies.new_replies({"c"}, "2026-12-03T20:00:00Z")
    assert [m["id"] for m in got] == ["b"] and seen["immutable_ids"] is True


def test_lock_lets_only_one_run_at_a_time(tmp_path, monkeypatch):
    monkeypatch.setattr(replies, "LOCK", tmp_path / "replies.lock")
    monkeypatch.setattr(replies, "LOCK_WAIT_S", 0)
    with replies.locked() as first:
        assert first
        with replies.locked() as second:
            assert not second
    with replies.locked() as again:
        assert again


def test_done_stores_the_specific_item_not_the_bare_word(monkeypatch):
    monkeypatch.setattr(replies, "match_done", lambda things, text: [
        {"done": "enterprise", "hides": ["Enterprise — you asked how to add a rental driver"],
         "entry": "Enterprise: the add-a-rental-driver / GEICO coverage question", "suggest": ""},
        {"done": "tyrone", "hides": [], "entry": "", "suggest": ""}])
    items = replies.done_matches(["enterprise", "tyrone"], "brief text")
    assert replies.specific_done("Enterprise", items) == "Enterprise: the add-a-rental-driver / GEICO coverage question"
    assert replies.specific_done("tyrone", items) == "tyrone"  # nothing matched: as typed
    assert replies.specific_done("enterprise", None) == "enterprise"  # model down: as typed
    entry = replies.specific_done("enterprise", items)
    note, _, added, _ = replies.apply("brief", "Mark", BRIEF_NOTE, [("done", entry)], [])
    assert f" {entry} (Mark)" in note and added[0]["done"] == entry
    out = replies.done_section([entry], "brief text", items, {entry: "enterprise"})
    assert ("- **enterprise** (saved as “Enterprise: the add-a-rental-driver / GEICO coverage question”, "
            "so other news about it still shows) hides “Enterprise — you asked how to add a rental driver”") in out
