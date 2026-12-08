// LP-core wind and rain pulse counter (PLAN.md M3). Runs on the ESP32-C6's
// LP RISC-V core, which keeps going while the HP core sleeps (light or deep),
// so no pulse is lost between reports. Based on ESP-IDF's
// examples/system/ulp/lp_core/gpio_intr_pulse_counter.
//
// Both pins share one LP IO interrupt; the status register says which pin
// fired, so read it before clearing (clearing clears all pins).
// Timestamps come from the LP timer (RTC slow clock, ~136 kHz on the C6,
// ~7 us per tick), which keeps counting while this core waits for an interrupt.
//
// Lockouts (bench test 2026-12-05, PLAN.md M3):
//   wind: ignore edges within 1 ms of the last counted one (contact bounce).
//   rain: the reed closes twice per tip, 50-100 ms apart: ignore edges for
//         2 s after a counted one (tips are seconds apart even in a downpour).
//
// Shared with the HP core (ulp_main.h, pulses.c). Counters only ever go up
// (the HP core takes differences, so it never has to write them);
// wind_shortest_ticks is the one value the HP core clears.
#include <stdint.h>
#include "ulp_lp_core.h"
#include "ulp_lp_core_utils.h"
#include "ulp_lp_core_gpio.h"
#include "ulp_lp_core_interrupts.h"
#include "ulp_lp_core_lp_timer_shared.h"
#include "hal/rtc_io_ll.h"
#include "../pulse_pins.h"

volatile uint32_t wind_count;            // counted wind pulses, ever
volatile uint32_t rain_count;            // counted rain tips, ever
volatile uint32_t wind_shortest_ticks;   // shortest gap between counted wind pulses since the HP core cleared it (0 = none)
volatile uint32_t wind_max3s;            // most wind pulses in any 3 consecutive 1-s slots since the HP core cleared it (WMO-style 3-s gust)
volatile uint32_t ticks_per_s;           // LP timer ticks per second, for the HP core's conversion
volatile uint32_t running;               // set once the counters are live
volatile uint32_t wind_rejected;         // wind edges ignored by the lockout, ever (0.7.9 diagnostics)
// Gap log (HA "Wind live", 0.7.9): while gap_log_on, every counted wind gap
// (LP timer ticks, capped at 0xFFFF) goes into a ring the HP core drains
// every second, so single pulses, revolutions and glitches can be analysed.
#define GAP_LOG_N 384                    // 768 B: what fits in the 4 KB LP memory; drained every second, so up to ~384 Hz (~65 kn)
volatile uint32_t gap_log_on;
volatile uint32_t gap_head;              // total gaps written (index = gap_head % GAP_LOG_N)
volatile uint16_t gap_log[GAP_LOG_N];

static uint64_t wind_lockout, rain_lockout;
static uint64_t wind_last, rain_last;    // LP timer value at the last counted edge (0 = none yet)
// 3-second gust (2026-12-07, Mark: use the standard 3-s gust): pulses per
// 1-s slot (slot = LP timer / ticks_per_s), last three slots kept. Updated
// at each pulse; with no pulses the window sum can't grow, so no timer
// wake-ups are needed.
static uint64_t slot_cur;
static uint32_t slot_n[3];               // [0] = current slot, [1] = previous, [2] = the one before

void LP_CORE_ISR_ATTR ulp_lp_core_lp_io_intr_handler(void)
{
    uint32_t st = rtcio_ll_get_interrupt_status();
    ulp_lp_core_gpio_clear_intr_status();
    uint64_t now = ulp_lp_core_lp_timer_get_cycle_count();

    if (st & (1u << WS_WIND_PIN)) {
        uint64_t gap = now - wind_last;
        if (wind_last == 0 || gap >= wind_lockout) {
            if (wind_last != 0) {
                uint32_t g = gap > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)gap;
                if (wind_shortest_ticks == 0 || g < wind_shortest_ticks) wind_shortest_ticks = g;
                if (gap_log_on) { gap_log[gap_head % GAP_LOG_N] = g > 0xFFFFu ? 0xFFFFu : (uint16_t)g; gap_head++; }
            }
            wind_count++;
            wind_last = now;
            uint64_t slot = now / ticks_per_s;
            if (slot != slot_cur) {
                uint64_t d = slot - slot_cur;
                if (d >= 3) { slot_n[2] = slot_n[1] = slot_n[0] = 0; }
                else if (d == 2) { slot_n[2] = slot_n[0]; slot_n[1] = slot_n[0] = 0; }
                else { slot_n[2] = slot_n[1]; slot_n[1] = slot_n[0]; slot_n[0] = 0; }
                slot_cur = slot;
            }
            slot_n[0]++;
            uint32_t sum = slot_n[0] + slot_n[1] + slot_n[2];
            if (sum > wind_max3s) wind_max3s = sum;
        } else {
            wind_rejected++;
        }
    }
    if (st & (1u << WS_RAIN_PIN)) {
        if (rain_last == 0 || now - rain_last >= rain_lockout) {
            rain_count++;
            rain_last = now;
        }
    }
}

int main(void)
{
    wind_lockout = ulp_lp_core_lp_timer_calculate_sleep_ticks(WS_WIND_LOCKOUT_US);
    rain_lockout = ulp_lp_core_lp_timer_calculate_sleep_ticks(WS_RAIN_LOCKOUT_US);
    ticks_per_s = (uint32_t)ulp_lp_core_lp_timer_calculate_sleep_ticks(1000000);

    ulp_lp_core_intr_enable();
    ulp_lp_core_gpio_intr_enable(WS_WIND_PIN, LP_IO_INTR_NEGEDGE);   // anemometer NPN pulls low
    ulp_lp_core_gpio_intr_enable(WS_RAIN_PIN, LP_IO_INTR_POSEDGE);   // reed closes to 3V3
    running = 1;
    while (1) ulp_lp_core_wait_for_intr();
    return 0;
}
