#pragma once

#include "esp_err.h"

// The physical button: debounce plus short and long press detection.
//
//   Debounce    the pin must hold the same level for 30 ms.
//   Long press  reported as soon as the button has been held for 500 ms (while still held).
//   Short press reported on release, if the button was held for less than 500 ms.
//
// Presses are posted to app_state as EVT_LONG_PRESS and EVT_SHORT_PRESS. What a press means
// depends on the state, and that logic lives in app_state, not here.
//
// A button already held down when input_init() runs must be released before it counts, so
// holding the button at power-on never starts a recording. A button held for over 10 s is
// reported once as E620 (stuck).

// The two buttons: debounce plus press detection. Both pins are inputs with the internal
// pull-up; pressed = low. The pin must hold the same level for 30 ms.
//
//   Record   held for 500 ms: EVT_LONG_PRESS (start or stop; reboot from ERROR), reported while
//            still held. A shorter press does nothing, so a bump cannot end a recording.
//   Privacy  EVT_SHORT_PRESS as soon as it is pressed (toggle pause, or arm it in IDLE).
//
// What an event means depends on the state, and that logic lives in app_state, not here.
// A button already held down when input_init() runs must be released before it counts.
// A button held for over 10 s is reported once as E620 (stuck).

esp_err_t input_init(int rec_gpio, int privacy_gpio);