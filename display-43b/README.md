# Calendar display: Waveshare ESP32-S3-Touch-LCD-4.3B (Bluetooth)

A bigger version of the Bluetooth calendar display, for the
[Waveshare ESP32-S3-Touch-LCD-4.3B](https://docs.waveshare.com/ESP32-S3-Touch-LCD-4.3B)
(800x480 touch screen). Like the Cheap Yellow Display's `cyd-ble` build, it gets
the calendar over Bluetooth from:

- the **Send to display** page on a phone: https://dgtown.github.io/unraid-calendar/
- or `desktop/send_to_display.py` on a computer (see `desktop/README.md`)

Both read an `.ics` calendar (such as Outlook's published calendar link), turn
it into days and months, and send them to the display, which advertises as
**Calendar-Display**. The display keeps the last calendar in flash and the time
in its battery-backed clock, so both are back after a restart. No Wi-Fi is used.

The screens come from the smart alarm clock's calendar page
(dgtown/smart-alarm-clock), built with ESP-IDF 5.5 and LVGL 9:

- **List**: today and the next two weeks; the event on now is highlighted, long
  titles scroll sideways. The title bar shows the date and time.
- **Month**: tap *Month*; a dot per event (up to three); arrows or a swipe for
  other months; tap a day to see it.
- **Day**: one day's events; arrows or a swipe for the day before or after.
- After two minutes without a touch it goes back to today's list.
- **Settings** (gear, top left): Bluetooth status, *Let a different one send*,
  24-hour times, and turning the picture upside down.

The first phone or computer to send is remembered and others get "locked";
press *Let a different one send* in Settings to switch.

## Install

Download `calendar-display-43b.bin` (the GitHub Actions build of this folder,
or the `display-latest` release once merged) and flash it **at 0x0** with
https://espressif.github.io/esptool-js/ or:

```sh
esptool.py --chip esp32s3 -p COMx write_flash 0x0 calendar-display-43b.bin
```

Then send the calendar from the phone page or the Python app.

## Build

```sh
cd display-43b
idf.py set-target esp32s3
idf.py build
idf.py -p COMx flash monitor
```

## Hardware notes

- Pins and panel timings follow Waveshare's 4.3B examples: RGB data on GPIO
  0-2, 10, 14, 17, 18, 21, 38-42, 45, 47, 48; HSYNC 46, VSYNC 3, DE 5, PCLK 7.
- Touch (GT911), the PCF85063 clock and the CH422G IO expander share I2C on
  GPIO 8 (SDA) and 9 (SCL). The CH422G drives touch reset (EXIO1), the
  backlight (EXIO2, on or off only), panel reset (EXIO3) and the microSD chip
  select (EXIO4).
- If the picture is shifted or flickers, the panel timings in
  `components/bsp/bsp_lcd43b.cpp` are the place to look.
