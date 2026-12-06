// Shared by the LP-core counter (ulp/main.c) and pulses.c. Plain numbers:
// the LP core can't include board.h (it pulls in HP drivers). pulses.c
// checks these against board.h at compile time.
#pragma once

#define WS_WIND_PIN         4         // LP IO 4 = GPIO4 (PIN_WIND_PULSE)
#define WS_RAIN_PIN         5         // LP IO 5 = GPIO5 (PIN_RAIN_PULSE)
#define WS_WIND_LOCKOUT_US  1000      // 1 ms
#define WS_RAIN_LOCKOUT_US  2000000   // 2 s
