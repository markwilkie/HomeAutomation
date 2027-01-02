#include "HealthChecks.h"

// Short ids: they go in the "Check:" lines, which wyse and HA read
static const char* CHECK_IDS[CK_COUNT] = {
    "link", "conn1", "conn2", "open1", "open2", "bms1", "bms2",
    "nocharge1", "nocharge2", "nocharge", "cells1", "cells2", "freeze1", "freeze2",
    "overcharge", "bt2_volts", "charger", "shunt_volts", "shunt_amps",
    "cellsum1", "cellsum2", "stale"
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
        checks[i].fault[0] = 0;
        checks[i].evidence[0] = 0;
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
    if(lastSummary == 0 ? millis() > 60000UL : millis() - lastSummary >= 600000UL) logSummary(true);
}

/*
 * set() - What one evaluation says about a check. It is raised only once the same
 * level (or worse) has held for the hold time, and cleared after 5 min of green.
 * The fault and evidence are kept up to date while it isn't green.
 */
void HealthChecks::set(CheckId id, CheckLevel level, const char* fault, const char* evidence)
{
    Check& c = checks[id];
    uint32_t now = millis();
    if(level != c.pending)
    {
        c.pending = level;
        c.pendingSince = now;
    }
    if(level != CHECK_GREEN)
    {
        strlcpy(c.fault, fault, sizeof(c.fault));
        strlcpy(c.evidence, evidence, sizeof(c.evidence));
    }

    uint32_t held = now - c.pendingSince;
    CheckLevel raised = c.level;
    if(level == CHECK_RED && held >= CHECK_RED_HOLD_MS) raised = CHECK_RED;
    else if(level == CHECK_YELLOW && held >= CHECK_YELLOW_HOLD_MS && c.level != CHECK_RED) raised = CHECK_YELLOW;
    else if(level == CHECK_YELLOW && c.level == CHECK_RED && held >= CHECK_CLEAR_HOLD_MS) raised = CHECK_YELLOW;
    else if(level == CHECK_GREEN && held >= CHECK_CLEAR_HOLD_MS) raised = CHECK_GREEN;

    if(raised != c.level)
    {
        c.level = raised;
        logCheck(c);
        logSummary(false);
    }
}

// "Check: conn2 yellow Bat2 bad connection | gave 18% of a 9.1 A load, ..."
void HealthChecks::logCheck(Check& c)
{
    if(c.level == CHECK_GREEN) logger.log(INFO, "Check: %s green cleared", c.id);
    else logger.log(WARNING, "Check: %s %s %s | %s", c.id, levelName(c.level), c.fault, c.evidence);
}

