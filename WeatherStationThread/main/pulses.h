// Wind and rain pulse counting on the LP core (PLAN.md M3), which keeps
// counting while the HP core sleeps. The anemometer's power (GPIO6) can be
// switched from HA; while it's off, wind isn't measured.
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t wind_pulses;
    uint32_t wind_shortest_us;   // shortest gap between wind pulses, 0 if under 2 pulses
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
