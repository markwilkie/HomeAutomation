# SpaV2 — Spa Water Monitor Rewrite (Matter over Thread)

Rewrite of the original SmartThings/ST_Anything spa monitor onto the same
**ESP32-C6-WROOM-1-N4 DevKitM-1** board used by `MiniSplit`, built with
**ESP-IDF + esp-matter**, joined to Home Assistant over **Matter/Thread**
(`WilkieMatterNet`).

Measures: **pH, ORP, water temperature**, plus **SmarterSpa salt-chlorine
generator state** (from the `saltview` reverse-engineering work) and **pump
running** state.

---

## 1. Background / existing assets

### Original firmware
- `SmartThings_based_solution/Arduino/Sketches/ST_Anything_SPA_ESP32WiFi/ST_Anything_SPA_ESP32WiFi.ino`
  - Classic ESP32, Wi-Fi, ST_Anything → SmartThings hub.
  - pH: Atlas Scientific **Gravity isolated analog pH** (`ph_iso_grav`), GPIO34, 120 s poll.
  - ORP: Atlas Scientific **Gravity isolated analog ORP** (`orp_iso_grav`), GPIO35, 120 s poll.
  - Temp: **DS18B20**, GPIO4, 60 s poll.
  - Calibration via serial: `PHCAL,4|7|10|CLEAR`, `ORPCAL,<mV>|CLEAR`; stored in EEPROM by the Atlas libs.
- Wrappers: `SmartThings_based_solution/Arduino/libraries/ST_Anything_Ph`, `ST_Anything_ORP`.
- ⚠️ The old sketch has the Wi-Fi SSID/password hard-coded in a public repo — rotate it; keep secrets out of the rewrite.

### saltview (SmarterSpa tap)
- `SpaV2/saltview/saltview.ino` — Arduino sketch that prints pins 2–9 on change.
  Used to map the SmarterSpa controller's 8-wire ribbon (Trilium note
  "Hottub V2 (Spa View)", Apr 2023).

| Ribbon wire | Arduino pin | Function | Polarity |
|---|---|---|---|
| 1 | 6 | White LED | active-low (high = off) |
| 2 | 7 | Button (DOWN?) | low = not pressed |
| 3 | 8 | Button (UP?) | low = not pressed |
| 4 | 9 | Button (BOOST?) | low = not pressed |
| 5 | 2 | Red LED | active-low |
| 6 | 3 | Blue LED | active-low |
| 7 | 4 | **Yellow** LED (physically yellow on the panel; the manual calls it **GREEN**) | active-low |
| 8 | 5 | +5 V | — |

Decision: **resistor dividers, 470 kΩ top / 470 kΩ bottom**, on the **4 LED lines only** (no power sense, no button inputs) (menu activity is filtered by white-solid + 5 s steady rule). Shared GND with SmarterSpa low-voltage side.

**Measured 2026-11-14 (red line, `test_leds`):** the LED lines are *not* 0/5 V logic.
- Unloaded at the ribbon: **5.5 V off, 3.4 V on**, a 2.1 V swing that never gets near 0 V.
- **High source impedance.** The original 56k/100k divider dragged red's off level from 5.5 V down to ~2.7 V (on ~2.5 V), leaving almost no swing. Yellow reading stuck-ON with 56k/100k is probably the same loading problem (not measured).
- With **470k/470k**, the line measured as "red" (GPIO20) sits at **~2.7 V off and ~1.7–2.0 V on**, and the C6 reads it cleanly in steady state. Red chattered with 56k/100k because its on level landed near the C6's actual switching point (~2.2 V observed).
- Margins are **empirical, not guaranteed**: the datasheet's V_IL ≤ 0.83 V / V_IH ≥ 2.48 V at 3.3 V are *not* met. If a line chatters in steady state, the guaranteed fix is an LM339 quad comparator at 3.3 V: high-value divider into IN+, ~1.1 V reference into IN−, 10k pull-up on the output (stays active-low). A 74LVC125A will **not** work, because it reads 3.4 V as high.
- Pulls must stay **off** (a ~45k internal pull-up beats a 235k divider). `test_leds` confirms `Pullup: 0, Pulldown: 0` on GPIO19–22 via `gpio_dump_io_configuration`.
- Red still chatters for ~1.4 s while the SmarterSpa powers up (slow supply ramp through the threshold). The decoder must filter this (Phase 5).
- All 4 lines are on 470k/470k (red measured; white/blue/yellow confirmed same values and read cleanly in `test_leds`).

### SmarterSpa LED semantics (ControlOMatic manual, ver. 06/27/16)
This unit has **no green LED**: where the manual says green, it means the **yellow** LED (GPIO19).

| Pattern | Meaning |
|---|---|
| Single flash every 10 s | Standby (manual says green, i.e. yellow; **captured unit flashes WHITE**, a ~10 ms pulse; trust the capture) |
| Solid BLUE | Generating, salt normal |
| Solid RED | Generating, salt low |
| Solid YELLOW | Generating, salt high |
| Solid RED + YELLOW | Shut down — salt over max |
| RED / BLUE / YELLOW **flashing** | Same as solid, in a cycle started with **Boost** (manual p. 10: "the above lights may flash instead of being solid"). Firmware counts a colour lit within the last 2.5 s as on (`LED_FLASH_HOLD_MS`). **Confirmed on this unit 2026-11-25:** an automatic cycle (sensor < zero point) shows solid blue; a Boost cycle blinks blue. Both read as Generating in HA |
| No lights (no standby blink) | No power / GFCI / supply fault |
| WHITE solid | User in power-change or zero-point edit mode (ignore) |
| YELLOW+BLUE flash | Boost confirmation (ignore) |
| Counted flashes (Y×100 + B×10 + R) | Numeric readout after a button press (manual p. 14). Decoded by the firmware (`readout_poll()` in `spa_leds.c`) and published on endpoint 15; meaning depends on the button (DOWN in standby = chlorine voltage, mV). Every sequence's timings are logged on serial for tuning |

**Observed power-up (2026-11-14, `test_leds`):** WHITE+BLUE flash **together** ×5 (158 ms on / 477 ms period;
the manual says WHITE ×2), then WHITE → RED → BLUE → YELLOW at 528 ms each, then standby WHITE blinks
every 10 s. Ignore the whole sequence in the decoder.

Other facts: cycle starts when sensor < zero point; cycle length by power level
(L3 default = 2 h); electrode life ~7,000–10,000 production hours; DOWN during a
cycle shows electrode current (>160 too much salt, <125 + low output = add salt; the
2020+ manual says >240 too much, <150 may add salt).

Measured on this unit (2026-11-25, old electrode): DOWN in standby read 110 at ~1.3 ppm
chlorine and 30 at near zero, so the sensor tracks chlorine but sits above the factory
zero point (15) even when chlorine is gone. **Zero point set to 35.** To set it: hold UP
until WHITE is solid, release, let it flash the current value, then tap UP/DOWN slowly
(~1/s) while WHITE is still solid; hands off ~3 s and it flashes the new value (SpaV2's
readout entity shows it). Boost+Down = % electrode life used (39% on 11-25); all three
buttons = reset it after an electrode swap.

How it decides on/off (manual in Trilium, pp. 11–13, 17): the sensor detects whether any
chlorine is left, not how much. When it reads below the zero point a cycle starts and
runs a **fixed time set by the power level** (L1 30 min, L2 1 h, L3 2 h, L4 3 h … L10
9 h, one hour per level above 2); it never stops early because chlorine is high. After
a cycle it waits **at least 3 h** before an automatic cycle can start again. Boost starts
one cycle of the same length regardless of the zero point; Boost during a cycle cancels
it. The manual's fix for consistently low chlorine is a higher power level (the zero point
only changes how early it starts). Size chart: < 200 gal L1–3, 200–300 L4, 300–400 L5,
400–500 L6, > 500 L7. **This tub is 250 gal, so L4 (3 h)**; it was on the factory L3
(11-25 cycle 9:55–11:54 am, exactly 2 h, then standby with ORP falling to ~447 mV).
Change (p. 12): press UP and DOWN together → WHITE solid (power-change mode); each UP =
+1 (GREEN flashes; solid at 10), each DOWN = −1 (RED flashes; solid at 1); hands off 3 s and
WHITE flashes the new level. To only view it: press UP or DOWN once and count WHITE flashes.
Tune by strip at the end of a cycle, ±1 level per day.

---

## 2. Target architecture

### Matter endpoint map
Implemented in `SpaV2/firmware/src/matter_device.cpp`. **Endpoint order is fixed**: HA names entities by it, and
`homeassistant/rename_entities.py` maps them to stable ids by endpoint number.

| EP | Value | Device type / cluster | Encoding | HA (after rename + package) |
|---|---|---|---|---|
| 1 | Water temp | Temperature Sensor | °C ×100 | `sensor.spa_water_temperature` |
| 2 | pH | Humidity Sensor (repurposed) | pH ×100 | `sensor.spa_ph` (device_class ph) |
| 3 | ORP | Humidity Sensor (repurposed) | mV + 2000 | `sensor.spa_orp` (mV), `sensor.spa_chlorine` (Low/Good/High) |
| 4 | pH/ORP readings live | Occupancy Sensor | 1 = current | `binary_sensor.spa_readings_live` |
| 5 | Pump running | Occupancy Sensor | CT hysteresis | `binary_sensor.spa_pump_running` |
| 6 | Pump current | Humidity Sensor (repurposed) | A ×100 | `sensor.spa_pump_current` |
| 7 | SmarterSpa state | Humidity Sensor (repurposed) | `spa_state_t` ×100 | `sensor.smarterspa_state` + binary sensors generating / salt low / salt high / salt shutdown / fault |
| 8 | Electrode hours | Humidity Sensor (repurposed) | whole hours | `sensor.spa_electrode_hours` |
| 9 | Calibration status | Humidity Sensor (repurposed) | `cal_status_t` ×100 | `sensor.spa_calibration_status` |
| 10–14 | Calibrate pH 7 / pH 4 / pH 10 / ORP / Clear | On/Off Plug-in Unit | momentary | `switch.spa_calibrate_*` (dashboard buttons) |
| 15 | SmarterSpa readout | Humidity Sensor (repurposed) | counted-flash value (0–999) | HA side pending: needs a re-interview after the firmware update |
| 16 | pH probe body temp | Temperature Sensor | °C ×100 (−273.15 = no sensor) | second DS18B20 strapped to the pH probe body where it leaves the tee (firmware 0.1.3; 0.1.2 failed, see data log). Matter entity `sensor.under_deck_spa_monitor_temperature_16` (hidden, raw) → `sensor.spa_ph_probe_body_temperature` (°F, empty with no sensor) |

