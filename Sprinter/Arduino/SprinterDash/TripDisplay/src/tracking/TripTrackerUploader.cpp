#include <Arduino.h>
#include <ArduinoJson.h>
#include "TripTrackerUploader.h"
#include "RTClib.h"
#include "../Globals.h"
#include "../../secrets.h"
#include <WiFiClientSecure.h>

//
// TripTrackerUploader.cpp - Sends telemetry straight to TripTracker's own
// ingestion API on wyse, over the internet: Caddy on wilkiefamily.duckdns.org
// passes /van/<VAN_TOKEN>/api/v1/positions* to TripTracker (setup-caddy.sh;
// PowerMonitor PLAN.md "Plan: van to wyse over DuckDNS"). The Tailscale tunnel
// this first planned never worked: the van's GL-X750 can't run Tailscale.
//
// POST TRIPTRACKER_URL_BASE/api/v1/positions
// Header: X-Device-Key: TRIPTRACKER_DEVICE_KEY
// Body: {"recorded_at": <unix ts>, "lat":.., "lon":.., "elevation_m":..,
//        "speed_mps":.., "ignition":.., "engine_miles":..}
//
// recorded_at is sent as a plain Unix timestamp (number, not an ISO8601
// string) - TripTracker's Pydantic schema accepts either.
//
// HTTPS without checking the certificate: the token in the path (and the
// device key) keep bots out; TLS only keeps them out of plain sight.
//

#ifndef TRIPTRACKER_URL_BASE   // Older secrets.h: plain http to host:port
#define TRIPTRACKER_STR2(x) #x
#define TRIPTRACKER_STR(x) TRIPTRACKER_STR2(x)
#define TRIPTRACKER_URL_BASE "http://" TRIPTRACKER_HOST ":" TRIPTRACKER_STR(TRIPTRACKER_PORT)
#endif

static void beginRequest(HTTPClient &http, WiFiClientSecure &tls, WiFiClient &plain, const char *url)
{
    if (strncmp(url, "https://", 8) == 0)
    {
        tls.setInsecure();
        http.begin(tls, url);
    }
    else
        http.begin(plain, url);
}

void TripTrackerUploader::init(TrackLogger *_trackLogger)
{
    trackLoggerPtr = _trackLogger;

    _requestQueue = xQueueCreate(TRIPTRACKER_QUEUE_SIZE, sizeof(PositionRequest));
    xTaskCreatePinnedToCore(backgroundTask, "TripTrackerHTTP", 12288, this, 1, &_taskHandle, 0);

    // Not the URL: it carries the token, and these logs go to Papertrail
    logger.log(INFO, "TripTrackerUploader ready (async) -> %s", strncmp(TRIPTRACKER_URL_BASE, "https://", 8) == 0 ? "wyse over https" : "plain http");
}

// ---- Background task running on Core 0 ----

void TripTrackerUploader::backgroundTask(void* param)
{
    TripTrackerUploader* self = (TripTrackerUploader*)param;
    PositionRequest req;

    for (;;)
    {
        if (xQueueReceive(self->_requestQueue, &req, portMAX_DELAY) == pdTRUE)
        {
            if (self->sendPosition(req))
                self->uploadedCount++;
            else
                self->failedCount++;
        }
    }
}

// ---- Enqueue a live-position request for the background task ----

bool TripTrackerUploader::enqueue(float lat, float lon, float elevMeters, float speedMps, uint32_t unixTimestamp, int ignition, float engineMiles)
{
    if (_requestQueue == nullptr)
        return false;

    PositionRequest req = { lat, lon, elevMeters, speedMps, unixTimestamp, ignition, engineMiles };

    if (xQueueSend(_requestQueue, &req, 0) != pdTRUE)
    {
        PositionRequest discarded;
        xQueueReceive(_requestQueue, &discarded, 0);  // remove oldest
        logger.log(WARNING, "TripTracker queue full — dropped oldest position");
        failedCount++;
        xQueueSend(_requestQueue, &req, 0);  // now guaranteed to succeed
    }
    return true;
}

// ---- Live position sending ----

