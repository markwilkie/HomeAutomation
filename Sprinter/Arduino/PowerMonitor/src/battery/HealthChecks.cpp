#include "HealthChecks.h"
#include <ArduinoJson.h>
#include <time.h>

// Short ids: they go in the "Check:" lines, which wyse and HA read
static const char* CHECK_IDS[CK_COUNT] = {
    "link", "conn1", "conn2", "open1", "open2", "bms1", "bms2",
    "nocharge1", "nocharge2", "nocharge", "cells1", "cells2", "freeze1", "freeze2",
    "overcharge", "bt2_volts", "charger", "shunt_volts", "shunt_amps",
    "cellsum1", "cellsum2", "stale",
    "flat", "counters", "hot1", "hot2", "heater1", "heater2", "capacity1", "capacity2",
    "drain", "nofull", "chargerhot", "chargerfault", "alternator", "solar",
    "wifi"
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
    capEvidence[0][0] = capEvidence[1][0] = 0;
}

// True once cond has held for ms (since = when it started, 0 = not holding)
bool HealthChecks::held(uint32_t& since, bool cond, uint32_t ms)
{
    if(!cond) { since = 0; return false; }
    if(since == 0) since = millis() | 1;
    return millis() - since >= ms;
}

const char* HealthChecks::levelName(CheckLevel l)
{
    return l == CHECK_RED ? "red" : (l == CHECK_YELLOW ? "yellow" : "green");
}

void HealthChecks::poll(bool wifiConnected)
{
    if(wifiConnected) wifiLastUp = millis();
    if(millis() - lastStep < CHECK_STEP_MS) return;
    lastStep = millis();
    evaluate();

    // WiFi: on the "!!" only (owner, 2027-01-01). Not logged as a Check line: while it's
    // raised nothing reaches HA anyway, and it would only arrive, stale, after it cleared.
    char e[96];
    snprintf(e, sizeof(e), "not connected for %d min; logs wait on the board (2 KB) until it's back",
        (int)((millis() - wifiLastUp) / 60000UL));
    set(CK_WIFI, wifiConnected ? CHECK_GREEN : CHECK_YELLOW, "WiFi disconnected", e);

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
    if(&c == &checks[CK_WIFI]) return;   // Screen only
    if(c.level == CHECK_GREEN) logger.log(INFO, "Check: %s green cleared", c.id);
    else logger.log(WARNING, "Check: %s %s %s | %s", c.id, levelName(c.level), c.fault, c.evidence);
}

void HealthChecks::evaluate()
{
    char f[40], e[96];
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

    // Devices not heard for 30 min: all of them. Also when none is heard: the board lives in
    // the van, so hearing nothing means they're all off or its Bluetooth has stopped (owner 2027-01-02)
    if(bt2Ok) lastBt2Current = millis();
    const char* names[4] = {"Bat1", "Bat2", "Shunt", "Charger"};
    uint32_t ages[4] = {sok[0]->getLastHeardMs(), sok[1]->getLastHeardMs(),
        shunt ? shunt->getAgeMs() : 0, millis() - lastBt2Current};
    char quiet[40] = "", why[96] = "", heard[40] = "";
    for(int i = 0; i < 4; i++)
    {
        if(i == 2 && !shunt) continue;
        bool silent = ages[i] > CK_STALE_MS;
        char* list = silent ? quiet : heard;
        size_t n = strlen(list);
        snprintf(list + n, 40 - n, "%s%s", n ? ", " : "", names[i]);
        if(silent)
        {
            n = strlen(why);
            snprintf(why + n, sizeof(why) - n, "%s%s %d min", n ? ", " : "not heard for: ", names[i], (int)(ages[i] / 60000UL));
        }
    }
    snprintf(f, sizeof(f), "%s gone quiet", quiet);
    size_t n = strlen(why);
    snprintf(why + n, sizeof(why) - n, "; heard: %s", heard[0] ? heard : "none");
    set(CK_STALE, quiet[0] ? CHECK_YELLOW : CHECK_GREEN, f, why);

    evaluateMore(cur, a, mv, soc, charger, shuntOk);
}

