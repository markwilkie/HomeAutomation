#include "BatteryGauge.h"

#define GAUGE_SAVE_VERSION 1
#define MIN_VALID_EPOCH 1704067200UL  // 2024-01-01; a failed time sync leaves the clock in 1970

static const float cutoffAmps[2] = {CUTOFF_AMPS_1, CUTOFF_AMPS_2};

void BatteryGauge::begin(SOKReader* sok1, SOKReader* sok2, BT2Reader* _bt2, ESP32Time* _rtc)
{
    sok[0] = sok1;
    sok[1] = sok2;
    bt2 = _bt2;
    rtc = _rtc;
    live[0].cmos = live[1].cmos = -1;

    prefs.begin("batgauge", false);
    size_t len = prefs.getBytesLength("state");
    bool loaded = len == sizeof(saved) && prefs.getBytes("state", &saved, sizeof(saved)) == sizeof(saved)
        && saved.version == GAUGE_SAVE_VERSION && saved.shareNext < SHARE_SAMPLES
        && saved.eventCount <= MAX_FULL_EVENTS;

    if(loaded)
    {
        // Uptime stamps from before the reboot can't be converted any more
        for(int i = 0; i < 2; i++)
            if(saved.bat[i].fullTime < 0) saved.bat[i].fullTime = 0;
        if(saved.pairFullTime < 0) saved.pairFullTime = 0;
        for(int i = 0; i < saved.eventCount; i++)
            if(saved.events[i].time < 0) saved.events[i].time = 0;
    }
    else
    {
        saved = Saved();
        saved.version = GAUGE_SAVE_VERSION;
        saved.bat[0].hiddenAh = HIDDEN_SEED_AH_1;
        saved.bat[1].hiddenAh = HIDDEN_SEED_AH_2;
        saved.loadAmps = DEFAULT_LOAD_AMPS;
        for(int i = 0; i < SHARE_SAMPLES; i++)
            saved.shareSamples[i] = SHARE_START;
    }
    logger.log(INFO, "Gauge: %s, hidden=%f/%fAh", loaded ? "restored from NVS" : "no saved state, using seeds",
        saved.bat[0].hiddenAh, saved.bat[1].hiddenAh);

    updateShare(0, 0);
    loadBucketStart = millis();
    lastSaveTime = millis();
}

void BatteryGauge::poll(bool wifiConnected)
{
    rotateLoadBuckets();
    shuntLoad();

    for(int i = 0; i < 2; i++)
    {
        if(sok[i]->getSampleCount() != live[i].samplesSeen)
        {
            live[i].samplesSeen = sok[i]->getSampleCount();
            newSample(i);
            // Polled one after the other, so pair up once per round, on Bat2
            if(i == 1) newPair();
        }
    }

    if(clockValid())
    {
        fixTime(saved.bat[0].fullTime);
        fixTime(saved.bat[1].fullTime);
        fixTime(saved.pairFullTime);
        for(int i = 0; i < saved.eventCount; i++)
            fixTime(saved.events[i].time);
    }

    // Wait for WiFi and room in the log cache, so these lines aren't dropped
    if(saved.eventCount > 0 && wifiConnected && logCacheIndex < MAXLOGSIZE / 2)
        logOneFullEvent();

    if(dirty && millis() - lastSaveTime >= GAUGE_SAVE_TIME)
        save();
}

/*
 * newSample() - One battery's new 0xF0 reading: add up its reported Ah
 */
void BatteryGauge::newSample(int i)
{
    Live& now = live[i];
    BatteryTotals& total = saved.bat[i];
    uint32_t time = sok[i]->getSampleTime();
    float amps = sok[i]->getAmps();
    uint32_t step = time - now.sampleTime;
    bool longGap = !now.hasSample || step > GAUGE_MAX_STEP;

    if(!longGap)
    {
        double hours = step / 3600000.0;
        double ah = (now.amps + amps) / 2.0 * hours;
        if(ah > 0) total.ahIn += ah;
        else total.ahOut -= ah;
        total.countedHours += hours;

        // The BMS stops at 100% while the battery keeps charging: what goes in
        // then refills the hidden Ah, so take it off (README, "Battery gauge firmware")
        if(ah > 0 && sok[i]->getSoc() >= 100)
            total.hiddenAh = max(0.0, total.hiddenAh - ah);
    }

    now.sampleTime = time;
    now.amps = amps;
    now.volts = sok[i]->getVolts();
    now.hasSample = true;
    dirty = true;

    checkFull(i, longGap);
}

