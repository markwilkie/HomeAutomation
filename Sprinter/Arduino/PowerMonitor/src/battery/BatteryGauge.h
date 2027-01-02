#ifndef BATTERY_GAUGE_H
#define BATTERY_GAUGE_H

/*
 * BatteryGauge - Ah and hours left for the pair of SOK batteries
 *
 * Neither BMS reports small currents, so a battery can supply power while it
 * reads exactly 0 A and its percentage doesn't move. This class estimates those
 * hidden Ah, keeps per-battery Ah totals, and detects a full charge, which resets them.
 *
 * poll() runs in the main loop (never in a BLE callback) and only does work when a
 * new 0xF0 packet has arrived. State is kept in NVS so a reboot doesn't lose it.
 *
 * See README.md "Battery gauge firmware" for the reasoning.
 */

#include <Arduino.h>
#include <ESP32Time.h>
#include <Preferences.h>
#include "../ble/BT2Reader.h"
#include "../ble/SOKReader.h"
#include "../ble/ShuntReader.h"
#include "../logging/logger.h"

extern Logger logger;

// ============================================================================
// TUNABLE NUMBERS - all estimates from the Dec 2026 logs unless noted; expect changes
// ============================================================================
#define BATTERY_AH            100.0f  // Rated Ah of one battery (not measured)
#define CUTOFF_AMPS_1         0.89f   // Smallest discharge each BMS was seen to report
#define CUTOFF_AMPS_2         0.78f
#define HIDDEN_FILL           1.0f    // How much of the hidden current is real: 1 = all, 0 = none
#define HIDDEN_SEED_AH_1      27.0f   // Hidden Ah on first boot (empty NVS), as of 2026-12-27 19:59
#define HIDDEN_SEED_AH_2      4.0f
#define SHARE_START           0.9f    // Bat1 amps / Bat2 amps until it has been measured
#define SHARE_MIN             0.4f
#define SHARE_MAX             2.0f
#define SHARE_MIN_PAIR_AMPS   2.5f    // Only measure the share at or above this total
#define DEFAULT_LOAD_AMPS     1.9f    // Average load until there is an hour of data
#define NO_CHARGE_AMPS        0.5f    // Below this the charger counts as off
#define FULL_VOLTS            14.4f
#define FULL_TAPER_AMPS       4.0f
#define LOW_VOLTS             12.5f   // Low-voltage warning, a guess
#define SAME_CHARGE_AH        5.0f    // Pair discharge after which a battery no longer counts as full, a guess

// ============================================================================
// TIMING (ms)
// ============================================================================
#define GAUGE_MAX_STEP        30000UL    // Don't add up across longer gaps
#define GAUGE_MAX_PAIR_AGE    10000UL    // Both readings must be this fresh to be paired
#define SHARE_INTERVAL        600000UL   // At most one share sample per 10 minutes
#define FULL_TAPER_TIME       180000UL
#define FULL_CMOS_WINDOW      60000UL    // Voltage sags once charging stops, so look back this far
#define LOW_VOLTS_TIME        300000UL
#define GAUGE_SAVE_TIME       600000UL   // NVS write interval
#define LOAD_BUCKET_TIME      3600000UL
#define SHUNT_LOAD_STEP       1000UL     // Shunt amps go into the load average once a second

#define SHARE_SAMPLES         10
#define LOAD_BUCKETS          24         // Hourly buckets = rolling 24 h
#define MAX_FULL_EVENTS       6          // Full-charge log lines held while WiFi is down

class BatteryGauge
{
public:
    void begin(SOKReader* sok1, SOKReader* sok2, BT2Reader* bt2, ESP32Time* rtc);
    void poll(bool wifiConnected);  // Call every loop
    void logStatus();               // Call with the 10-minute status line
    void setShunt(ShuntReader* s) { shunt = s; }  // Optional: its amps then feed the average load

    bool hasEstimate() { return estimateValid; }
    float getAhLeft() { return ahLeft; }
    float getBatteryPercent(int i); // BMS percent minus the hidden Ah (the gauge's correction), per battery
    float getHoursLeft();
    float getHoursFor(float ah);    // Hours for a given Ah left at the average load
    bool isLowVoltage() { return lowVoltage; }
    int getDaysSinceFull();         // -1 if unknown
    bool takePairFull() { bool f = pairFullEvent; pairFullEvent = false; return f; }  // Both just full

private:
    enum FullSignal { FULL_CMOS = 0, FULL_TAPER = 1, FULL_CMOS_AFTER_TAPER = 2 };

    // Times are epoch seconds, 0 for unknown, or negative: -(uptime seconds + 1),
    // converted once the clock is set (the van is often without internet).
    struct BatteryTotals {
        double ahIn;
        double ahOut;
        double zeroHours;       // Read exactly 0 A while the other battery discharged
        double countedHours;    // Hours the Ah totals cover
        double hiddenAh;
        double pairAhSinceFull;
        int64_t fullTime;
        uint8_t full;           // Reached full in this charge
        uint8_t cmosSeen;       // Charging-off signal already logged for this charge
    };

    struct FullEvent {
        int64_t time;
        float ahIn, ahOut, zeroHours, countedHours, hiddenAh;
        uint8_t battery;
        uint8_t signal;
    };

    struct Saved {              // NVS blob: bump GAUGE_SAVE_VERSION when changing this
        uint32_t version;
        BatteryTotals bat[2];
        int64_t pairFullTime;
        float shareSamples[SHARE_SAMPLES];
        uint8_t shareNext;
        float loadAmps;
        uint8_t eventCount;
        FullEvent events[MAX_FULL_EVENTS];
    };

    struct Live {               // Not saved
        uint32_t samplesSeen;
        uint32_t sampleTime;
        float amps;
        float volts;
        bool hasSample;
        int cmos;               // -1 until a 0xF2 packet has been received
        bool highVolts;
        uint32_t highVoltsTime;
        bool tapering;
        uint32_t taperStart;
    };

    SOKReader* sok[2] = {nullptr, nullptr};
    BT2Reader* bt2 = nullptr;
    ShuntReader* shunt = nullptr;
    uint32_t lastShuntLoadTime = 0;
    ESP32Time* rtc = nullptr;
    Preferences prefs;

    Saved saved = {};
    Live live[2] = {};

    float share = SHARE_START;
    bool shareTimed = false;
    uint32_t lastShareTime = 0;

    bool pairTimed = false;
    uint32_t lastPairTime = 0;

    double loadAmpSeconds[LOAD_BUCKETS] = {};
    double loadSeconds[LOAD_BUCKETS] = {};
    int loadBucket = 0;
    uint32_t loadBucketStart = 0;

    bool estimateValid = false;
    float ahLeft = 0;
    bool lowTimed = false;
    uint32_t lowStart = 0;
    bool lowVoltage = false;

    bool dirty = false;
    bool pairFullEvent = false;
    uint32_t lastSaveTime = 0;

    void newSample(int i);
    void checkFull(int i, bool longGap);
    void batteryFull(int i, FullSignal signal);
    void newPair();
    float hiddenAmps(int i);
    void updateShare(float amps1, float amps2);
    void updateLoad(float amps, float seconds);
    void rotateLoadBuckets();
    bool shuntMeasuring();
    bool chargerOff();
    void shuntLoad();
    void updateLowVoltage();

    bool clockValid();
    int64_t stamp();
    double ageSeconds(int64_t time);  // -1 if unknown
    void fixTime(int64_t& time);
    void logOneFullEvent();
    void save();
};

#endif
