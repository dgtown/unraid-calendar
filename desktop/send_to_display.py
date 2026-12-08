#!/usr/bin/python3
# (Not "/usr/bin/env python3": on Windows, "py send_to_display.py" then searches PATH for python3 and hits the Microsoft Store shortcut.)
"""Send to display: the Python version of the phone page.

Reads a calendar link (.ics, such as Outlook's published calendar) or a downloaded .ics file and
sends it over Bluetooth to the calendar display's Bluetooth build ("Calendar-Display"). It sends
exactly what the phone page (phone/index.html + phone/pack.js) sends, so the display can't tell
the difference.

    python send_to_display.py                      first run asks for the link, then sends
    python send_to_display.py --url <ICS link>     change the saved link
    python send_to_display.py --file cal.ics       send a downloaded .ics file instead
    python send_to_display.py --every 30           keep running, sending every 30 minutes
    python send_to_display.py --preview            show what would be sent; no Bluetooth

Settings (link, weeks ahead, this computer's key, the last calendar read) are kept in
~/.calendar-display.json. Times are in this computer's time zone.

Needs Python 3.9+ and:  pip install -r requirements.txt
"""

import argparse
import asyncio
import json
import re
import sys
import time
import unicodedata
import urllib.request
import uuid
from datetime import date, datetime, timedelta
from pathlib import Path

# The display's Bluetooth service (display/src/main.cpp, "Bluetooth").
DISPLAY_NAME = "Calendar-Display"
SERVICE = "6b3f0001-8c1e-4f4a-9a43-7d1c2a6c0de1"
RX = "6b3f0002-8c1e-4f4a-9a43-7d1c2a6c0de1"  # we write here
STATUS = "6b3f0003-8c1e-4f4a-9a43-7d1c2a6c0de1"  # the display answers here
CHUNK = 200

MAX_PER_DAY = 30
MAX_BYTES = 46 * 1024  # the display keeps up to 48 KB
DAY = 86400

WEEKDAYS = ["Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"]
WEEKDAYS_LONG = ["Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"]
MONTHS = ["Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"]
MONTHS_LONG = ["January", "February", "March", "April", "May", "June", "July", "August",
               "September", "October", "November", "December"]

CONFIG = Path.home() / ".calendar-display.json"


# ---------------------------------------------------------------------------------------------
# Calendar -> display messages (same as phone/pack.js)
# ---------------------------------------------------------------------------------------------

_SWAPS = [
    (re.compile("[‘’‚′]"), "'"),
    (re.compile("[“”„″]"), '"'),
    (re.compile("[–—−]"), "-"),
    (re.compile("…"), "..."),
    (re.compile("[  -​  ]"), " "),
]


def ascii_text(s, limit=120):
    """The display's fonts only have ASCII: swap common punctuation, drop accents and the rest."""
    if not s:
        return ""
    out = str(s)
    for pattern, repl in _SWAPS:
        out = pattern.sub(repl, out)
    out = unicodedata.normalize("NFKD", out)
    out = "".join(c for c in out if not unicodedata.combining(c))
    out = re.sub(r"[^\x20-\x7E]", "", out)
    out = re.sub(r"\s+", " ", out).strip()
    return out[: limit - 3].rstrip() + "..." if len(out) > limit else out


def local_midnight(d):
    """A calendar date -> aware datetime at local midnight."""
    return datetime(d.year, d.month, d.day).astimezone()


def to_local(value):
    """An iCalendar date or datetime -> aware local datetime. Floating times count as local."""
    if isinstance(value, datetime):
        return value.astimezone()  # a naive (floating) time is taken as local
    return local_midnight(value)


def clock(dt):
    """9:30 AM, like the phone page."""
    h = dt.hour % 12 or 12
    return f"{h}:{dt.minute:02d} {'AM' if dt.hour < 12 else 'PM'}"


def _cancelled(comp):
    if str(comp.get("STATUS", "")).upper() == "CANCELLED":
        return True
    # Outlook marks cancelled meetings in the title rather than STATUS.
    return bool(re.match(r"^\s*(canceled|cancelled)\s*:", str(comp.get("SUMMARY", "")), re.I))