The SmarterSpa booleans are derived in HA from the one state code (fewer endpoints; one source of truth).
Booleans use **Occupancy Sensor**, not Contact/BooleanState: in this esp-matter version BooleanState's
StateValue is managed internally and `attribute::update()` can't set it (MiniSplit, `matter_device.cpp`).

**pH/ORP have no Matter cluster**, so they reuse MiniSplit's proven pattern: a **repurposed Humidity
Sensor** endpoint per value, decoded by an HA template sensor. MiniSplit already does this for compressor
load, outage reason and Thread RSSI (`MiniSplit/src/matter_device.cpp`; templates in
`Wyse5070DebSetup/homeassistant-config/configuration.yaml`, e.g. `sensor.minisplit_thread_rssi`).
Rules MiniSplit learned the hard way:
- **Never repurpose a Temperature Sensor:** HA converts it °C→°F and corrupts the value. Humidity has no unit conversion.
- **`MeasuredValue` is unsigned (uint16):** negative values need an offset (hence ORP + 2000). HA divides by 100 itself.
- **Numeric template sensors render `none` for invalid, never the string `unknown`:** the string fails HA's
  numeric check, and MiniSplit's RSSI sensor stuck on "unknown" for days because of it.

**HA presentation (templates in the same `configuration.yaml`):**
- **pH** → template sensor with `device_class: ph` showing plain **pH 7.45**.
- **ORP** → hidden raw-mV template sensor (for history/graphs) plus a **Low / Good / High** chlorine
  label. Thresholds live in HA so they can be tuned without reflashing. Starting points: **Low < 650 mV,
  Good 650–800, High > 800**, tuned against test strips (see Phase 3, ORP label tuning).

### Hardware
- ESP32-C6 DevKitM-1, Thread **FTD/router** (mains powered, no sleepy features). Board MAC **58:8C:81:5D:89:1C**: the former `ThreadRouter` board, repurposed 2026-11-14 (`test_leds/flash.ps1` refuses any other board).
- pH/ORP Gravity boards through the Atlas analog isolators (GRV-ISO, now sold as SRV-ISO) → GPIO4/GPIO5 as **digital PWM inputs** (no ADC). Isolator outputs are **3.3 V max**, so they connect directly (no divider, no filter), as on the old ESP32 (GPIO34/35).
- DS18B20 (1-Wire) → GPIO7 (digital only; no ADC on GPIO7), 4.7 kΩ pull-up.
- SmarterSpa ribbon → 470k/470k resistor dividers (shared GND) → 4 GPIO inputs (LEDs only).
- Pump CT clamp (SCT-013-030) → GPIO6 (ADC1), AC-coupled around a 1.65 V bias.


