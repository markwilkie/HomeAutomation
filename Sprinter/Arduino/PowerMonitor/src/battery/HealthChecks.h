#ifndef HEALTH_CHECKS_H
#define HEALTH_CHECKS_H

/*
 * HealthChecks - compare the SOKs, the shunt and the charger to catch something wrong
 * (PLAN.md "Health checks"). Each check is green, yellow (worth a look) or red (act now),
 * and has to hold for its hold time before it is raised.
 *
 * Thresholds: from the Papertrail history of 2026-12-16 to 2027-01-01 where there is
 * one (marked "hist"), else a guess. The shunt and the cells have no history yet.
 *
 * Output:
 * - "Check: worst=<level> active=<id>:<level>,..." on every change and every 10 min.
 *   A job on wyse reads it (Wyse5070DebSetup/van-checks) for HA and the weekly email.
 * - "Check values: ..." every 10 min: the raw differences, to review the thresholds.
 * - getWorst() / getActiveText() for the screen.
 */

#include <Arduino.h>
#include "../ble/SOKReader.h"
#include "../ble/BT2Reader.h"
#include "../ble/ShuntReader.h"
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

enum CheckLevel { CHECK_GREEN = 0, CHECK_YELLOW = 1, CHECK_RED = 2 };

enum CheckId {
    CK_PAIR_VOLTS, CK_SHUNT_VOLTS, CK_BT2_VOLTS, CK_SHUNT_AMPS, CK_CHARGER,
    CK_SHARE, CK_CELLS1, CK_CELLS2, CK_CELLSUM1, CK_CELLSUM2,
    CK_BMS1, CK_BMS2, CK_FREEZE1, CK_FREEZE2, CK_STALE,
    CK_COUNT
};

class HealthChecks {
public:
    void begin(SOKReader* sok1, SOKReader* sok2, BT2Reader* bt2, ShuntReader* shunt);
    void poll();                       // Call every loop
    void logValues();                  // Call with the 10-minute status line
    CheckLevel getWorst() { return worst; }
    void getActiveText(char* buf, size_t len);  // Worst active check for the screen ("" if none)

private:
    struct Check {
        const char* id;
        CheckLevel level;          // Raised level
        CheckLevel pending;        // What the last evaluation said
        uint32_t pendingSince;
        char detail[28];
    };
    Check checks[CK_COUNT];
    CheckLevel worst = CHECK_GREEN;
    uint32_t lastStep = 0;
    uint32_t lastSummary = 0;
    uint32_t lastBt2Current = 0;
    SOKReader* sok[2] = {nullptr, nullptr};
    BT2Reader* bt2 = nullptr;
    ShuntReader* shunt = nullptr;
    float share[CK_SHARE_SAMPLES];
    int shareCount = 0, shareNext = 0;
    // Latest raw differences, for logValues()
    int pairMv = 0, shuntMv = 0, bt2Mv = 0, spread[2] = {0, 0}, cellSum[2] = {0, 0};
    float ampsDiff = 0, chargerDiff = 0, shareMedian = 0;

    void evaluate();
    void set(CheckId id, CheckLevel level, const char* detail);
    void logSummary();
    static const char* levelName(CheckLevel l);
};

#endif