def parse_ics(text, start, end):
    """.ics text -> occurrences overlapping [start, end) (epoch seconds), sorted by start.

    Each is {title, location, allDay, start, end, recurring} with times in epoch seconds.
    """
    import icalendar
    import recurring_ical_events

    if not re.search(r"BEGIN:VCALENDAR", text, re.I):
        raise ValueError("That isn't a calendar (.ics) file")
    cal = icalendar.Calendar.from_ical(text)
    a = datetime.fromtimestamp(start).astimezone()
    b = datetime.fromtimestamp(end).astimezone()
    # Events that repeat: the library marks every occurrence it hands back, so look at the file.
    repeating = {str(c.get("UID")) for c in cal.walk("VEVENT")
                 if any(k in c for k in ("RRULE", "RDATE", "RECURRENCE-ID"))}
    rows = []
    for ev in recurring_ical_events.of(cal, skip_bad_series=True).between(a - timedelta(days=1), b + timedelta(days=1)):
        if _cancelled(ev) or "DTSTART" not in ev:
            continue
        raw_start = ev["DTSTART"].dt
        all_day = not isinstance(raw_start, datetime)
        s = to_local(raw_start)
        if "DTEND" in ev:
            e = to_local(ev["DTEND"].dt)
        elif "DURATION" in ev:
            e = s + ev["DURATION"].dt
        else:
            e = s
        s_ts, e_ts = s.timestamp(), e.timestamp()
        if not e_ts > s_ts:
            e_ts = s_ts + (DAY if all_day else 0)
        if not (s_ts < end and (e_ts > start or (e_ts == s_ts and s_ts >= start))):
            continue
        rows.append({
            "title": str(ev.get("SUMMARY", "")),
            "location": str(ev.get("LOCATION", "")),
            "allDay": all_day,
            "start": s_ts,
            "end": e_ts,
            "recurring": str(ev.get("UID")) in repeating,
        })
    rows.sort(key=lambda r: r["start"])
    return rows


def _overlaps(e, a, b):
    return e["start"] < b and (e["end"] > a or (e["end"] == e["start"] and e["start"] >= a))


def build_day(events, day):
    """One day (a date), like the server's /api/display."""
    a = local_midnight(day).timestamp()
    b = local_midnight(day + timedelta(days=1)).timestamp()
    todays = sorted((e for e in events if _overlaps(e, a, b)), key=lambda e: (not e["allDay"], e["start"]))
    items = []
    for e in todays[:MAX_PER_DAY]:
        starts_today, ends_today = e["start"] >= a, e["end"] <= b
        items.append({
            "title": ascii_text(e["title"], 80) or "(no title)",
            "where": ascii_text(e["location"], 60),
            "allDay": e["allDay"],
            "time": "All day" if e["allDay"] else clock(datetime.fromtimestamp(e["start"])) if starts_today else "cont.",
            "end": "" if e["allDay"] else clock(datetime.fromtimestamp(e["end"])) if ends_today else "",
            "start": int(e["start"]),
            "stop": int(e["end"]),
            "repeats": e["recurring"],
        })
    noon = datetime(day.year, day.month, day.day, 12).astimezone()
    wd = (day.weekday() + 1) % 7
    return {
        "type": "day",
        "date": day.isoformat(),
        "off": int(noon.utcoffset().total_seconds()),
        "title": f"{WEEKDAYS[wd]} {MONTHS[day.month - 1]} {day.day}",
        "long": f"{WEEKDAYS_LONG[wd]}, {MONTHS_LONG[day.month - 1]} {day.day}",
        "events": items,
    }


def build_month(events, year, month):
    first = date(year, month, 1)
    n = ((first.replace(day=28) + timedelta(days=4)).replace(day=1) - first).days
    counts = []
    for d in range(n):
        day = first + timedelta(days=d)
        a = local_midnight(day).timestamp()
        b = local_midnight(day + timedelta(days=1)).timestamp()
        counts.append(sum(1 for e in events if _overlaps(e, a, b)))
    return {
        "type": "month", "ym": f"{year}-{month:02d}", "title": f"{MONTHS_LONG[month - 1]} {year}",
        "year": year, "month": month, "firstWeekday": (first.weekday() + 1) % 7, "days": n, "counts": counts,
    }


def _line(obj):
    return json.dumps(obj, separators=(",", ":"))