/*
 * evaluateMore() - The faults that need the gauge, the clock, the charger's other registers
 * or a memory of the last hours (PLAN.md "Health checks", added 2027-01-01).
 */
void HealthChecks::evaluateMore(bool cur[2], float a[2], int mv[2], int soc[2], float charger, bool shuntOk)
{
    char f[40], e[96];
    const float dt = CHECK_STEP_MS / 1000.0f;
    bool bothSok = cur[0] && cur[1];
    bool bt2Ok = bt2->isCurrent();
    float net = shuntOk ? shunt->getAmps() : a[0] + a[1];
    bool netKnown = shuntOk || bothSok;
    bool full[2];
    for(int b = 0; b < 2; b++)
        full[b] = cur[b] && (mv[b] >= CK_PROTECT_MV || (sok[b]->isCMOSKnown() && !sok[b]->isCMOS() && mv[b] >= CK_CMOS_OFF_MV));
    bool anyFull = full[0] || full[1];
    bool nearFull = mv[0] >= CK_FULL_MV || mv[1] >= CK_FULL_MV || soc[0] >= CK_FULL_SOC || soc[1] >= CK_FULL_SOC;
    bool charging = bt2Ok && charger >= 1.0f;

    // About to run flat: Ah left (shunt, else the gauge) or the packs' volts, while discharging
    {
        float ah = -1;
        if(shuntOk && shunt->hasAhUsed()) ah = constrain(CK_PAIR_AH + shunt->getAhUsed(), 0.0f, CK_PAIR_AH);
        else if(gauge && gauge->hasEstimate()) ah = gauge->getAhLeft();
        int packMv = bothSok ? (mv[0] + mv[1]) / 2 : (cur[0] ? mv[0] : mv[1]);
        bool out = netKnown && net < -0.5f && !charging;
        CheckLevel l = CHECK_GREEN;
        if(out && ((ah >= 0 && ah < CK_FLAT_AH_RED) || ((cur[0] || cur[1]) && packMv < CK_FLAT_MV_RED))) l = CHECK_RED;
        else if(out && ((ah >= 0 && ah < CK_FLAT_AH_YELLOW) || (gauge && gauge->isLowVoltage()))) l = CHECK_YELLOW;
        snprintf(e, sizeof(e), "%.0f Ah left (%d%%), about %.1f h at the usual load; packs %.2f V, %.1f A out",
            ah, (int)(ah * 100 / CK_PAIR_AH), gauge ? gauge->getHoursFor(max(0.0f, ah)) : 0.0f, packMv / 1000.0, -net);
        set(CK_FLATRUN, l, "Batteries nearly flat", e);
    }

    // Charge counters: the gauge's corrected percents should be close for two batteries in parallel
    if(bothSok && gauge && gauge->hasEstimate())
    {
        int p1 = (int)gauge->getBatteryPercent(0), p2 = (int)gauge->getBatteryPercent(1);
        snprintf(e, sizeof(e), "Bat1 %d%%, Bat2 %d%% after correction (BMSs say %d/%d); in parallel they stay close",
            p1, p2, soc[0], soc[1]);
        set(CK_COUNTERS, abs(p1 - p2) > CK_COUNTER_DIFF ? CHECK_YELLOW : CHECK_GREEN, "Charge counters disagree", e);
    }
    else if(!bothSok) set(CK_COUNTERS, CHECK_GREEN);

    for(int b = 0; b < 2; b++)
    {
        int o = 1 - b;
        int t = (int)sok[b]->getTemperature(), to = (int)sok[o]->getTemperature();

        // Running hot, or well warmer than the other one
        if(cur[b])
        {
            bool warmer = cur[o] && t - to > CK_HOT_DIFF_C;
            CheckLevel l = t > CK_HOT_C_RED ? CHECK_RED : ((t > CK_HOT_C_YELLOW || warmer) ? CHECK_YELLOW : CHECK_GREEN);
            snprintf(f, sizeof(f), "Bat%d running hot", b + 1);
            if(cur[o]) snprintf(e, sizeof(e), "%d C, Bat%d %d C, at %.1f A (limit 45 C, or 8 C warmer than the other)", t, o + 1, to, a[b]);
            else snprintf(e, sizeof(e), "%d C at %.1f A (limit 45 C)", t, a[b]);
            set((CheckId)(CK_HOT1 + b), l, f, e);
        }
        else set((CheckId)(CK_HOT1 + b), CHECK_GREEN);

        // Heater: should be on when it's cold and there's charge to take, off when warm
        bool noHeat = held(heaterSince[b], cur[b] && t <= CK_HEATER_COLD_C && charging && charger > CK_NOCHG_CHARGER
            && !sok[b]->isHeating(), CK_HEATER_MS);
        bool stuck = cur[b] && t > CK_HEATER_WARM_C && sok[b]->isHeating();
        snprintf(f, sizeof(f), stuck ? "Bat%d heater stuck on" : "Bat%d heater not working", b + 1);
        if(stuck) snprintf(e, sizeof(e), "heater on at %d C; it should only run near freezing", t);
        else snprintf(e, sizeof(e), "heater off for 15+ min at %d C with the charger giving %.1f A", t, charger);
        set((CheckId)(CK_HEATER1 + b), (noHeat || stuck) ? CHECK_YELLOW : CHECK_GREEN, f, e);
    }

    // Capacity: in a charge, when one battery is full first, the Ah the other still takes.
    // Two healthy 100 Ah batteries fill within a few Ah of each other.
    if(bothSok)
    {
        if(capFirst < 0 && charging && full[0] != full[1])
        {
            capFirst = full[0] ? 0 : 1;
            capFirstMs = millis();
            capAh = 0;
        }
        if(capFirst >= 0)
        {
            int o = 1 - capFirst;
            if(a[o] > 0) capAh += a[o] * dt / 3600.0f;
            if(full[o])
            {
                capFault[capFirst] = capAh > CK_CAP_AH;
                capFault[o] = false;
                snprintf(capEvidence[capFirst], sizeof(capEvidence[0]),
                    "full %d min before Bat%d, which then took %.1f Ah more (about %d%% less capacity)",
                    (int)((millis() - capFirstMs) / 60000UL), o + 1, capAh, (int)(capAh * 100 / (CK_PAIR_AH / 2)));
                logger.log(INFO, "Check capacity: Bat%d full first, Bat%d took %f Ah more", capFirst + 1, o + 1, capAh);
                capFirst = -1;
            }
            else if(held(capIdleSince, !charging, 1800000UL)) capFirst = -1;   // Charge ended first: no answer
        }
    }
    for(int b = 0; b < 2; b++)
    {
        snprintf(f, sizeof(f), "Bat%d lost capacity", b + 1);
        set((CheckId)(CK_CAP1 + b), capFault[b] ? CHECK_YELLOW : CHECK_GREEN, f, capEvidence[b]);
    }

    // Something left on: average draw over the hours since the last charge
    if(netKnown)
    {
        if(charging || net > 0.5f) { drainAs = 0; drainS = 0; }
        else { drainAs += max(0.0f, -net) * dt; drainS += dt; }
    }
    {
        float avg = drainS > 0 ? drainAs / drainS : 0;
        snprintf(e, sizeof(e), "%.1f A on average for the last %d h with no charging (a normal night ~2 A)", avg, (int)(drainS / 3600));
        set(CK_DRAIN, drainS * 1000 >= CK_DRAIN_MS && avg > CK_DRAIN_AMPS ? CHECK_YELLOW : CHECK_GREEN, "Something left on", e);
    }

    // Not reaching full: hours of real charging since both were last full
    if(full[0] && full[1]) nofullS = 0;
    else if(bt2Ok && charger > CK_NOFULL_AMPS) nofullS += dt;
    snprintf(e, sizeof(e), "%d h of charging over 10 A since the last full charge; from low it takes about 7",
        (int)(nofullS / 3600));
    set(CK_NOFULL, nofullS >= CK_NOFULL_HOURS * 3600.0f ? CHECK_YELLOW : CHECK_GREEN, "Not reaching full", e);

    // The charger: its own temperature, its error flags, the alternator and the panel
    if(bt2Ok)
    {
        int ct = (int)bt2->getTemperature();
        snprintf(e, sizeof(e), "charger at %d C giving %.1f A (limit 60 C, guess)", ct, charger);
        set(CK_CHARGER_HOT, ct > CK_CHARGER_HOT_RED ? CHECK_RED : (ct > CK_CHARGER_HOT_YELLOW ? CHECK_YELLOW : CHECK_GREEN),
            "Charger running hot", e);

        chargerFlags1 = bt2->getRegisterValue(RENOGY_ERROR_FLAGS_1);
        chargerFlags2 = bt2->getRegisterValue(RENOGY_ERROR_FLAGS_2);
        e[0] = 0;
        for(size_t i = 0; i < sizeof(renogyBitFlags) / sizeof(renogyBitFlags[0]); i++)
        {
            int v = renogyBitFlags[i].registerAddress == RENOGY_ERROR_FLAGS_1 ? chargerFlags1 : chargerFlags2;
            if(!(v & (1 << renogyBitFlags[i].bit))) continue;
            size_t n = strlen(e);
            snprintf(e + n, sizeof(e) - n, "%s%s", n ? ", " : "it says: ", renogyBitFlags[i].bitName);
        }
        set(CK_CHARGER_FAULT, e[0] ? CHECK_YELLOW : CHECK_GREEN, "Charger reports a fault", e);

        altVolts = bt2->getRegisterValue(RENOGY_ALTERNATOR_VOLTAGE) * 0.1f;
        solarVolts = bt2->getRegisterValue(RENOGY_SOLAR_VOLTAGE) * 0.1f;
        bool notFull = !nearFull && !anyFull;
        bool altDead = held(engineSince, altVolts > CK_ENGINE_V && bt2->getAlternaterAmps() < 1.0f && notFull, CK_SOLAR_MS);
        snprintf(e, sizeof(e), "engine side %.1f V (running) for 20+ min but it gives %.1f A; batteries %.2f V",
            altVolts, bt2->getAlternaterAmps(), (mv[0] + mv[1]) / 2000.0);
        set(CK_ALTERNATOR, altDead ? CHECK_YELLOW : CHECK_GREEN, "Alternator not charging", e);

        // Solar: only in the middle of the day, when the clock is set (the van is online on trips)
        bool clock = rtc && rtc->getEpoch() > 1700000000UL;
        int hour = clock ? rtc->getHour(true) : -1;
        bool midday = hour >= 10 && hour < 15;
        bool dark = midday && solarVolts < CK_SOLAR_NIGHT_V;
        bool idle = midday && solarVolts > CK_SOLAR_LIT_V && bt2->getSolarAmps() < 0.2f && notFull && bt2->getAlternaterAmps() < 1.0f;
        bool solarBad = held(solarSince, dark || idle, CK_SOLAR_MS);
        if(dark) snprintf(e, sizeof(e), "panel reads %.1f V at %d:%02d; in daylight it reads 15+ V even when cloudy", solarVolts, hour, rtc->getMinute());
        else snprintf(e, sizeof(e), "panel at %.1f V but gives %.1f A at %d:%02d, batteries not full", solarVolts, bt2->getSolarAmps(), hour, clock ? rtc->getMinute() : 0);
        set(CK_SOLAR, solarBad ? CHECK_YELLOW : CHECK_GREEN, dark ? "Solar panel disconnected" : "Solar not charging", e);
    }
    else
    {
        set(CK_CHARGER_HOT, CHECK_GREEN); set(CK_CHARGER_FAULT, CHECK_GREEN);
        set(CK_ALTERNATOR, CHECK_GREEN); set(CK_SOLAR, CHECK_GREEN);
        engineSince = solarSince = 0;
    }
}

