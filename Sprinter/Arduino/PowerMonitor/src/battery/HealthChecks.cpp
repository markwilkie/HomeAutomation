#include "HealthChecks.h"

// Short ids: they go in the "Check:" line, which wyse and HA read
static const char* CHECK_IDS[CK_COUNT] = {
    "pair_volts", "shunt_volts", "bt2_volts", "shunt_amps", "charger",
    "share", "cells1", "cells2", "cellsum1", "cellsum2",
    "bms1", "bms2", "freeze1", "freeze2", "stale"
};

void HealthChecks::begin(SOKReader* sok1, SOKReader* sok2, BT2Reader* _bt2, ShuntReader* _shunt)
{
    sok[0] = sok1; sok[1] = sok2; bt2 = _bt2; shunt = _shunt;
    lastBt2Current = millis();
    for(int i = 0; i < CK_COUNT; i++)
    {
        checks[i].id = CHECK_IDS[i];
        checks[i].level = CHECK_GREEN;
        checks[i].pending = CHECK_GREEN;
        checks[i].pendingSince = 0;
        checks[i].detail[0] = 0;
    }
}

const char* HealthChecks::levelName(CheckLevel l)
{
    return l == CHECK_RED ? "red" : (l == CHECK_YELLOW ? "yellow" : "green");
}

void HealthChecks::poll()
{
    if(millis() - lastStep < CHECK_STEP_MS) return;
    lastStep = millis();
    evaluate();

    CheckLevel newWorst = CHECK_GREEN;
    for(int i = 0; i < CK_COUNT; i++)
        if(checks[i].level > newWorst) newWorst = checks[i].level;
    worst = newWorst;

    // First summary a minute after boot (wyse sees the board is back), then every 10 min
    if(lastSummary == 0 ? millis() > 60000UL : millis() - lastSummary >= 600000UL) logSummary();
}

/*
 * set() - What one evaluation says about a check. It is raised only once the same
 * level (or worse) has held for the hold time, and cleared after 5 min of green.
 */
void HealthChecks::set(CheckId id, CheckLevel level, const char* detail)
{
    Check& c = checks[id];
    uint32_t now = millis();
    if(level != c.pending)
    {
        c.pending = level;
        c.pendingSince = now;
    }
    if(level != CHECK_GREEN) strlcpy(c.detail, detail, sizeof(c.detail));

    uint32_t held = now - c.pendingSince;
    CheckLevel raised = c.level;
    if(level == CHECK_RED && held >= CHECK_RED_HOLD_MS) raised = CHECK_RED;
    else if(level == CHECK_YELLOW && held >= CHECK_YELLOW_HOLD_MS && c.level != CHECK_RED) raised = CHECK_YELLOW;
    else if(level == CHECK_YELLOW && c.level == CHECK_RED && held >= CHECK_CLEAR_HOLD_MS) raised = CHECK_YELLOW;
    else if(level == CHECK_GREEN && held >= CHECK_CLEAR_HOLD_MS) raised = CHECK_GREEN;

    if(raised != c.level)
    {
        c.level = raised;
        logger.log(raised == CHECK_GREEN ? INFO : WARNING, "Check: %s %s %s", c.id, levelName(raised),
            raised == CHECK_GREEN ? "cleared" : c.detail);
        logSummary();
    }
}

