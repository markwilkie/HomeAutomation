#include "ScreenController.h"
#include "../tanks/WaterTank.h"
#include "../tanks/GasTank.h"

// Static instance for callbacks
ScreenController* ScreenController::instance = nullptr;

ScreenController::ScreenController() {
    instance = this;
}

void ScreenController::init(Layout* _layout, Screen* _screen, BLEManager* _bleManager) {
    layout = _layout;
    screen = _screen;
    bleManager = _bleManager;
    
    // Register touch callbacks
    screen->addTouchCallback(&ScreenController::touchCallback);
    screen->addLongTouchCallback(&ScreenController::longTouchCallback);
    
    // Initialize timing
    lastBitmapUpdateTime = millis();
}

void ScreenController::setDeviceReaders(BT2Reader* bt2, SOKReader* sok1, SOKReader* sok2) {
    bt2Reader = bt2;
    sokReader1 = sok1;
    sokReader2 = sok2;
}

void ScreenController::setTankReaders(WaterTank* water, GasTank* gas) {
    waterTank = water;
    gasTank = gas;
}

void ScreenController::setBatteryGauge(BatteryGauge* gauge) {
    batteryGauge = gauge;
}

/*
 * update() - Main screen update handler, called from Arduino loop()
 * 
 * Manages display refresh timing and coordinates data loading.
 * 
 * TWO UPDATE CYCLES:
 * 1. SCR_UPDATE_TIME (500ms) - Text and meter values
 *    - Load current values from BLE readers
 *    - Update LCD text displays
 *    - Update WiFi/BLE indicators
 *    - Track water/gas usage
 *    - Calculate data rate (hertz)
 * 
 * 2. BITMAP_UPDATE_TIME (longer) - Bar meter fills
 *    - More expensive redraw operation
 *    - Updates battery/water/gas bar fills
 * 
 * PARAMETERS:
 * @param rtc - Real-time clock for timestamp display
 * @param wifiConnected - Current WiFi connection status for indicator
 * 
 * The delay(50) calls after screen updates help avoid
 * power spikes that could affect analog readings.
 */
void ScreenController::update(ESP32Time* rtc, bool wifiConnected) {
    // The detail screens go back to the main screen by themselves
    if(currentScreen != MAIN_SCREEN && millis() - detailScreenTime >= DETAIL_SCREEN_TIME) {
        showMainScreen();
    }

    // Screen update
    if(millis() > lastScrUpdateTime + SCR_UPDATE_TIME) {
        lastScrUpdateTime = millis();
        
        // loadSimulatedValues();  // Uncomment for testing
        loadValues();
        
        if(currentScreen == MAIN_SCREEN) {
            layout->updateLCD(rtc);
        }
        layout->setWifiIndicator(wifiConnected);
        if(bleManager) {
            layout->setBLEIndicator(bleManager->getCurrentIndicatorColor());
        }
        
        // Track water usage percentage per day
        if(waterTank) waterTank->updateUsage();
        // Track gas usage percentage per day
        if(gasTank) gasTank->updateUsage();
        
        // Calc hertz
        if(millis() > hertzTime + 1000) {
            layout->displayData.currentHertz = hertzCount;
            hertzTime = millis();
            hertzCount = 0;
        }
        
        // Delay after screen refresh to avoid power spike
        delay(50);
    }

    // The battery screen's values
    if(currentScreen == BATTERY_DETAIL_SCREEN && millis() - lastDetailRefresh >= DETAIL_REFRESH_TIME) {
        lastDetailRefresh = millis();
        updateBatteryDetail();
    }
    
    // Update bitmaps if needed
    if(millis() > lastBitmapUpdateTime + BITMAP_UPDATE_TIME) {
        if(currentScreen == MAIN_SCREEN) {
            layout->updateBitmaps();
        }
        
        // Delay after screen refresh to avoid power spike
        delay(100);
        
        lastBitmapUpdateTime = millis();
    }
}

