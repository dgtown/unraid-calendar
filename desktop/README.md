# Send to display (Python)

A computer version of the phone page (<https://dgtown.github.io/unraid-calendar/>): it reads your
calendar link (Outlook's published ICS link, or any `.ics`) and sends it over Bluetooth to the
**Bluetooth build** of the display (`cyd-ble`, shows up as **Calendar-Display**). It sends exactly what
the phone page sends, so the display works the same either way.

Handy on a work PC next to the display: it can read the Outlook link directly (no "download the .ics"
workaround), and it can keep running and re-send every half hour so the display stays current.

## Setup (once)

1. Install Python 3.9 or newer (on Windows, from python.org; tick **Add python.exe to PATH**).
   The computer needs Bluetooth.
2. Download this folder (`send_to_display.py` and `requirements.txt`), open a terminal in it and run:

       py -m pip install -r requirements.txt        (Windows)
       python3 -m pip install -r requirements.txt   (Mac/Linux)

3. The display accepts only the first sender it saw (your phone, if you've used the phone page).
   To let this computer send: on the display, hold the screen 5 seconds, let go, tick
   **Let a different phone send**, and Save. After that the computer is the sender; to go back to the
   phone, tick it again.

## Use

    py send_to_display.py                 first time it asks for your ICS link, then sends
    py send_to_display.py --every 30      keep running and send every 30 minutes (Ctrl+C stops)
    py send_to_display.py --weeks 8       how far ahead: 2, 4, 6 (default) or 8 weeks
    py send_to_display.py --file cal.ics  send a downloaded .ics file instead of the link
    py send_to_display.py --url <link>    change the saved link
    py send_to_display.py --preview       show what would be sent, without Bluetooth

(`python3` instead of `py` on Mac/Linux.) The display must be away from its home Wi-Fi, since it only
listens on Bluetooth when it can't reach the calendar app.

Settings (the link, weeks, this computer's key and the last calendar read) are kept in
`.calendar-display.json` in your home folder. If the link can't be read, the last copy is sent.
Times use this computer's time zone.

## Tests

    pip install -r requirements.txt pytest && pytest desktop
