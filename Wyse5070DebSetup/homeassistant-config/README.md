# Home Assistant config (source of truth)

Home Assistant runs as a Container install (see [../setup-homeassistant.sh](../setup-homeassistant.sh)), live
config at `/mnt/data/appdata/homeassistant/config` on wyse. **Everything configurable is code in this
directory** and goes live only through `./deploy.sh` (commit, push, run it from this checkout):

| Here | What it is |
|---|---|
| `configuration.yaml`, `automations.yaml`, `scripts.yaml`, `scenes.yaml` | core config and automations |
| `packages/*.yaml` | one file per feature (e.g. `spa.yaml`, `minisplit_followme_band.yaml`) |
| `dashboards/*.yaml` | every dashboard (YAML mode, listed under `lovelace:` in `configuration.yaml`) -- not editable in the HA UI |
| `registry/registry.yaml` | floors, areas, which area each device/entity is in, renames, hidden/disabled, the default dashboard -- applied by `registry/apply_registry.py` through the HA API, since HA has no YAML for these |

`deploy.sh` refuses a live file edited on the box since the last deploy, config-checks with rollback, then
reloads (or `--restart`), and applies the registry on every run, printing each change. Anything set in the
HA UI that the registry file doesn't say gets reset; `./deploy.sh --registry-check` shows that drift without
changing anything. Areas follow the SmartThings rooms while devices migrate from SmartThings into HA.

**SmartThings migration:** what's left on SmartThings and the step-by-step plan to retire the hub is
[SMARTTHINGS_MIGRATION_PLAN.md](SMARTTHINGS_MIGRATION_PLAN.md); progress is tracked in issue #38.

Not code (and can't usefully be): integrations and their logins (SmartThings OAuth, Matter, Z-Wave, MQTT,
Cast, mobile app), users/auth, `secrets.yaml`, the recorder database, and helper *values* (the current
setting of an `input_number`). The nightly `homeassistant-backup.timer` on wyse covers those.

One-off live actions with no ongoing state (deleting an orphaned entity, clearing old statistics) are
recorded in `history/`.

## MiniSplit cascade setpoint correction

The most involved automation here is `MiniSplit BME280 cascade setpoint correction` in `automations.yaml`
(the only one of the three MiniSplit automations currently enabled — see the automation's own `description:`
field for the full mechanism, kept in sync with the code since that's what actually runs). Summary of how it
got to its current form, in order:

1. **Base cascade control** — every 10 minutes, bias-corrects Tuya's onboard setpoint from the BME280 (true
   room) reading, projected forward by the measured BME280-behind-Tuya lag, gain-scaled up on hot days via
   outdoor temp. Replaced an earlier `generic_thermostat` + template switch approach that only toggled
   `hvac_mode` and never touched Tuya's actual setpoint.
2. **Asymmetric step cap** — downward moves (more cooling) capped at 1°F/cycle; upward moves (backing off an
   overshoot) allowed up to 4°F/cycle, added 2026-07-15 after the symmetric 1°F cap left the setpoint chasing
   an overshoot for several cycles.
3. **Ramping-guard bypass on upward moves** — the anti-short-cycle "demand changed in the last 3 minutes"
   guard now only blocks downward (more-cooling) corrections; an upward overshoot-correction is let through
   even mid-ramp, since relieving cooling demand doesn't fight the compressor the way adding more would.
4. **Adaptive gain** — the fixed `base_gain: 1.0` became a persisted, self-adjusting value
   (`input_number.minisplit_adaptive_gain` + `input_number.minisplit_last_correction_sign` in
   `configuration.yaml`, since automation templates carry no state between triggers). After every cycle that
   writes a correction, a same-direction repeat eases gain up 5%; a direction flip (oscillation) cuts it 15%;
   clamped to `[0.3, 1.2]`. Added 2026-07-16 in response to an overnight comparison showing BME280 stdev 1.45
   vs. 1.24 the prior night and 27 setpoint reversals >1.5°F, once a chart of BME280/setpoint/compressor state
   made the oscillation visible.

   **Cold-start caveat:** since these two `input_number` helpers are brand new with nothing to restore, HA's
   first-ever boot defaulted them to their configured `min` (`0.3` and `-1`) rather than a neutral `1.0`/`0`.
   It self-corrects over ~20-25 consistent-direction cycles (a few hours), bounded the whole time by the step
   cap above. Not repeated on subsequent restarts — from the second boot onward these restore whatever value
   was last learned (same "no `initial:`" reasoning as `input_number.minisplit_target_temp`).
