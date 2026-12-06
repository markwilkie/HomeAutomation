// OTA over Thread (PLAN.md OTA recommendation, M6). Plain HTTP over a raw
// IPv6 socket to wyse -- no esp-tls/getaddrinfo, the step that broke
// MiniSplit -- written with esp_ota_begin/write/end into the other app slot.
//
// Trigger (not decided in PLAN.md yet, see "Still open"): the station polls a
// manifest on the same server, CONFIG_WS_OTA_MANIFEST_PATH:
//   {"version":"0.2.0","path":"/firmware/weatherstation/weatherstation-0.2.0.bin",
//    "size":654321,"sha256":"<64 hex>"}
// and updates when "version" is newer than the running one or is the
// version HA requested (PLAN.md M4c).
#pragma once
#include <stdbool.h>

typedef enum {
    OTA_NO_SERVER,      // manifest not reachable
    OTA_UP_TO_DATE,     // manifest read, same version
    OTA_FAILED,         // newer image offered but download/verify failed
} ota_result_t;         // (on success the device reboots and never returns)

// True if this boot is a new OTA image that hasn't been confirmed yet.
bool ota_pending_verify(void);
// Confirm the running image so the bootloader keeps it (cancels rollback).
void ota_mark_valid(void);
// Fetch the manifest and update if it offers a newer version, or exactly
// `requested` (HA's OTA version, may be NULL/""), which allows a deliberate
// downgrade. Reboots on success.
ota_result_t ota_check(const char *requested);