// "Check: worst=yellow active=conn2:yellow,bms1:red" - one line wyse reads. Every 10 min the
// active faults are logged again first, with their latest evidence.
void HealthChecks::logSummary(bool withFaults)
{
    lastSummary = millis();
    char active[400];
    active[0] = 0;
    for(int i = 0; i < CK_COUNT; i++)
    {
        if(checks[i].level == CHECK_GREEN || i == CK_WIFI) continue;
        if(withFaults) logCheck(checks[i]);
        size_t n = strlen(active);
        snprintf(active + n, sizeof(active) - n, "%s%s:%s", n ? "," : "", checks[i].id, levelName(checks[i].level));
    }
    CheckLevel w = CHECK_GREEN;
    for(int i = 0; i < CK_COUNT; i++) if(i != CK_WIFI && checks[i].level > w) w = checks[i].level;
    logger.log(INFO, "Check: worst=%s active=%s", levelName(w), active[0] ? active : "none");
    reportSeq++;
}

// {"worst":"yellow","active":{"conn2":"yellow"},"detail":{"conn2":"Bat2 bad connection"},
//  "evidence":{"conn2":"..."},"logged":"2027-01-02T18:04:05Z"}: what van_checks_relay.py
// publishes from Papertrail, so HA reads both the same way. WiFi is left out (screen only).
String HealthChecks::buildReport()
{
    DynamicJsonDocument doc(6144);
    JsonObject active = doc.createNestedObject("active");
    JsonObject detail = doc.createNestedObject("detail");
    JsonObject evidence = doc.createNestedObject("evidence");
    CheckLevel w = CHECK_GREEN;
    for(int i = 0; i < CK_COUNT; i++)
    {
        if(checks[i].level == CHECK_GREEN || i == CK_WIFI) continue;
        if(checks[i].level > w) w = checks[i].level;
        active[checks[i].id] = levelName(checks[i].level);
        detail[checks[i].id] = (const char*)checks[i].fault;
        evidence[checks[i].id] = (const char*)checks[i].evidence;
    }
    doc["worst"] = levelName(w);
    // UTC from the clock setTime() set; before that (no time yet) the board's uptime
    char t[32];
    time_t now = time(nullptr);
    if(now > 1700000000)
    {
        struct tm tmv;
        gmtime_r(&now, &tmv);
        strftime(t, sizeof(t), "%Y-%m-%dT%H:%M:%SZ", &tmv);
    }
    else snprintf(t, sizeof(t), "uptime %lus", (unsigned long)(millis() / 1000));
    doc["logged"] = t;
    String out;
    serializeJson(doc, out);
    return out;
}