/*
 * checkFull() - Has this battery just been charged full?
 *
 * The percentage isn't used because Bat1 reads 100% early.
 * Main signal: the BMS turns charging off (CMOS 1 to 0) at 14.4 V or more. CMOS also
 * turns off for faults, hence the voltage check. The cell voltage sags as soon as
 * charging stops, so any reading in the last minute counts.
 * Backup: 14.4 V or more and under 4 A for 3 minutes, with charging still allowed.
 */
void BatteryGauge::checkFull(int i, bool longGap)
{
    Live& now = live[i];
    uint32_t time = now.sampleTime;
    bool high = now.volts >= FULL_VOLTS;

    if(high)
    {
        now.highVolts = true;
        now.highVoltsTime = time;
    }
    else if(now.highVolts && time - now.highVoltsTime > FULL_CMOS_WINDOW)
        now.highVolts = false;

    int cmos = sok[i]->isCMOSKnown() ? (sok[i]->isCMOS() ? 1 : 0) : -1;
    if(now.cmos == 1 && cmos == 0 && now.highVolts)
        batteryFull(i, FULL_CMOS);
    now.cmos = cmos;

    if(!high || now.amps >= FULL_TAPER_AMPS || cmos != 1)
        now.tapering = false;
    else if(!now.tapering || longGap)
    {
        now.tapering = true;
        now.taperStart = time;
    }
    else if(time - now.taperStart >= FULL_TAPER_TIME)
        batteryFull(i, FULL_TAPER);
}

/*
 * batteryFull() - Queue a log line with the totals, then reset them
 *
 * Runs again on every reading while the battery is held full; only the first one per
 * charge is logged, plus the BMS turning charging off if the taper was seen first.
 */
void BatteryGauge::batteryFull(int i, FullSignal signal)
{
    BatteryTotals& total = saved.bat[i];
    bool firstTime = !total.full;
    bool lateCmos = total.full && signal == FULL_CMOS && !total.cmosSeen;

    if(firstTime || lateCmos)
    {
        if(saved.eventCount == MAX_FULL_EVENTS)  // Drop the oldest
        {
            memmove(&saved.events[0], &saved.events[1], sizeof(FullEvent) * (MAX_FULL_EVENTS - 1));
            saved.eventCount--;
        }
        FullEvent& event = saved.events[saved.eventCount++];
        event.time = stamp();
        event.ahIn = total.ahIn;
        event.ahOut = total.ahOut;
        event.zeroHours = total.zeroHours;
        event.countedHours = total.countedHours;
        event.hiddenAh = total.hiddenAh;
        event.battery = i + 1;
        event.signal = lateCmos ? FULL_CMOS_AFTER_TAPER : signal;
    }

    if(signal == FULL_CMOS) total.cmosSeen = 1;
    total.hiddenAh = 0;

    if(firstTime)
    {
        total.ahIn = total.ahOut = total.zeroHours = total.countedHours = 0;
        total.pairAhSinceFull = 0;
        total.full = 1;
        total.fullTime = stamp();
        if(saved.bat[1 - i].full)
        {
            saved.pairFullTime = total.fullTime;
            pairFullEvent = true;  // The shunt gets synced from this
        }
    }
}

/*
 * hiddenAmps() - Amps battery i probably supplies while its BMS reads 0
 *
 * Its usual share of what the other battery supplies, but never more than the
 * smallest current its BMS reports.
 */
float BatteryGauge::hiddenAmps(int i)
{
    float other = -live[1 - i].amps;
    if(live[i].amps != 0 || other <= 0) return 0;

    float ratio = (i == 0) ? share : 1.0f / share;
    return min(other * ratio, cutoffAmps[i]) * HIDDEN_FILL;
}

/*
 * newPair() - Both batteries have a fresh reading: hidden Ah, share, load, Ah left
 */
