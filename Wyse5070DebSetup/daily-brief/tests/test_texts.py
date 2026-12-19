import asyncio
import datetime
import json

import brief

NOW = datetime.datetime.now(datetime.timezone.utc)


def stamp(days_ago: float) -> str:
    return (NOW - datetime.timedelta(days=days_ago)).strftime("%Y-%m-%dT%H:%M:%SZ")


CONVERSATIONS = {
    # my unanswered ask, quiet for days: must reach the model
    "2177": ("Isaac Wellborn", [(5, "←", "Isaac Wellborn", "half an hour*"),
                                (4, "→", "Me", "Dinner Friday the night of the 20th?")]),
    # they asked me something: open on me
    "15": ("Karl Abel", [(3, "→", "Me", "How is he?"), (2, "←", "Karl Abel", "Home tomorrow?")]),
    # older than the window: left out
    "9": ("Old Friend", [(20, "→", "Me", "Hey")]),
}


async def fake_call(session, name, args):
    if name == "get_status":
        return "ok"
    if name == "list_conversations":
        rows = sorted(CONVERSATIONS.items(), key=lambda kv: kv[1][1][-1][0])
        return "\n".join(f"- {n} (ID: {cid}, last: {stamp(msgs[-1][0])})" for cid, (n, msgs) in rows)
    msgs = CONVERSATIONS[args["conversation_id"]][1]
    return "\n".join(f"[{stamp(d)}] {a} {s}: «{b}»" for d, a, s, b in reversed(msgs))


def test_quiet_thread_where_i_asked_last_is_kept(monkeypatch):
    monkeypatch.setattr(brief, "call_mcp", fake_call)
    out = json.loads(asyncio.run(brief.texts_digest(None)))
    names = {c["name"]: c for c in out["conversations"]}
    assert set(names) == {"Isaac Wellborn", "Karl Abel"}
    isaac = names["Isaac Wellborn"]
    assert isaac["last_from_me"]
    assert out["awaiting_reply"][0]["my_messages"][-1]["text"] == "Dinner Friday the night of the 20th?"


def test_awaiting_reply_has_my_whole_messages_and_is_never_trimmed(monkeypatch):
    long_invite = ("We're doing Thanksgiving at our place this year and if you're still in town "
                   "you'd be very welcome to come over, bring anyone you like. " * 4).strip()
    monkeypatch.setitem(CONVERSATIONS, "3001", ("Jamie", [
        (3, "←", "Jamie", "Back in Seattle for a bit"),
        (2, "→", "Me", "Great to hear!"), (2, "→", "Me", long_invite)]))
    # enough quiet chatter that the digest has to trim
    for n in range(60):
        monkeypatch.setitem(CONVERSATIONS, str(5000 + n), (f"Chatty {n}", [
            (1.6, "→", "Me", "y" * 270), (1 + n / 100, "←", f"Chatty {n}", "x" * 270)]))
    monkeypatch.setattr(brief, "call_mcp", fake_call)
    out = json.loads(asyncio.run(brief.texts_digest(None)))
    waiting = {w["name"]: w for w in out["awaiting_reply"]}
    assert set(waiting) == {"Isaac Wellborn", "Jamie"}  # Karl replied; Old Friend too old
    jamie = waiting["Jamie"]
    assert [m["text"] for m in jamie["my_messages"]] == ["Great to hear!", long_invite[:brief.TEXTS_WAITING_CHARS]]
    assert jamie["their_message_before"]["text"] == "Back in Seattle for a bit"
    assert waiting["Isaac Wellborn"]["their_message_before"]["from"] == "Isaac Wellborn"
    convs_out = {c["name"]: c for c in out["conversations"]}
    # over the cap: threads already in awaiting_reply go first, then the oldest
    assert out["quiet_conversations_left_out"] > 2
    assert "Jamie" not in convs_out and "Isaac Wellborn" not in convs_out
    assert "Chatty 0" in convs_out and "Chatty 59" not in convs_out


def test_awaiting_thread_shows_only_the_lead_up_in_conversations(monkeypatch):
    monkeypatch.setattr(brief, "call_mcp", fake_call)
    out = json.loads(asyncio.run(brief.texts_digest(None)))
    isaac = {c["name"]: c for c in out["conversations"]}["Isaac Wellborn"]
    assert [m["text"] for m in isaac["messages"]] == ["half an hour*"]
    assert isaac["my_last_messages"] == "in awaiting_reply"
    assert "quiet_conversations_left_out" not in out
    assert len(json.dumps(out, ensure_ascii=False, separators=(",", ":"))) <= brief.MAX_TOOL_OUTPUT_CHARS


def test_unanswered_heartfelt_text_is_shown_nearly_whole(monkeypatch):
    letter = ("Christmas Memories From the Heart. Awwww, Christmas time is here! " + "memories " * 200
              + "Love to you all, and from the bottom of my heart, Merry Christmas!")
    monkeypatch.setitem(CONVERSATIONS, "15", ("Karl Abel", [
        (14, "→", "Me", "Amen and well said cuz."), (13.5, "←", "Karl Abel", "Dad and Uncle Lyle"),
        (13, "←", "Karl Abel", letter)]))
    monkeypatch.setitem(CONVERSATIONS, "77", ("Cousins [group]", [(2, "←", "Ann", "z" * 900)]))
    monkeypatch.setattr(brief, "call_mcp", fake_call)
    out = json.loads(asyncio.run(brief.texts_digest(None)))
    convs = {c["name"]: c for c in out["conversations"]}
    karl = convs["Karl Abel"]["messages"]
    assert karl[0] == {"at": karl[0]["at"], "from": "me", "text": "Amen and well said cuz."}
    assert karl[-1]["unanswered"] and karl[-1]["chars"] == len(letter)
    assert karl[-1]["text"] == letter[:brief.TEXTS_UNANSWERED_CHARS]
    assert karl[-2]["unanswered"]
    # group threads keep the short cut
    assert len(convs["Cousins [group]"]["messages"][0]["text"]) == brief.TEXTS_BODY_CHARS
    assert "unanswered" not in convs["Cousins [group]"]["messages"][0]