// The raw differences, every 10 minutes, to review the thresholds against real trips
void HealthChecks::logValues()
{
    logger.log(INFO, "Check values: pair=%d shunt=%d bt2=%d amps=%f chg=%f share=%f sp=%d/%d sum=%d/%d",
        pairMv, shuntMv, bt2Mv, ampsDiff, chargerDiff, shareMedian, spread[0], spread[1], cellSum[0], cellSum[1]);
    // The charger registers these newer checks use are unconfirmed on ours: logged to check them
    logger.log(INFO, "Check values2: altV=%f solarV=%f ctemp=%d flags=%d/%d drain=%f/%d h nofull=%d h heat=%d/%d",
        altVolts, solarVolts, (int)bt2->getTemperature(), chargerFlags1, chargerFlags2,
        drainS > 0 ? drainAs / drainS : 0.0f, (int)(drainS / 3600), (int)(nofullS / 3600),
        (int)sok[0]->isHeating(), (int)sok[1]->isHeating());
}

// The n-th active fault, red ones first
bool HealthChecks::getActive(int n, CheckLevel& level, const char*& fault, const char*& evidence)
{
    for(int want = CHECK_RED; want >= CHECK_YELLOW; want--)
        for(int i = 0; i < CK_COUNT; i++)
        {
            if(checks[i].level != want) continue;
            if(n-- > 0) continue;
            level = checks[i].level;
            fault = checks[i].fault;
            evidence = checks[i].evidence;
            return true;
        }
    return false;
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