void BatteryGauge::newPair()
{
    if(!live[0].hasSample) return;
    uint32_t time = live[1].sampleTime;
    if(abs((int32_t)(time - live[0].sampleTime)) > (int32_t)GAUGE_MAX_PAIR_AGE) return;

    uint32_t step = time - lastPairTime;
    bool usable = pairTimed && step <= GAUGE_MAX_STEP;
    pairTimed = true;
    lastPairTime = time;

    bool charging = !chargerOff();
    if(!charging) updateShare(-live[0].amps, -live[1].amps);

    float hidden[2] = {hiddenAmps(0), hiddenAmps(1)};
    float reported = -(live[0].amps + live[1].amps);
    float pairAmps = max(0.0f, reported) + hidden[0] + hidden[1];

    if(usable)
    {
        double hours = step / 3600000.0;
        for(int i = 0; i < 2; i++)
        {
            BatteryTotals& total = saved.bat[i];
            if(live[i].amps == 0 && live[1 - i].amps < 0) total.zeroHours += hours;
            total.hiddenAh += hidden[i] * hours;
            total.pairAhSinceFull += pairAmps * hours;
            if(total.full && total.pairAhSinceFull >= SAME_CHARGE_AH)
            {
                total.full = 0;
                total.cmosSeen = 0;
            }
        }
        // Net charging with the BT2 idle means another charger is on: load unknown
        // With the shunt measuring, shuntLoad() fills the average instead
        if(!charging && reported >= 0 && !shuntMeasuring()) updateLoad(pairAmps, step / 1000.0f);
    }

    ahLeft = 0;
    for(int i = 0; i < 2; i++)
        ahLeft += max(0.0f, (float)(sok[i]->getSoc() * BATTERY_AH / 100.0f - saved.bat[i].hiddenAh));
    estimateValid = true;

    updateLowVoltage();
}

// One battery's percent with the gauge's correction: BMS percent minus the hidden Ah
float BatteryGauge::getBatteryPercent(int i)
{
    if(i < 0 || i > 1 || !sok[i]) return 0;
    return max(0.0f, (float)(sok[i]->getSoc() - saved.bat[i].hiddenAh * 100.0f / BATTERY_AH));
}

// Bat1 amps / Bat2 amps: median of the last 10 samples (starts filled with SHARE_START)
void BatteryGauge::updateShare(float amps1, float amps2)
{
    if(amps1 > 0 && amps2 > 0 && amps1 + amps2 >= SHARE_MIN_PAIR_AMPS
        && (!shareTimed || millis() - lastShareTime >= SHARE_INTERVAL))
    {
        shareTimed = true;
        lastShareTime = millis();
        saved.shareSamples[saved.shareNext] = amps1 / amps2;
        saved.shareNext = (saved.shareNext + 1) % SHARE_SAMPLES;
    }

    float sorted[SHARE_SAMPLES];
    memcpy(sorted, saved.shareSamples, sizeof(sorted));
    for(int i = 1; i < SHARE_SAMPLES; i++)
        for(int j = i; j > 0 && sorted[j] < sorted[j - 1]; j--)
        {
            float swap = sorted[j];
            sorted[j] = sorted[j - 1];
            sorted[j - 1] = swap;
        }
    share = constrain((sorted[SHARE_SAMPLES / 2 - 1] + sorted[SHARE_SAMPLES / 2]) / 2.0f, SHARE_MIN, SHARE_MAX);
}

void BatteryGauge::updateLoad(float amps, float seconds)
{
    loadAmpSeconds[loadBucket] += amps * seconds;
    loadSeconds[loadBucket] += seconds;

    double ampSeconds = 0, total = 0;
    for(int i = 0; i < LOAD_BUCKETS; i++)
    {
        ampSeconds += loadAmpSeconds[i];
        total += loadSeconds[i];
    }
    if(total >= 3600)  // Until then keep the default, or the average saved before a reboot
        saved.loadAmps = ampSeconds / total;
}

void BatteryGauge::rotateLoadBuckets()
{
    while(millis() - loadBucketStart >= LOAD_BUCKET_TIME)
    {
        loadBucketStart += LOAD_BUCKET_TIME;
        loadBucket = (loadBucket + 1) % LOAD_BUCKETS;
        loadAmpSeconds[loadBucket] = 0;
        loadSeconds[loadBucket] = 0;
    }
}

void BatteryGauge::updateLowVoltage()
{
    if(live[0].volts >= LOW_VOLTS || live[1].volts >= LOW_VOLTS)
    {
        lowTimed = false;
        lowVoltage = false;
        return;
    }
    if(!lowTimed)
    {
        lowTimed = true;
        lowStart = millis();
    }
    lowVoltage = millis() - lowStart >= LOW_VOLTS_TIME;
}

float BatteryGauge::getHoursLeft()
{
    return getHoursFor(ahLeft);
}

float BatteryGauge::getHoursFor(float ah)
{
    return min(999.0f, ah / max(0.1f, saved.loadAmps));
}

// Unknown counts as charging
bool BatteryGauge::chargerOff()
{
    return bt2->isConnected() && bt2->isCurrent()
        && bt2->getSolarAmps() + bt2->getAlternaterAmps() < NO_CHARGE_AMPS;
}

bool BatteryGauge::shuntMeasuring()
{
    return shunt && shunt->isConnected() && shunt->isCurrent() && shunt->hasAmps();
}