void HealthChecks::evaluate()
{
    char d[28];
    bool cur[2] = {sok[0]->isCurrent(), sok[1]->isCurrent()};
    bool bothSok = cur[0] && cur[1];
    bool shuntOk = shunt && shunt->isCurrent() && shunt->hasAmps() && shunt->hasVolts();
    bool bt2Ok = bt2->isCurrent();
    float a1 = sok[0]->getAmps(), a2 = sok[1]->getAmps();
    int mv1 = sok[0]->getMilliVolts(), mv2 = sok[1]->getMilliVolts();
    bool rest = bothSok && fabsf(a1) < CK_REST_AMPS && fabsf(a2) < CK_REST_AMPS;
    bool flat = mv1 < CK_FLAT_MAX_MV && mv2 < CK_FLAT_MAX_MV;

    // Bat1 vs Bat2 volts at rest: a cable or terminal between them
    if(rest && flat)
    {
        pairMv = abs(mv1 - mv2);
        snprintf(d, sizeof(d), "Bat1-Bat2 %d mV", mv1 - mv2);
        set(CK_PAIR_VOLTS, pairMv > CK_PAIR_MV_RED ? CHECK_RED : (pairMv > CK_PAIR_MV_YELLOW ? CHECK_YELLOW : CHECK_GREEN), d);
    }
    else if(!bothSok) set(CK_PAIR_VOLTS, CHECK_GREEN, "");

    // Shunt vs the SOKs' average, at rest
    if(rest && flat && shuntOk)
    {
        int diff = (int)(shunt->getVolts() * 1000) - (mv1 + mv2) / 2;
        shuntMv = diff;
        snprintf(d, sizeof(d), "Shunt-SOK %d mV", diff);
        set(CK_SHUNT_VOLTS, abs(diff) > CK_SHUNT_MV_YELLOW ? CHECK_YELLOW : CHECK_GREEN, d);
    }
    else if(!shuntOk) set(CK_SHUNT_VOLTS, CHECK_GREEN, "");

    // BT-2 battery volts vs the SOKs, at rest (its usual offset taken off)
    if(rest && flat && bt2Ok && bt2->getBatteryVolts() > 5)
    {
        int diff = (int)(bt2->getBatteryVolts() * 1000) - (mv1 + mv2) / 2 - CK_BT2_OFFSET_MV;
        bt2Mv = diff;
        snprintf(d, sizeof(d), "BT2 off by %d mV", diff);
        set(CK_BT2_VOLTS, abs(diff) > CK_BT2_MV_YELLOW ? CHECK_YELLOW : CHECK_GREEN, d);
    }
    else if(!bt2Ok) set(CK_BT2_VOLTS, CHECK_GREEN, "");

    // Shunt amps vs Bat1 + Bat2
    if(shuntOk && bothSok)
    {
        float s = shunt->getAmps(), b = a1 + a2;
        ampsDiff = s - b;
        float limit = max(CK_AMPS_DIFF, 0.1f * fabsf(s));
        bool big = fabsf(s) > CK_AMPS_MIN || fabsf(b) > CK_AMPS_MIN;
        snprintf(d, sizeof(d), "Shunt %.1f BMS %.1f A", s, b);
        set(CK_SHUNT_AMPS, big && fabsf(ampsDiff) > limit ? CHECK_YELLOW : CHECK_GREEN, d);
    }
    else set(CK_SHUNT_AMPS, CHECK_GREEN, "");

    // The batteries can't take more than the charger gives
    if(bt2Ok && (shuntOk || bothSok))
    {
        float charger = bt2->getSolarAmps() + bt2->getAlternaterAmps();
        float taken = shuntOk ? shunt->getAmps() : a1 + a2;
        chargerDiff = taken - charger;
        float limit = max(CK_CHARGER_DIFF, 0.15f * charger);
        snprintf(d, sizeof(d), "In %.1f chg %.1f A", taken, charger);
        set(CK_CHARGER, chargerDiff > limit ? CHECK_YELLOW : CHECK_GREEN, d);
    }
    else set(CK_CHARGER, CHECK_GREEN, "");

    // Bat1's share of a discharge: median of the last 15 min of samples
    if(bothSok && a1 + a2 < -CK_AMPS_MIN)
    {
        share[shareNext] = a1 / (a1 + a2);
        shareNext = (shareNext + 1) % CK_SHARE_SAMPLES;
        if(shareCount < CK_SHARE_SAMPLES) shareCount++;
    }
    if(shareCount >= CK_SHARE_SAMPLES / 2)
    {
        float sorted[CK_SHARE_SAMPLES];
        memcpy(sorted, share, sizeof(float) * shareCount);
        for(int i = 1; i < shareCount; i++)   // Insertion sort, at most 90 values
            for(int j = i; j > 0 && sorted[j] < sorted[j - 1]; j--) { float t = sorted[j]; sorted[j] = sorted[j - 1]; sorted[j - 1] = t; }
        shareMedian = sorted[shareCount / 2];
        snprintf(d, sizeof(d), "Bat1 share %d%%", (int)(shareMedian * 100));
        set(CK_SHARE, (shareMedian < CK_SHARE_LOW || shareMedian > CK_SHARE_HIGH) ? CHECK_YELLOW : CHECK_GREEN, d);
    }

    for(int b = 0; b < 2; b++)
    {
        SOKReader* s = sok[b];
        int mv = b == 0 ? mv1 : mv2;
        float amps = b == 0 ? a1 : a2;

        // Cells: spread while in the flat part and near rest; added up vs the pack
        if(cur[b] && s->hasCells())
        {
            int lo = 9999, hi = 0, sum = 0;
            for(int i = 0; i < 4; i++) { int c = s->getCellMv(i); lo = min(lo, c); hi = max(hi, c); sum += c; }
            spread[b] = hi - lo;
            cellSum[b] = sum - mv;
            if(lo >= CK_CELL_FLAT_LOW && hi <= CK_CELL_FLAT_HIGH && fabsf(amps) < 2 * CK_REST_AMPS)
            {
                snprintf(d, sizeof(d), "Bat%d cells %d mV apart", b + 1, spread[b]);
                set((CheckId)(CK_CELLS1 + b), spread[b] > CK_CELL_SPREAD_RED ? CHECK_RED
                    : (spread[b] > CK_CELL_SPREAD_YELLOW ? CHECK_YELLOW : CHECK_GREEN), d);
            }
            // The 0xF4 packet is read once a cycle, the volts every packet: only at rest
            if(fabsf(amps) < CK_REST_AMPS)
            {
                snprintf(d, sizeof(d), "Bat%d cells sum %+d mV", b + 1, cellSum[b]);
                set((CheckId)(CK_CELLSUM1 + b), abs(cellSum[b]) > CK_CELL_SUM_MV ? CHECK_YELLOW : CHECK_GREEN, d);
            }
        }
        else if(!cur[b]) { set((CheckId)(CK_CELLS1 + b), CHECK_GREEN, ""); set((CheckId)(CK_CELLSUM1 + b), CHECK_GREEN, ""); }

        // BMS switches and protection. Charging off / protection at full is the normal end of
        // a charge (hist: all 14 "protected" samples were at 14.4-14.5 V with charging off).
        if(cur[b] && s->isCMOSKnown())
        {
            CheckLevel l = CHECK_GREEN;
            if(!s->isDMOS()) { l = CHECK_RED; snprintf(d, sizeof(d), "Bat%d discharge OFF", b + 1); }
            else if(!s->isCMOS() && mv < CK_CMOS_OFF_MV) { l = CHECK_RED; snprintf(d, sizeof(d), "Bat%d charge OFF %dmV", b + 1, mv); }
            else if(s->isProtected() && mv < CK_PROTECT_MV) { l = CHECK_RED; snprintf(d, sizeof(d), "Bat%d protection %dmV", b + 1, mv); }
            set((CheckId)(CK_BMS1 + b), l, d);
        }
        else if(!cur[b]) set((CheckId)(CK_BMS1 + b), CHECK_GREEN, "");

        // Charging below freezing damages LiFePO4
        if(cur[b])
        {
            bool freeze = amps > CK_CHARGE_AMPS && s->getTemperature() <= CK_FREEZE_C;
            snprintf(d, sizeof(d), "Bat%d charging at %dC", b + 1, (int)s->getTemperature());
            set((CheckId)(CK_FREEZE1 + b), freeze ? CHECK_RED : CHECK_GREEN, d);
        }
    }

    // A device not heard for 30 min while another one is (so the van is in range)
    bool anyCurrent = cur[0] || cur[1] || bt2Ok || shuntOk;
    const char* silent = nullptr;
    if(sok[0]->getLastHeardMs() > CK_STALE_MS) silent = "Bat1 BMS";
    else if(sok[1]->getLastHeardMs() > CK_STALE_MS) silent = "Bat2 BMS";
    else if(shunt && shunt->getAgeMs() > CK_STALE_MS) silent = "Shunt";
    if(bt2Ok) lastBt2Current = millis();
    else if(!silent && millis() - lastBt2Current > CK_STALE_MS) silent = "Charger";
    if(silent) snprintf(d, sizeof(d), "%s not heard 30 min", silent);
    set(CK_STALE, anyCurrent && silent ? CHECK_YELLOW : CHECK_GREEN, silent ? d : "");
}