// Static callback wrapper
void ScreenController::touchCallback(int x, int y) {
    if(instance) {
        instance->handleTouch(x, y);
    }
}

// Static callback wrapper
void ScreenController::longTouchCallback(int x, int y) {
    if(instance) {
        instance->handleLongTouch(x, y);
    }
}

/*
 * handleTouch() - Process short touch events
 * 
 * Called via static callback when finger lift is detected (not long press).
 * Any touch resets screen brightness to full.
 * 
 * TOUCH REGIONS AND ACTIONS:
 * 
 * VAN REGION (bottom right, van/sun icons):
 * - From MAIN_SCREEN: Switch to BT2_DETAIL_SCREEN
 * - From BT2_DETAIL_SCREEN: Return to MAIN_SCREEN
 * 
 * BATTERY REGION (battery bar on the left, and the battery icon):
 * - From MAIN_SCREEN: the battery screen (both BMSs side by side, cells, the pair)
 *
 * Any touch on a detail screen returns to MAIN_SCREEN.
 * 
 * Note: Long touches are handled separately in handleLongTouch().
 */
void ScreenController::handleTouch(int x, int y) {
    // Any touch increases screen brightness
    screen->setBrightness(STND_BRIGHTNESS);
    
    // Check if van region touched - toggle between main and BT2 detail screens
    if(currentScreen != FAULT_SCREEN && layout->isCheckRegion(x, y)) {
        currentScreen = FAULT_SCREEN;   // The "!!", from the main or the battery screen
        detailScreenTime = millis();
        layout->showFaults(healthChecks);
        logger.log(INFO, "Fault screen shown");
    }
    else if(currentScreen != MAIN_SCREEN) {
        showMainScreen();
    }
    else if(layout->isVanRegion(x, y)) {
        currentScreen = BT2_DETAIL_SCREEN;
        detailScreenTime = millis();
        layout->showBT2Detail(bt2Reader);
        logger.log(INFO, "BT2 detail screen shown");
    }
    else if(layout->isBatteryRegion(x, y)) {
        currentScreen = BATTERY_DETAIL_SCREEN;
        detailScreenTime = millis();
        layout->showBatteryDetail();
        updateBatteryDetail();
        lastDetailRefresh = millis();
        logger.log(INFO, "Battery screen shown");
    }
}

/*
 * handleLongTouch() - Process long press events
 * 
 * Called when touch duration exceeds LONG_TOUCH_TIME.
 * Used for less common maintenance actions.
 * 
 * LONG TOUCH REGIONS AND ACTIONS:
 * 
 * CENTER REGION (middle of screen):
 * - Performs full display reset (lcd.init())
 * - Useful for brownout recovery when display is garbled
 * - Redraws entire initial screen
 * 
 * BLE REGION (top right corner):
 * - Toggles BLE on/off
 * - Calls bleManager->turnOff() or turnOn()
 * - Useful for power saving or debugging BLE issues
 */
void ScreenController::handleLongTouch(int x, int y) {
    // Long touch in center region - reset screen (for brownout recovery)
    if(layout->isCenterRegion(x, y)) {
        logger.log(WARNING, "Screen reset requested via long touch");
        screen->resetDisplay();
        layout->drawInitialScreen();
        // Restore correct BLE indicator color after reset
        if(bleManager) {
            layout->setBLEIndicator(bleManager->getCurrentIndicatorColor());
        }
    }

    // Check if in the BLE region - toggle BLE on/off
    else if(layout->isBLERegion(x, y)) {
        static bool BLEOn = true;
        BLEOn = !BLEOn;
        logger.log(WARNING, "BLE Toggled %d (%d,%d)", BLEOn, x, y);
        if(!BLEOn) {
            bleManager->turnOff();
        }
        else {
            bleManager->turnOn();
        }
    }
}

