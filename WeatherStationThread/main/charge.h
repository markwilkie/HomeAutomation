// Cold-charge cutoff (PLAN.md power §5): GPIO7 drives the RFP30N06LE in the
// PlusRoc's negative lead. Off below CONFIG_WS_CHARGE_OFF_C air temperature,
// back on above CONFIG_WS_CHARGE_ON_C; keeps the last state if the BME280 fails.
#pragma once
#include <stdbool.h>

void charge_init(void);
void charge_update(bool temp_valid, float temp_c);
bool charge_enabled(void);
