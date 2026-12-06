// Wind and rain pulse counting. For now on HP-core GPIO interrupts, which
// only count while the chip is awake; the LP-core version that keeps
// counting through sleep is M3 (PLAN.md).
#pragma once
#include <stdint.h>

typedef struct {
    uint32_t wind_pulses;
    uint32_t wind_shortest_us;   // shortest gap between wind pulses, 0 if under 2 pulses
    uint32_t rain_tips;
    uint32_t elapsed_ms;         // since the previous pulses_take()
} pulse_counts_t;

void pulses_init(void);
// Read and reset the counters.
void pulses_take(pulse_counts_t *c);