/*
 * loadValues() - Aggregate data from all BLE readers into displayData
 * 
 * Copies current values from device readers to layout.displayData struct.
 * Handles device status (online/stale/offline) to determine display behavior.
 * 
 * DEVICE STATUS LOGIC:
 * - DEVICE_ONLINE: Connected AND receiving current data
 *   -> Update displayData with latest values
 * - DEVICE_STALE: Connected but no recent data, OR disconnected but still trying
 *   -> Keep previous values (don't update)
 * - DEVICE_OFFLINE: Disconnected AND in backoff (gave up trying)
 *   -> Zero out values
 * 
 * BATTERY VALUES:
 * - bat[0], bat[1]: each battery's BMS values, for the Bat1/Bat2 view
 * - pair*: the pair from BatteryGauge (stage 1) for the one-battery view
 * - Battery icon: always the pair (amps summed, temperature averaged)
 * 
 * DERIVED VALUES:
 * - chargeAmps: Solar + Alternator from BT2
 * - drawAmps: chargeAmps minus net battery current (shows house load)
 * - currentVolts: Average of both battery voltages
 * - pairAhLeft / pairHoursLeft / pairPercent: from BatteryGauge, which holds the last value
 */
void ScreenController::loadValues() {
    if(!sokReader1 || !sokReader2 || !bt2Reader) return;
    
    // Determine device status for each reader
    // Offline (red, zero values) only if in backoff
    // Stale (grey, keep last value) if disconnected but still trying, or connected but no recent data
    // Online (normal) if connected and current
    
    // SOK1 status - device index 1 (BT2 is 0, SOK1 is 1, SOK2 is 2)
    if(!sokReader1->isConnected()) {
        // Only show as offline (red) if device is in backoff
        if(bleManager && bleManager->isDeviceInBackoff(1)) {
            layout->displayData.sok1Status = DEVICE_OFFLINE;
        } else {
            layout->displayData.sok1Status = DEVICE_STALE;  // Still trying to connect
        }
    } else if(!sokReader1->isCurrent()) {
        layout->displayData.sok1Status = DEVICE_STALE;
    } else {
        layout->displayData.sok1Status = DEVICE_ONLINE;
    }
    
    // SOK2 status - device index 2
    if(!sokReader2->isConnected()) {
        if(bleManager && bleManager->isDeviceInBackoff(2)) {
            layout->displayData.sok2Status = DEVICE_OFFLINE;
        } else {
            layout->displayData.sok2Status = DEVICE_STALE;
        }
    } else if(!sokReader2->isCurrent()) {
        layout->displayData.sok2Status = DEVICE_STALE;
    } else {
        layout->displayData.sok2Status = DEVICE_ONLINE;
    }
    
    // BT2 status - device index 0
    if(!bt2Reader->isConnected()) {
        if(bleManager && bleManager->isDeviceInBackoff(0)) {
            layout->displayData.bt2Status = DEVICE_OFFLINE;
        } else {
            layout->displayData.bt2Status = DEVICE_STALE;
        }
    } else if(!bt2Reader->isCurrent()) {
        layout->displayData.bt2Status = DEVICE_STALE;
    } else {
        layout->displayData.bt2Status = DEVICE_ONLINE;
    }
    
    // Per-battery values (kept for loadSimulatedValues) - only updated while online, so a
    // stale or offline battery keeps its last values (drawn red / grey)
    SOKReader* soks[2] = {sokReader1, sokReader2};
    DeviceStatus sokStatus[2] = {layout->displayData.sok1Status, layout->displayData.sok2Status};
    for(int i = 0; i < 2; i++) {
        if(sokStatus[i] != DEVICE_ONLINE) continue;
        BatteryColumn& col = layout->displayData.bat[i];
        col.soc = soks[i]->getSoc();
        col.volts = soks[i]->getVolts();
        col.amps = soks[i]->getAmps();
        col.temperature = soks[i]->getTemperature();
        bool known = soks[i]->isCMOSKnown();  // 0xF2 carries both CMOS and DMOS
        col.cmos = known ? (soks[i]->isCMOS() ? 1 : 0) : -1;
        col.dmos = known ? (soks[i]->isDMOS() ? 1 : 0) : -1;
        col.heater = soks[i]->isHeating();
    }

    // The pair (stage 1: the gauge's estimate; the shunt replaces it in stage 2)
    if(batteryGauge) {
        layout->displayData.pairKnown = batteryGauge->hasEstimate();
        layout->displayData.pairEstimated = true;
        layout->displayData.pairAhLeft = batteryGauge->getAhLeft();
        layout->displayData.pairPercent = batteryGauge->getAhLeft() * 100.0f / (2 * BATTERY_AH);
        layout->displayData.pairHoursLeft = batteryGauge->getHoursLeft();
        layout->displayData.pairLowVoltage = batteryGauge->isLowVoltage();
        layout->displayData.pairDaysSinceFull = batteryGauge->getDaysSinceFull();
    }
    
    // BT2 values - keep last values if offline (backoff) or stale, only update if online
    if(layout->displayData.bt2Status == DEVICE_ONLINE) {
        layout->displayData.chargeAmps = bt2Reader->getSolarAmps() + bt2Reader->getAlternaterAmps();
        layout->displayData.chargerTemperature = bt2Reader->getTemperature();
        layout->displayData.solarAmpValue = bt2Reader->getSolarAmps();
        layout->displayData.alternaterAmpValue = bt2Reader->getAlternaterAmps();
    }
    // Stale: don't update, keep last values
    
    // Combined/derived values - use available battery data
    // If both online: average volts, sum amps
    // If one online: use that battery's data (battery with offline BMS isn't contributing)
    // If both offline: zero out
    float totalAmps = 0;
    float avgVolts = 0;
    bool hasData = false;
    
    if(layout->displayData.sok1Status == DEVICE_ONLINE && layout->displayData.sok2Status == DEVICE_ONLINE) {
        // Both batteries online - combine data
        totalAmps = sokReader1->getAmps() + sokReader2->getAmps();
        avgVolts = (sokReader1->getVolts() + sokReader2->getVolts()) / 2.0;
        hasData = true;
    } else if(layout->displayData.sok1Status == DEVICE_ONLINE) {
        // Only SOK1 online - use its data directly
        totalAmps = sokReader1->getAmps();
        avgVolts = sokReader1->getVolts();
        hasData = true;
    } else if(layout->displayData.sok2Status == DEVICE_ONLINE) {
        // Only SOK2 online - use its data directly
        totalAmps = sokReader2->getAmps();
        avgVolts = sokReader2->getVolts();
        hasData = true;
    } else if(layout->displayData.sok1Status == DEVICE_OFFLINE && layout->displayData.sok2Status == DEVICE_OFFLINE) {
        // Both offline (in backoff) - zero out
        layout->displayData.currentVolts = 0;
        layout->displayData.drawAmps = 0;
    }
    // If both stale (still trying), keep last values
    
    if(hasData) {
        layout->displayData.currentVolts = avgVolts;
        layout->displayData.pairVolts = avgVolts;
        // Calculate actual house load based on battery state
        if(totalAmps < 0)
            layout->displayData.drawAmps = layout->displayData.chargeAmps + (-totalAmps);
        else
            layout->displayData.drawAmps = layout->displayData.chargeAmps - totalAmps;
    }
    layout->displayData.netAmps = layout->displayData.chargeAmps - layout->displayData.drawAmps;
    layout->displayData.pairStatus = (layout->displayData.sok1Status == DEVICE_ONLINE && layout->displayData.sok2Status == DEVICE_ONLINE)
        ? DEVICE_ONLINE : DEVICE_STALE;


    // Use cached water and gas tank values (show '-' if > 9 days)
    // Round to 1 decimal place to match display format
    if(waterTank) {
        layout->displayData.stateOfWater = waterTank->getWaterLevel();
        float waterDays = waterTank->getWaterDaysRemaining();
        waterDays = roundf(waterDays * 10) / 10;  // Round to 1 decimal
        layout->displayData.waterDaysRem = (waterDays > 9) ? 0 : waterDays;
    }
    if(gasTank) {
        layout->displayData.stateOfGas = gasTank->getGasLevel();
        float gasDays = gasTank->getGasDaysRemaining();
        gasDays = roundf(gasDays * 10) / 10;  // Round to 1 decimal
        layout->displayData.gasDaysRem = (gasDays > 9) ? 0 : gasDays;
    }
    
    // Battery icon: always the pair. Dots count the batteries with the switch on.
    if(layout->displayData.sok1Status == DEVICE_ONLINE && layout->displayData.sok2Status == DEVICE_ONLINE) {
        layout->displayData.batteryTemperature = (sokReader1->getTemperature() + sokReader2->getTemperature()) / 2.0;
        layout->displayData.batteryAmpValue = sokReader1->getAmps() + sokReader2->getAmps();
        layout->displayData.cmosCount = (int)sokReader1->isCMOS() + (int)sokReader2->isCMOS();
        layout->displayData.dmosCount = (int)sokReader1->isDMOS() + (int)sokReader2->isDMOS();
        layout->displayData.heater = sokReader1->isHeating() || sokReader2->isHeating();
    } else if(layout->displayData.sok1Status == DEVICE_OFFLINE && layout->displayData.sok2Status == DEVICE_OFFLINE) {
        layout->displayData.batteryTemperature = 0;
        layout->displayData.batteryAmpValue = 0;
        layout->displayData.cmosCount = 0;
        layout->displayData.dmosCount = 0;
        layout->displayData.heater = false;
    }
    // One online, or both still trying: keep the last pair values

    // Last, so it wins: the shunt, when heard in the last 5 minutes, replaces the
    // estimate and the SOK sums (the icon's temperature and dots stay from the SOKs)
    loadShuntValues();

    if(healthChecks) {
        layout->displayData.checkLevel = healthChecks->getWorst();
        healthChecks->getActiveText(layout->displayData.checkText, sizeof(layout->displayData.checkText));
    }
}