void TripTrackerUploader::sendLivePosition(float lat, float lon, float elevFeet, float speedMph, uint32_t secondsSince2000, bool ignitionOn, float engineMiles)
{
    // Skip if no valid position (0,0 = no fix yet)
    if (lat == 0 || lon == 0)
        return;

    // Throttle to LIVE_SEND_INTERVAL to avoid flooding the server/tunnel
    if (millis() < nextLiveSend)
        return;
    nextLiveSend = millis() + LIVE_SEND_INTERVAL;

    float elevMeters = elevFeet * 0.3048;
    float speedMps = speedMph * 0.44704;
    uint32_t unixTs = secondsSince2000 + SECONDS_FROM_1970_TO_2000;

    logger.log(VERBOSE, "TripTracker live: %f,%f elev=%fm spd=%fmps ign=%d miles=%f", lat, lon, elevMeters, speedMps, ignitionOn, engineMiles);

    enqueue(lat, lon, elevMeters, speedMps, unixTs, ignitionOn ? 1 : 0, engineMiles);
}

// ---- Synchronous send of a single position (used by the background task) ----

bool TripTrackerUploader::sendPosition(const PositionRequest &req)
{
    StaticJsonDocument<384> doc;
    doc["recorded_at"] = req.unixTimestamp;
    doc["lat"] = req.lat;
    doc["lon"] = req.lon;
    doc["elevation_m"] = req.elevMeters;
    doc["speed_mps"] = req.speedMps;
    if (req.ignition >= 0)
        doc["ignition"] = (bool)req.ignition;
    if (req.engineMiles >= 0)
        doc["engine_miles"] = req.engineMiles;

    String body;
    serializeJson(doc, body);

    char url[192];
    snprintf(url, sizeof(url), "%s/api/v1/positions", TRIPTRACKER_URL_BASE);

    WiFiClientSecure tls;
    WiFiClient plain;
    HTTPClient http;
    beginRequest(http, tls, plain, url);
    http.addHeader("Content-Type", "application/json");
    http.addHeader("X-Device-Key", TRIPTRACKER_DEVICE_KEY);
    http.setTimeout(5000);
    int httpCode = http.POST(body);
    http.end();

    if (httpCode == 201)
    {
        logger.log(VERBOSE, "TripTracker send OK (total: %d)", uploadedCount + 1);
        return true;
    }
    logger.log(WARNING, "TripTracker upload failed: HTTP %d  body: %s", httpCode, body.c_str());
    return false;
}

// ---- Batch upload of stored GPX files ----
// Called periodically from the main loop when connected. Reads trackpoints
// from previously-recorded GPX files on LittleFS and replays them as JSON
// array POSTs to /positions/batch, BATCH_POINTS_PER_UPLOAD at a time - this
// backfills TripTracker's history with positions recorded while offline.

void TripTrackerUploader::loadProgress()
{
    progressLoaded = true;
    progressFile = "";
    progressSent = 0;
    File p = LittleFS.open(BATCH_PROGRESS_FILE, "r");
    if (!p)
        return;
    progressFile = p.readStringUntil('\n');
    progressFile.trim();
    progressSent = p.readStringUntil('\n').toInt();
    p.close();
}

void TripTrackerUploader::saveProgress()
{
    File p = LittleFS.open(BATCH_PROGRESS_FILE, "w");
    if (!p)
        return;
    p.printf("%s\n%d\n", progressFile.c_str(), progressSent);
    p.close();
}

