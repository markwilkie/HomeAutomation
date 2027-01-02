#ifndef HEALTH_CHECKS_H
#define HEALTH_CHECKS_H

/*
 * HealthChecks - compare the SOKs, the shunt and the charger to catch something wrong
 * (PLAN.md "Health checks"). Each check is one fault ("Bat2 bad connection"), reported with
 * the evidence for it ("gave 18% of a 9.1 A load ..."). Green, yellow (worth a look) or red
 * (act now); a level has to hold for its hold time before it is raised.
 *
 * Thresholds: from the Papertrail history of 2026-12-16 to 2027-01-01 where there is
 * one (marked "hist"), else a guess. The shunt and the cells have no history yet.
 *
 * Output:
 * - "Check: <id> <level> <fault> | <evidence>" when one changes, and for every active one
 *   every 10 min (so the evidence wyse shows is fresh).
 * - "Check: worst=<level> active=<id>:<level>,..." on every change and every 10 min.
 *   A job on wyse reads both (Wyse5070DebSetup/van-checks) for HA and the weekly email.
 * - "Check values: ..." every 10 min: the raw differences, to review the thresholds.
 * - getWorst() / getActiveText() (the worst fault's name) for the screen.
 */

#include <Arduino.h>
#include "../ble/SOKReader.h"
#include "../ble/BT2Reader.h"
#include "../ble/ShuntReader.h"
#include "BatteryGauge.h"
#include <ESP32Time.h>
#include "../logging/logger.h"

extern Logger logger;

#define CHECK_STEP_MS          10000UL   // Evaluate every 10 s
#define CHECK_YELLOW_HOLD_MS   600000UL  // Yellow: must hold 10 min
#define CHECK_RED_HOLD_MS      120000UL  // Red: must hold 2 min
#define CHECK_CLEAR_HOLD_MS    300000UL  // Cleared after 5 min back in green