DeviceStatus ScreenController::deviceStatus(BTDevice* device, int index) {
    if(!device->isConnected())
        return (bleManager && bleManager->isDeviceInBackoff(index)) ? DEVICE_OFFLINE : DEVICE_STALE;
    return device->isCurrent() ? DEVICE_ONLINE : DEVICE_STALE;
}

/*
 * loadShuntValues() - The pair from the shunt (PLAN.md "Values on screen")
 * - Heard within 60 s: measured values, white
 * - 60 s to 5 min: last values, grey
 * - Longer, or never: leave the gauge estimate ("est") that loadValues() put in, drawn red / grey fill
 * Returns true when the shunt values are used.
 */
bool ScreenController::loadShuntValues() {
    DisplayData& d = layout->displayData;
    if(!shuntReader) { d.shuntStatus = DEVICE_OFFLINE; return false; }
    d.shuntStatus = deviceStatus(shuntReader, SHUNT_INDEX);
    if(!shuntReader->hasData() || shuntReader->getAgeMs() > SHUNT_FALLBACK_TIME) {
        // Showing the gauge estimate: mark the pair like any device that isn't current
        // (red text, grey fill), not only with "est" (owner, 2027-01-01)
        d.pairStatus = d.shuntStatus == DEVICE_OFFLINE ? DEVICE_OFFLINE : DEVICE_STALE;
        return false;
    }

    d.pairStatus = d.shuntStatus;
    d.pairEstimated = false;
    d.pairKnown = shuntReader->hasAhUsed();
    float ahLeft = constrain(PAIR_CAPACITY_AH + shuntReader->getAhUsed(), 0.0f, PAIR_CAPACITY_AH);
    d.pairAhLeft = ahLeft;
    d.pairHoursLeft = batteryGauge ? batteryGauge->getHoursFor(ahLeft) : 0;
    // Charge left not available (e.g. never synced): 0 is drawn as "--"
    d.pairPercent = shuntReader->hasSoc() ? shuntReader->getSoc() : 0;
    bool lowPercent = shuntReader->hasSoc() && shuntReader->getSoc() <= SHUNT_LOW_PERCENT;
    d.pairLowVoltage = (batteryGauge && batteryGauge->isLowVoltage()) || lowPercent;
    if(shuntReader->hasVolts()) {
        d.pairVolts = shuntReader->getVolts();
        d.currentVolts = shuntReader->getVolts();
    }
    if(d.shuntStatus == DEVICE_ONLINE && shuntReader->hasAmps()) {
        float amps = shuntReader->getAmps();
        d.netAmps = amps;
        d.batteryAmpValue = amps;
        d.drawAmps = max(0.0f, d.chargeAmps - amps);  // Load = charger minus what the batteries took
    }
    return true;
}

