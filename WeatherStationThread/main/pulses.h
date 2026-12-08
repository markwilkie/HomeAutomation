// Wind and rain pulse counting on the LP core (PLAN.md M3), which keeps
// counting while the HP core sleeps. The anemometer's power (GPIO6) can be
// switched from HA; while it's off, wind isn't measured.
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t wind_pulses;
    uint32_t wind_shortest_us;   // shortest gap between wind pulses, 0 if under 2 pulses (old-style peak, diagnostics)
    uint32_t wind_max3s;         // most wind pulses in any 3 consecutive 1-s slots (3-s gust)
    uint32_t wind_max5s;         // same over 5 slots (5-s gust, ASOS; the reported gust from 0.8.0)
    uint32_t wind2_pulses;       // pulses in the last ~2 minutes (10-s bins) ...
    uint32_t wind2_ms;           // ... and the time they cover (0 = not available)
    uint32_t rain_tips;
    uint32_t elapsed_ms;         // since the previous pulses_take() (or since the anemometer came on)
    bool wind_valid;             // anemometer powered for the whole span: wind_* mean something
} pulse_counts_t;

void pulses_init(void);
// Read and reset the counters.
void pulses_take(pulse_counts_t *c);
// Switch the anemometer's power. Turning it on restarts the wind span, so
// pulses from before (or a power-up glitch) aren't counted.
void pulses_set_anemometer(bool on);
bool pulses_anemometer_on(void);
// Diagnostics for the report (2026-12-07: cups turning on the roof, no wind
// counted): LP-core running total and running flag, pin levels right now.
typedef struct {
    uint32_t wind_total, rain_total;
    bool lp_running;
    uint32_t lp_restarts;        // times pulses_take() found it stopped and restarted it
    int lp_mode;                 // 0 not running, 1 started on the first try, 2 on the second
    int lp_load_err, lp_run_err; // esp_err_t of the last load / run
    int wind_pin, anemo_pwr_pin;
    uint32_t wind_rejected;      // edges ignored by the 1 ms lockout, ever
    uint32_t wind_pin_high;      // rising edges skipped (the chip interrupts on both edges), ever
} pulse_diag_t;
void pulses_diag(pulse_diag_t *d);
// Wind live (0.7.9): start/stop logging every wind gap on the LP core.
void pulses_gap_log(bool on);
// Drain logged gaps (LP ticks) into out (up to max). *lost = gaps
// overwritten or not drained. *ticks_per_s = LP timer rate.
int pulses_gap_drain(uint16_t *out, int max, uint32_t *lost, uint32_t *ticks_per_s);
// Rain timing (0.8.2): *gap_ms = between the last two tips (valid if the
// return is >= 2), *age_ms = since the last tip (valid if >= 1). Returns the
// tips counted since the LP core started.
uint32_t pulses_rain_timing(uint32_t *gap_ms, uint32_t *age_ms);
uint32_t pulses_wind_total(void);
uint32_t pulses_wind_rejected(void);
