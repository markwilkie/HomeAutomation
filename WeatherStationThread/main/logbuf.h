// Keeps the last LOGBUF_SIZE bytes of ESP log output in RAM so the station
// can send them over MQTT (no USB on the roof). Added 2026-12-07 to see why
// the LP-core counter wouldn't start after the move to the roof.
#pragma once
#include <stddef.h>

#define LOGBUF_SIZE 1536

void logbuf_init(void);              // hook esp_log; call first thing in app_main
// Copy the buffer, oldest first, NUL-terminated; returns the length.
size_t logbuf_copy(char *dst, size_t len);
