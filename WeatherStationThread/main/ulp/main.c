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
// Rain timing (0.8.2, HA "Rate (now)"): LP timer in ms at the last two
// counted tips. Written before rain_count goes up; the HP core reads all
// three twice and uses them only if both reads agree.
volatile uint32_t rain_last_ms, rain_prev_ms;
volatile uint32_t wind_shortest_ticks;   // shortest gap between counted wind pulses since the HP core cleared it (0 = none)
volatile uint32_t wind_max3s;            // most wind pulses in any 3 consecutive 1-s slots since the HP core cleared it (WMO-style 3-s gust)
volatile uint32_t wind_max5s;            // most wind pulses in any 5 consecutive 1-s slots since the HP core cleared it (ASOS-style 5-s gust, 0.8.0)
// 2-minute average (ASOS, 0.8.0): pulses per 10-s bin, the last 12 bins,
// each tagged with its absolute bin number so the HP core can tell current
// bins from stale ones (bins only change when a pulse lands).
#define BIN_N 12
volatile uint32_t bin_no[BIN_N];
volatile uint16_t bin_cnt[BIN_N];
volatile uint32_t ticks_per_s;           // LP timer ticks per second, for the HP core's conversion
volatile uint32_t running;               // set once the counters are live
volatile uint32_t wind_pin_high;         // wind edges skipped because the pin read high (rising edges; 0.8.1), ever
volatile uint32_t wind_rejected;         // wind edges ignored by the lockout, ever (0.7.9 diagnostics)
// Gap log (HA "Wind live", 0.7.9): while gap_log_on, every counted wind gap
// (LP timer ticks, capped at 0xFFFF) goes into a ring the HP core drains
// every second, so single pulses, revolutions and glitches can be analysed.
#define GAP_LOG_N 256                    // 512 B, leaving ~490 B of LP stack; drained every second, so up to ~256 Hz (~43 kn)
volatile uint32_t gap_log_on;
volatile uint32_t gap_head;              // total gaps written (index = gap_head % GAP_LOG_N)
volatile uint16_t gap_log[GAP_LOG_N];

static uint64_t wind_lockout, rain_lockout;
static uint64_t wind_last, rain_last;    // LP timer value at the last counted edge (0 = none yet)
// Gusts: pulses per 1-s slot (slot = LP timer / ticks_per_s), last five
// slots kept; the 3-s (0.7.6) and 5-s (0.8.0, ASOS: Mark 2026-12-07) sums
// are checked at each pulse. With no pulses a window sum can't grow, so no
// timer wake-ups are needed.
#define SLOTS 5
static uint64_t slot_cur;
static uint32_t slot_n[SLOTS];           // [0] = current slot, [1] = previous, ...

void LP_CORE_ISR_ATTR ulp_lp_core_lp_io_intr_handler(void)
{
    uint32_t st = rtcio_ll_get_interrupt_status();
    ulp_lp_core_gpio_clear_intr_status();
    uint64_t now = ulp_lp_core_lp_timer_get_cycle_count();

    // Only falling edges count: with LP_IO_INTR_NEGEDGE the C6 still
    // interrupted on rising edges too (0.8.0: exactly half the counted
    // pulses found the pin high), so every wind speed up to 0.8.0 was 2x.
    // An edge that finds the pin high is a rising one: skip it (counted in
    // wind_pin_high for diagnostics).
    if ((st & (1u << WS_WIND_PIN)) && ulp_lp_core_gpio_get_level(WS_WIND_PIN)) {
        wind_pin_high++;
        st &= ~(1u << WS_WIND_PIN);
    }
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
                if (d > SLOTS) d = SLOTS;
                for (int i = SLOTS - 1; i >= 0; i--) slot_n[i] = i >= (int)d ? slot_n[i - d] : 0;
                slot_cur = slot;
            }
            slot_n[0]++;
            uint32_t sum3 = slot_n[0] + slot_n[1] + slot_n[2];
            uint32_t sum5 = sum3 + slot_n[3] + slot_n[4];
            if (sum3 > wind_max3s) wind_max3s = sum3;
            if (sum5 > wind_max5s) wind_max5s = sum5;
            uint32_t bn = (uint32_t)(now / ((uint64_t)ticks_per_s * 10));
            int bi = bn % BIN_N;
            if (bin_no[bi] != bn) { bin_no[bi] = bn; bin_cnt[bi] = 0; }
            bin_cnt[bi]++;
        } else {
            wind_rejected++;
        }
    }
    if (st & (1u << WS_RAIN_PIN)) {
        if (rain_last == 0 || now - rain_last >= rain_lockout) {
            rain_prev_ms = rain_last_ms;
            rain_last_ms = (uint32_t)(now * 1000 / ticks_per_s);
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
