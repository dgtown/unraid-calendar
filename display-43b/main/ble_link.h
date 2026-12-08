// Bluetooth LE receiver: the same service and messages as the Cheap Yellow
// Display's cyd-ble build (display/src/main.cpp, "Bluetooth"), so the
// "Send to display" phone page and desktop/send_to_display.py work unchanged.
//
// The sender writes lines of JSON, each ending in "\n":
//   {"type":"hello","v":1,"key":"<random per sender>","now":<unix s>,"offset":<s east of UTC>,
//    "updated":"Sat 3:15 PM","from":"2026-11-14","to":"2026-12-26"}
//   {"type":"day","date":"2026-11-21",...}     one per day, same as /api/display
//   {"type":"month","ym":"2026-11",...}        one per month
//   {"type":"end"}
// and the display answers on the status characteristic: "ready", "ok <days>"
// or "error <why>". The first sender is remembered by its key; others are
// turned away until "Let a different phone send" is pressed in Settings.
#pragma once

#include <cstddef>

#define BLE_NAME "Calendar-Display"

enum class BleState { Off, Waiting, Connected, Receiving };

void ble_link_start();
BleState ble_link_state();
// The last thing worth telling the user ("Received 42 days", "Another phone tried to send").
// Copies it into `out`; returns a number that changes with each new message.
unsigned ble_link_message(char *out, size_t len, bool *is_error);
// Forget the remembered sender, so the next one to send is accepted.
void ble_link_forget_sender();
