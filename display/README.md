# Calendar on a Cheap Yellow Display

Firmware for the ESP32-2432S028R "Cheap Yellow Display" (2.8" 320x240 touchscreen) that shows the
next few days of your calendar, refreshing every few minutes over Wi-Fi.

- Agenda for today and the coming days (7 by default), with the event that's on now highlighted
- Month view with a dot for each event (up to three per day); tap a day to see its events
- Clock in the top bar, using the calendar server's time zone
- Tap the top bar to switch between the list and the month (it remembers your choice)
- List: tap the right half (or swipe left) for the next page, the left half for the previous page
- Month: tap the arrows at either end of the top bar (or swipe left/right) for the next/previous
  month; in a day, the arrows (or a swipe) go to the next/previous day and the middle of the top bar
  goes back to the month
- Left alone it cycles through today, the week list and the month every 15 seconds; touching it
  holds the current view for a minute (both times, and switching it off, are in setup)
- Dims at night (10pm-7am by default); a tap lights it up for 30 seconds
- Quick, light taps count; if it misses taps or reacts to nothing, change "Touch sensitivity" in
  setup (1 = firm press, 8 = lightest, 4 by default)
- Everything is set up from your phone, no code changes needed

## 1. Turn on the display feed in the calendar app

The display reads `/api/display?token=...`, which uses the same `FEED_TOKEN` as the phone feed.
If you already subscribed your phone to `calendar.ics?token=...`, you're done. Otherwise set
`FEED_TOKEN` to a long random string in the Unraid template and apply.

Check it in a browser: `http://<unraid-ip>:8080/api/display?token=<FEED_TOKEN>` should show JSON.

## 2. Flash the firmware (no tools to install)

1. On GitHub, open **Actions → Build display firmware**, pick the latest green run, and download
   the artifact: `calendar-display-cyd` for the usual board with one micro-USB port, or
   `calendar-display-cyd2usb` for the newer board with both micro-USB and USB-C. Unzip it.
2. Plug the display into your computer with a USB data cable.
3. In Chrome or Edge, open <https://espressif.github.io/esptool-js/>, click **Connect** and pick the
   serial port (it's a CH340; Windows and older macOS may need the CH340 driver).
4. Set **Flash Address** to `0x0`, choose the `.bin` file, click **Program** and wait for it to
   finish. Press the board's RST button (or unplug and replug).

With PlatformIO instead: `cd display && pio run -e cyd -t upload`.

## 3. Set it up from your phone

On first start the screen shows setup instructions:

1. Join the Wi-Fi **Calendar-Setup** (password `calendar`).
2. A setup page opens (or browse to `http://192.168.4.1`). Tap **Configure WiFi**.
3. Pick your home Wi-Fi and enter its password, then fill in:
   - **Calendar address**: `http://<unraid-ip>:8080` (add the `BASE_PATH` if you use one, or use your
     `https://` reverse-proxy address)
   - **FEED_TOKEN**
4. Tap **Save**. The display restarts and shows your calendar.

The setup screen shows why it opened at the bottom. To change settings later, hold your finger on the
screen until the bottom line says "Let go: setup" (about 5 seconds), then let go. Once it's set up it
never opens setup by itself: if your Wi-Fi isn't back yet after a power cut, it shows "No Wi-Fi, retrying"
and keeps trying every 30 seconds.

## Updating later (over Wi-Fi, settings kept)

Flashing over USB at `0x0` erases the Wi-Fi, calendar and touch settings. Once the display is running
you can update it from a browser instead, and everything is kept:

1. Download the newest update file for your board from the
   [display-latest release](https://github.com/dgtown/unraid-calendar/releases/tag/display-latest):
   `calendar-display-cyd-update.bin` (or `calendar-display-cyd2usb-update.bin`).
2. On a computer on the same network, open `http://calendar-display.local/update`. If that name
   doesn't work, use the display's address, shown for a couple of seconds each time it starts
   ("To update later, browse to: http://192.168.x.x/update").
3. Sign in with the name `calendar` and your `FEED_TOKEN` as the password.
4. Choose the `-update.bin` file and press **Update**. The display shows "Updating", then restarts.

The file without `-update` is only for the first install over USB. If an update ever leaves the
display unusable, flash that one at `0x0` again.

## Bluetooth version (for a desk without usable Wi-Fi)

The `cyd-ble` build (`cyd2usb-ble` for the two-port board) also works where the display can't reach
the calendar app, such as at work. There it shows a calendar that your Android phone sends over
Bluetooth from the **Send to display** page, <https://dgtown.github.io/unraid-calendar/>, which reads an
Outlook (or any) `.ics` calendar link right on the phone. Nothing goes through the calendar server or
any other server.

- At start-up it looks for its saved Wi-Fi for 15 seconds. If that network is there (and a calendar
  address is set), it works exactly like the normal build, Wi-Fi updates included. Otherwise it
  switches to Bluetooth and shows up as **Calendar-Display**. With no calendar address set it always
  uses Bluetooth, and setup doesn't open by itself.
- The display keeps the last calendar it was sent (in flash, so it survives a power cut) and reads the
  days, week and month views from it. The phone sends a week back and 2 to 8 weeks ahead (up to about
  300 events); days outside that show as empty.
- The clock comes from the phone. After a restart it carries on from the last send and the bottom line
  says "Clock may be off: send from phone" until you send again.
- Only the first phone that sends is accepted. To use another phone (or after clearing Chrome's data
  for the page), open setup (hold the screen 5 seconds, let go), tick **Let a different phone send**
  and Save.

### Phone page

1. Publish your Outlook calendar: Outlook on the web → Settings → Calendar → Shared calendars →
   Publish a calendar, choose **Can view all details**, and copy the **ICS** link.
2. On the Pixel, open <https://dgtown.github.io/unraid-calendar/> in Chrome (Menu → Add to Home screen
   makes it an app icon) and paste the link.
3. Tap **Send to display**, pick **Calendar-Display**, and wait for "Sent ... events".

If Outlook doesn't let the page read the link, the page says so: open the link in Chrome so the `.ics`
file downloads, then tap **Use a downloaded .ics file instead** and pick it.

From a computer instead of the phone: see [`desktop/`](../desktop/README.md), a Python script that
sends the same thing over the computer's Bluetooth and can re-send on a timer.

The page lives in `phone/` and is published by the "Publish phone page" workflow. One-time setup:
repository **Settings → Pages → Source: GitHub Actions**.

### Installing it

The first install of a Bluetooth build is over USB at `0x0` (step 2, using the `calendar-display-cyd-ble`
artifact). That erases saved settings, so touch calibration runs again. Afterwards, Wi-Fi updates
work whenever the display is on its Wi-Fi: use `calendar-display-cyd-ble-update.bin`.

## Troubleshooting

| Bottom line says | Fix |
| --- | --- |
| Wrong token | The token doesn't match `FEED_TOKEN` in the app. |
| Not found | Update the calendar container (Force Update) so it has `/api/display`, or check `BASE_PATH`. |
| Can't reach calendar | Check the address. Use the server's LAN IP, not `localhost`. |
| Too many wrong tokens | The app locks out an address after repeated bad tokens; wait 15 minutes. |

- **Colours look like a negative**: open setup and tick *Invert colours*.
- **Upside down**: tick *Turn the picture upside down*.
- **White or garbled screen**: you probably have the other board version; flash the other `.bin`.
- **Taps land in the wrong place**: on first start the display asks you to tap five crosses so it
  learns how its touch panel is wired (press each firmly for a second). The small numbers at the
  bottom are the raw readings, useful when reporting a problem. To do it again, hold the screen 5 s, let go, tick
  "Redo touch calibration" in setup and Save.