// The battery screen, with the gauge's corrected percent per battery (-1 = none yet)
void ScreenController::updateBatteryDetail() {
    bool known = batteryGauge && batteryGauge->hasEstimate();
    layout->updateBatteryDetail(sokReader1, sokReader2,
        known ? batteryGauge->getBatteryPercent(0) : -1, known ? batteryGauge->getBatteryPercent(1) : -1);
}

/*
 * showMainScreen() - Back from a detail screen
 */
void ScreenController::showMainScreen() {
    currentScreen = MAIN_SCREEN;
    layout->drawInitialScreen();
    // Restore correct BLE indicator color after redraw
    if(bleManager) {
        layout->setBLEIndicator(bleManager->getCurrentIndicatorColor());
    }
    lastScrUpdateTime = 0;     // Fill in the values on the next update()
    lastBitmapUpdateTime = 0;
    logger.log(INFO, "Returned to main screen");
}

void ScreenController::loadSimulatedValues() {
    // Static variables to track water percentage cycling
    static int waterPercent = 0;
    static bool waterIncreasing = true;
    
    if(waterIncreasing) {
        waterPercent += 1;
        if(waterPercent >= 100) waterIncreasing = false;
    }
    else {
        waterPercent -= 1;
        if(waterPercent <= 0) waterIncreasing = true;
    }
    
    layout->displayData.bat[0].soc = random(90) + 10;
    layout->displayData.bat[1].soc = random(90) + 10;
    layout->displayData.stateOfWater = waterPercent;
    layout->displayData.stateOfGas = random(100);
    
    layout->displayData.chargeAmps = ((double)random(150)) / 9.2;
    layout->displayData.drawAmps = ((double)random(100)) / 9.2;

    layout->displayData.currentVolts = ((double)random(40) + 100.0) / 10.0;
    layout->displayData.bat[0].volts = ((double)random(40) + 100.0) / 10.0;
    layout->displayData.bat[1].volts = ((double)random(40) + 100.0) / 10.0;
    layout->displayData.pairVolts = layout->displayData.bat[0].volts;
    layout->displayData.pairKnown = true;
    layout->displayData.pairAhLeft = random(200);
    layout->displayData.pairPercent = layout->displayData.pairAhLeft / 2;
    layout->displayData.pairHoursLeft = random(150);
    layout->displayData.waterDaysRem = ((double)random(10)) / 10.0;
    layout->displayData.gasDaysRem = ((double)random(10)) / 10.0;

    layout->displayData.batteryTemperature = ((double)random(90)) - 20;
    layout->displayData.chargerTemperature = ((double)random(90)) - 20;
    layout->displayData.batteryAmpValue = ((double)random(200)) / 10.0;
    layout->displayData.solarAmpValue = ((double)random(200)) / 10.0;
    layout->displayData.alternaterAmpValue = ((double)random(200)) / 10.0;

    layout->displayData.heater = random(2);
    layout->displayData.cmosCount = random(3);
    layout->displayData.dmosCount = random(3);
}