5. **Day/night setpoint ramp, replacing the flat target** — `input_number.minisplit_target_temp` (a single
   hand-set slider) was retired 2026-08-07 in favor of `input_number.minisplit_day_setpoint` /
   `minisplit_night_setpoint` plus a read-only `sensor.minisplit_computed_setpoint` (`template:` sensor,
   `configuration.yaml`) that ramps between them across the day. Deliberately a template sensor, not another
   input_number: the earlier design had an automation write a computed value into an input_number, and a
   user's own edit would just get silently overwritten within minutes. A template sensor has no `set` service
   at all, so there's nothing to silently overwrite.
6. **BME280 smoothing and a corrected indoor-temp reading** — `sensor.minisplit_bme280_smoothed` (5-minute
   moving average) replaced the raw BME280 sensor as `bme280_now`'s source 2026-08-08, after confirming on
   real hardware that the raw reading swings genuinely (not noise) by several degrees within 15 minutes,
   almost certainly from picking up the mini-split's own blown-air stream — sampled once per 10-minute cycle,
   that swing was what actually drove the setpoint's persistent flip-flopping, not any control-loop bug.
   Same day, `input_number.minisplit_temp_offset` was added (seeded to `-8`, assigned to the `bedroom` area)
   to correct a BME280 placement/calibration bias, with `sensor.minisplit_bme280_corrected` = smoothed +
   offset. **This offset must be applied on the BME280 side only.** It was briefly folded into
   `sensor.minisplit_computed_setpoint`'s day/night values too, on the reasoning that "the target should
   reflect the offset as well" — but `bme280_now - target_temp` is a subtraction, so an identical offset on
   both sides cancels out completely and the offset ended up with zero effect on the setpoint actually
   written to Tuya, only on what the display-facing sensors showed. Reverted the same day: `bme280_now` reads
   `sensor.minisplit_bme280_corrected` (offset-adjusted), `target_temp` reads the un-offset computed setpoint.
7. **Heat/cool setpoint split** — `minisplit_day_setpoint`/`minisplit_night_setpoint` (from item 5) were a
   single pair regardless of `hvac_mode`, so the same number had to serve as both "heat is satisfied" and
   "cool is needed," with no deadband between the two — part of why the separate MiniSplit Auto Mode Shadow
   Decision automation's `error` term stayed ambiguous against live heat-mode behavior. Split 2026-10-01 into
   `minisplit_day_setpoint_heat`/`_night_setpoint_heat` (67°F/66°F, carried over unchanged) and
   `minisplit_day_setpoint_cool`/`_night_setpoint_cool` (74°F/71°F, new). `sensor.minisplit_computed_setpoint`
   now picks a pair based on `climate.bedroom_mini_split_ac_bridge_thermostat_6`'s current mode (same
   `hvac_mode_now` read pattern the cascade/predictive automations already use for their Follow-Me safety
   clamp), and gained a `state: trigger` on that same entity (alongside its existing `time_pattern: /5`) so a
   mode flip picks the right pair immediately instead of up to 5 minutes late.

New `input_number`/template-sensor entities added via YAML don't get an `area_id` or (for `input_number`) a
real starting value from config alone — both need a one-time `docker stop` / edit `.storage/core.entity_registry`
+ `.storage/core.restore_state` / `docker start` cycle after deploying. Done for `minisplit_day_setpoint`,
`minisplit_night_setpoint` (2026-08-07), `minisplit_temp_offset` (2026-08-08), the four heat/cool split
setpoints above (2026-10-01), the shadow-mode rework's target/Wanted/Satisfied entities (2026-10-04),
and `input_datetime.minisplit_predictive_last_write` (2026-10-05). Removed again on 2026-10-05: the
`minisplit_mode_cool_outdoor_min`/`_heat_outdoor_max` and predictor-weight helpers and the three trend sensors.
Removed 2026-11-22 with the predictive controller: its gain/sign/last-write helpers, the strategy select and
`sensor.minisplit_duty_cycle_ewma`.

This history — the *why* behind each change — lives in this repo's git log for this directory, not in the
live HA instance itself.