// "Check: worst=yellow active=share:yellow,bms1:red" - one line wyse reads
void HealthChecks::logSummary()
{
    lastSummary = millis();
    char active[160];
    active[0] = 0;
    for(int i = 0; i < CK_COUNT; i++)
    {
        if(checks[i].level == CHECK_GREEN) continue;
        size_t n = strlen(active);
        snprintf(active + n, sizeof(active) - n, "%s%s:%s", n ? "," : "", checks[i].id, levelName(checks[i].level));
    }
    CheckLevel w = CHECK_GREEN;
    for(int i = 0; i < CK_COUNT; i++) if(checks[i].level > w) w = checks[i].level;
    logger.log(INFO, "Check: worst=%s active=%s", levelName(w), active[0] ? active : "none");
}

// The raw differences, every 10 minutes, to review the thresholds against real trips
void HealthChecks::logValues()
{
    logger.log(INFO, "Check values: pair=%d shunt=%d bt2=%d amps=%f chg=%f share=%f sp=%d/%d sum=%d/%d",
        pairMv, shuntMv, bt2Mv, ampsDiff, chargerDiff, shareMedian, spread[0], spread[1], cellSum[0], cellSum[1]);
}

// The worst active check, for the screen
void HealthChecks::getActiveText(char* buf, size_t len)
{
    buf[0] = 0;
    int best = -1, count = 0;
    for(int i = 0; i < CK_COUNT; i++)
    {
        if(checks[i].level == CHECK_GREEN) continue;
        count++;
        if(best < 0 || checks[i].level > checks[best].level) best = i;
    }
    if(best < 0) return;
    if(count > 1) snprintf(buf, len, "%s +%d", checks[best].detail, count - 1);
    else strlcpy(buf, checks[best].detail, len);
}
