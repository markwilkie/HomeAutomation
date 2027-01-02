#ifndef CHECK_REPORTER_H
#define CHECK_REPORTER_H

/*
 * CheckReporter - POSTs the health checks straight to wyse (Caddy -> HA webhook), next to
 * the Papertrail lines (PLAN.md "Plan: van to wyse over DuckDNS"). Sends the latest state on
 * every summary (each change and every 10 min); if it can't (no WiFi, wyse not answering),
 * it tries again every minute with whatever is latest then. Only the latest matters: HA
 * shows the state now, the Papertrail lines keep the history.
 *
 * HTTPS without checking the certificate (like the time API call): the token in the path is
 * what keeps bots out; TLS only keeps it out of plain sight on the way.
 */

#include <Arduino.h>
#include "../battery/HealthChecks.h"

#define REPORT_RETRY_MS   60000UL   // After a failed send
#define REPORT_TIMEOUT_MS 8000      // Per request: cellular can be slow, but the loop waits on it

class CheckReporter {
public:
    void begin(HealthChecks* checks, const char* url) { hc = checks; this->url = url; }
    void poll(bool wifiConnected);  // Call every loop
private:
    HealthChecks* hc = nullptr;
    const char* url = nullptr;
    uint32_t sentSeq = 0;
    uint32_t lastTry = 0;
    bool tried = false;
    int failures = 0;               // In a row; logged on the first and when it works again
};

#endif