def build_messages(events, key, now=None, days_back=7, weeks_ahead=6, max_bytes=MAX_BYTES):
    """Everything to send, as lines of JSON. Trims days off the end until it fits the display."""
    now = time.time() if now is None else now
    now_dt = datetime.fromtimestamp(now).astimezone()
    first = now_dt.date() - timedelta(days=days_back)
    n_days = days_back + weeks_ahead * 7
    day_msgs = [build_day(events, first + timedelta(days=i)) for i in range(n_days)]

    def build(n):
        last = first + timedelta(days=n - 1)
        months = []
        y, m = first.year, first.month
        while (y, m) <= (last.year, last.month):
            months.append(build_month(events, y, m))
            y, m = (y + 1, 1) if m == 12 else (y, m + 1)
        hello = {
            "type": "hello", "v": 1, "key": key, "now": int(now),
            "offset": int(now_dt.utcoffset().total_seconds()),
            "updated": ascii_text(f"{WEEKDAYS[(now_dt.weekday() + 1) % 7]} {clock(now_dt)}"),
            "from": first.isoformat(), "to": last.isoformat(),
        }
        lines = [_line(o) for o in [hello, *day_msgs[:n], *months, {"type": "end"}]]
        return lines, hello

    def size(lines):  # what the display stores
        return sum(len(l) + 1 for l in lines[1:-1])

    lines, hello = build(n_days)
    while size(lines) > max_bytes and n_days > days_back + 1:
        n_days -= 1
        lines, hello = build(n_days)
    return {
        "lines": lines, "from": hello["from"], "to": hello["to"], "days": n_days,
        "events": sum(len(d["events"]) for d in day_msgs[:n_days]), "bytes": size(lines),
    }


# ---------------------------------------------------------------------------------------------
# Settings and reading the calendar
# ---------------------------------------------------------------------------------------------