// Thresholds (see PLAN.md "Health checks" for where each came from)
#define CK_REST_AMPS           1.0f      // Each battery under this = at rest
#define CK_FLAT_MAX_MV         13600     // Volts checks only below this: at full the batteries part (hist)
#define CK_PAIR_MV_YELLOW      50        // Bat1 vs Bat2 at rest; hist p95 21 mV, max 25 below 13.6 V
#define CK_PAIR_MV_RED         150       // guess
#define CK_SHUNT_MV_YELLOW     100       // Shunt vs SOK average at rest, guess
#define CK_BT2_OFFSET_MV      -120       // BT-2 reads this much below the SOKs at rest (hist median)
#define CK_BT2_MV_YELLOW       300       // Off that offset by more (hist p95 88 mV)
#define CK_AMPS_MIN            3.0f      // Current check only above this (the BMSs read 0 under ~0.8 A)
#define CK_AMPS_DIFF           1.5f      // Shunt vs Bat1+Bat2, or 10 %, whichever is larger (guess)
#define CK_CHARGER_DIFF        2.0f      // Batteries take more than the charger gives by this or 15 % (guess)
#define CK_SHARE_LOW           0.25f     // Bat1's share of a discharge over 3 A; hist p1 0.26
#define CK_SHARE_HIGH          0.58f     //   hist p99 0.57
#define CK_SHARE_SAMPLES       90        // Median of the last 15 min of samples (90 x 10 s)
#define CK_CELL_FLAT_LOW       3200      // Cell spread only while the cells are in the flat part (guess)
#define CK_CELL_FLAT_HIGH      3350
#define CK_CELL_SPREAD_YELLOW  30        // mV, guess (1 mV on both on 2027-01-01)
#define CK_CELL_SPREAD_RED     100       // mV, guess
#define CK_CELL_SUM_MV         50        // Cells added up vs pack volts (parser or BMS), guess
#define CK_FREEZE_C            0         // Charging at or below this: red
#define CK_CHARGE_AMPS         1.0f
#define CK_CMOS_OFF_MV         14000     // Charging switch off below this is not "full"
#define CK_PROTECT_MV          14200     // Protection below this is not the end-of-charge one (hist: 14 at 14.4-14.5 V)
#define CK_STALE_MS            1800000UL // A device not heard for 30 min
#define CK_OPEN_AMPS           4.0f      // One battery gives this while the other reads ~0: disconnected
#define CK_IDLE_AMPS           0.5f      // A battery under this is taking/giving nothing
#define CK_LOAD_GAP_MV         30        // Low share + reads this much higher under load than at rest = connection (guess)
#define CK_NOCHG_CHARGER       5.0f      // Charger gives this, the other battery takes CK_AMPS_MIN, this one nothing
#define CK_NOCHG_BOTH          10.0f     // Charger gives this and neither battery takes 1 A
#define CK_FULL_MV             14000     // At or above this (or 98 %), a battery not taking charge is full
#define CK_FULL_SOC            98
#define CK_OVER_MV_YELLOW      14650     // Pack volts; hist max 14538 (guess)
#define CK_OVER_MV_RED         14800     // guess
#define CK_OVER_CELL_MV        3650      // Any cell over this while charging (guess)
#define CK_PAIR_AH             200.0f    // Both batteries, rated
#define CK_FLAT_AH_YELLOW      30.0f     // Ah left (15 %) while discharging (guess)
#define CK_FLAT_AH_RED         14.0f     // 7 % (guess)
#define CK_FLAT_MV_RED         12000     // Packs below this while discharging (guess; LiFePO4 ~5-10 % left)
#define CK_COUNTER_DIFF        40        // Corrected Bat1 vs Bat2 percent, points (hist max 34, p95 31: the known BMS counting error)
#define CK_HOT_C_YELLOW        45        // Battery temperature (LiFePO4 charge limit; hist max 17 C)
#define CK_HOT_C_RED           55
#define CK_HOT_DIFF_C          8         // One battery this much warmer than the other (guess)
#define CK_HEATER_COLD_C       2         // Charging at or below this, the heater should be on (guess)
#define CK_HEATER_WARM_C       15        // Heater on above this: stuck (guess)
#define CK_HEATER_MS           900000UL  // Must hold 15 min first
#define CK_CAP_AH              10.0f     // After one is full, the other takes more than this: the first has less capacity (guess)
#define CK_DRAIN_MS            21600000UL // 6 h with no charging...
#define CK_DRAIN_AMPS          3.5f      // ...averaging more than this: something left on (hist: a normal night 2.1 A over 8.5 h)
#define CK_NOFULL_HOURS        15        // Charging over 10 A this long since the last full charge (hist max 6.3 h)
#define CK_NOFULL_AMPS         10.0f
#define CK_CHARGER_HOT_YELLOW  60        // Charger's own temperature, C (guess)
#define CK_CHARGER_HOT_RED     70
#define CK_ENGINE_V            13.3f     // Charger's alternator input above this: engine running (unconfirmed register)
#define CK_SOLAR_NIGHT_V       5.0f      // Panel under this in the middle of the day: disconnected
#define CK_SOLAR_LIT_V         16.0f     // Panel over this but no current: not charging
#define CK_SOLAR_MS            1200000UL // Solar and alternator checks: must hold 20 min first

enum CheckLevel { CHECK_GREEN = 0, CHECK_YELLOW = 1, CHECK_RED = 2 };

enum CheckId {
    CK_LINK, CK_CONN1, CK_CONN2, CK_OPEN1, CK_OPEN2, CK_BMS1, CK_BMS2,
    CK_NOCHG1, CK_NOCHG2, CK_NOCHG, CK_CELLS1, CK_CELLS2, CK_FREEZE1, CK_FREEZE2,
    CK_OVER, CK_BT2_VOLTS, CK_CHARGER, CK_SHUNT_VOLTS, CK_SHUNT_AMPS,
    CK_CELLSUM1, CK_CELLSUM2, CK_STALE,
    CK_FLATRUN, CK_COUNTERS, CK_HOT1, CK_HOT2, CK_HEATER1, CK_HEATER2, CK_CAP1, CK_CAP2,
    CK_DRAIN, CK_NOFULL, CK_CHARGER_HOT, CK_CHARGER_FAULT, CK_ALTERNATOR, CK_SOLAR,
    CK_WIFI,                           // Screen only: while it's on, nothing can reach wyse anyway
    CK_COUNT
};

