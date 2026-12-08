# Calendar Sender (Android)

An Android app version of the phone page (<https://dgtown.github.io/unraid-calendar/>) and the Python
sender (`desktop/`). It reads your calendar link (Outlook's published ICS link, or any `.ics` link) and
sends it over Bluetooth to every **Calendar-Display** in range: the `cyd-ble` build of the Cheap Yellow
Display and the 4.3" Waveshare build. It sends exactly what the phone page and the Python app send
(the tests check this line for line), so the displays work the same whichever one sent.

What it adds over the web page: it can **send by itself in the background**. With "Send automatically"
on, Android watches for a display's Bluetooth signal (a low-power scan the phone runs for the app, even
when it's closed). When you walk up to a display, the app reads your calendar link and sends it, then
sends again at the interval you pick (default every hour) while you stay near it. No display around,
nothing happens. It also reads the Outlook link directly, with no "download the .ics" workaround.

Needs Android 12 or newer and Bluetooth.

## Install (sideload)

1. On the phone, open <https://github.com/dgtown/unraid-calendar/releases/tag/android-latest> and tap
   **calendar-sender.apk**. (Before the first merge to main, the APK is in the PR's
   "Android app" check, under Artifacts.)
2. Open the download. Android asks to allow installs from Chrome: allow it, then **Install**.
   Play Protect may warn that it doesn't know the app; choose **Install anyway**.
3. Newer builds install over the old one and keep the settings.

## Set up

1. Paste your Outlook published ICS link (the same one the phone page uses). To show several calendars
   together, put each link on its own line; the display gets them merged into one calendar. If a link
   can't be read, the app uses its last good copy of that link and says so.
2. Near a display, tap **Send now**. The first time, allow **Nearby devices**.
3. Each display accepts only the first phone or computer that sent to it. If the app says the display
   knows a different phone: on the display, hold the screen 5 seconds, let go, tick
   **Let a different phone send**, Save, and send again.
4. Turn on **Send automatically when I'm near a display** and pick how often to re-send. Tap
   **Let it run in the background** so Android doesn't put the app to sleep.

**Preview** reads the calendar and shows the next three days without using Bluetooth, which is handy for
checking the link at home.

## How it works

- `core/Pack.kt`: `.ics` to display messages; a port of `desktop/send_to_display.py` (same JSON lines).
- `ble/Display.kt`: finds displays by their service UUID and sends the lines (200-byte writes with
  response; `hello` must answer `ready`, `end` must answer `ok <days>`), as in `display/src/main.cpp`.
- `Background.kt`: the "display seen" scan (`NearbyReceiver`) and a periodic WorkManager job.

## Build

GitHub Actions (`.github/workflows/android.yml`) runs the tests, comparing the output with the Python
app's for `app/src/test/resources/outlook.ics`, and builds the signed APK. Locally, with the Android SDK:
`gradle -p android assembleRelease`.

`app/sideload.keystore` is a signing key kept in the repo on purpose, so that every build can update the
installed app. It's only for sideloading this personal app, not a Play Store key.