// Oldest file first (names are dates). A file is deleted only once TripTracker has every
// point in it, and never while it's today's file (still being written). Until 2027-01-02
// this deleted each file as soon as it had read 20 points from it, before the POST and
// whatever its result, so offline tracks (and today's file, every GPS update) were lost.
// Today's file waits for BATCH_POINTS_PER_UPLOAD new points: live mode covers the present.
// TripTracker drops points it already has (same recorded_at), so a resend is harmless.
void TripTrackerUploader::uploadBuffered()
{
    if (trackLoggerPtr == nullptr)
        return;

    if (millis() < nextBatchRetry)
        return;

    if (!progressLoaded)
        loadProgress();

    int fileCount = trackLoggerPtr->getFileCount();
    if (fileCount == 0)
        return;
    String filename;
    for (int fi = 0; fi < fileCount; fi++)
    {
        String n = trackLoggerPtr->getFileName(fi);
        if (n.length() > 0 && (filename.length() == 0 || n < filename))
            filename = n;
    }
    if (filename.length() == 0)
        return;
    String fullPath = String(TRACK_DIR) + "/" + filename;
    bool isToday = (fullPath == trackLoggerPtr->getCurrentFileName());
    if (filename != progressFile)
    {
        progressFile = filename;
        progressSent = 0;
    }

    DynamicJsonDocument doc(8192);
    JsonArray points = doc.createNestedArray("points");
    int pointsQueued = 0;
    int pointIndex = 0;
    bool moreInFile = false;

    File f = LittleFS.open(fullPath, "r");
    if (!f)
        return;
    while (f.available())
    {
        String line = f.readStringUntil('\n');
        if (line.indexOf("<trkpt") < 0)
            continue;
        if (pointIndex++ < progressSent)
            continue;
        if (pointsQueued >= BATCH_POINTS_PER_UPLOAD)
        {
            moreInFile = true;
            break;
        }

        float lat = 0, lon = 0, ele = 0, speedMps = 0;
        long ts = 0;

        int latIdx = line.indexOf("lat=\"");
        int lonIdx = line.indexOf("lon=\"");
        if (latIdx >= 0 && lonIdx >= 0)
        {
            lat = line.substring(latIdx + 5, line.indexOf("\"", latIdx + 5)).toFloat();
            lon = line.substring(lonIdx + 5, line.indexOf("\"", lonIdx + 5)).toFloat();
        }

        int eleIdx = line.indexOf("<ele>");
        if (eleIdx >= 0)
            ele = line.substring(eleIdx + 5, line.indexOf("</ele>")).toFloat();

        // GPX <speed> is already stored in m/s (see TrackLogger)
        int spdIdx = line.indexOf("<speed>");
        if (spdIdx >= 0)
            speedMps = line.substring(spdIdx + 7, line.indexOf("</speed>")).toFloat();

        int timeIdx = line.indexOf("<time>");
        if (timeIdx >= 0)
        {
            String timeStr = line.substring(timeIdx + 6, line.indexOf("</time>"));
            int yr = timeStr.substring(0, 4).toInt();
            int mo = timeStr.substring(5, 7).toInt();
            int dy = timeStr.substring(8, 10).toInt();
            int hr = timeStr.substring(11, 13).toInt();
            int mn = timeStr.substring(14, 16).toInt();
            int sc = timeStr.substring(17, 19).toInt();
            DateTime dt(yr, mo, dy, hr, mn, sc);
            ts = dt.unixtime();
        }

        pointsQueued++;   // Counted even if skipped below, so progress stays in step with the file
        if (lat != 0 && lon != 0)
        {
            JsonObject point = points.createNestedObject();
            point["recorded_at"] = ts;
            point["lat"] = lat;
            point["lon"] = lon;
            point["elevation_m"] = ele;
            point["speed_mps"] = speedMps;
            // Ignition state isn't stored per point in the GPX, so it's omitted
            // (TripTracker doesn't use it for trip detection anyway).
        }
    }
    f.close();

    // Nothing new in it
    if (pointsQueued == 0)
    {
        if (!isToday)
        {
            trackLoggerPtr->deleteFile(filename);   // Every point is in TripTracker
            progressFile = "";
            progressSent = 0;
            saveProgress();
        }
        return;
    }
    // Today's file: wait for a full batch (live mode already sent the latest)
    if (isToday && !moreInFile && pointsQueued < BATCH_POINTS_PER_UPLOAD)
        return;

    batchInProgress = true;
    int httpCode = 201;
    if (points.size() > 0)
    {
        String body;
        serializeJson(doc, body);

        char url[192];
        snprintf(url, sizeof(url), "%s/api/v1/positions/batch", TRIPTRACKER_URL_BASE);

        WiFiClientSecure tls;
        WiFiClient plain;
        HTTPClient http;
        beginRequest(http, tls, plain, url);
        http.addHeader("Content-Type", "application/json");
        http.addHeader("X-Device-Key", TRIPTRACKER_DEVICE_KEY);
        http.setTimeout(10000);
        httpCode = http.POST(body);
        http.end();
    }
    batchInProgress = false;

    if (httpCode == 201)
    {
        uploadedCount += points.size();
        progressSent += pointsQueued;
        saveProgress();
        nextBatchRetry = millis() + BATCH_SEND_INTERVAL;
        logger.log(VERBOSE, "TripTracker batch upload OK: %d points (%s, %d sent)", (int)points.size(), filename.c_str(), progressSent);
    }
    else
    {
        failedCount += points.size();
        logger.log(WARNING, "TripTracker batch upload failed: HTTP %d (kept for retry)", httpCode);
        nextBatchRetry = millis() + BATCH_RETRY_INTERVAL;
    }
}

bool TripTrackerUploader::isUploading()
{
    return batchInProgress;
}

int TripTrackerUploader::getUploadedCount()
{
    return uploadedCount;
}

int TripTrackerUploader::getFailedCount()
{
    return failedCount;
}