def load_config():
    try:
        return json.loads(CONFIG.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return {}


def save_config(cfg):
    try:
        CONFIG.write_text(json.dumps(cfg, indent=2), encoding="utf-8")
    except OSError as err:
        print(f"(Couldn't save settings to {CONFIG}: {err})")


def fetch(url):
    url = re.sub(r"^webcals?://", "https://", url.strip(), flags=re.I)
    req = urllib.request.Request(url, headers={"User-Agent": "calendar-display-sender"})
    with urllib.request.urlopen(req, timeout=60) as res:
        text = res.read().decode("utf-8", errors="replace")
    if not re.search(r"BEGIN:VCALENDAR", text, re.I):
        raise ValueError("the link didn't return a calendar")
    return text


def get_calendar(cfg, file=None):
    """The newest calendar we can get: the file, else the link, else the last copy."""
    if file:
        text = Path(file).read_text(encoding="utf-8", errors="replace")
        if not re.search(r"BEGIN:VCALENDAR", text, re.I):
            raise ValueError(f"{file} isn't a calendar (.ics) file")
        return text
    url = cfg.get("url")
    if url:
        try:
            text = fetch(url)
            cfg["last_ics"], cfg["last_ics_when"] = text, time.time()
            save_config(cfg)
            return text
        except Exception as err:  # noqa: BLE001 - network errors come in many shapes
            if cfg.get("last_ics"):
                when = datetime.fromtimestamp(cfg.get("last_ics_when", 0)).strftime("%a %I:%M %p")
                print(f"Couldn't read the link ({err}), so sending the copy from {when}.")
                return cfg["last_ics"]
            raise RuntimeError(f"Couldn't read the calendar link: {err}") from err
    if cfg.get("last_ics"):
        return cfg["last_ics"]
    raise RuntimeError("No calendar yet. Run with --url <your ICS link> or --file <downloaded .ics>.")


def preview(lines, days=3):
    msgs = [json.loads(l) for l in lines]
    day_msgs = [m for m in msgs if m["type"] == "day"]
    today = date.today().isoformat()
    start = next((i for i, d in enumerate(day_msgs) if d["date"] == today), 0)
    for d in day_msgs[start:start + days]:
        print(f"\n{d['long']}")
        if not d["events"]:
            print("  Nothing scheduled")
        for ev in d["events"]:
            where = f"  ({ev['where']})" if ev["where"] else ""
            print(f"  {ev['time']:>8}  {ev['title']}{where}")


# ---------------------------------------------------------------------------------------------
# Bluetooth
# ---------------------------------------------------------------------------------------------

def explain(reply):
    why = re.sub(r"^error\s*", "", reply)
    if why == "locked":
        return ("The display knows a different sender (your phone). On the display, open setup (hold the "
                "screen 5 seconds, let go), tick \"Let a different phone send\", Save, and run this again.")
    return f"The display said: {why}."


async def send_lines(lines, address=None, scan_seconds=15.0, log=print):
    from bleak import BleakClient, BleakScanner

    if address:
        device = address
        log(f"Connecting to {address}...")
    else:
        log(f"Looking for {DISPLAY_NAME}...")
        device = await BleakScanner.find_device_by_filter(
            lambda d, adv: SERVICE in [u.lower() for u in (adv.service_uuids or [])] or d.name == DISPLAY_NAME,
            timeout=scan_seconds,
        )
        if device is None:
            raise RuntimeError(f"Didn't find {DISPLAY_NAME}. Is it on, nearby, and away from its home Wi-Fi?")
        log(f"Found it ({device.address}). Connecting...")

    replies = asyncio.Queue()
    async with BleakClient(device, timeout=20.0) as client:
        await client.start_notify(STATUS, lambda _c, data: replies.put_nowait(bytes(data).decode("utf-8", "replace")))
        chunk = max(20, min(CHUNK, (getattr(client, "mtu_size", 23) or 23) - 3))

        async def write_line(line):
            data = (line + "\n").encode("utf-8")
            for i in range(0, len(data), chunk):
                await client.write_gatt_char(RX, data[i:i + chunk], response=True)

        async def reply(seconds):
            try:
                return await asyncio.wait_for(replies.get(), seconds)
            except asyncio.TimeoutError:
                raise RuntimeError("The display didn't answer.") from None

        log("Sending...")
        await write_line(lines[0])
        hello = await reply(10)
        if hello != "ready":
            raise RuntimeError(explain(hello))
        total = len(lines) - 1
        for i, line in enumerate(lines[1:], 1):
            await write_line(line)
            if i % 10 == 0 or i == total:
                log(f"  {i}/{total}", end="\r")
        log("")
        done = await reply(15)
        if not done.startswith("ok"):
            raise RuntimeError(explain(done))
        return done


# ---------------------------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------------------------

def send_once(cfg, args):
    text = get_calendar(cfg, args.file)
    now = time.time()
    weeks = cfg.get("weeks", 6)
    events = parse_ics(text, now - 8 * DAY, now + (weeks * 7 + 2) * DAY)
    out = build_messages(events, cfg["key"], now=now, weeks_ahead=weeks)
    through = date.fromisoformat(out["to"]).strftime("%b %d").replace(" 0", " ")
    fits = "" if out["days"] - 7 >= weeks * 7 else " (that's all that fits)"
    if args.preview:
        print(f"Would send {out['events']} events, through {through}{fits}, {out['bytes']} bytes.")
        preview(out["lines"])
        return True
    asyncio.run(send_lines(out["lines"], address=args.address or cfg.get("address"),
                           log=lambda *a, **k: print(*a, **k, flush=True)))
    print(f"Sent {out['events']} events, through {through}{fits}.")
    preview(out["lines"])
    return True


def main(argv=None):
    p = argparse.ArgumentParser(description="Send your calendar to the Bluetooth calendar display.")
    p.add_argument("--url", help="calendar link (.ics, e.g. Outlook's published ICS link); saved for next time")
    p.add_argument("--file", help="send a downloaded .ics file instead of the link")
    p.add_argument("--weeks", type=int, choices=[2, 4, 6, 8], help="how far ahead to send (saved; default 6)")
    p.add_argument("--every", type=float, metavar="MINUTES", help="keep running and send again every MINUTES")
    p.add_argument("--address", help="the display's Bluetooth address, to skip scanning (saved)")
    p.add_argument("--preview", action="store_true", help="show what would be sent; don't use Bluetooth")
    args = p.parse_args(argv)

    cfg = load_config()
    cfg.setdefault("key", uuid.uuid4().hex)  # identifies this computer to the display
    if args.url:
        cfg["url"] = args.url.strip()
    if args.weeks:
        cfg["weeks"] = args.weeks
    if args.address:
        cfg["address"] = args.address
    if not cfg.get("url") and not args.file and not cfg.get("last_ics"):
        try:
            cfg["url"] = input("Paste your calendar's ICS link: ").strip()
        except EOFError:
            cfg["url"] = ""
        if not cfg["url"]:
            print("No link given. Run again with --url <link> or --file <downloaded .ics>.")
            return 2
    save_config(cfg)

    while True:
        try:
            send_once(cfg, args)
            ok = True
        except Exception as err:  # noqa: BLE001 - report and carry on (or stop)
            print(f"Not sent: {err}")
            ok = False
        if not args.every:
            return 0 if ok else 1
        nxt = datetime.now() + timedelta(minutes=args.every)
        print(f"Next send at {nxt.strftime('%I:%M %p').lstrip('0')}. Press Ctrl+C to stop.\n")
        try:
            time.sleep(args.every * 60)
        except KeyboardInterrupt:
            return 0


if __name__ == "__main__":
    sys.exit(main())
