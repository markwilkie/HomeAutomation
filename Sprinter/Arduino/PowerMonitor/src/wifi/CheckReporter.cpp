#include "CheckReporter.h"
#include <WiFiClientSecure.h>
#include <HTTPClient.h>

void CheckReporter::poll(bool wifiConnected)
{
    if(!hc || !url || !wifiConnected) return;
    uint32_t seq = hc->getReportSeq();
    if(seq == sentSeq) return;
    if(tried && failures > 0 && millis() - lastTry < REPORT_RETRY_MS) return;
    tried = true;
    lastTry = millis();

    String body = hc->buildReport();
    WiFiClientSecure client;
    client.setInsecure();
    HTTPClient http;
    http.begin(client, url);
    http.setTimeout(REPORT_TIMEOUT_MS);
    http.setConnectTimeout(REPORT_TIMEOUT_MS);
    http.addHeader("Content-Type", "application/json");
    int code = http.POST(body);
    http.end();

    // HA's webhook answers 200 whatever the automation does
    if(code >= 200 && code < 300)
    {
        if(failures > 0) logger.log(INFO, "Report: sent to wyse again after %d failed tries", failures);
        failures = 0;
        sentSeq = seq;
        return;
    }
    if(failures == 0) logger.log(WARNING, "Report: couldn't send to wyse (HTTP %d), retrying every minute", code);
    failures++;
}