class HealthChecks {
public:
    void begin(SOKReader* sok1, SOKReader* sok2, BT2Reader* bt2, ShuntReader* shunt);
    void setGauge(BatteryGauge* g, ESP32Time* r) { gauge = g; rtc = r; }
    void poll(bool wifiConnected);     // Call every loop
    void logValues();                  // Call with the 10-minute status line
    CheckLevel getWorst() { return worst; }
    void getActiveText(char* buf, size_t len);  // Worst active fault's name for the screen ("" if none)
    // Active faults, red first, for the fault screen: false once n is past the last
    bool getActive(int n, CheckLevel& level, const char*& fault, const char*& evidence);
    // For the direct report to wyse (src/wifi/CheckReporter): goes up on every summary
    // (each change and every 10 min), and the same state as JSON, like the relay's
    uint32_t getReportSeq() { return reportSeq; }
    String buildReport();

private:
    struct Check {
        const char* id;
        CheckLevel level;          // Raised level
        CheckLevel pending;        // What the last evaluation said
        uint32_t pendingSince;
        char fault[40];            // What's wrong, short enough for the screen
        char evidence[96];         // Why we think so
    };
    Check checks[CK_COUNT];
    CheckLevel worst = CHECK_GREEN;
    uint32_t lastStep = 0;
    uint32_t lastSummary = 0;
    uint32_t reportSeq = 0;
    uint32_t lastBt2Current = 0;
    SOKReader* sok[2] = {nullptr, nullptr};
    BT2Reader* bt2 = nullptr;
    ShuntReader* shunt = nullptr;
    BatteryGauge* gauge = nullptr;
    ESP32Time* rtc = nullptr;
    // Timers and counters for the slower faults
    uint32_t heaterSince[2] = {0, 0}, engineSince = 0, solarSince = 0;
    int capFirst = -1;                 // Battery that was full first in this charge, -1 none
    uint32_t capFirstMs = 0, capIdleSince = 0;
    float capAh = 0;                   // What the other one took since
    bool capFault[2] = {false, false};
    char capEvidence[2][96];
    float drainAs = 0, drainS = 0;     // Amp-seconds and seconds out since the last charge
    float nofullS = 0;                 // Seconds of charging over 10 A since the last full charge
    float altVolts = 0, solarVolts = 0;
    uint32_t wifiLastUp = 0;           // millis() when WiFi was last connected
    int chargerFlags1 = 0, chargerFlags2 = 0;
    bool held(uint32_t& since, bool cond, uint32_t ms);
    void evaluateMore(bool cur[2], float a[2], int mv[2], int soc[2], float charger, bool shuntOk);
    float share[CK_SHARE_SAMPLES];
    int loadGap[CK_SHARE_SAMPLES];     // Bat1 - Bat2 mV with each share sample
    float loadAmps = 0;                // Bat1 + Bat2 of the last share sample
    int shareCount = 0, shareNext = 0;
    int restGap = 0;                   // Bat1 - Bat2 mV at rest, latest
    bool restGapKnown = false;
    // Latest raw differences, for logValues()
    int pairMv = 0, shuntMv = 0, bt2Mv = 0, spread[2] = {0, 0}, cellSum[2] = {0, 0};
    float ampsDiff = 0, chargerDiff = 0, shareMedian = 0;

    void evaluate();
    void set(CheckId id, CheckLevel level, const char* fault = "", const char* evidence = "");
    void logCheck(Check& c);
    void logSummary(bool withFaults);
    static const char* levelName(CheckLevel l);
};

#endif
