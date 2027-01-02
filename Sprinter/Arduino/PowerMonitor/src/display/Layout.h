#ifndef LAYOUT_H
#define LAYOUT_H

/*
 * Layout - Display layout manager and UI renderer
 * 
 * This class handles all visual rendering on the 480x320 TFT display.
 * 
 * SCREEN LAYOUT (Main Dashboard):
 * ┌──────────────────────────────────────────────────────────┐
 * │  DateTime          Sprinkle Data          WiFi  BLE     │
 * ├──────────────────────────────────────────────────────────┤
 * │ ┌────┐ ┌────┐    [Moon]  [Calendar]    ┌────┐ ┌────┐    │
 * │ │Bat1│ │Bat2│   NightAh   DayAh        │Gas │ │Water│   │
 * │ │ %  │ │ %  │  [sparkline][sparkline]  │ %  │ │  %  │   │
 * │ │    │ │    │                          │    │ │     │   │
 * │ │    │ │    │      ┌───────────┐       │    │ │     │   │
 * │ │    │ │    │      │  Center   │       │    │ │     │   │
 * │ │    │ │    │      │  Meters   │       │    │ │     │   │
 * │ │    │ │    │      │  ±Amps    │       │    │ │     │   │
 * │ │    │ │    │      │  Volts    │       │    │ │     │   │
 * │ └────┘ └────┘      └───────────┘       └────┘ └─────┘   │
 * │  V1     V2                              D     D         │
 * │  Ah + hours left (pair), days since full                │
 * │  (left area: one battery by default; press for Bat1/Bat2)│
 * │      [Battery Icon]      [Van/Solar Icons]              │
 * │      Temp  Amps          Solar  Alt  ChargerTemp        │
 * │      [C/D MOS indicators]                               │
 * └──────────────────────────────────────────────────────────┘
 * 
 * TOUCH REGIONS (detected by is*Region methods):
 * - isBLERegion: Top-right corner for BLE toggle
 * - isVanRegion: Van/solar icons for BT2 detail screen
 * - isBatteryRegion: Battery bars or icon, opens the battery screen
 * - isCenterRegion: Center area for screen reset (long touch)
 * 
 * COLOR CODING:
 * - White: Device online, current data
 * - Grey: Device stale or disconnected (trying to reconnect)
 * - Red: Device in backoff (offline)
 */

#include <ESP32Time.h>
#include <LovyanGFX.hpp>
#include "LGFX_ST32-SC01Plus.hpp"
#include "bitmaps.h"
#include "BitmapMeter.h"
#include "BarMeter.h"
#include "CircularMeter.h"
#include "SparkLine.h"
#include "Screen.h"
#include "DisplayData.h"
#include "../logging/logger.h"
#include "../ble/BT2Reader.h"
#include "../ble/SOKReader.h"
#include "../battery/HealthChecks.h"

//Screen
extern Screen screen;

// Battery area on the left: cleared and redrawn when the view switches
#define BATTERY_AREA_TOP    45
#define BATTERY_AREA_RIGHT  94

class Layout 
{
    public:
        void init();
        void drawInitialScreen();
        void drawBatteryArea();     // Titles and outlines of the battery view that is showing
        void updateLCD(ESP32Time *);
        void updateBitmaps();
        void setWifiIndicator(boolean online);
        void setBLEIndicator(uint32_t color);  // 24-bit RGB from BLEManager
        void drawCheckMark();                  // Health checks: "!!" by the BT icon
        bool isCheckRegion(int x, int y);      // The "!!": a tap opens the fault screen
        bool isBLERegion(int x,int y);
        bool isWaterRegion(int x,int y);
        bool isVanRegion(int x, int y);
        bool isBatteryIconRegion(int x,int y);
        bool isBatteryRegion(int x,int y);   // Battery bars or battery icon
        bool isCenterRegion(int x, int y);
        void showBT2Detail(BT2Reader* bt2Reader);
        void showBatteryDetail();                                       // Titles and labels, once
        void showFaults(HealthChecks* checks);                          // Every active fault with its evidence
        void updateBatteryDetail(SOKReader* sok1, SOKReader* sok2, float est1, float est2);  // est: gauge percent, -1 = unknown     // Values, every DETAIL_REFRESH_TIME
        SparkLine<float> *getDaySparkPtr();
        SparkLine<float> *getNightSparkPtr();

        DisplayData displayData;

    private:

        float cTof(float c);
        uint16_t getStatusColor(DeviceStatus status);  // Get text color based on device status
        void updatePairView(bool pairOnline);

        //Meters
        CircularMeter centerOutMeter;
        CircularMeter centerInMeter;
        BarMeter pairMeter;
        BarMeter battery1Meter;
        BarMeter battery2Meter;
        BarMeter waterMeter;
        BarMeter gasMeter;

        BitmapConfig battery1Config;
        BitmapConfig battery2Config;
        FillConfig socFill;
        BitmapConfig waterConfig;
        BitmapConfig gasConfig;
        FillConfig waterFill;

        BitmapConfig heaterConfig;
        BitmapConfig calendarConfig;
        BitmapConfig moonConfig;

        Primitive cmosIndicator;
        Primitive dmosIndicator;

        //Dynamic text
        // One-battery view
        Text pairTitle;
        Text pairPercentText;
        Text pairVoltsText;
        Text pairEst;
        Text pairAhLeft;
        Text pairHoursLeft;
        Text pairEstTag;
        // Bat1/Bat2 view
        Text splitTitle;
        Text batTitle[2];
        Text batSoc[2];
        Text batVolts[2];
        Text batAmps[2];
        Text batTemp[2];
        Text batHeat[2];
        Text waterDaysLeft;
        Text waterPercent;
        Text gasPercent;
        Text gasDaysLeft;
        Text waterTitle;
        Text gasTitle;
        Text volts;
        Text hertz;
        Text batteryTemp;
        Text batteryAmps;
        Text chargerTemp;
        Text solarAmps;
        Text alternaterAmps;
        Text nightAh;
        Text dayAh;  
        Text dateTime;  
};

#endif