void HealthChecks::evaluate()
{
    char f[28], e[96];
    bool cur[2] = {sok[0]->isCurrent(), sok[1]->isCurrent()};
    bool bothSok = cur[0] && cur[1];
    bool shuntOk = shunt && shunt->isCurrent() && shunt->hasAmps() && shunt->hasVolts();
    bool bt2Ok = bt2->isCurrent();
    float a[2] = {sok[0]->getAmps(), sok[1]->getAmps()};
    int mv[2] = {sok[0]->getMilliVolts(), sok[1]->getMilliVolts()};
    int soc[2] = {sok[0]->getSoc(), sok[1]->getSoc()};
    bool rest = bothSok && fabsf(a[0]) < CK_REST_AMPS && fabsf(a[1]) < CK_REST_AMPS;
    bool flat = mv[0] < CK_FLAT_MAX_MV && mv[1] < CK_FLAT_MAX_MV;
    float charger = bt2Ok ? bt2->getSolarAmps() + bt2->getAlternaterAmps() : 0;

    // Bat1 vs Bat2 volts at rest: two connected batteries read the same, so a gap means the
    // link between them is open (fuse, cable or lug)
    if(rest && flat)
    {
        restGap = mv[0] - mv[1];
        restGapKnown = true;
        pairMv = abs(restGap);
        snprintf(e, sizeof(e), "Bat1 %.2f V, Bat2 %.2f V with no load; connected they match within 25 mV",
            mv[0] / 1000.0, mv[1] / 1000.0);
        set(CK_LINK, pairMv > CK_PAIR_MV_RED ? CHECK_RED : (pairMv > CK_PAIR_MV_YELLOW ? CHECK_YELLOW : CHECK_GREEN),
            "Bat1-Bat2 not connected", e);
    }
    else if(!bothSok) set(CK_LINK, CHECK_GREEN);

    // One battery gives nothing while the other carries the load: it's cut off (its BMS
    // switch is on, else bms1/2 below says so)
    for(int b = 0; b < 2; b++)
    {
        int o = 1 - b;
        bool open = bothSok && a[o] < -CK_OPEN_AMPS && fabsf(a[b]) < CK_IDLE_AMPS
            && (!sok[b]->isCMOSKnown() || sok[b]->isDMOS());
        snprintf(f, sizeof(f), "Bat%d disconnected", b + 1);
        snprintf(e, sizeof(e), "Bat%d %.1f A while Bat%d %.1f A; its switch is on, so a fuse, cable or lug",
            b + 1, a[b], o + 1, a[o]);
        set((CheckId)(CK_OPEN1 + b), open ? CHECK_RED : CHECK_GREEN, f, e);
    }

    // Share of a discharge (median of the last 15 min). The battery doing less has either a
    // bad connection (it then sags less, so reads higher than the other under load than it
    // does at rest) or is weak itself (aging or a bad cell)
    if(bothSok && a[0] + a[1] < -CK_AMPS_MIN)
    {
        share[shareNext] = a[0] / (a[0] + a[1]);
        loadGap[shareNext] = mv[0] - mv[1];
        loadAmps = a[0] + a[1];
        shareNext = (shareNext + 1) % CK_SHARE_SAMPLES;
        if(shareCount < CK_SHARE_SAMPLES) shareCount++;
    }
    if(shareCount >= CK_SHARE_SAMPLES / 2)
    {
        float sorted[CK_SHARE_SAMPLES];
        int gaps[CK_SHARE_SAMPLES];
        memcpy(sorted, share, sizeof(float) * shareCount);
        memcpy(gaps, loadGap, sizeof(int) * shareCount);
        for(int i = 1; i < shareCount; i++)   // Insertion sort, at most 90 values
        {
            for(int j = i; j > 0 && sorted[j] < sorted[j - 1]; j--) { float t = sorted[j]; sorted[j] = sorted[j - 1]; sorted[j - 1] = t; }
            for(int j = i; j > 0 && gaps[j] < gaps[j - 1]; j--) { int t = gaps[j]; gaps[j] = gaps[j - 1]; gaps[j - 1] = t; }
        }
        shareMedian = sorted[shareCount / 2];
        int gap = gaps[shareCount / 2];
        int low = shareMedian < CK_SHARE_LOW ? 0 : (shareMedian > CK_SHARE_HIGH ? 1 : -1);
        for(int b = 0; b < 2; b++)
        {
            if(b != low) { set((CheckId)(CK_CONN1 + b), CHECK_GREEN); continue; }
            int sign = b == 0 ? 1 : -1;                       // This battery minus the other
            int extra = sign * (gap - (restGapKnown ? restGap : 0));
            int pct = (int)((b == 0 ? shareMedian : 1 - shareMedian) * 100 + 0.5f);
            snprintf(f, sizeof(f), extra > CK_LOAD_GAP_MV ? "Bat%d bad connection" : "Bat%d weak (aging)", b + 1);
            snprintf(e, sizeof(e), "gave %d%% of a %.1f A load (normal %s); reads %+d mV vs Bat%d under load, %+d at rest",
                pct, -loadAmps, b == 0 ? "25-58%" : "42-75%", sign * gap, 2 - b, sign * restGap);
            set((CheckId)(CK_CONN1 + b), CHECK_YELLOW, f, e);
        }
    }

    // Not taking charge: the charger gives, the other battery takes, this one doesn't and
    // isn't full (its charge switch is on, else bms1/2 says so)
    for(int b = 0; b < 2; b++)
    {
        int o = 1 - b;
        bool full = mv[b] >= CK_FULL_MV || soc[b] >= CK_FULL_SOC;
        bool noChg = bothSok && bt2Ok && charger > CK_NOCHG_CHARGER && a[o] > CK_AMPS_MIN
            && a[b] < CK_IDLE_AMPS && !full && (!sok[b]->isCMOSKnown() || sok[b]->isCMOS());
        snprintf(f, sizeof(f), "Bat%d not taking charge", b + 1);
        snprintf(e, sizeof(e), "Bat%d %.1f A in at %d%%, while Bat%d takes %.1f A and the charger gives %.1f A",
            b + 1, a[b], soc[b], o + 1, a[o], charger);
        set((CheckId)(CK_NOCHG1 + b), noChg ? CHECK_YELLOW : CHECK_GREEN, f, e);
    }
    {
        float taken = shuntOk ? shunt->getAmps() : a[0] + a[1];
        bool notFull = mv[0] < CK_FULL_MV && mv[1] < CK_FULL_MV && soc[0] < CK_FULL_SOC && soc[1] < CK_FULL_SOC;
        bool none = bt2Ok && (shuntOk || bothSok) && charger >= CK_NOCHG_BOTH && taken < 1.0f && notFull;
        snprintf(e, sizeof(e), "charger gives %.1f A, batteries take %.1f A at %.2f V: cable or fuse from the charger",
            charger, taken, (mv[0] + mv[1]) / 2000.0);
        set(CK_NOCHG, none ? CHECK_YELLOW : CHECK_GREEN, "Charge not reaching batts", e);
    }

    // Over-charging: pack or a cell above what a LiFePO4 charge should reach
    {
        CheckLevel l = CHECK_GREEN;
        e[0] = 0;
        for(int b = 0; b < 2 && l == CHECK_GREEN; b++)
        {
            if(!cur[b]) continue;
            int hiCell = 0, hiIdx = 0;
            if(sok[b]->hasCells())
                for(int i = 0; i < 4; i++) if(sok[b]->getCellMv(i) > hiCell) { hiCell = sok[b]->getCellMv(i); hiIdx = i; }
            if(mv[b] > CK_OVER_MV_RED) l = CHECK_RED;
            else if(mv[b] > CK_OVER_MV_YELLOW || hiCell > CK_OVER_CELL_MV) l = CHECK_YELLOW;
            if(l == CHECK_GREEN) continue;
            if(hiCell) snprintf(e, sizeof(e), "Bat%d %.2f V, cell %d %.3f V (a charge should stop by 14.60 V, 3.650 V)",
                b + 1, mv[b] / 1000.0, hiIdx + 1, hiCell / 1000.0);
            else snprintf(e, sizeof(e), "Bat%d %.2f V (a charge should stop by 14.60 V)", b + 1, mv[b] / 1000.0);
        }
        set(CK_OVER, l, "Charger over-charging", e);
    }

    // The charger's own readings vs the batteries
    if(rest && flat && bt2Ok && bt2->getBatteryVolts() > 5)
    {
        int avg = (mv[0] + mv[1]) / 2;
        int diff = (int)(bt2->getBatteryVolts() * 1000) - avg - CK_BT2_OFFSET_MV;
        bt2Mv = diff;
        snprintf(e, sizeof(e), "it reads %.2f V, the batteries %.2f V (it usually reads 0.12 V lower)",
            bt2->getBatteryVolts(), avg / 1000.0);
        set(CK_BT2_VOLTS, abs(diff) > CK_BT2_MV_YELLOW ? CHECK_YELLOW : CHECK_GREEN, "Charger reporting wrong", e);
    }
    else if(!bt2Ok) set(CK_BT2_VOLTS, CHECK_GREEN);

    // The batteries can't take more than the charger gives
    if(bt2Ok && (shuntOk || bothSok))
    {
        float taken = shuntOk ? shunt->getAmps() : a[0] + a[1];
        chargerDiff = taken - charger;
        float limit = max(CK_CHARGER_DIFF, 0.15f * charger);
        snprintf(e, sizeof(e), "batteries take %.1f A, more than the %.1f A it says it gives", taken, charger);
        set(CK_CHARGER, chargerDiff > limit ? CHECK_YELLOW : CHECK_GREEN, "Charger reporting wrong", e);
    }
    else set(CK_CHARGER, CHECK_GREEN);

    // Shunt vs the batteries
    if(rest && flat && shuntOk)
    {
        int avg = (mv[0] + mv[1]) / 2;
        int diff = (int)(shunt->getVolts() * 1000) - avg;
        shuntMv = diff;
        snprintf(e, sizeof(e), "it reads %.2f V, the batteries %.2f V with no load", shunt->getVolts(), avg / 1000.0);
        set(CK_SHUNT_VOLTS, abs(diff) > CK_SHUNT_MV_YELLOW ? CHECK_YELLOW : CHECK_GREEN, "Shunt reading wrong", e);
    }
    else if(!shuntOk) set(CK_SHUNT_VOLTS, CHECK_GREEN);

    if(shuntOk && bothSok)
    {
        float s = shunt->getAmps(), b = a[0] + a[1];
        ampsDiff = s - b;
        float limit = max(CK_AMPS_DIFF, 0.1f * fabsf(s));
        bool big = fabsf(s) > CK_AMPS_MIN || fabsf(b) > CK_AMPS_MIN;
        snprintf(e, sizeof(e), "it reads %.1f A, the two batteries add up to %.1f A", s, b);
        set(CK_SHUNT_AMPS, big && fabsf(ampsDiff) > limit ? CHECK_YELLOW : CHECK_GREEN, "Shunt reading wrong", e);
    }
    else set(CK_SHUNT_AMPS, CHECK_GREEN);

    for(int b = 0; b < 2; b++)
    {
        SOKReader* s = sok[b];

        // Cells: spread while in the flat part and near rest; added up vs the pack
        if(cur[b] && s->hasCells())
        {
            int lo = 9999, hi = 0, sum = 0, loIdx = 0, hiIdx = 0;
            for(int i = 0; i < 4; i++)
            {
                int c = s->getCellMv(i);
                if(c < lo) { lo = c; loIdx = i; }
                if(c > hi) { hi = c; hiIdx = i; }
                sum += c;
            }
            spread[b] = hi - lo;
            cellSum[b] = sum - mv[b];
            if(lo >= CK_CELL_FLAT_LOW && hi <= CK_CELL_FLAT_HIGH && fabsf(a[b]) < 2 * CK_REST_AMPS)
            {
                CheckLevel l = spread[b] > CK_CELL_SPREAD_RED ? CHECK_RED : (spread[b] > CK_CELL_SPREAD_YELLOW ? CHECK_YELLOW : CHECK_GREEN);
                snprintf(f, sizeof(f), l == CHECK_RED ? "Bat%d weak cell" : "Bat%d cells out of balance", b + 1);
                snprintf(e, sizeof(e), "cell %d %.3f V, cell %d %.3f V: %d mV apart at rest (normal under 30)",
                    loIdx + 1, lo / 1000.0, hiIdx + 1, hi / 1000.0, spread[b]);
                set((CheckId)(CK_CELLS1 + b), l, f, e);
            }
            // The 0xF4 packet is read once a cycle, the volts every packet: only at rest
            if(fabsf(a[b]) < CK_REST_AMPS)
            {
                snprintf(f, sizeof(f), "Bat%d BMS reporting wrong", b + 1);
                snprintf(e, sizeof(e), "its cells add up to %.3f V but it reports %.3f V for the pack", sum / 1000.0, mv[b] / 1000.0);
                set((CheckId)(CK_CELLSUM1 + b), abs(cellSum[b]) > CK_CELL_SUM_MV ? CHECK_YELLOW : CHECK_GREEN, f, e);
            }
        }
        else if(!cur[b]) { set((CheckId)(CK_CELLS1 + b), CHECK_GREEN); set((CheckId)(CK_CELLSUM1 + b), CHECK_GREEN); }

        // BMS switches and protection. Charging off / protection at full is the normal end of
        // a charge (hist: all 14 "protected" samples were at 14.4-14.5 V with charging off).
        if(cur[b] && s->isCMOSKnown())
        {
            CheckLevel l = CHECK_GREEN;
            e[0] = 0;
            if(!s->isDMOS()) { l = CHECK_RED; snprintf(e, sizeof(e), "its discharge switch is off at %.2f V, %d%%", mv[b] / 1000.0, soc[b]); }
            else if(!s->isCMOS() && mv[b] < CK_CMOS_OFF_MV) { l = CHECK_RED; snprintf(e, sizeof(e), "its charge switch is off at %.2f V, %d%% (not full)", mv[b] / 1000.0, soc[b]); }
            else if(s->isProtected() && mv[b] < CK_PROTECT_MV) { l = CHECK_RED; snprintf(e, sizeof(e), "its protection is on at %.2f V, %d%% (not full)", mv[b] / 1000.0, soc[b]); }
            snprintf(f, sizeof(f), "Bat%d switched itself off", b + 1);
            set((CheckId)(CK_BMS1 + b), l, f, e);
        }
        else if(!cur[b]) set((CheckId)(CK_BMS1 + b), CHECK_GREEN);

        // Charging below freezing damages LiFePO4
        if(cur[b])
        {
            bool freeze = a[b] > CK_CHARGE_AMPS && s->getTemperature() <= CK_FREEZE_C;
            snprintf(f, sizeof(f), "Bat%d charging in freezing", b + 1);
            snprintf(e, sizeof(e), "%.1f A in at %d C; LiFePO4 must not charge at 0 C or below", a[b], (int)s->getTemperature());
            set((CheckId)(CK_FREEZE1 + b), freeze ? CHECK_RED : CHECK_GREEN, f, e);
        }
    }

    // A device not heard for 30 min while another one is (so the van is in range)
    bool anyCurrent = cur[0] || cur[1] || bt2Ok || shuntOk;
    const char* silent = nullptr;
    uint32_t silentMs = 0;
    if(sok[0]->getLastHeardMs() > CK_STALE_MS) { silent = "Bat1 BMS"; silentMs = sok[0]->getLastHeardMs(); }
    else if(sok[1]->getLastHeardMs() > CK_STALE_MS) { silent = "Bat2 BMS"; silentMs = sok[1]->getLastHeardMs(); }
    else if(shunt && shunt->getAgeMs() > CK_STALE_MS) { silent = "Shunt"; silentMs = shunt->getAgeMs(); }
    if(bt2Ok) lastBt2Current = millis();
    else if(!silent && millis() - lastBt2Current > CK_STALE_MS) { silent = "Charger"; silentMs = millis() - lastBt2Current; }
    if(silent)
    {
        snprintf(f, sizeof(f), "%s gone quiet", silent);
        snprintf(e, sizeof(e), "not heard for %d min while the others are", (int)(silentMs / 60000UL));
    }
    set(CK_STALE, anyCurrent && silent ? CHECK_YELLOW : CHECK_GREEN, silent ? f : "", silent ? e : "");
}

// "Check: worst=yellow active=conn2:yellow,bms1:red" - one line wyse reads. Every 10 min the
// active faults are logged again first, with their latest evidence.
void HealthChecks::logSummary(bool withFaults)
{
    lastSummary = millis();
    char active[240];
    active[0] = 0;
    for(int i = 0; i < CK_COUNT; i++)
    {
        if(checks[i].level == CHECK_GREEN) continue;
        if(withFaults) logCheck(checks[i]);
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

// The worst active fault's name, for the screen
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
    if(count > 1) snprintf(buf, len, "%s +%d", checks[best].fault, count - 1);
    else strlcpy(buf, checks[best].fault, len);
}