### Pin assignment (ESP32-C6-DevKitM-1)
| Signal | GPIO | Notes |
|---|---|---|
| pH (Gravity via isolator, PWM, 3.3 V) | GPIO4 | digital input, high-pulse timing (MCPWM capture); direct, no divider/filter |
| ORP (Gravity via isolator, PWM, 3.3 V) | GPIO5 | digital input, high-pulse timing (MCPWM capture); direct, no divider/filter |
| Pump CT clamp, SCT-013-030 (30 A → 1 V RMS, burden built in) | GPIO6 | ADC1_CH6; CT **red** lead (extended by a **purple** wire) → GPIO6; CT **white** lead (extended by a **blue** wire) → 1.65 V bias midpoint (10k/10k + 10 µF), never GND; one conductor only; RMS over 200 ms |
| Spare analog | GPIO2, GPIO3 (C6 ADC is GPIO0–6 only; GPIO4/5 are used as digital) | ADC1_CH2/3 |
| DS18B20 data | GPIO7 | 1-Wire via RMT (`espressif/ds18b20`); 4.7 kΩ pull-up to 3.3 V. Up to two sensors in parallel: the water probe (address saved in NVS `ds18b20/water` the first time it's alone on the bus) and an optional pH-probe-body sensor (any other address) |
| SmarterSpa Yellow LED, manual's "green" (ribbon 7, **yellow** wire) | GPIO19 | 470k/470k divider, active-low, no pulls |
| SmarterSpa Blue LED (ribbon 6, **blue** wire) | GPIO20 | 470k/470k divider, active-low, no pulls |
| SmarterSpa Red LED (ribbon 5, **red** wire) | GPIO21 | 470k/470k divider, active-low, no pulls |
| SmarterSpa White LED (ribbon 1, **white** wire) | GPIO22 | 470k/470k divider, active-low, no pulls |
| Spare digital (Phase 8 BOOST drive) | GPIO23 | |
| SmarterSpa GND (**green** wire) | GND | common ground |

Harness (left→right): yellow, blue, red, white, green(GND). The ribbon→colour mapping above is correct; on the board the GPIO order is **reversed** from the original plan: yellow (green LED) → GPIO19, blue → GPIO20, red → GPIO21, white → GPIO22 (per the board wiring, 2026-11-14). **Confirmed 2026-11-15** with `test_leds` on this table: power-up W+B ×5, then lamp test white → red → blue → yellow (530 ms each), standby 10 ms blink on white every 10 s, then red steady (as seen by eye). Clean edges, no chatter.

Avoid: GPIO8 (strap + onboard RGB LED), GPIO9 (strap/BOOT button), GPIO15 (strap), GPIO12/13 (USB), GPIO16/17 (UART0 console).

---

## 3. Phases

Each phase ends with a testable exit criterion.

### Phase 0 — Hardware prep
- Build SmarterSpa interface: dividers on the 4 LED lines, common ground; verify LED-off lines read high at the GPIO with the divider attached. ✅ Done: 470k/470k on all 4 lines; levels and mapping verified with `test_leds` (see §1 measurements).
- Verify the isolator PWM on GPIO4/5: 3.3 V high level, ~80 µs period (the library treats an 80 µs high pulse as 100% = 2800 mV). A scope or the Phase 3 code's period log confirms it.
- Source DS18B20, pump CT clamp, enclosure.
- Rotate the Wi-Fi password exposed in the old sketch.
- **Exit:** parts on bench; pin assignment table committed to this file.

### Phase 1 — Skeleton + temperature
- Copy MiniSplit's ESP-IDF/esp-matter scaffolding (build/flash scripts, `partitions.csv`, `sdkconfig.defaults`, logging) into `SpaV2`.
- Strip BME280/Tuya code; add Temperature Sensor endpoint fed by DS18B20.
- Commission from wyse with `Wyse5070DebSetup/commission-thread-device.sh` (see `Wyse5070DebSetup/README.md`).
- **Exit:** commissioned on `WilkieMatterNet`; water temp visible in HA.

### Phase 2 — pH/ORP presentation check (short, the pattern is proven by MiniSplit)
- Add the pH + ORP repurposed Humidity Sensor endpoints publishing fake values (pH 7.45; ORP stepping
  600 → 700 → 850 mV).
- Add the HA templates: pH (`device_class: ph`), ORP raw mV (hidden), ORP Low/Good/High label.
- **Exit:** HA shows pH 7.45, and the ORP label steps Low → Good → High as the fake value crosses the thresholds.

### Phase 3 — Real pH & ORP
- **Use the existing Atlas Gravity libraries** (`atlas_gravity`: `ph_iso_grav`, `orp_iso_grav`, MIT, Atlas Scientific 2020;
  what the old sketch's `PS_Ph_Probe`/`PS_ORP_Probe` wrappers call; not vendored here, and copies are on GitHub, e.g.
  `abdisag1/atlas_gravity`). The **isolated** variants don't use the ADC. `read_voltage()` averages
  `pulseIn(pin, HIGH, 400)` over 3000 pulses and returns **mV = avg high time (µs) × 35**; if no pulses come
  (avg < 0.1 µs), the pin level decides: 80 µs if high, else 0. Everything else is the base classes, unchanged:
  - pH: `read_ph` is piecewise-linear through mid (pH 7) / low (pH 4) / high (pH 10) cal points in mV;
    cleared defaults mid 1500, low 2030, high 975.
  - ORP: `read_orp` = mV − 1500 − `cal_offset`; `cal(value)` sets `cal_offset = mV − (value + 1500)`.
- Port: vendor the library sources into a SpaV2 component and replace only the Arduino calls. `pulseIn` becomes
  MCPWM capture on GPIO4/5 (hardware edge timestamps; average the high-pulse width over 3000 pulses, ~0.25 s).
  Also log the period as a sanity check. `EEPROM` becomes NVS.
- Persist calibration in NVS (the libraries use Arduino EEPROM).

**Calibration plan.** The library math stays as is: pH calibration stores the probe's mV at pH 7 / 4 / 10,
and ORP calibration stores one offset against a reference solution.
- **Triggers:** HA buttons (momentary On/Off endpoints: *pH 7*, *pH 4*, *pH 10*, *ORP*, *Clear*). The
  serial console accepts the original commands as backup: `PHCAL,7|4|10|CLEAR`, `ORPCAL,<mV>|CLEAR`.
- **Procedure:** rinse the probe, put it in the solution, wait for it to settle, press the button.
  - **pH:** order **7 first, then 4, then 10** (mid point sets the centre; 4 and 10 set each slope).
    Two points (7 + 4) are enough for a spa (normal range 7.2–7.8); 10 is optional.
  - **ORP:** **optional**. It only corrects a fixed offset. If done: one point in a redox reference solution.
    The value comes from `ORP_CAL_REF_MV`, default **225 mV** (Atlas's ORP calibration solution);
    `ORPCAL,<mV>` on serial uses another value. ORP **cannot** be derived from pH (it depends mainly on
    free chlorine, plus pH, stabilizer/CYA and temperature), so there is no buffer-based shortcut.
  - **ORP label tuning (the step that matters):** the Low/Good/High boundaries are tuned in HA against test
    strips, which absorbs any probe offset plus this spa's stabilizer and pH:
    1. Run for 1–2 weeks. At each strip test, note free chlorine (ppm) next to the raw ORP mV in HA.
    2. Set **Good** to the ORP range where strips read in range (spa target ~1–3 ppm free chlorine);
       Low/High are below and above it.
    3. Re-check after big changes (stabilizer top-up, water change, probe replacement).
- **No calibration limits (decided 2026-11-15).** Stability and plausibility guards were built and then removed
  at the owner's call: the spa is electrically noisy and a rejected press was worse than an imperfect one. A press
  stores the 30 s mean as-is; only "no signal from the isolator" is refused. The serial log prints the 30 s mean,
  the drift over the window and the resulting slopes, so a bad point is visible and can be redone or cleared
  (`PHCAL,CLEAR` / the Clear button). Sanity reference: library defaults are 2030 / 1500 / 975 mV at
  pH 4 / 7 / 10 (≈175 board-mV per pH; the Gravity board amplifies the ~59 mV/pH glass electrode), and pH 4 must
  read above pH 7.
- **2026-11-15 first calibration:** ORP stored offset −356 mV (new probe read 1369 mV raw in 225 mV solution;
  steady). pH could not be calibrated: the pH channel swung 1435–2596 mV in buffer (pH 4 read *below* the pH 7
  point), so pH was cleared back to factory values pending the BNC-short test (probe vs board/isolator).
- **Feedback:** the *Calibration status* endpoint reports *Calibrating...* at each press, then OK / cleared /
  no signal (decoded by an HA template; the unused *unstable* / *out of range* codes stay reserved). Always
  changing state lets HA react to every press.
- **Cal mode bypasses pump gating:** while calibrating, the probe is in a cup, not the spa. A cal press
  enables live pH/ORP publishing for 10 min regardless of the Phase 4 pump gate.
- **Stored in NVS.** The board has no clock, so HA keeps the dates: an automation stamps
  `input_datetime.spa_last_ph_calibration` / `_orp_` when a press ends in OK.
- **Recommended interval:** pH monthly; ORP every 3 months, or whenever ORP drifts from what test strips suggest.
- **Exit:** matches calibration solutions within tolerance (pH ±0.1, ORP ±10 mV); cal survives reboot.

### Phase 4 — Pump detection & gating
- CT clamp → Pump Running (Occupancy Sensor) + Pump current (A).
- RMS of 1000 samples at 5 kHz (200 ms, 12 cycles), hysteresis `CT_ON_A` / `CT_OFF_A` in `firmware/src/spa_config.h`.
  Heater test 2026-11-14: noise floor **0.30–0.34 A** (10 mV RMS); fan ~0.4 A; heater low 7.4 A, high 11.0 A.
  The old 0.5 / 0.3 A thresholds sat in the noise (stuck ON after the load stopped).
  ~~Pump measured 2026-11-15: low 2.6 A, high 8.0 A~~ -- that clamp was on heater lead P4, not the pump.
  **Clamp on the pump's white common since 2026-11-22: low 3.0 A, high 9.4 A, noise ~0.15 A.** Thresholds
  **on > 1.5 A, off < 1.0 A**. HA's *Spa pump speed* template reads Off / Low / High (Low/High split at 6 A).
- Readings count as live after the pump has run ≥5 min (`binary_sensor.spa_readings_live`). Since firmware 0.1.1, pH/ORP are published every 10 s whether or not the pump runs; HA's main `sensor.spa_ph` / `sensor.spa_orp` follow them only while live and hold otherwise, and the hidden `sensor.spa_ph_all` / `sensor.spa_orp_all` keep every reading for analysis (pump-off stagnant water, the first 5 min of each run).
- **Exit:** pH/ORP update only during pump runs.

### Phase 5 — SmarterSpa decoder
- **Timer-sampled inputs, not edge interrupts:** read GPIO19–22 every 1 ms with a short majority/
  debounce filter (e.g. 3–5 consistent samples). Catches the ~10 ms standby blink; ignores power-up
  chatter, which overflowed a 512-entry interrupt queue in `test_leds` (27k events dropped).
- State machine: standby / generating-OK / generating-low / generating-high / salt-shutdown / fault.
  - Solid state accepted only after ~5 s steady.
  - Ignore while WHITE solid (menu modes) and for 5 s after it ends. (Button lines aren't wired, so no
    button-change rule; counted-flash readouts and boost flashes never hold 5 s, so they're ignored anyway.)
  - Fault = no standby blink for >15 s while not generating, **or all four lines "lit" for >15 s**: with the
    SmarterSpa unpowered every line sits at 0 V, which reads as all LEDs on (seen in `test_leds`).
  - Implemented in `firmware/src/spa_leds.c`; also keeps a lifetime electrode-hours counter in NVS (Phase 7 item).
- Expose one SmarterSpa state code (endpoint 7); HA derives the booleans (see the endpoint map).
- **Exit:** boost cycle and power cycle produce correct states; button presses at the unit cause no false states.

### Phase 6 — Home Assistant side
- Package `Wyse5070DebSetup/homeassistant-config/packages/spa.yaml` (templates, threshold helpers,
  `history_stats` generating + pump runtime 24 h, calibration date stamps, alerts), deployed by that folder's
  `deploy.sh`. Entity renames and the dashboard: `SpaV2/homeassistant/` (steps in its README).
- Alerts (persistent notifications): salt shutdown (5 min), fault / no power (10 min), salt low (30 min),
  pH outside the helper range for 30 min while live, chlorine label **Low** for 1 h while live.
  **Superseded 2026-12-11 (owner):** green / yellow / red tiers. Green = ideal (the aim band), yellow =
  not ideal but not urgent (weekly health email only), red = urgent: one phone + persistent alert per
  episode, re-armed after 6 h out of red. Red: pH < 7.0 / > 8.4 for 30 min, ORP < 600 mV for 3 h,
  ORP > 850 mV for 3 h (not within 24 h of a logged Boost / MPS), salt shutdown, fault / no power. Salt low is yellow (email only). Red values are general
  spa-chemistry guesses, not tuned here. Details: packages/spa.yaml, history/alert-tiers-2026-12-11.md.
- **Spa** sidebar dashboard (`/spa-dashboard`, from `spa_dashboard.yaml`): tiles, pH gauge, 24 h graphs, details,
  calibration buttons and threshold helpers. (Now `homeassistant-config/dashboards/spa.yaml`, with tabs since
  2026-12-11: Spa, Settings, Calibration, Device.)
- **Exit:** alerts fire on test values.

### Phase 7 — Hardening & install
- Task watchdog, esp-matter OTA, behavior on Thread loss.
- NVS lifetime electrode-hours counter (wear tracking vs. 7–10k h life).
- Install, in-situ calibration, 1–2 week soak.
- **Exit:** two weeks stable with no manual intervention.

### Phase 8 (optional) — Active control
- Drive buttons via high-side switches (P-FET/PNP from 5 V, or opto across contacts): DOWN during a cycle → decode flash count → electrode current (real salt proxy).
- BOOST from HA.

## 4. Data log (read before judging pH/ORP trends)

All times PST. Values before each change aren't comparable with values after it.

| When | Change | Effect on history |
|---|---|---|
| 2026-11-16 ~8:45 pm | Drained and refilled with fresh (unchlorinated) water; salt added that night | Water chemistry reset |
| 2026-11-16 8:52 pm | HA pH offset +3.9 set to 0 | `sensor.spa_ph` stops being raw + 3.9 |
| 2026-11-17 ~7:55 am | **pH and ORP isolator wires swapped at GPIO4/GPIO5** (they had been reversed since install). Readings resumed 7:55:56 | Before: "pH" was really the ORP probe and "ORP" the pH probe. Firmware ORP cal (offset −357 mV) was taken on the pH probe and is still stored |
| 2026-11-17 8:04:30 am | HA offsets set to match a strip: pH −0.6 (strip ~7.1 vs 7.72), ORP +265 mV (usual strip sanitizer level → mid "Good", 725). ORP "low" threshold reset 895 → 650 | pH/ORP/chlorine history before 8:04:31 am was deleted from HA (2026-11-17); HA trends start here |
| 2026-11-19 ~8:40–11 pm | **Leak; pump stopped; partial refill with cold water.** Last normal pump run 7:56–8:37 pm at ~101 °F; by the next pump run (11:13 pm) the water was ~88–90 °F | Temperature drop is the cold top-up, not a heater fault. Salt, pH and sanitizer diluted |
| 2026-11-19 11:13 pm – 11-20 1:28 am | Pump short-cycled (on 20 s–5 min every ~15 min, ~7.9 A), then stopped; panel showed FLO (low flow) | No pH/ORP readings after 11:52 pm (gated on pump) |
| 2026-11-20 ~3:35 pm | **pH/ORP pulse-timing fix flashed** (committed as 3a3390e; the board reports `0.1.0+0e09b37-dirty`). The old firmware timed the wrong half of the PWM pulse, so readings were mirrored (real ≈ 2831 − old board mV) | **pH/ORP history before this is invalid** |
| 2026-11-20 3:39 pm | pH buffer calibration (7 / 4); HA pH offset back to 0 by 11-22 | pH trusted from here |
| 2026-11-22 ~2:30 pm | **Pump CT moved** off heater lead P4 (its "pump" current was the heater, ~7.8 A) onto the pump's white common: low 3.0 A, high 9.4 A, noise ~0.15 A. HA Low/High split 9 A → 6 A | Pump running/current history before this is the heater, not the pump |
| 2026-11-22 ~2:30–3:05 pm | ORP chain tested: BNC shorted = 1468 board mV; pH probe on the ORP board read −80 mV vs −83 expected; old ORP probe +~500 mV in bleach. **ORP calibrated in 225 mV** at 3:03:55 pm with the old probe; HA ORP offset 265 → 0 at 2:58 pm. Swapping probes, a probe in air reads strongly negative (−615 mV) | ORP trusted from here. The earlier ~0 mV ORP was not the board, isolator or firmware |
| 2026-11-22 3:10 – 6:50 pm | SmarterSpa boost (generated 3 h 40 min) | Strip TBr 0–1 → 2–3; ORP climbed slowly overnight (~220 → 720 mV), partly probe settling |
| 2026-11-22 ~4:45 pm | pH down added: pH 8.0 → 6.56 (first reading after mixing), then rose ~0.4/day by aeration (7.43 on 11-23 5 pm, 7.9 on 11-25) | Alkalinity ~120 → ~80–100 |
| 2026-11-25 9:50–9:55 am | **SmarterSpa zero point 15 → 35.** At near-zero chlorine (strip TBr 0–1, ORP ~693 mV, pH 7.9) DOWN in standby read **30**, above the factory 15, so the unit never started a cycle on its own. It started generating at 9:55 am. During the cycle DOWN read **136 (1.36 A, salt OK/low end)**; Boost+Down read **39% electrode life used**. The new SS-Electrode (arrived 11-24) was not installed, kept as a spare | The old electrode is fine; the zero point was the fault. Retune ±few counts from strips over the next days |
| 2026-11-25 ~9:30–10:50 am | **Soak** (one person, during the zero-point work) | ORP 691 → 568 in the first 78 min, 445 by 1 pm despite the 2 h cycle (9:55–11:54 am); bather load with chlorine starting near zero |
| 2026-11-25 1:55 pm | **SmarterSpa power level 3 → 4** (3 h cycles; manual chart says L4 for 200–300 gal, tub is 250 gal), then Boost 1:55–4:55 pm (exactly 3 h, confirms L4). Zero point rechecked: 35 | ORP 445 → 583 by the end of the boost; probe response OK |
| 2026-11-25 8:29 pm | pH down (logged in HA) | pH 7.93 → ~7.0 (overshot again), back to 7.31 by 11-26 4:30 am. Use about half that dose next time |
| 2026-11-26 2:47–5:46 am | First automatic 3 h cycle (no button press) | Zero point 35 works; ORP 759 at 1 am, 710 at 4:30 am |
| 2026-11-26 ~7:15 am | **Strip test** (logged in HA 7:25 am): FC ~3 ppm, pH ~7.2–7.5, TA ~80–120, TH ~150–250, phosphate ~300–500 ppb. Then **boric acid**, **calcium hardness increaser** and **phosphate remover** added | SpaV2 at the time: pH 7.31, ORP 710 (last run). Expect haze from the phosphate remover; rinse the filter ~11-28/29 |
| 2026-11-26 ~7:20–8:35 am | **Soak, two people** (jets on 7:20 am, out ~8:35 am). Chlorinator stayed in Standby throughout | ORP 675 → 612, pH 7.70 → 7.52 (additions still mixing), water ~101 → 100.4 °F. Much smaller ORP drop than 11-25 because FC started at ~3 ppm |
| 2026-11-26 10:51 am – 1:50 pm, 4:51–7:51 pm, 11:58 pm – 11-27 2:58 am | Three 3 h cycles after the two-person soak (first presumably Boost, the others automatic; the 4:51 pm one started the moment the 3 h rest ended) | ORP stayed ~550 all afternoon (soak demand + modest output, current 136), then climbed 558 → 638 → 653 → 676 by 11-27 8:30 am. pH held 7.6–7.7 for 30 h after the borates (previously +0.4/day) |
| 2026-11-27 ~2:15 pm | **Strip test** (logged in HA 2:17 pm): TBr ~4–5 (≈ 2 ppm FC), pH ~7.5–7.8, TA ~80–120, CH ~150–250. SpaV2 live: pH 7.76, ORP 614 | 614 was the old probe at the start of a run (previous run ended 690; 750 by 3:26 pm after a high-flow run), so pair ~2 ppm with ORP ~690–750, not 614. Compare 11-26: ~3 ppm, pH 7.31, ORP 710 |
| 2026-11-27 ~2:20–3:00 pm | **Soak, two people** (Soak button not tapped). Chlorinator in Standby throughout (an automatic 3 h cycle ran 10:37 am – 1:36 pm) | pH 7.76 → 7.68, water 100.4 °F. ORP read 615 → 607, but 615 (2:15 pm) was taken **before** the soak, at the start of the run, while the old probe was still settling (the previous run ended at 690). Pump on high with air 3:02–3:10 pm; ORP jumped 609 → 708 at 3:10 and reached 750 by 3:26 pm. So the water was ~700+ throughout and the soak's effect is not measurable; the 606/607 points are the slow probe, not the water |
| 2026-11-27 ~3:30 pm | **Strip test** after the soak + 8 min high-speed air run (logged in HA): TBr ~2 (≈ 1 ppm FC, down from ~2 ppm at 2:15 pm), pH ~7.3–7.5 (probe 7.75), TA ~80–120, CH ~150–250. Chlorinator last ran 10:37 am – 1:36 pm | **Strip and ORP disagree:** FC fell while ORP rose 690 → 753. Likely the air run (dissolved oxygen / bubbles at the probe) inflating ORP; see whether later end-of-run values fall back |
| 2026-11-27 ~3:34 pm | **Calcium hardness increaser added** (logged in HA, Calcium button) | CH strip ~150–250 before (target 250–450); recheck on the next strip |
| 2026-11-27 8:05 pm – 11-28 7:15 am | **pH start-of-run jump is the probe, not the water.** Every run starts high and drifts down 30–45 min (8:05 pm 7.81→7.75; 9:32 pm 7.78→7.74; 11:00 pm 7.77→7.75; 2:36 am 7.85→7.78; 6:24 am 7.87→7.78) | Jump size tracks idle time: +0.03 after ~35 min off, +0.09–0.10 after ~3 h off, when the plumbing water cooled to 84–88 °F (DS18B20 recovers in ~2 min, the pH glass takes 30–45). No chlorinator or air during these runs. Use end-of-run pH: 7.69 → 7.75 → 7.74 → 7.75 → 7.78 → 7.78, a slow rise of ~0.1/day |
| 2026-11-29 8:44 am | **Firmware 0.1.1 flashed**: pH/ORP now sent every 10 s pump on or off (`sensor.spa_ph_all` / `sensor.spa_orp_all`). First full cycle: pump off 8:11 → pH climbed 7.82 → 7.88 by 8:53 then flat at 7.88–7.89 to 9:27 while the pipe cooled to 86 °F; pump on 9:27 (temp 88 → 100 °F in ~70 s), live 9:32 at 7.84, still sliding at 7.79–7.80 at 9:58 | Start-of-run pH jump is a reading artifact (fresh tub water within a minute, pH takes 30+ min). Temperature vs flow not yet separated. **Graph goal (owner):** graphs show real data incl. soak/addition movement and filter out points that aren't real. A settled-only rule (graph points only after readings live 30 min) was drafted 2026-11-29 and held back until there's enough full data to pick the settle time |
| 2026-11-29 ~10:30 am | **pH drift analysis, 31 runs 11-25 → 11-29** (DS18B20 is in its own tee right beside the pH/ORP tees, probe tips in the main pipe; outdoor temp from NWS Boeing Field + Paine Field, the HA outdoor sensor is offline) | Water at the probes is fresh within ~70 s of pump start, so the drift is inside the probe. pH falls 0.1–0.16 from pump start and keeps sliding ~1.5–2 h (11-28: 7.87 at 6:24 → 7.79 at the 7:21 stop → 10 min off → 7.71 flat from 8:15), so end-of-run values of 45–60 min runs are still ~0.05–0.08 high. Pump off: rises ~0.1 in ~40 min, then flat. Fast rise / slow fall and the 2 h tail fit a flow/reference-junction effect better than probe temperature. Jump vs outdoor temp: ~0.04 at 55–59 °F, 0.04–0.06 at 42–46 °F, too narrow a range to call. Chlorinator cycles run on their own schedule (often with the pump off); no pH step at 9:48 Standby |
| 2026-11-30 ~9 am | **pH vs pipe temperature, 15 pump-off periods 11-29 8:45 am → 11-30 7:53 am** (full 10 s data, firmware 0.1.1) | Pump off: the reading climbs in step with the pipe cooling, ~+0.10 for 102 → 86 °F (~0.011 pH/°C), every period, and flattens when the temperature flattens. Pump on: water back to 100 °F in ~2 min, but pH drops only ~0.03 in that time and the rest over 60+ min (no run was long enough to see where it settles). ~~So the reading follows the probe's temperature with a lag of an hour or more, not the water.~~ **Corrected 12-06:** the hour lag was eyeballed from the slow tail, not fitted, and it was wrong: a lag model fitted to this same data (11-29 9 am → 11-30 8 am) fits best at ~10 min (R² 0.93, −0.0063 pH/°F, plus +0.06/day trend); a 60 min lag fits worse (R² 0.70). See the 12-06 row. This corrects the 11-29 "flow/junction" reading: the asymmetry is just the temperature changing slowly when the pump stops and fast when it starts. ATC (Nernst slope) can't explain it: at pH ~7.8 it is ~0.003 pH/°C and in the opposite direction. Either the cooled pipe water's real pH rises (carbonate/borate water is ~−0.01 pH/°C) and the probe lags it, or the electrode's reference shifts with temperature; both mean pump-off and early-run readings aren't the tub's pH. The probe-body DS18B20 (0.1.2) will show whether the body's warming matches the hour-long tail (12-06: it doesn't; see that row) |
| 2026-12-01 8:01 pm – 9:05 pm | **0.1.2 flashed and failed; 0.1.3 fixed it.** 0.1.2's new endpoint 16 made 17 endpoints with `CONFIG_ESP_MATTER_MAX_DYNAMIC_ENDPOINT_COUNT=16`; boot log: "Matter failed to start; sensors still run". The spa was out of HA ~8:02 – 9:05 pm. The 0.1.1 image had been overwritten, so no quick rollback (a 0.1.1 rebuild was 2,008 steps). 0.1.3 = cap 20; flashed 9:02 pm, back in HA 9:05 pm, endpoint 16 added. Since then `flash.ps1` archives every image (`-Rollback`, tools/ESP_BUILDS.md). Water DS18B20 saved as the water probe (933C01B607CC7F28) | No pH/ORP data 8:02 – 9:05 pm. Probe-body sensor not fitted yet (reads empty) |
| 2026-12-01 ~9:10 pm | **SmarterSpa power level 4 → 3** (2 h cycles; zero point unchanged at 35). Cycles had been starting almost as soon as each 3 h rest ended, with ORP 700–790 mV | Chlorinator in Standby; ORP 781, pH 7.86. Watch whether ORP holds with ~1/3 less output |
| 2026-12-01 9:10 pm | **SmarterSpa readouts** (decoded by SpaV2, `sensor.smarterspa_readout`): 1 at 9:09:28 (likely the power-change DOWN), 43 at 9:10:06, **48 at 9:11:37 (owner pressed DOWN in standby)**; **zero point read back as 35 at 9:18:22 pm** (hold UP) | ORP 781 at the time (label Good). 43 is near the low end (11-25, old electrode: 110 at ~1.3 ppm, 30 at ~0), so the wand and ORP disagree; strip test to decide. Second DS18B20 not fitted yet |
| 2026-12-01 ~9:15 pm | **Strip test** (photo): TBr ~10 (purple, between 5 and 20 → ≈ 4+ ppm FC), pH ~7.8–8.4, TA ~120–180, CH not readable in the light | SpaV2: pH 7.86–7.96, ORP 781. **The wand's 43 is wrong for this much chlorine** (11-25: 30 at ~0 ppm): its sensor reads near the zero point even at ~4 ppm, so it keeps starting cycles. Chlorine is high, not low; L3 was the right move. Tune power level by strip ±1/day (L2 next if still high) rather than lowering the zero point, which could stop it starting when chlorine really runs out |
| 2026-12-05 10:13 am | **Soak** (Soak button tapped 10:13 am; pump ran 9:25–11:55 am, longer than the usual run). Chlorinator in Standby (no generating cycle since 12-01 9:07 pm) | Settled ORP ~765 → 758 by the end of that run and 737–740 in the 1:55–2:30 pm run: about −25 mV, and it lasted into the next run. Small, like 11-26, because FC was high (~4 ppm on 12-01). No pH change visible beyond the usual start-of-run drift |
| 2026-12-05 3:15–3:49 pm | **SpaV2 offline 34 min**, almost certainly while the probe-body DS18B20 was being fitted (`sensor.spa_ph_probe_body_temperature` reports from 3:49 pm), then more short drops at 5:07, 5:24 and 5:35 pm | Back at 3:49 with water 96.8 °F (was 100.4 at 3:10, pump on), pH 8.32 and ORP 476. ORP then climbed 476 → 700 by 4:42 → 724 by 7:11 pm and pH fell 8.32 → 7.81 by 4:58 pm with the chlorinator in Standby, so that was the probes recovering, not the water |
| 2026-11-29 → 12-05 | **pH trend** (median of the last 10 min of runs over 50 min) | 7.80 (11-30) → 7.83 (12-01) → 7.88 (12-02) → 7.91 (12-03) → 7.93 (12-04) → 7.95 (12-05 2:40 am): about +0.03/day, against +0.4/day before the borates. Probably still CO2 outgassing (strip TA 120–180 on 12-01); the chlorinator did not run 12-02 → 12-05, so it is not the cause this week |
| 2026-12-06 ~8 am | **pH vs probe-body and pipe temperature, 12-05 5:55 pm → 12-06 7:39 am** (825 min, 1-min grid; fitted models, first 2 h after the fitting skipped) | Probe body sits 75–91 °F, far below the water, and warmed to 86–89 °F after ~1 am while the water cycled as usual. pH vs body temperature alone: R² 0.20; adding it to pipe temperature changes nothing (R² 0.959 → 0.963), so **the electrode body's temperature is not the cause**. Pipe water temperature lagged ~5 min fits the cycling: −0.0041 pH/°F, R² 0.96, rms 0.008, but only with a steady +0.19/day rise on top (+0.10 overnight), ~6× the ~0.03/day settled trend. Same model on 11-29/30: ~10 min, −0.0063 pH/°F, +0.06/day. Slope and trend changed since then, possibly because the fitting disturbed the probe (it read 8.32 at 3:49 pm); guess, not confirmed. Still confounded: pump state and temperature always change together, so cause isn't proven (cup test or pump-on cooling would separate them). Compensation candidate once 2–3 undisturbed days show a stable slope: pH + k × (5–10 min lagged water °F − 101), k ≈ 0.004–0.006 |
| 2026-12-06 | **Why pH rises: CO2 loss model and plan** (see §5) | One CO2-loss rate constant (k ≈ 0.22–0.23 at TA 100) fits 11-22 → 12-05 in three separate stretches; chlorinator effect not measurable; resting level ~8.4. Open: 11-27 air-run jump, daily late-morning dip, fast recovery after the 12-05 soak, TA only measured by strip |
| 2026-12-09 ~9:45 am | **Drop tests (Taylor kit, guide #2004B), measured:** total bromine 15 drops × 0.5 ppm (25 mL) = **7.5 ppm** (≈ 3.3 ppm total chlorine, ÷ 2.25; this kit cannot split free from combined); **TA 8 drops × 10 = 80 ppm** (±10, one drop; includes borate and any CYA); **calcium hardness 7 drops × 10 = 70 ppm** | SpaV2 at the time: pH 8.00–8.05, ORP 716–718 mV (pump on from 9:29 am, so ~15 min into the run), water 100.8 °F. Chlorine/ORP pairs so far: ~3 ppm ↔ 710 (11-26, pH 7.3), ~2 ppm ↔ 690–750 (11-27), ~4+ ppm ↔ 781 (12-01, strip), ~3.3 ppm total ↔ ~717 (12-09, pH 8.0). pH not drop-tested; borate product/amount still unknown. Model refit at TA 80 (fitted, from existing run data): k 0.27–0.29, ~13–15 ppm boron, resting pH ~8.33. Calcite saturation index (calculated, Plummer–Busenberg Ksp, Davies I = 0.04, no ion pairing so slightly high): −0.43 at pH 7.6, −0.24 at 7.8, −0.05 at 8.0, +0.12 at 8.2 (TA 80, CH 70). The 11-26 strip TH 150–250 read total hardness and is superseded |
| 2026-12-09 ~10:30 am | **pH temperature compensation fitted and added to HA (`sensor.spa_ph_all`, so `spa_ph` and per-run follow)** | Fitted 12-06 8 am → 12-09 10 am PST (4,121 usable min; chlorinator cycle +60 min and 30 min after dropouts excluded): pH vs pipe water temperature, best lag 2 min (R² 0.73; 0 min 0.71, 10 min 0.67, 30 min 0.44), **−0.0039 pH/°F**, per day −0.0036/−0.0039/−0.0043/−0.0032 (last day partial). A pump on/off term adds nothing (R² 0.727 → 0.728), so the swing tracks temperature, not pump state. Correction pH + 0.0039 × (°F − 101), no lag: mean deviation from the 3 h median 0.015 → 0.007, 95th percentile 0.040 → 0.019 (fitted). This supersedes the 11-29/30 −0.0063 (before the probe-body fitting). Cause still not proven (real pH of cooled water vs electrode). Raw stays in `sensor.spa_ph_raw` |
| 2026-12-09 ~10:25 am | **Compensation switched to the 5-min average temperature; dashboard pH now continuous** (`sensor.spa_ph_5_min`: 5-min time-weighted mean of the compensated `spa_ph_all`, pump on or off; ORP graphs stay per run) | What's left after compensation (fitted): lagged temperature explains 25%, probe-body temperature 2% (it is not the cause), pump state 0–4%, all together 42%; the rest is ±0.008 noise (0.01 reading steps ≈ ±0.003). The instant-temperature version read +0.010 high in the first 15 min of runs; the 5-min average cuts that to +0.002 (std 0.0094 → 0.0085). Live from 10:23 am |
| 2026-12-09 ~11 am | **ORP temperature compensation and continuous ORP graph** (`sensor.spa_orp_all` + 0.65 × (5-min °F − 101); dashboard ORP = `sensor.spa_orp_5_min`) | Fitted 12-06 → 12-09 with 6 h baselines (chlorinator cycles +60 min and dropouts excluded): pump off, ORP rises +2 to +16 mV over 80–90 min as the pipe cools ~98 → 84 °F (one +52 mV outlier 12-07 00:54 UTC, during SpaV2 dropouts). Pipe temperature −0.65 mV/°F (per day −0.51 to −0.76); instant and 5-min mean fit the same, 20–30 min means worse; probe-body temperature alone explains nothing (R² 0.003); pump on/off term adds nothing. Temperature explains only ~18% of within-6 h variation; the rest is slower drift within and between runs, which flips sign day to day (12-06/07 runs climb ~10–17 mV after the start, 12-08 runs fall ~5–15 mV) and isn't corrected. Swing around the 3 h median: std 5.7 → 4.5 mV, 95th pct 7.7 → 4.6 mV (fitted). Cause not proven |
| 2026-12-09 ~11:15 am | **Main `sensor.spa_ph` / `sensor.spa_orp` made continuous** (were pump-running only, held between runs): now the 5-min averages of the compensated readings, pump on or off. Affects the home dashboard pH, the Chlorine label, and the pH / chlorine-low alerts, which also lost their pump-running condition | The old condition skipped any pH crossing whose 30 min ended while the pump was idle. Per-run sensors (`*_per_run`) still record but are on no dashboard |
| 2026-12-09 ~noon | **Drop-test pH (Taylor, phenol red, 44 mL):** sample above the chart's 8.0 (deeper magenta than 8.0; eyeballed from photos). **Acid demand: 5 drops R-0005 → about 7.4–7.6** (coral, eyeballed) | Probe ~11:45 am–12:05 pm (pump off, then on at 12:00): compensated 7.97–8.01, actual 8.01–8.04. **Calculated (model, closed sample, TA 80):** the same water reads ~+0.10 higher at 77 °F than at 102 °F (+0.06 at 86 °F), so a probe 8.0 at tub temperature should read ~8.06–8.10 in a cooled tube, consistent with 'above 8.0'; not proof the probe is right. Back-calculating the start pH from the 5 drops needs R-0005's strength: my assumed ~0.1 meq/L per drop gave 8.3–8.9 (above the water's resting level, so the assumption is wrong); the model needs ~0.02 meq/L per drop for an ~8.0 start. Get the strength from the kit guide's acid demand table. **Corrected same day:** the 0.02 figure assumed the fitted ~13 ppm boron; with the kit's real strength (next row) the start pH depends mostly on the borate level |
| 2026-12-09 ~12:30 pm | **Acid demand reagent strength from the kit guide** (Taylor K-2106, 2000-series comparator, R-0005; guide Table E, muriatic 31.45 %: 1 drop = 14.3 mL per 2,000 L) | **Calculated:** 31.45 % HCl ≈ 10.0 M, so 1 drop = 0.0715 meq/L (3.6 ppm TA); 5 drops = 0.36 meq/L (18 ppm TA). Start pH that 5 drops bring to 7.4–7.6 (model, closed sample, TA 80, ~80 °F in the tube): boron 13 ppm → 8.57–8.65; 30 → 8.25–8.33; 50 → 8.07–8.16; 80 → 7.93–8.03. The probe's ~8.0 at tub temperature (≈ 8.06–8.10 cooled) fits **only with ~50–80 ppm boron**; at the fitted 13–30 ppm the probe would be reading 0.2–0.5 low. **A borate test decides which.** Dose from the table (stoichiometric, independent of borate): 5 drops in 250 gal ≈ 1.14 fl oz (34 mL) 31.45 % muriatic for ~7.5, lowering TA ~18 ppm |
| 2026-12-09 ~1 pm | **Borate product and amount** (owner): about 1 cup of ProTeam Gentle Spa (78 % boric acid, 22 % sodium tetraborate pentahydrate), presumably the 11-26 'boric acid' addition | **Calculated:** 0.169 g boron per g of product. 1 cup weighs ~150–230 g (guess: bulk density not measured) → **~27–41 ppm boron, ~36 at 200 g** in 250 gal, less any dilution since. The borax part adds ~12–18 ppm TA of base. With ~36 ppm boron, the 5-drop acid demand puts the tube start at 8.18–8.27 (~80 °F), **≈ 8.1–8.2 at tub temperature**; the probe read ~8.0, so it is **probably 0.1–0.2 low** (stacked uncertainties: cup weight, eyeballed end colour, tube temperature). The model's fitted 13–15 ppm boron is below this; refit with boron fixed near 36 |
| 2026-12-09 ~1:30 pm | **Owner: the cup was the 11-26 addition; no water change or additions since. No borate test strip.** Model refit of the 11-26 → 12-05 run-end data with boron fixed (TA 80) | **Fitted:** the drift data can't pin boron or a probe offset: rms 0.0197 (13 ppm) / 0.0202 (27) / 0.0208 (36) / 0.0212 (41) with no offset, and 0.0195–0.0197 with a free offset. At 36 ppm the free offset comes out −0.15 (probe reading *high*), the opposite of the acid-demand estimate (probe 0.1–0.2 *low*); both rest on weak evidence, so neither decides. Note: the borax part means TA before 11-26 was ~16 ppm lower (~64), which the pre-borate stretches (A, B) didn't assume. **Deciding test without strips:** read the probe in pH 7 and pH 10 buffer (read only, no calibration press); also weigh a level cup of the product to firm up boron |
| 2026-12-09 12:24 pm | **pH down: 8.5 g HTH pH Down (92 % sodium bisulfate), weighed** (about ⅓ tablespoon; logged with the pH down button), pump running since 12:00 | **Measured:** probe 5-min average 7.98–8.01 before (12:05–12:24 pm), **7.87–7.89 from 12:28 to 1:02 pm** (settled within minutes): drop **~0.115**. **Calculated:** 8.5 g = 3.4 ppm TA of acid (TA ~80 → ~77). Model drop from 8.0 at TA 80: 0.26 (13 ppm boron), 0.19 (20), 0.15 (27), **0.115 (36)**, 0.10 (41), 0.085 (50). **So boron ≈ 36–41 ppm**, matching the 1 cup of Gentle Spa (~36 ppm) and ruling out the model's fitted 13–15 ppm. **Superseded 12-09 evening:** that used the old (0.25 low) probe scale; on the corrected scale, where borate buffers more, the three weighed acid additions fit **~20 ppm boron** (see §5 refit). The drop doesn't depend on the probe's calibration offset. With ~36 ppm boron the 12-09 acid demand implies the probe reads ~0.1–0.2 low; the drift-model fit preferred the opposite (weak); buffer check still to do |
| 2026-12-09 ~6:40 pm | **Second drop-test pH (Taylor, phenol red), owner's photos:** sample again deeper magenta than the chart's 8.0 in every square (eyeballed from two photos; above 8.0, off the scale, so it can't say how far) | Probe at the time: compensated 5-min 7.89–7.90 all hour (pump off 6:00–6:38 pm, pipe cooled to ~93 °F; uncompensated 7.90–7.93), pump on 6:38. **Calculated:** a closed sample cooled from ~101 °F reads ~+0.06–0.10 higher (12-09 noon row), so the probe's 7.89 would read ~7.95–8.0 in the tube: at the 8.0 square, not clearly past it. The noon test was also above 8.0, and the 12:24 pH down lowered the probe 0.115 since; still above 8.0 after that points the same way as the acid-demand estimate (probe ~0.1–0.2 low), but both readings are off the scale, so it is weak evidence. Halogen bleaching/purpling of phenol red needs ~10+ ppm; total bromine was 7.5 ppm (≈3.3 ppm chlorine), so probably not the cause (general figure, not measured). An acid-demand count on this sample, or the pH 7/10 buffer read-check, would put a number on it |
| 2026-12-09 ~6:44 pm | **pH down: 7 g HTH pH Down (92 % sodium bisulfate)** (owner; logged with the pH down button 6:45 pm), pump on since 6:38 pm, water 101.3 °F | **Measured:** probe 7.89 at 6:45 → 7.83 (6:47) → **7.77–7.78 from 6:49 to 6:53 pm** (settled within ~4 min): drop **~0.12**. **Calculated:** 7 g = 2.8 ppm TA of acid (TA ~77 → ~74). Scaling the 12:24 pm addition (8.5 g → 0.115) predicted ~0.095; the larger drop per gram fits borate buffering less as pH falls below ~7.9 (eyeballed against the model, not refitted) |
| 2026-12-09 ~7:03 pm | **Third drop-test pH (phenol red), ~20 min after the 7 g pH down, owner's photos:** sample now about the 8.0 square, perhaps a touch above, and clearly deeper than 7.8 (eyeballed from two photos under different light; less purple than at 6:40 pm) | Probe 7.76–7.77 (pump on, 101.3 °F). **Calculated:** cooled-sample shift +0.06–0.10 puts the probe's value at ~7.82–7.87 in the tube, vs ~8.0 seen: **probe ~0.1–0.2 low**, the first on-scale drop reading to say so, matching the noon acid-demand estimate (still an eyeballed colour, ±0.1). The buffer read-check (pH 7 / 10) would confirm before changing the offset |
| 2026-12-09 ~7:10 pm | **Test strip (4-way TBr/Alk/pH/CH), owner's photos, eyeballed:** pH pad coral, between the 7.2 and 7.8 squares and nearer 7.8 (clearly not 8.4); Alk green ≈ 80; TBr lilac ≈ 3–5; CH blue ≈ 100–250 | Probe 7.76–7.77. **The strip agrees with the probe, not with the phenol-red ~8.0**, but its pH steps are 0.6 apart, so it can't resolve a 0.1–0.2 offset either way. Owner asked to adjust the probe if the strip agreed; it doesn't support a change, so `input_number.spa_ph_offset` stays 0 (note: the drop tests implied the probe reads *low*, i.e. a + offset, not a − one). Alk ≈ 80 matches the 12-09 titration. Buffer read-check (pH 7 / 10) remains the deciding test |
| 2026-12-09 7:16–7:46 pm | **Buffer check, then 3-point pH calibration (owner), raw probe readings measured:** before calibrating, pH 7 buffer read **6.76–6.79** (settled 2 min; buffer ≈ 7.02 at room temperature, so **−0.25**). Pressed pH 7 → OK 7:21:33 (reads 7.00). pH 10 buffer then read **9.73–9.75** (≈ 10.05 real: the never-calibrated base side read ~0.3 low; the 11-20 cal was 7/4 only, so readings above 7 used the factory pH 10 point. **Corrected same evening:** with 7 also 0.25 low, the slope error is only ~2 % (3.03 / 2.97), not the ~10 % first written: it was mostly an offset) → pressed pH 10, OK 7:28:17 (reads 10.00). pH 4 read **3.81** → pressed pH 4, OK ~7:32 (reads 4.00). **Re-check in pH 7: 7.07–7.08** (~+0.05, probe ~11 °F cooler than at the press; within the ±0.1 exit tolerance, accepted). HA offset stays 0 | Back in the spa 7:38 pm (pump on, 100.4 °F): **8.00–8.02 by 7:40**, was 7.76 before (+0.25). **So all pH before 7:21 pm 12-09 reads ~0.25 low (more at higher pH), back at least to the drop tests; the 7 pm phenol-red ~8.0 was right and the strip (~7.8) and the earlier probe were low.** Today's pH-down drops (0.115, 0.13) were measured on the old scale: ~2 % larger on the new one (first written as ~10 %, wrong, see the slope correction). The temperature compensation (−0.0039 pH/°F) was fitted on the old slope; ~2 % low now, negligible. Model fits that used probe pH need the +0.25 (and slope) shift |
| 2026-12-09 ~7:48 pm | **pH down: 10.6 g HTH pH Down (92 % sodium bisulfate)** (owner; logged with the pH down button 7:48 pm), pump on, first addition on the new calibration | **Measured:** probe 8.00–8.02 before; dipped to 7.56 at 7:48:42 (acid passing the probe), then **7.75–7.76 from 7:49:42 to 7:53**: drop **~0.25**. **Calculated:** 10.6 g = 4.2 ppm TA of acid (TA ~74 → ~70). Back inside the 7.5–7.8 range |
| 2026-12-09 8 pm → 12-11 6 am | **Trend after the calibration and the 10.6 g dose** (run ends, HA `sensor.spa_ph_per_run` / `spa_orp_per_run`) | **Measured:** pH 7.77 → 7.84 (12-10 6 am) → 7.94 (5:30 pm) → 8.03 (12-11 6 am): **~+0.18/day, steady, not yet slowing**. ORP 768 → 735 (12-10 9 pm) → ~700–710 (12-11 morning). Chlorinator ran once in ~34 h (12-11 2:18–4:18 am, L3 2 h cycle). Part of the ORP fall is the pH rise (less HOCl), not less chlorine. No soaks. **Calculated (rough, not fitted):** buffer capacity at pH 7.9 is mostly borate at ~20 ppm boron, consistent with the fitted ~3.7 g per 0.1 pH; raising boron to ~50 ppm should roughly double it, so roughly half the drift per day and twice the acid per 0.1 pH |
| 2026-12-11 9:27 am | **Soak** (owner, logged with the soak button) | Before it: ORP 709–712 all morning, pH 8.05, pump on 9:05 am; small dip to 705 at pump start (cool pipe water), back in ~90 s |
| 2026-12-11 9:28 am | **SmarterSpa zero point 35 → 32** (owner: lower by 3, so cycles start nearer the 650–700 mV aim; the 2:18 am cycle started at ORP 723). Read back by SpaV2 (`sensor.smarterspa_readout`): 35 at 9:28:30, a stray 3 at 9:28:35 (guess: partial read mid-edit), **32 at 9:28:42** | Margin is thin: on 11-25 the wand read ~30 at near-zero chlorine. Judge by the ORP at the next cycle start (clean only before the cycle; see next row); step down 2–3 more if it still starts well above 700, stop if ORP sinks below 650 first |
| 2026-12-11 ~9:40 am | **ORP falls during every chlorinator cycle (measured, 6 cycles 12-01 → 12-11, `sensor.spa_orp_all`)**: start → end 781→760, 715→664, 699→670, 716→691, 704→661, 723→685 (−20 to −45 mV), pH flat (±0.05) | **Cause unknown.** No step at cycle start or end (12-11: gradual 723 → 683 over the 2 h, pump on only 2:27–3:27), so a direct electrical effect of the cell current looks unlikely (eyeballed). Guess: hydrogen from the cell's cathode lowering the ORP reading until it gasses off; the old ORP probe's slow response may add to it. Afterwards it recovers in some cycles (+2 h: 661→691, 685→704) but not others. **(12-13: it recovers after all 9 cycles checked; the ones that looked flat were cut short by the next cycle or a soak, and recovery takes ~6 pump-on hours, see the 12-13 row.)** To confirm: drop test right at a cycle end vs one before it; if chlorine is higher while ORP reads lower, the dip is a measurement effect. Meanwhile treat ORP during and ~2 h after a cycle as low-biased **Split by pump state (measured, same 6 cycles, `spa_orp_all` vs `spa_pump_running`):** cell on + pump on −30 mV/h (356 min); cell on + pump off −1.6 mV/h (412 min); after the cycle with pump on it recovers (+46 mV over ~250 min, excluding the 12-06 4 pm soak run); outside cycles ±3 mV/h. So the fall needs both the cell running and flow past the probe, which fits something the cell makes being carried to the probe (hydrogen guess) and gassing/mixing away after; the slow old probe explains the 12-11 tail after the pump stopped (eyeballed). Still unconfirmed by a drop test |
| 2026-12-11 12:23–2:23 pm | **First chlorinator cycle on zero point 32** (3 h after the 9:27 am soak) | **Measured:** started at ORP ~689 (5-min), pH 8.0; before the change the 2:18 am cycle started at 723. One point, and the soak had lowered chlorine, so not yet proof of the new start level. During the cycle ORP fell to 630 (the cycle dip, see the 9:40 am row), back to ~670 by 3:30 pm. Owner reports **some chlorine smell after soaks** (chloramines, guess; this kit can't split free/combined; MPS/Boost never logged after a soak) |
| 2026-12-11 ~6:45 pm | **Boric acid: 140 g, weighed** (Eco Living Solutions 99.99 % boric acid, 17.5 % boron; owner; borate button logged 6:48–6:49 pm). Pump on 6:47 pm (short stop 6:49–6:53) | **Measured:** pH 8.03–8.05 before → **7.75–7.76 settled from 6:54 pm** (brief 7.49 at 6:48 as the unmixed slug passed the probe): drop **~0.28–0.30**. ORP 684 → 730 by 7:18 pm (pH effect; no chlorinator cycle). **Calculated (model, TA 69, from 8.00):** 140 g drops pH 0.30 if boron was ~20 ppm, 0.22 if ~36, so **boron was ~20–25 ppm before and is ~46–51 ppm now** (+25.9 ppm from the dose). Confirms the §5 refit's ~20 ppm over the 12-09 ~36 estimate. Pure boric acid is acidic, so no pH down was needed. Owner moved the pH aim to 7.8–8.0 and red lines to 7.5 / 8.2 the same evening (dashboard 624ca8e2) |
| 2026-12-13 ~7 pm | **ORP keeps rising for ~12–17 h after a chlorinator cycle (fitted, 9 cycles 12-05 → 12-13, `sensor.spa_orp_all` while the pump runs; windows stopped at the next cycle, a soak, the 12-09 acid or the 12-11 boric acid)** | **Measured:** the rise happens only during pump runs; between runs ORP is flat. Per-run change by time since the cycle ended: +15 to +48 mV in runs 0–3 h after, +10 to +18 at 4–6 h, +3 to +8 at 8–12 h, ~0 after ~13 h. 12-13: cycle ended 6:03 am at ~680-700, then 678 → 714 (7:33 run) → 733 (11:42) → 740 (2:27 pm) → 740 (5:25 pm, flat); pH flat 7.88–7.90, so not a pH effect. **Fitted:** ORP = A − B·exp(−t/τ) with one τ for all cycles: against pump-on hours since the cycle ended τ = **1.9 h** (rms 5.9 mV), against clock hours τ = 4.7 h (rms 7.1), so pump-on time is the better clock. At ~8 pump hours/day that is ~95 % recovered after ~6 pump hours (~12–17 h). Recovery size B 51–115 mV, larger than the 20–45 mV fall during the cycle, so the settled level ends above the pre-cycle level (+13 to +40 mV where the window was long enough). **Cause not proven.** Chlorine can't rise without the cell running, so the rise after the cycle is either the cycle's real gain showing up late at the probe, or the cycle's dip (12-11 ~9:40 am row) fading. Following pump time rather than clock time fits something carried in the water and removed while it circulates (the hydrogen guess), or the old probe's slow response (it only sees tub water while the pump runs); both are guesses. **To confirm:** total bromine drop test at a cycle end and again ~6 pump-hours later with no soak between: the same reading both times means the late rise is the measurement, a higher second reading means it's the water. **Meanwhile:** judge the chlorine level (and the zero-point 32 test) by ORP ~6 pump hours after a cycle, not soon after it **Sources (web, 12-13; reported, not measured here):** the dip-then-slow-recovery is a known pattern with salt cells, called "ORP suppression" (Orenda blog and help centre: "the ORP can drop and stay low until the salt system shuts off. The ORP then slowly recovers"; their leading theory is hydrogen from the cell, a little of which dissolves, interfering with the platinum tip, stated as not proven; gold tips are "a bit less susceptible"; less effect where aeration drives the hydrogen off; probes usually go before the cell). A TroubleFreePool user reports ORP rising steadily over ~24 h after the cell stops (search snippet only, thread not readable). A healthy probe settles in 10–20 min after a chlorine change (Steininger & Pareja 1996, NSPI symposium: new sensors 867 → 876 mV between 5 and 20 min, then flat for 16 h), so a ~2 pump-hour time constant is not normal probe settling. Electrochemistry: dissolved hydrogen reduces the oxide layer on platinum, and a reduced platinum surface can hold a different potential for a long time (1963 J. Electrochem. Soc. oxide-film paper, abstract). Dissolved H2 leaves water with a half-life of ~0.5–2 h in still open containers, faster with agitation (vendor and review figures, not for spas). **How that fits this tub (guess):** the SmarterSpa electrode is in the tub and makes chlorine and hydrogen whether or not the pump runs; the probe only sees tub water while the pump runs, so both candidates follow pump time: (a) dissolved H2 in the water leaving while it circulates, (b) the probe's platinum, reduced during the cycle, re-oxidising only while chlorinated water flows past it. The cathode raising pH near the probe is ruled out here: the pH probe in the next tee stays flat (±0.05 pH, a few mV of ORP). If (a) the drop test at cycle end already reads the full chlorine gain; if (b) as well; to separate (a) from (b), take a jar of tub water at a cycle end and read it with the probe out of the pipe (not done; the probe is old, and when it is replaced a gold-tip ORP probe is the option the sources point to) |
| 2026-12-13 9:50 – 11:50 pm | **Chlorinator cycle (L3, 2 h, zero point 32) and an ORP drop of ~55 mV** (`sensor.spa_orp_uncompensated`, `spa_pump_running`, `spa_smarterspa_state_raw`) | **Measured:** cycle started at ORP ~734 (5-min), so on zero point 32 it still starts well above 700. Pump off until a 2-min run 10:58–11:00 pm: raw ORP 748 → 728 during the run, then kept sliding with the pump off to 693 by 11:30 pm (5-min compensated 739 → 687; the pipe cooling 99 → 87 °F adds ~−8 mV of that). Flat ~694–698 until the next run; at 12:22 am it dipped again to 678 (12:33 am), then climbed 678 → 735 by 3:35 am and 745–748 by 8 am, flat the rest of the morning; pH flat. Same pattern as the 12-11 ~9:40 am and 12-13 ~7 pm rows (dip with cell on + flow, recovery over a few pump hours), larger than most (−20 to −59 so far). **Guess:** the slide after the pump stopped is the slow old probe catching up with the water the 2-min run brought in. Not a chlorine loss: no soak logged, and ORP ended ~10 mV above the pre-cycle level |
| 2026-12-16 ~12:03 pm | **SmarterSpa zero point 32 → 30** (owner). Read back by SpaV2 (`sensor.smarterspa_readout`): 32 at 12:03:18, a stray 2 at 12:03:22 (guess: partial read mid-edit, like the stray 3 on 12-11), **30 at 12:03:28**; state blinked 'Fault / no power' 12:03:34–37 then Standby (seen on button use before; guess). Also replaces the leftover 111 readout from the 12-14 Spa Monitor power-cycle | **Measured at the change:** ORP 716 (uncompensated), pH 8.01–8.02, chlorinator in Standby. Margin is now at its thinnest: on 11-25 the wand read ~30 at near-zero chlorine, so at 30 it may stop starting cycles on its own (the 12-01 note prefers the power level for tuning). Watch the ORP at the next cycle start and whether a cycle starts at all within ~a day |
| 2026-12-16 2:52 – 4:51 pm | **First chlorinator cycle on zero point 30** (`binary_sensor.smarterspa_generating`, `sensor.spa_orp_5_min`) | **Measured:** started on its own (the worry at 30 was that it wouldn't) at ORP ~712 (5-min), 2 h 39 min after the change; ORP had sat at 710–714 since noon. Earlier starts: 723 (12-11 2:18 am, zero point 35), 689 (12-11, 32, after a soak), 734 (12-13, 32). During the cycle ORP dipped to ~661 by 5 pm (the usual cycle dip), back to 678–681 by 5:30–6 pm. Owner: zero point looks perfect. One cycle so far: confirm with the next few starts (aim: start near 700, never below 650 first) |
| 2026-12-16 8:47 pm and 12-17 10:59 am | **Next two cycle starts on zero point 30** (`binary_sensor.smarterspa_generating`, `sensor.spa_orp_5_min`) | **Measured:** 12-16 8:47–10:46 pm started at ORP ~690, 3 h 56 min after the 4:51 pm cycle ended (the 3 h minimum rest is the only limit). 12-17 10:59 am–12:59 pm started at **ORP ~745**, the highest start so far (712, 734, 723, 689 earlier); pump was off 10:54 am–12:22 pm, so 745 is the 9:55–10:54 am run's reading, settled ~12 h after the previous cycle. During the cycle ORP fell 747 → 703 in the 12:22 pm run (the usual cycle dip). Owner found it odd that it started with ORP already high. **Why (from §1 notes, not newly measured):** the unit doesn't see ORP; it starts when its own in-tub sensor reads below the zero point, and that sensor reads close to the zero point even at high chlorine (12-01: 43 at ~4 ppm by strip). So starts above 700 are expected while the margin is this thin. Lowering the zero point further risks no cycles when chlorine is really gone (11-25: ~30 at near zero); the 12-01 note prefers the power level (L3 → L2) if chlorine runs high |

## 5. Why pH rises: chemistry, model and plan (2026-12-06)

### What the sources say
- **CO2 loss drives it.** Spa and pool water is supersaturated with CO2 because it carries more alkalinity than water in balance with air can hold; the excess escapes and pH rises. Total alkalinity (TA) is unchanged (bicarbonate shifts to carbonate). In 189 real pools 92–96 % of all acid added went to undoing CO2 loss (Wojtowicz, *Factors Affecting Loss of CO2*, Table 5).
- **Rate law (measured):** CO2 loss rate = k × (excess CO2)², second order. k rises with stirring and pump run time, surface-to-volume ratio and temperature (activation energy 5 kcal/mol); a cover cuts it more than tenfold; drift per week rises roughly in proportion to TA (same paper, Tables 2–4).
- **Resting level:** the rise slows and stops when dissolved CO2 matches the air; higher TA means a higher resting pH and a faster climb. Wojtowicz's pool examples level off near 8.3 (*Buffer Chemistry*, Table 9).
- **Borates** buffer weakly below pH 7.8 and strongly above it, so they slow the rise near 8 (*Buffer Chemistry*, Table 3).
- **Bathers:** urea adds little CO2 in a pool (~0.03 ppm/day for 4 bathers in 20,000 gal). Chlorine reacting with ammonia releases acid (TFP wiki).
- **Salt chlorinator:** base at the cathode, acid when the chlorine forms; a full make-then-use-up cycle is about pH neutral. Its only real push on pH is hydrogen bubbles stirring CO2 out (TFP wiki; Orenda).
- **Hot tub practice (TFP forum consensus, not measured):** TA around 50 (40–60) plus 30–50 ppm borates slows the rise.

### Model fitted to this tub (fitted, not a guess)
Wojtowicz's rate law in a full carbonate and borate model at 102 °F (Plummer–Busenberg constants, ionic strength 0.04, outdoor-air CO2 420 ppm). It was fitted separately to three stretches; scripts and the run-end data are in `SpaV2/analysis/ph_co2_model/` (see its README).

| Stretch | Borates? | pH | Rate constant k at TA 100, (ppm·day)⁻¹ |
|---|---|---|---|
| A: 11-22 → 11-25 (data log) | no | 6.56 → 7.43 → 7.93 | 0.22 |
| B: night of 11-25 (data log) | no | 7.0 → 7.31 in 8 h | 0.23 |
| C: 11-26 → 12-05 (56 run-end readings) | yes | 7.58 → 7.96 | 0.23 (rms 0.02 pH, implies ~20 ppm boron) |

- **One rate constant fits all three** (k 0.18–0.29 for TA 80–120). The slowdown from +0.4/day to +0.01–0.03/day comes from the water nearing its resting level, plus the borates. For comparison, Wojtowicz's uncovered pool pumping 24 h/day measured 0.19.
- **The chlorinator has no measurable effect.** Mean residual −0.008 while cycling (11-28 → 12-01) and +0.004 with no cycles (12-02 → 12-05).
- **Forecast with no action** (TA 100, ~20 ppm boron): 7.95 → 8.01 in 1 week, 8.11 in 1 month, 8.16 in 2 months; resting level ~8.4. It depends on TA, which only strips have measured, and on the CO2 under the cover, assumed to be outdoor air.

### Not explained by the model (open)
1. **11-27 air run:** readings ran +0.03 to +0.06 above the model until ~7 am 11-28. That fits a burst of CO2 loss from the air run, but it's only one event.
2. **Daily dip:** residual −0.016 for 9 am–noon runs vs +0.012 for 3–9 am runs, worst on the fixed 10:27 am/pm runs. Chemistry doesn't predict it. Candidates (unverified): a different pump speed or the heater on those cycles, the cover open in the day, the probe responding to temperature.
3. **12-05 soak:** −0.12 during the soak, recovered in ~20 h, but the model's rate from 7.83 is 0.028/day, 5–7× too slow. Acid from the soak would recover only that slowly, and extra CO2 is too small (+1.2 ppm CO2 = −0.06). Unexplained.
4. **TA:** strips said 80–120 (11-26, 11-27) and 120–180 (12-01); too coarse for the model. **12-09: drop test TA 80** (see data log); the model now uses TA 80.

### Refit after the 12-09 calibration (2026-12-09 evening; `refit.py`, December run ends in `runs_dec.json`)
Old readings mapped onto the new calibration from the buffer readings just before calibrating (pH 7 read 6.775, pH 10 read 9.745, pH 4 read 3.81; buffers taken as 7.02 / 10.05 / 4.00 at room temperature): old 7.00 → 7.25, 7.76 → 8.03, 8.00 → 8.27 (mostly a +0.25 offset, slope ×1.02).
- **Boron ≈ 20 ppm (fitted, solid):** the three weighed sodium bisulfate additions (8.5 / 7 / 10.6 g = 3.4 / 2.8 / 4.3 ppm TA; corrected drops 0.117 / 0.128 / 0.255) fit 20 ppm within 0.01 pH each (16–18 ppm if TA were 95–125). Less than the ~36 ppm estimated from "about 1 cup" of Gentle Spa (cup weight guessed, any dilution since). **TA now ~69** (80 by titration this morning, less the three additions).
- **Acid dose (model, B 20, TA ~69):** ~3.7 g sodium bisulfate per 0.1 pH near 7.8–7.9 (the 7:48 pm addition measured 4.2 g per 0.1 from 8.0).
- **Drift: the CO2-loss model doesn't fit the corrected history (fitted, negative result).** With the uncorrected readings one k fits both 11-26 → 12-05 and 12-06 → 12-09 (k 0.34 and 0.71 at TA 80, rms 0.02). On the corrected scale the water sat at ~8.15–8.27, close to the model's resting level (8.31 at TA 80, B 20), yet still rose ~0.04/day, so the fitted k jumps to 3.6 (11-26 → 12-05) and 20 (12-06 → 12-09); higher TA narrows but never closes the gap (TA 125: 0.7 vs 1.7). Assuming the error grew linearly from 11-20, or appeared at the 12-05 probe-body fitting, fits worse. The model also predicts a fast rebound after acid; after the 12:24 pm dose the probe rose only ~0.01–0.02 in 6 h. So something structural is missing (candidates, unverified: the resting level is higher than air equilibrium predicts, CO2 loss happens mainly during pump/jet time so a per-day k is the wrong clock, or the past calibration error wasn't a constant offset).
- **What to use meanwhile (eyeballed from run ends, not the model):** ~0.04–0.05 pH/day near 8.0–8.2 (12-06 → 12-09), ~0.01–0.02 in the 6 h after today's first dose. From 7.76 that means leaving 7.8 within about a day and ~8.0 in roughly 4–6 days; faster is possible since it's further from resting. **Superseded 12-11 (measured):** after the 10.6 g dose the rise was ~0.18/day from 7.77, about 4× this estimate; 7.8 was passed in ~4 h and 8.0 in ~28 h. The lower the pH after acid, the faster the CO2 loss (as the model expects), so near 7.8 expect ~0.15–0.2/day at TA ~69 and ~20 ppm boron.
- **Next:** refit using only post-calibration data (clean scale, TA ~69 and B ~20 known) after 3–4 days of normal running; add pump run time as the clock if a per-day k still fails. The forecast table under Phase 3 below predates this and is superseded.

### Plan
**Phase 1: measure what the model needs**
- Measure TA with a drop test (titration, e.g. Taylor K-2006). **Done 12-09: 80 ppm; calcium hardness 70.**
- Measure borate with a test strip (e.g. AquaChek borate), and note the borate product and amount added 11-26. pH went 7.31 → 7.70 after that addition, which fits a borax-type product rather than boric acid. **12-09: product is ProTeam Gentle Spa (78 % boric acid, 22 % sodium tetraborate pentahydrate), about 1 cup** (owner); the borax part (~44 g) adds ~16 ppm TA of base, enough to explain the rise. See the 12-09 data log row.
- Measure the fill water's pH and TA. Seattle surface water is ~15–30 TA; the Lake Forest Park Water District uses groundwater, which may be higher. **12-09:** the house is on LFP Water District, untreated well water. District data (lfpwd.org/ourwater, 2024 water quality report): hardness 93–101 mg/L as CaCO3 (2007–2019), pH 7.2–7.6 (2000, 2007), calcium 14 mg/L (2007); alkalinity not published. Fill TA still unmeasured.
- Check pH once with a drop test against the probe.
- Then refit with only k free, so the model becomes a prediction.

**Phase 2: one test per open effect, logged in HA**
- Air run of 10–15 min with the cover closed. Expect a lasting step of a few hundredths.
- Cover open 2 h with the pump idle, compared with a normal covered day.
- Find what the 10:27 cycle does differently (pump speed, heater) and compare it with the runs on either side.
- Next soak: Soak button at the start, log the end time, drop test before and after. That shows whether the drop and recovery are water or probe.
- Cup test (hot vs cooled tub water, no pump).

**Phase 3: control, chosen after Phase 1** (model, ~23 ppm boron)

**12-09 update (fitted, TA 80 by drop test, ~13 ppm boron):** the table below assumed TA 100. At TA 80: leaving it gives resting pH ~8.33 (8.15 a month after 7.95); lowering to 70 gives ~8.28; lowering to 50 gives ~8.13 (7.97 a month after 7.5). From 80 to 50 takes ~3 × the per-10-ppm dose below.

| Option | Resting pH | pH 1 month later | Trade-off |
|---|---|---|---|
| Leave TA ~100 | ~8.4 | 8.1 from 7.95 | small acid doses, ongoing |
| Lower TA to 70 | ~8.24 | ~7.95 from 7.5 | one-time acid-plus-aeration |
| Lower TA to 50 (TFP hot tub target) | ~8.09 | ~7.84 from 7.5 | lowest drift; TFP pairs it with 30–50 ppm borates |

Acid-plus-aeration lowers TA in steps: acid drops pH and TA, then jets and air bring pH back up without restoring TA. In 250 gal, each 10 ppm of TA takes ~0.8 oz dry acid (sodium bisulfate) or ~19 mL 31 % muriatic.

**Phase 4: ongoing monitoring**
Put the model in HA as the expected pH drift. Departures from it (soaks, air runs, chlorinator problems) become the signal. Refit at each drop-test TA and borate reading.

### Sources
- Wojtowicz, "Factors Affecting Loss of Carbon Dioxide," J. Swimming Pool & Spa Industry 1(3): https://www.poolhelp.com/wp-content/uploads/2017/05/JSPSI_V1N3_pp19-26.pdf
- Wojtowicz, "Swimming Pool Water Buffer Chemistry," JSPSI 3(2): https://www.poolhelp.com/wp-content/uploads/2024/09/JSPSI_V3N2_pp34-41.pdf
- Wojtowicz, "Swimming Pool and Spa Water Chemical Adjustments," JSPSI 5(1): https://www.poolhelp.com/wp-content/uploads/2017/05/JSPSI_V5N1_pp39-56.pdf
- TFP wiki, Pool Chemistry: https://www.troublefreepool.com/wiki/index.php?title=Pool_Chemistry
- Orenda, "Does chlorine affect pH?": https://blog.orendatech.com/does-chlorine-affect-ph
- TFP threads: https://www.troublefreepool.com/threads/ph-keeps-creeping-up.88747 , https://www.troublefreepool.com/threads/borates-good-ta-ph-still-goes-high.34339 , https://www.troublefreepool.com/threads/ta-and-ph-new-hot-tub-owner.154551/post-1367209 , https://www.troublefreepool.com/threads/water-balance-with-borax.168373
- Mav Aquadoc, hot tub pH rising: https://www.mavaquadoc.com/blogs/hot-tub-maintenance-blog/hot-tub-ph-keeps-rising-why-it-happens-and-how-to-fix-it
- SPU water quality analyses: https://www.seattle.gov/utilities/services/water/water-quality/analyses
- LFP Water District groundwater source: https://shorelineareanews.com/2016/09/lfp-water-district-hydrogeological.html
