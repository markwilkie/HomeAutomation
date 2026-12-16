// Cold-charge cutoff (PLAN.md power §5): GPIO7 drives the RFP30N06LE in the
// PlusRoc's negative lead. Off below CONFIG_WS_CHARGE_OFF_DECI_C (tenths of a
// degree C) air temperature; back on once the air has stayed above
// CONFIG_WS_CHARGE_ON_DECI_C for CONFIG_WS_CHARGE_ON_HOLD_MIN minutes. A failed
// BME280 read keeps the state and restarts the hold.
#pragma once
#include <stdbool.h>

void charge_init(void);
void charge_update(bool temp_valid, float temp_c);
bool charge_enabled(void);
// Seconds until charging comes back on: 0 = on now, -1 = air not above the
// on threshold (no countdown running).
int charge_on_in_s(void);