/*
 * shuntLoad() - Measured discharge into the 24 h load average, once a second.
 * The shunt only sends changes, so its last value holds until the next one.
 * Same rule as the estimate: only while the charger is off, and only discharge
 * (net charging with the charger off means another charger: load unknown).
 */
void BatteryGauge::shuntLoad()
{
    if(millis() - lastShuntLoadTime < SHUNT_LOAD_STEP) return;
    uint32_t step = millis() - lastShuntLoadTime;
    lastShuntLoadTime = millis();
    if(step > GAUGE_MAX_STEP || !shuntMeasuring() || !chargerOff()) return;
    float amps = shunt->getAmps();
    if(amps <= 0) updateLoad(-amps, step / 1000.0f);
}

int BatteryGauge::getDaysSinceFull()
{
    double age = ageSeconds(saved.pairFullTime);
    return age < 0 ? -1 : (int)(age / 86400);
}

/*
 * logStatus() - One line per battery plus one for the pair
 *
 * Kept under 180 characters each: PapertrailLogger splits lines at 200.
 * mv is whole millivolts because the logger prints floats with 2 decimals.
 *   in/out = reported Ah and z = hours at 0 A while the other discharged, since full
 *   h = hours those totals cover, c/d = CMOS/DMOS (-1 unknown), p = protection
 *   r8/r11 = raw 0xF0 bytes 8-10 and 11-13, f9 = 0xF9 flag bytes from byte 2 on
 */
void BatteryGauge::logStatus()
{
    for(int i = 0; i < 2; i++)
    {
        char flags[2 * SOK_FLAG_BYTES + 1];
        sok[i]->getProtectionFlags(flags);
        BatteryTotals& total = saved.bat[i];
        bool known = sok[i]->isCMOSKnown();
        logger.log(INFO, "Gauge SOK%d: in=%f out=%f z=%f h=%f mv=%d c=%d d=%d p=%d t=%d cyc=%d r8=%d r11=%d f9=%s",
            i + 1, total.ahIn, total.ahOut, total.zeroHours, total.countedHours, sok[i]->getMilliVolts(),
            known ? (int)sok[i]->isCMOS() : -1, known ? (int)sok[i]->isDMOS() : -1, (int)sok[i]->isProtected(),
            (int)sok[i]->getTemperature(), sok[i]->getCycles(), sok[i]->getRaw8(), sok[i]->getRaw11(), flags);
    }

    double age = ageSeconds(saved.pairFullTime);
    logger.log(INFO, "Gauge pair: valid=%d left=%fAh hours=%f load=%fA hidden=%f/%fAh r=%f low=%d fulldays=%f",
        (int)estimateValid, ahLeft, getHoursLeft(), saved.loadAmps,
        saved.bat[0].hiddenAh, saved.bat[1].hiddenAh, share, (int)lowVoltage, age < 0 ? -1.0 : age / 86400);
}

void BatteryGauge::logOneFullEvent()
{
    static const char* const names[] = {"cmos", "taper", "cmos-after-taper"};
    FullEvent& event = saved.events[0];
    double age = ageSeconds(event.time);
    logger.log(INFO, "Gauge full: SOK%d signal=%s ago=%fh in=%f out=%f z=%f h=%f hidden=%f",
        (int)event.battery, names[event.signal <= FULL_CMOS_AFTER_TAPER ? event.signal : 0],
        age < 0 ? -1.0 : age / 3600, event.ahIn, event.ahOut, event.zeroHours, event.countedHours, event.hiddenAh);

    saved.eventCount--;
    memmove(&saved.events[0], &saved.events[1], sizeof(FullEvent) * saved.eventCount);
    dirty = true;
}

void BatteryGauge::save()
{
    if(prefs.putBytes("state", &saved, sizeof(saved)) != sizeof(saved))
        logger.log(ERROR, "Gauge: saving to NVS failed");
    dirty = false;
    lastSaveTime = millis();
}

bool BatteryGauge::clockValid()
{
    return rtc->getEpoch() > MIN_VALID_EPOCH;
}

int64_t BatteryGauge::stamp()
{
    return clockValid() ? (int64_t)rtc->getEpoch() : -(int64_t)(millis() / 1000) - 1;
}

double BatteryGauge::ageSeconds(int64_t time)
{
    if(time < 0) return (double)(millis() / 1000) + time + 1;
    if(time == 0 || !clockValid()) return -1;
    return max(0.0, (double)((int64_t)rtc->getEpoch() - time));
}

void BatteryGauge::fixTime(int64_t& time)
{
    if(time < 0) time = (int64_t)rtc->getEpoch() - (int64_t)ageSeconds(time);
}
