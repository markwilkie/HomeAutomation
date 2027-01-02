#ifndef DISPLAYDATA_H
#define DISPLAYDATA_H

/*
 * DisplayData - Centralized data structure for UI display values
 * 
 * This struct holds all values that are displayed on the screen.
 * It acts as a bridge between device readers and the display layer.
 * 
 * VALUES ARE POPULATED BY:
 * - ScreenController::loadValues() - reads from device readers and populates this struct
 * 
 * VALUES ARE CONSUMED BY:
 * - Layout::updateLCD() - renders values to screen
 * - Layout::updateBitmaps() - updates bar meters and icons
 * 
 * DEVICE STATUS:
 * - ONLINE (white text): Device connected and receiving current data
 * - STALE (grey text): Device disconnected or no recent data, showing last known value
 * - OFFLINE (red text): Device in backoff mode after multiple connection failures
 */

#define PAIR_CAPACITY_AH   200.0f  // 2 x 100 Ah; must match Battery capacity in the Victron app
#define PAIR_CHARGING_AMPS 0.3f    // Pair amps above this: show time to full instead of time left (a guess)

// What the battery area on the left shows (only the pair since 2027-01-01; per-battery values are on the battery screen)
enum BatteryView {
    VIEW_PAIR = 0,          // One battery: the pair together
    VIEW_SPLIT = 1          // Bat1 and Bat2 from their BMSs
};

// Per-battery values for the split view
struct BatteryColumn {
    int soc = 0;
    float volts = 0;
    float amps = 0;
    float temperature = 0;  // C
    int cmos = -1;          // 1 on, 0 off, -1 not received yet
    int dmos = -1;
    bool heater = false;
};

// Device connection/data status for color coding
// This determines text color in the UI to indicate data freshness
enum DeviceStatus {
    DEVICE_ONLINE = 0,      // Connected and receiving current data (white text, normal fill)
    DEVICE_STALE = 1,       // Connected but data is stale (red text, grey fill, showing last value)
    DEVICE_OFFLINE = 2      // Not connected / in backoff (red text, grey fill, showing last value)
};

struct DisplayData
{
    BatteryColumn bat[2];       // Bat1, Bat2 (BMS values)
    int stateOfWater;
    int stateOfGas;
    int rangeForWater;
    float currentVolts;
    float chargeAmps;
    float drawAmps;
    float netAmps;              // Into the batteries (+) or out (-): center number and sparklines
    float pairPercent = 0;      // Both batteries together
    float pairVolts = 0;
    float pairAhLeft = 0;
    float pairHoursLeft = 0;
    bool pairKnown = false;     // False until both batteries have reported
    bool pairEstimated = true;  // From BatteryGauge, not measured (shown as "est")
    bool pairLowVoltage = false;
    int pairDaysSinceFull = -1; // -1 = unknown
    float waterDaysRem = 0;
    float gasDaysRem = 0;
    float batteryTemperature;
    float chargerTemperature;
    float batteryAmpValue;
    float solarAmpValue;
    float alternaterAmpValue;
    int cmosCount;              // Battery icon: how many batteries accept charge (0-2)
    int dmosCount;              // ... and can discharge
    bool heater;                // Either battery heating
    int currentHertz;
    BatteryView batteryView = VIEW_PAIR;
    
    // Device status for color coding
    DeviceStatus sok1Status = DEVICE_OFFLINE;
    DeviceStatus sok2Status = DEVICE_OFFLINE;
    DeviceStatus bt2Status = DEVICE_OFFLINE;
    DeviceStatus shuntStatus = DEVICE_OFFLINE;
    DeviceStatus pairStatus = DEVICE_OFFLINE;  // Source of the one-battery values: shunt, or both SOKs
    int checkLevel = 0;         // HealthChecks: 0 green, 1 yellow, 2 red (mark by the BT icon)
    char checkText[40] = "";    // Worst active check, shown on the battery screen
};

#endif