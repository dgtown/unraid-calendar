"""Tests for send_to_display.py. Run: pip install -r requirements.txt pytest && pytest desktop
The expected messages match what the phone page (phone/pack.js) builds for the same calendar."""
import asyncio
import json
import os
import sys
import time
import types
from datetime import datetime
from pathlib import Path

import pytest

os.environ["TZ"] = "America/New_York"
if hasattr(time, "tzset"):
    time.tzset()
sys.path.insert(0, str(Path(__file__).parent))
import send_to_display as s  # noqa: E402

ICS = """BEGIN:VCALENDAR
VERSION:2.0
PRODID:Microsoft Exchange Server 2010
BEGIN:VTIMEZONE
TZID:Eastern Standard Time
BEGIN:STANDARD
DTSTART:16010101T020000
TZOFFSETFROM:-0400
TZOFFSETTO:-0500
RRULE:FREQ=YEARLY;INTERVAL=1;BYDAY=1SU;BYMONTH=11
END:STANDARD
BEGIN:DAYLIGHT
DTSTART:16010101T020000
TZOFFSETFROM:-0500
TZOFFSETTO:-0400
RRULE:FREQ=YEARLY;INTERVAL=1;BYDAY=2SU;BYMONTH=3
END:DAYLIGHT
END:VTIMEZONE
BEGIN:VEVENT
UID:standup
SUMMARY:Stand–up “daily”
LOCATION:Room 4 café
DTSTART;TZID=Eastern Standard Time:20261116T093000
DTEND;TZID=Eastern Standard Time:20261116T094500
RRULE:FREQ=DAILY;BYDAY=MO,TU,WE,TH,FR
EXDATE;TZID=Eastern Standard Time:20261124T093000
END:VEVENT
BEGIN:VEVENT
UID:standup
RECURRENCE-ID;TZID=Eastern Standard Time:20261125T093000
SUMMARY:Stand-up (moved)
DTSTART;TZID=Eastern Standard Time:20261125T110000
DTEND;TZID=Eastern Standard Time:20261125T111500
END:VEVENT
BEGIN:VEVENT
UID:holiday
SUMMARY:Thanksgiving
DTSTART;VALUE=DATE:20261126
DTEND;VALUE=DATE:20261128
END:VEVENT
BEGIN:VEVENT
UID:cancelled
SUMMARY:Canceled: Budget review
DTSTART;TZID=Eastern Standard Time:20261123T140000
DTEND;TZID=Eastern Standard Time:20261123T150000
END:VEVENT
END:VCALENDAR
"""

NOW = datetime(2026, 11, 23, 8, 0).timestamp()  # Mon Nov 23 2026, 8 AM
pytestmark = pytest.mark.skipif(not hasattr(time, "tzset"), reason="needs TZ switching (not on Windows)")


def msgs():
    rows = s.parse_ics(ICS, NOW - 8 * 86400, NOW + 44 * 86400)
    out = s.build_messages(rows, "abcdefgh12345678", now=NOW, weeks_ahead=6)
    return out, [json.loads(l) for l in out["lines"]]


def test_recurring_outlook_events_with_exceptions_and_cancelled():
    rows = s.parse_ics(ICS, NOW - 8 * 86400, NOW + 14 * 86400)
    standups = [r for r in rows if "Stand" in r["title"]]
    days = [datetime.fromtimestamp(r["start"]).day for r in standups]
    assert 23 in days and 24 not in days
    moved = next(r for r in standups if datetime.fromtimestamp(r["start"]).day == 25)
    assert moved["title"] == "Stand-up (moved)" and datetime.fromtimestamp(moved["start"]).hour == 11
    assert not any("Budget" in r["title"] for r in rows)
    assert not next(r for r in rows if r["title"] == "Thanksgiving")["recurring"]


def test_messages_match_the_phone_page():
    out, m = msgs()
    assert m[0] == {"type": "hello", "v": 1, "key": "abcdefgh12345678", "now": int(NOW), "offset": -18000,
                    "updated": "Mon 8:00 AM", "from": "2026-11-16", "to": "2027-01-03"}
    assert m[-1] == {"type": "end"}
    day = next(x for x in m if x.get("date") == "2026-11-23")
    assert day["title"] == "Mon Nov 23" and day["long"] == "Monday, November 23" and day["off"] == -18000
    assert day["events"] == [{"title": 'Stand-up "daily"', "where": "Room 4 cafe", "allDay": False,
                              "time": "9:30 AM", "end": "9:45 AM", "start": 1795444200, "stop": 1795445100,
                              "repeats": True}]
    thanks = next(x for x in m if x.get("date") == "2026-11-26")["events"][0]
    assert thanks["time"] == "All day" and thanks["allDay"] and not thanks["repeats"]
    months = [x for x in m if x["type"] == "month"]
    assert [x["ym"] for x in months] == ["2026-11", "2026-12", "2027-01"]
    assert months[0]["firstWeekday"] == 0 and months[0]["days"] == 30 and months[0]["counts"][25] == 2
    # Same compact JSON as JavaScript's JSON.stringify.
    assert out["lines"][-1] == '{"type":"end"}'


def test_trims_to_fit():
    rows = [{"title": f"Event {i} " + "x" * 70, "location": "Somewhere far away", "allDay": False,
             "start": NOW + i * 3600, "end": NOW + i * 3600 + 1800, "recurring": False} for i in range(1200)]
    out = s.build_messages(rows, "abcdefgh12345678", now=NOW, weeks_ahead=8)
    assert out["bytes"] <= s.MAX_BYTES and out["days"] < 7 + 56


def test_ascii():
    assert s.ascii_text("Café — “hi”… \U0001F600") == 'Cafe - "hi"...'
    assert s.ascii_text("a" * 100, 80) == "a" * 77 + "..."


class FakeClient:
    """Stands in for bleak's BleakClient: answers like the display does."""
    written = []

    def __init__(self, device, timeout=None):
        self.mtu_size = 247
        self.buf = b""

    async def __aenter__(self):
        return self

    async def __aexit__(self, *a):
        return False

    async def start_notify(self, uuid, cb):
        assert uuid == s.STATUS
        self.cb = cb

    async def write_gatt_char(self, uuid, data, response):
        assert uuid == s.RX and response and len(data) <= 200
        FakeClient.written.append(data)
        self.buf += data
        while b"\n" in self.buf:
            line, self.buf = self.buf.split(b"\n", 1)
            kind = json.loads(line)["type"]
            if kind == "hello":
                self.cb(None, bytearray(b"ready"))
            elif kind == "end":
                self.cb(None, bytearray(b"ok 49"))


def test_bluetooth_send(monkeypatch):
    fake = types.ModuleType("bleak")
    fake.BleakClient = FakeClient
    fake.BleakScanner = None
    monkeypatch.setitem(sys.modules, "bleak", fake)
    out, _ = msgs()
    FakeClient.written = []
    done = asyncio.run(s.send_lines(out["lines"], address="AA:BB", log=lambda *a, **k: None))
    assert done == "ok 49"
    assert b"".join(FakeClient.written) == ("\n".join(out["lines"]) + "\n").encode()


def test_locked_display_explains():
    assert "Let a different phone send" in s.explain("error locked")
