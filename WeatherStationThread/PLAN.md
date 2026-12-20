# Weather Station — Thread Rewrite Plan (v6, 2026-11-16)

Rewrite of [../SmartThings_Edge/Arduino/WeatherStation/](../SmartThings_Edge/Arduino/WeatherStation/)
(original ESP32 FireBeetle, Arduino, Wi-Fi → SmartThings Edge driver) as an
ESP-IDF project on the **ESP32-C6**, reporting over **Thread** instead of
Wi-Fi. Develop on an **ESP32-C6-DevKitC-1-N8**, deploy on a **DFRobot
FireBeetle 2 ESP32-C6 (DFR1075)**.

The old Arduino project stays in place, untouched, as the reference for
calibration constants, wind-direction thresholds, and wiring until this
project is deployed and verified. Do not delete it as part of this work.

**Decisions (Mark, 2026-11-16) — see "Decisions" at the bottom:**
transport **not final** — a reachability test (M4a) picks, in order of
preference: direct MQTT over a custom DNS-free transport, a UDP relay, or
Matter (direct MQTT failed in MiniSplit at the name-lookup step); wind in knots, rain in inches; same
anemometer/vane/rain gauge as the old station; add a cold-charge cutoff;
keep all three UV sensors and the moisture sensor; serve OTA images from an
existing web server on wyse; firmware-only cold cutoff accepted; Thread network
is `WilkieMatterNet`; report every 120 s by day, less often 22:00–06:00 and
on low battery; keep the old gust method. No open items remain.

---

## Scope

**Keep (port from the old project):**

| Sensor | Interface | Old pin(s) | Notes |
|---|---|---|---|
| BME280 (temp, humidity, pressure; dew point, heat index computed) | I2C | SDA 21, SCL 22 | Use forced mode, read once per cycle |
| Anemometer (wind speed) | Pulse, LP core | GPIO14 | NPN output, active low. 20 pulses/rev, `WINDFACTOR 3.914639` (see `WindRain.h`) |
| Wind gust | Derived from shortest wind-pulse interval | — | Old logic: `ULP::getULPShortestWindPulseTime()` + `GUSTFACTOR`. Keep, see Milestone 3 |
| Rain gauge (tipping bucket) | Pulse, LP core | GPIO26 | Active high with 10K pulldown. `RAINFACTOR 0.0102` per tip. **Raise the pulldown** (≥1M, or the pin's internal pull-down): a bucket resting with the switch closed draws 330 µA through 10K, more than the whole sleep budget |
| Wind direction (vane) | ADC | GPIO36 | 8-point threshold table in `WindRainHandler.ino` `calcWindDirection()` — port the thresholds verbatim, then recalibrate on the C6's ADC |
| LDR (lux) + 3x UV (readme says GY-8511; they read 1-5 mV dark, which fits GUVA-S12SD, not ML8511) | ADC via 74HC4051 MUX | MUX out GPIO34, EN 27 (active low), SEL 2/5 | Lux formula and UV-index conversion in `ADCHandler`. **The three UV sensors face sunrise, midday and sunset: they tell where the sun is in the sky, to control blinds (Mark, 2026-12-15).** See "UV sensors: sun position" in M8 |
| Moisture (wet/dry) | Digital | GPIO13 | 1M pulldown |
| Battery voltage | ADC | GPIO35 (old VCC divider) | On FireBeetle: GPIO0 via onboard 1M/1M divider |

**Drop:**
- PMS5003 air quality sensor, its 5V supply and `SET` pin, all `pm*` fields.
- Supercapacitors, Adafruit MiniBoost, boost-enable pin, cap-voltage ADC,
  and all cap/boost switching logic (`SWITCHTOTOBAT`, `SWITCHTOTOCAP`,
  `PMSMINVOLTAGE`). These existed only to feed the PMS5003's 5V draw.
- The SmartThings handshake/hub-port/HTTP server protocol.
- Papertrail logging over Wi-Fi.

---

## Hardware decisions (already made)

**Chip: ESP32-C6.** Hard requirement is counting wind and rain pulses
while asleep. The C6's LP RISC-V core does this (ESP-IDF example
`system/ulp/lp_core/gpio_intr_pulse_counter`), and keeps the project in the
same ESP-IDF toolchain as MiniSplit/ThreadRouter. Considered and rejected:
ESP32-H2 (no LP core), nRF54L15 (TIMER counter mode needs HFCLK, ~37 µA
measured; would need a CPU wake per pulse), EFR32MG24 (good hardware PCNT in
EM2, but only one PCNT instance, no pulse timing for gust, and a new SDK).

**Dev board: ESP32-C6-DevKitC-1-N8.** Second USB port (UART bridge) keeps
the console alive across sleep/wake, and the J5 header allows module
current measurement. Build for **4 MB flash** on it anyway, so the image
always fits the FireBeetle.

**Deploy board: FireBeetle 2 ESP32-C6, V1.1.** ESP32-C6FH4 (4 MB in-package
flash, not upgradeable). Onboard CN3165 solar Li-ion charger (VIN 4.5–6 V,
~540 mA charge current per schematic R9), TPS62A02 buck for 3V3, battery
sense on GPIO0 through a 1M/1M divider (~2 µA constant drain, acceptable).
Rated deep-sleep 36 µA (V1.1). Schematic:
https://img.dfrobot.com.cn/wikicn/5d57611a3416442fa39bffca/048c45084604c50576f027c7b97e80b4.pdf

---

## Power recommendation

With the PMS5003 gone, the station's average draw is set by the C6's sleep
mode plus sensor quiescent current, not by bursts of 5V load.

1. **Remove the supercaps and MiniBoost.** Nothing needs 5V anymore.
   The old "protection circuits" (photo 2026-11-27) are two round GSD-026
   35.5 mm boards soldered on the supercap terminals: per-cell shunt
   balancers (U1 + Q2 DPAK dumping into R4-R6 low-ohm resistors) that clamp
   each cap at ~2.7 V. The panel feeds the caps directly; there is no
   regulator. They go with the caps and can't feed VCC, hence the PlusRoc.
2. **Battery: keep the existing 1000 mAh LiPo**, connected to the FireBeetle
   battery connector. Budget check (calculated, not measured): a Thread SED
   in light sleep at ~0.25 mA average is ~6 mAh/day → months of autonomy
   with zero sun. Even at 1 mA average it is ~40 days. Capacity is not the
   constraint; cold-weather charging is (see §5).
   **Revised estimate 2026-12-06 (calculated, not measured)** — the
   0.25 mA above counted only sleep; the report cycles dominate:
   - Always on ≈ 257 µA: C6 light sleep 180 µA (datasheet v1.6 Table 5-11),
     board 29 µA (DFRobot's 36 µA deep-sleep rating − 7 µA chip; includes
     TPS62A02 IQ 20 µA, datasheet), Adafruit BME280 board LDO ~45 µA
     (**guess**, part not identified — measure, or feed the sensor from 3Vo),
     anemometer 1M pull-up 3.3 µA when parked closed.
   - Each report ≈ 86 mC: sensor read ~0.5 s at ~28 mA (14 mC; guess from
     datasheet modem-sleep current and the 400 ms MUX settle in the code) +
     MQTT session 794 ms (**measured**) at ~90 mA, radio on throughout
     (72 mC; datasheet RX 74 mA + CPU, guess).
   - SED polls ≈ 0.6 mC each (guess: ~4 ms RX, 0.6 ms TX at **20 dBm, ESP-IDF's
     default power table** = 305 mA peak per datasheet): 116 µA at a 5 s
     poll period, 19 µA at 30 s, 5 µA at 120 s.
   - Result (poll 30 s): day (120 s) 0.99 mA, night (600 s) 0.42 mA,
     16 h/8 h mix **0.80 mA ≈ 19 mAh/day → ~42 days on 800 mAh usable** with
     no charging; low-battery mode (3600 s) 0.30 mA ≈ 7 mAh/day.
   - Biggest levers, in order: radio-on time per report (the 794 ms session),
     the light-sleep floor (180 µA is the datasheet's figure; ESP-IDF
     peripheral power-down may go lower — measure in M5), the report
     interval, then the BME280 board's LDO. Poll period matters little above
     ~30 s. TX power (20 dBm) only affects the short TX bursts. Confirm all of
     it with the M7 battery measurement.
   **Re-estimate with the measured floor, 2026-12-06 (supersedes the
   ~42 days above):** board + chip in light sleep **0.3 mA (measured)**;
   extra 0.7–1.7 mA depending on cup position, mid case 1.2 mA
   (**superseded by the corrected table below**); polls 19 µA (calculated);
   reports 86–150 mC each (**guess**: the 86 mC above, up to 150 mC for
   the 1.6–1.9 s SED session, measured length, unmeasured current).
   800 mAh usable, no charging, day 120 s / night 600 s (528 reports/day):
   | Case | mAh/day | Days | Board | Anemometer | Reports |
   |---|---|---|---|---|---|
   | Low (0.7 mA, 86 mC) | 37 | 22 | 7 | 17 | 13 |
   | Mid (1.2 mA, 118 mC) | 54 | 15 | 7 | 29 | 17 |
   | High (1.7 mA, 150 mC) | 71 | 11 | 7 | 41 | 22 |
   Levers (mid case, calculated): reporting every 300 s by day → 18 days;
   600 s all day → 19; 3600 s → 22 (reports can save at most ~7 days).
   With no anemometer draw: 32 days at today's intervals, 52 at 300 s by
   day, 65 at 600 s. **The anemometer is the biggest single drain (~54 % of
   the mid case); report interval is second (~32 %).**
   **Corrected, same evening, from the split measurements:** floor without
   the anemometer **0.4 mA (measured)**; anemometer **0.1–1.2 mA
   (measured)**, mid case 0.65 mA (cups stop at random); polls and reports
   as above (reports still a guess).
   | Case | mAh/day | Days | Floor | Anemometer | Reports |
   |---|---|---|---|---|---|
   | Low (0.1 mA, 86 mC) | 25 | 32 | 10 | 2 | 13 |
   | Mid (0.65 mA, 118 mC) | 43 | 19 | 10 | 16 | 17 |
   | High (1.2 mA, 150 mC) | 61 | 13 | 10 | 29 | 22 |
   Levers (mid case, days; with the anemometer switched off in brackets):
   today 19 (29); 300 s by day 24 (45); 600 s all day 26 (54); 3600 s
   30 (74). Anemometer and reports are now about equal (~37 % / ~40 % of
   the mid case); the 0.4 mA floor is ~22 %.
   - Not covered: the charging side (winter sun, panel angle, PlusRoc and
     charger losses, and how often the 4 °C cutoff blocks charging). That
     decides whether the station ever runs down; no measured inputs yet.
3. **Solar: keep the 10 W / 12 V panel; step it down with a PlusRoc
   PR4A063 (Mark, 2026-11-25)** — potted, waterproof 15 W car converter,
   "12V/24V" in, 5 V 3 A out, 4 wires, no enable pin. Output goes to
   FireBeetle header VCC (P1 pin 1), the 4.5–6 V solar input, through the
   charge switch (§5). Why it fits: the panel is ~17 V working, ~21–22 V
   open-circuit, up to ~24 V on cold mornings; 3 A is far above the
   CN3165's ~540 mA, so it never runs near its limit; potted suits the pole.
   Its idle current comes from the panel, not the battery (FireBeetle D4/Q1
   stop back-feed), so it doesn't matter.
   **Before wiring:** confirm the listing's input range reaches ≥30 V, and
   measure its output with no load — must be ≤6.0 V (typically 5.0–5.2 V).
   Rejected: Pololu D36V6F5 (600 mA too tight), D36V28F5 (fine, $24, not
   sealed), S13V20F5 (22 V max input), S7V7F5 (11.8 V max), 7805 linear
   (~6.5 W heat at full charge, no enable).
4. **Gate sensor power.** The old build powered the wind vane, anemometer
   and BME280 from 3.3 V continuously. The vane is a resistor divider and can
   draw hundreds of µA depending on direction (verify against the vane's
   resistor table) — power it from a GPIO-driven high-side switch and only
   enable it during the read. Keep the existing PNP-gated MUX/UV/LDR supply
   (EN low = on). Anemometer quiescent current is unknown — measure it (Decision 3);
   it must stay powered because it is counted in sleep.
   **Every power-control line must hold its state through sleep.** In deep
   sleep (and in light sleep with peripheral power-down) ordinary digital
   GPIOs fall back to their reset state and can float:
   - **MUX/UV/LDR enable (PNP, active low):** a floating line can switch the
     sensors on for the whole sleep. Add an external pull-up (100K) so the
     default is *off*, and `gpio_hold_en()` it high before sleeping.
   - **Vane power enable:** external pull-down (default off), held off in sleep.
   - Check each line's sleep state with a meter in M5, not just on paper.
5. **Cold-charge cutoff (decided: add it).** LiPo must not charge below
   0 °C, and charging is hardware-driven by the CN3165, so cut the solar
   input instead:
   - **Charge switch in the PlusRoc's negative output lead** (the PlusRoc
     has no enable pin). One logic-level N-FET, the RFP30N06LE from Mark's
     kit (TO-220, G-D-S, tab = drain) (Mark, 2026-11-28; replaces the
     AO3401 P-FET + 2N7002 driver, so no SOT-23 parts or adapters):
     ```
     PlusRoc yellow 5V ─────────────────────────────► FireBeetle VCC
     PlusRoc black (−) ── RFP30N06LE source; drain (+ tab) → GND rail
     GPIO7 ── RFP30N06LE gate, 100K pull-up to 3V3
     ```
     GPIO7 high (or floating, via the pull-up) → FET on → the PlusRoc's
     return path is closed → charging. GPIO7 low → no return path → VCC
     has no source, charging stops, the board runs from the battery.
     Orientation matters: source to the PlusRoc, drain to GND. Reversed,
     the body diode would conduct the return current and the switch would
     never open. Why not one FET on the + side: a P-FET's gate can't be
     pulled within its threshold of 5 V by a 3.3 V GPIO, so it never turns
     off; that is what the 2N7002 driver was for.
     **Requirement:** the PlusRoc's input and output negatives are joined
     while it runs (Mark, 2026-11-28: open with it unpowered, beep when
     powered, i.e. a protection FET in its input negative). So the panel's
     negative, frame and mount must not reach the station's GND by any
     other path, or the return current bypasses the switch.
     RFP30N06LE Rds(on) is specified at 5 V gate, not 3.3 V (threshold
     1–2 V); at ~540 mA the drop should be well under 0.1 V, but measure
     the drain–source voltage while charging in M5.
   - Drive it from **GPIO7 (an LP IO pin)**. The cutoff matters most while
     the station sleeps, which is nearly all the time, so GPIO7 must be
     driven *during* sleep: hold it with `gpio_hold_en()` before every sleep
     and release it after waking to change it (every GPIO floats in light
     sleep otherwise, and the pull-up would turn charging back on).
   - **Temperature source: the BME280's air temperature (Mark, 2026-11-25 —
     battery thermistor cut).** Air in the radiation shield is not the
     cell's temperature (the box lags on cold mornings and runs warm in
     sun), so the thresholds carry extra margin.
   - Firmware: open the charge switch below **4 °C air**, re-enable above **7 °C
     air** (hysteresis), Kconfig values. Check every report cycle. If the
     BME280 read fails, keep the previous state. Retune the margin after
     M8 if the box temperature turns out to track air closely.
     **Changed in 0.9.6 (Mark, 2026-12-16):** off below **1.1 °C (34 °F)**,
     back on only after the air has stayed above **4.4 °C (40 °F) for 2 h**
     (see M8 "Cold-charge cutoff retuned").
   - **Fail-safe default:** pull EN to the *enabled* state in hardware, so
     if firmware hangs, charging continues rather than the station dying.
     This means the cutoff only works while firmware runs (including sleep,
     thanks to the hold) — **accepted by Mark 2026-11-16**; no hardware
     cutoff.
   - Report the cutoff state in every report.
6. **Measure, don't assume:** final average current is measured on the
   FireBeetle running from battery (Milestone 7). DevKitC readings are only
   useful for relative comparisons — its UART bridge and LEDs swamp the chip.

---

## OTA recommendation

**Do OTA, with two app slots, and design for it from Milestone 1.** The
station is on a pole; reflashing over USB means a ladder.

Partition table (4 MB), starting point — adjust after the M2 image-size
check:

```
# Name,   Type, SubType, Offset,   Size
nvs,      data, nvs,     0x9000,   0x6000
otadata,  data, ota,     0xf000,   0x2000
phy_init, data, phy,     0x11000,  0x1000
ota_0,    app,  ota_0,   0x20000,  0x1E0000
ota_1,    app,  ota_1,   0x200000, 0x1E0000
```

That is ~1.875 MB per slot. **Note: none of the existing 4 MB C6 projects in
this repo (MiniSplit, MiniSplitIR, ThreadRouter) use OTA** — they all use a
single 3 MB `factory` partition. If M4a picks plain Thread, the image should
be well under a slot; if it picks Matter, "Matter + two OTA slots in 4 MB" is
unproven — measure the image (`idf.py size`) before committing to this table.

**Mechanism:**
- **Trigger** (depends on the M4a transport):
  - B1 (direct MQTT): retained `weatherstation/cmd/ota` topic with firmware
    version + URL + SHA-256, read each wake; cleared by the device after it
    marks the new image valid.
  - B2 (relay): the relay's reply carries the same fields.
  - Matter: Matter OTA needs an OTA Provider on the fabric. Confirm what
    HA's matter-server offers before relying on it.
- **Download:** on an update, the device switches to rx-on-when-idle (stays
  awake, no SED polling delay), downloads over HTTP from wyse on the
  Thread interface, verifies the hash, reboots. Same idea as the old
  `wifionly_flag`.
- **DNS warning (from MiniSplit):** `esp_https_ota` goes through esp-tls,
  the same layer that failed to connect to an IP literal in MiniSplit
  (`getaddrinfo()` → `EAI_FAIL`). If it hits the same bug, fetch the image
  with a raw lwIP socket (or via the relay) and write it with the lower-level
  `esp_ota_begin/write/end` API, which needs no networking of its own.
- **The file has to be served from somewhere on wyse.** Before adding a new
  container, check whether an existing one (Caddy, the dashboard's web
  server) can serve a static `firmware/` directory on the LAN. If a new
  service is needed, follow repo `CLAUDE.md`: compose file written by a
  checked-in setup script, `restart: unless-stopped`, dashboard card and a
  port-table row in the same change. **Decided (Mark, 2026-11-16): reuse an
  existing web server** — check Caddy and the dashboard's server first; only
  add a container if neither can serve a static LAN-only `firmware/` dir.

Always enable app rollback (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`):
mark the new image valid only after it has joined Thread and delivered one
successful report.

---

## Pin plan (shared by both boards)

Same GPIO numbers on DevKitC and FireBeetle so switching boards is a
rebuild, not a code change. Keep all pin numbers in `include/board.h`.

Constraints (**VERIFY each against the ESP32-C6 datasheet/TRM before
wiring** — taken from memory and from the FireBeetle schematic extract):
- LP-core GPIO interrupts only on LP IO pins, GPIO0–GPIO7.
- ADC1 channels are on GPIO0–GPIO6 (the C6 has no ADC2).
- Avoid strapping pins GPIO8, GPIO9, GPIO15; avoid GPIO12/13 (native USB
  D-/D+). FireBeetle: GPIO0 = battery sense, GPIO15 = onboard LED,
  GPIO6/7 shared with the GDI display connector (free if no display),
  GPIO1 assignment unconfirmed — don't use it.
- DevKitC: GPIO8 = addressable RGB LED.

| Function | GPIO | Why |
|---|---|---|
| Battery sense (ADC) | 0 | FireBeetle onboard divider; stub on DevKitC |
| Wind direction (ADC) | 2 | ADC1, free on both |
| MUX common: LDR / UV (ADC) | 3 | ADC1, free on both |
| Wind pulse (LP IO) | 4 | LP IO; FireBeetle label LP_RX (LP UART unused) |
| Rain pulse (LP IO) | 5 | LP IO; FireBeetle label LP_TX |
| Anemometer power | 6 | Since 2026-12-06 (0.6.5): the anemometer's brown wire moved here from 3V3 so firmware can switch it (it draws 0.1–1.2 mA, M7). High = on, held through sleep; on all the time for now. After reset only the weak MTCK pull-up (~70 µA), too little to run it. Was the spare (thermistor cut 2026-11-25). P1 header "6" |
| Charge switch (cold cutoff) | 7 | Drives the RFP30N06LE gate in the PlusRoc's negative lead, high = charging. LP IO, held through sleep, see Power §5. 100K pull-up to 3V3 = charging by default |
| I2C SDA / SCL (BME280) | 19 / 20 | Both header rows have them: P2 labels them 19/20, P1 labels the same nets SDA/SCL. The BME280 lands on P2 19/20; the P1 SDA/SCL pins stay unused (see Pin check) |
| MUX EN (active low; also gates UV/LDR power) | 21 | External 100K pull-up (off), held in sleep — Power §4 |
| MUX SEL0, SEL1 | 22, 23 | |
| Moisture (digital) | 18 | 1M pull-down as before |
| Vane power enable | 1 | External pull-down (off), held in sleep — Power §4. Also powers the moisture sensor (2026-11-28) |

**Pin check (2026-11-25)** against the FireBeetle V1.1 schematic (headers
P1/P2) and the DevKitC-1 user guide (J1/J3):
- Headers on both boards: GPIO1–9, 15–23. FireBeetle has no GPIO10/11 (QFN32
  chip); the DevKitC doesn't break out GPIO14. FireBeetle GPIO0 is the
  onboard 1M/1M battery divider and is not on the header.
- **GPIO1 is free on the FireBeetle** — it only goes to the GDI connector's
  LCD_CS. (Was "unconfirmed" above.)
- **GPIO19/20 are on both rows** (Mark's photo, 2026-11-28). P1's silkscreen
  reads NC 7 6 15 NC 2 3 4 5 **SDA SCL** GND 3V3 **VIN**; P2 reads 17 16 8
  14 NC 1 18 9 **19 20** 21 22 23 NC GND NC 3V3 RST. SDA/SCL on P1 are the
  same nets as 19/20 on P2 (DFRobot pinout: SDA = GPIO19, SCL = GPIO20).
  The BME280 uses P2 19/20; the P1 SDA/SCL pins get no socket and nothing on
  their strips, since they'd short to the same signals. Before soldering,
  beep SDA↔19 and SCL↔20 with the board unpowered: each should read 0 Ω.
  P1's **VIN** is the pin the drawings and this file call VCC (the 5 V /
  solar input, printed protoboard column 5).
- Free digital pins after strapping 8/9/15 and the DevKitC console 16/17:
  1 and 18–23, all used. With the thermistor cut, **GPIO6 is the one spare**
  (taken for anemometer power 2026-12-06: no spare pins left).
- **Why the 74HC4051 stays (Mark, 2026-11-25):** ADC is GPIO0–6 only, and
  0/4/5 are taken (battery, wind, rain), and GPIO1 is a digital output
  (vane power), leaving 3 ADC pins (2, 3, 6) for 5 analog signals. Vane (2)
  gets its own; LDR + UV1–3 share the mux (3). An ADS1115 on I2C was the
  alternative (frees 21–23); not chosen.

**Datasheet check (2026-11-25, ESP32-C6 datasheet v1.6 + ESP-IDF 5.4.1
source).** The mapping works; these are the rules it depends on:
- **Strapping GPIO4/5 (MTMS/MTDI) are harmless:** they only select SDIO
  clock edges (Table 3-4), latched at reset; SPI boot needs only GPIO9=1
  (Table 3-3). A rain bucket resting closed at power-up is fine.
- **JTAG pins GPIO4–7 are free:** with unburned eFuses JTAG comes from
  USB-Serial/JTAG and GPIO15 is ignored (Table 3-7).
- **ADC:** ADC1_CH0–6 = GPIO0–6, no ADC2 (Table 2-9). ATTEN3 (12 dB)
  range 0–3300 mV, ±40 mV after calibration (Table 5-6) — battery divider
  ≤2.1 V and vane ≤3.3 V fit. Datasheet accuracy is with the radio off:
  read the ADC before the Thread exchange, not during it.
- **GPIO0/1 are the 32 kHz crystal pins**; the FireBeetle has no 32 kHz
  crystal, so they're free — but the LP timer then runs on the internal
  RC slow clock, which drifts with temperature. Scale gust intervals by
  the measured slow-clock calibration (`esp_clk_slowclk_cal_get()`).
- **Every GPIO floats in light sleep** unless held: ESP-IDF's
  `CONFIG_ESP_SLEEP_GPIO_RESET_WORKAROUND` (on in our sdkconfig) sets every
  pin's sleep config to disabled/floating. So the external pull-up on MUX
  EN (21) and pull-down on vane power (1) are **required**; the charge
  switch (7) must be `gpio_hold_en`'d; and **hold MUX SEL0/SEL1 (22/23) low** in
  sleep too — floating CMOS select inputs on an always-powered 4051 can
  draw current. All GPIOs on the C6 are holdable through deep sleep
  (`GPIO_HOLD_MASK`, `SOC_GPIO_SUPPORT_HOLD_IO_IN_DSLP`). Configure the
  pulse pins through `rtc_gpio_*` (LP IO), not `gpio_*`. Verify each
  line's sleep level with a meter in M5.
- **Reset states (Table 2-2):** GPIO18–23 have a weak pull-up *at reset*
  (MUX EN stays off — good). GPIO1 and GPIO7 have no pull, so the
  external resistors decide: vane off, charging on (fail-safe).
- **LP core:** wind and rain share one LP IO interrupt and the example's
  `ulp_lp_core_gpio_clear_intr_status()` clears all pins; read
  `rtcio_ll_get_interrupt_status()` first to tell GPIO4 from GPIO5.
- **Wind pull-up current:** the anemometer's NPN output sits low whenever
  the rotor stops in the "on" position; with the internal ~45K pull-up
  that's ~73 µA continuously. Use an external 470K–1M pull-up (like the
  rain pulldown fix) and measure the resting current in M3.
- **Sensor box power (checked 2026-11-25, FireBeetle V1.1 schematic):**
  - Header **VCC (P1 pin 1) is the 5 V/solar *input***, not an output.
    Q1 (AO3407, gate = VUSB, R11 pull-down) joins VCC to VCC1, the CN3165
    charger input; USB feeds VCC1 through D2. The battery reaches only the
    3V3 buck: VBAT → Q2 (AO3407, gate = VCC1, R10 pull-down) → TPS62A02,
    with D4 stopping VCC1 → buck back-feed. So **on battery alone VCC is
    ~0 V**, and it also drops whenever the cold cutoff opens the charge
    switch. **Never power sensors from VCC.**
  - **3V3 (P1 pin 2 / P2 pin 2) is always on** from battery or input:
    TPS62A02, EN tied to VIN, Vout = 0.6 × (1 + 453K/100K) ≈ 3.32 V. Feed
    the sensor box, BME280, vane and anemometer from 3V3. Below ~3.4 V
    battery the buck runs in dropout and 3V3 follows the battery.
  - **Everything runs on 3.3 V (Mark, 2026-11-25).** The PMS5003 was the
    only 5 V load — old readme: "VDD 3.3V which powers all sensors except
    for the PMS5003 (which is 5v) and LDR/UV which is an output pin". The
    74HC4051 (2–6 V) and GY-8511/ML8511 (2.7–3.6 V) are fine at 3.3 V, and
    3.3 V SEL logic is then within spec. The old readme's "Red - VIN" to
    the sensor box is wrong: Mark confirmed (2026-11-27) the box is already
    on the 3.3 V rail. Keep it there; it must stay on 3V3 (the 2N2907 PNP
    switch only turns off if its emitter is at the GPIO high level).
    Sensor box photo (2026-11-27): Perma-Proto with the 74HC4051 (NXP DIP),
    a 2N2907 PNP high-side switch for UV/LDR power, ~5 resistors, no
    regulator.

---

## Project layout

New top-level directory `WeatherStationThread/`, ESP-IDF, target `esp32c6`,
following MiniSplit's conventions (`build.ps1`/`flash.ps1`, `version.txt`,
`sdkconfig.defaults`).

```
WeatherStationThread/
  CMakeLists.txt
  partitions.csv
  sdkconfig.defaults              # shared: 4MB flash, LP core, OpenThread SED, PM, rollback
  sdkconfig.defaults.devkitc      # console on UART0 (bridge)
  sdkconfig.defaults.firebeetle   # console on USB-Serial/JTAG, battery ADC on
  include/board.h                 # pins + HAS_BATTERY_SENSE, per board via Kconfig/ifdef
  main/                           # HP core app
  ulp/                            # LP core program (C, replaces ulp_pulses.s)
```

Board selection: `idf.py -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.firebeetle" build`.

---

## Milestones

### M0 — Resolve open items
Done 2026-11-16 (see Decisions). M1 can start.

### M1 — Scaffold (DevKitC)
- ESP-IDF project, target esp32c6, 4 MB flash, partition table above.
- `board.h`, the three sdkconfig.defaults files, build/flash scripts.
- Blink + log over both consoles; confirm the secondary USB-Serial/JTAG
  console setting so the same build logs on the FireBeetle.
- **Status 2026-11-16:** scaffold written and built for the DevKitC
  (`build.ps1`; `-Board firebeetle` for the deploy board). App image 182 KB
  of a 1920 KB slot.
- **Done 2026-11-25 on the DevKitC** (MAC `AC:EB:E6:D2:94:0C`, recorded in
  `flash.ps1`; QFN40, 8 MB flash, chip rev v0.2). 4 MB image boots from
  `ota_0`; LED blinks; boot log and heartbeat appear on both ports — UART
  bridge (CP210x, COM10 on this PC) and native USB-Serial/JTAG (COM9).

### M2 — Sensors, awake (DevKitC)
- BME280 over I2C (forced mode). Dew point and heat index ported from the
  old handler.
  Board is the Adafruit BME280 (STEMMA QT version, photo 2026-11-27):
  wired to VIN, GND, SCK, SDI only, so SDO floats on the board's pull-up →
  **I2C address 0x77**, not 0x76. VIN takes 3–5 V through the board's own
  LDO and level shifters. It was on the old board's VCC (Mark,
  2026-11-27), which there was battery-or-USB; on the C6 VCC is the solar
  input only, so it moves to 3V3. At 3.3 V in, the LDO drops out
  and the sensor sees ~3.1 V: still in spec.
- ADC oneshot with calibration (curve fitting) for: wind direction, MUX
  (LDR + UV1–3, select via SEL0/SEL1, EN low), battery (DevKitC stub).
  Port the resample/tolerance logic from `ADCHandler` only if readings are
  noisy on the C6 — don't port it blindly.
- Wind-direction thresholds: start from the old table, then recalibrate —
  the C6 ADC's range/attenuation differs from the original ESP32.
- Moisture digital read: shares the vane's switched power. GPIO1 high, wait
  ~1 ms, read GPIO18, GPIO1 low. Never leave GPIO1 on between samples: DC on
  wet traces corrodes them.
- **Image-size check:** record the app binary size in this file. Matters for
  OTA slot sizing.

- **Status 2026-12-05 (station firmware 0.2.0; flashed and reporting 2026-12-06, now 0.3.1 — see M4 B1):**
  `main/sensors.c` reads everything with the old station's conversions
  (UV index, LDR lux, vane table converted to mV, dew point, NOAA heat index);
  `main/bme280.c` is the bench-tested driver. Mux channel order from the old
  code: 3 = LDR, 0 = UV1, 2 = UV2, 1 = UV3. Vane and moisture get GPIO1 power
  only during the read. Image 0x0AB910 = 702 KB (36 % of a slot).
  The report (`main/station.c`) is printed to the console as `REPORT {json}`
  until M4 exists. Fields: temperature, humidity, pressure, dew_point,
  heat_index, wind_speed/wind_gust (kn), wind_direction(+_label), vane_mv
  (for roof calibration), rain (in this interval), rain_tips, moisture, ldr,
  uv, uv1-3, battery, charging_enabled, low_battery_mode, interval,
  firmware_version, reset_reason, uptime, rloc16, parent_rssi.
  Also done: cold-charge cutoff (4/7 °C, `main/charge.c`; 34 °F / 40 °F for 2 h since 0.9.6), low-battery mode
  (3.55 V → 3600 s), GPIO pulse counting with the 2 s rain lockout
  (`main/pulses.c`, awake only until M3). The station also runs the M4a
  probes once after joining (`CONFIG_WS_REACH_AT_BOOT`), so flashing it
  answers M4a too.

### M3 — LP-core pulse counting (DevKitC)
- LP core program in C, based on `gpio_intr_pulse_counter`:
  - Wind (GPIO4): count falling edges; record the **shortest interval**
    between edges since last read (LP timer timestamps) for gust, matching
    the old `wind_low_tick_cnt` approach (Decision 9).
  - **Gust factor:** the old code had two fudge factors. `ULP.h`'s
    `GUSTFACTOR 2.3` turned ULP loop ticks (`ULPSLEEP` 40 µs) into real time —
    it corrected the old ULP loop's actual period, so **drop it**: LP timer
    timestamps are already real µs. Keep `WindRain.h`'s `GUSTFACTOR .225`
    (one pulse → rev/s) as the starting value, then check gusts against the
    old station side by side in M8 and retune.
    **Wrong, corrected 2026-12-07 (0.7.5):** the old ULP timed how long a
    pulse stayed *low*; both factors together turned that into a speed. The
    LP core times the gap between falling edges — a full pulse period — so
    gust = 1/(20 × gap) rev/s with **no factor** (GUST_FACTOR 1). With .225
    every gust was 22.5 % of the real value and came out below the average
    on the roof (0.7.4: gust 1.51 vs mean 2.57 kn). Still check against the
    old station in M8.
    **Superseded the same night (0.7.6, Mark: "switch to the three-second
    standard"):** gust is now the WMO/NWS definition, the highest 3-second
    average in the report period. The LP core counts pulses in 1-s slots
    (LP timer / ticks_per_s) and keeps the most pulses in any 3 consecutive
    slots (`wind_max3s`, cleared by the HP core each report); gust =
    max3s / 3 s / 20 × 3.4017 kn. No glitch filter (a 3-s average doesn't
    need the old 7×-mean one). The single-gap peak is still reported as
    `diag.peak_kn`. **Measured on the roof:** mean 0.96 / gust 3.40 / peak
    4.67 kn, then 2.60 / 5.84 / 8.43 kn (mean < 3-s gust < peak, as
    expected). (All 2x: both edges were counted until 0.8.1, see M8.)
  - Rain (GPIO5): count rising edges. **Lockout 2 s from the last counted
    edge** (measured 2026-12-05: two reed closures per tip, 50–100 ms apart;
    at 10 in/h a 0.0204 in bucket tips only every ~7 s). One count = one tip.
    Old code: `RAINFACTOR 0.0102` per pulse with `0.0204` commented out —
    consistent with it counting both closures. With the lockout, use 0.0204
    in per count (confirm against the old station in M8).
  - **Debounce in ms, not µs.** The example's debounce is ~0.6 µs; reed
    switches bounce for milliseconds. Ignore edges within N ms of the last
    counted edge (start ~5 ms rain, ~1–2 ms wind; tune on hardware). At
    20 pulses/rev a strong wind is a few hundred Hz — make sure the wind
    debounce window doesn't eat real pulses.
  - Shared counters read and reset atomically by the HP core each report.
- Verify counting continues across **both** light sleep and deep sleep.
- **Built 2026-12-06 (0.5.0, OTA'd via the HA trigger):** `main/ulp/main.c`
  on the LP core, one LP IO interrupt for both pins (status read before
  clear), LP-timer timestamps; lockouts 1 ms wind / 2 s rain
  (`main/pulse_pins.h`); monotonic totals the HP core differences in
  `pulses.c`. **Measured:** LP timer 157,616 ticks/s (≈6.3 µs/tick; the
  estimate was ~136 kHz). **Wind tested 2026-12-06 (0.6.5):** a hand spin
  between reports, with the HP core in light sleep, reported 1.66 kn /
  gust 6.43 kn. Rain (tip the bucket) not yet tested on the LP core.
- Bench test with a function generator or a second board toggling pins.

### M4a — Transport reachability test (do this first, before any M4 code)
**Why:** in MiniSplit, a direct MQTT client from a Thread-only C6 to mosquitto
was built and never connected (see `../MiniSplit/PLAN.md`, "Architecture
change, 2026-09-07"): esp-tls/lwIP did a DNS lookup even for IP literals
(`getaddrinfo()` returned `EAI_FAIL`), and OTBR's DNS64 only resolves public
names. Both failures were in the **name-lookup step**, not the network path.
This test checks whether the network path works when that step is skipped.

**Test:** a minimal ESP-IDF app on the DevKitC that joins `WilkieMatterNet`
(dataset from `ot-ctl dataset active -x` in the `otbr` container, written to
NVS, never committed). It uses **raw lwIP sockets** only — `sockaddr_in6`
filled by `inet6_aton`, no `getaddrinfo`, no esp-tls — and tries, against
each target address below:
- **TCP:** `connect()` to port **1883** (mosquitto). Success = connection
  established; then send a hand-built MQTT CONNECT packet and check for a
  CONNACK (that also proves the broker credentials).
- **UDP:** one datagram to a test port, plus a reply back to the device.

Target addresses, in this order:
1. **wyse's own IPv6 address** on the LAN/infrastructure link (`ip -6 addr`
   on wyse; prefer a stable ULA or another address routable from the
   Thread mesh). Try this first — it needs no NAT64.
2. The NAT64-embedded form of `192.168.15.30` (`c0a8:0f1e` appended to the
   NAT64 /96 prefix). The prefix is **not** the well-known `64:ff9b::/96` —
   otbr-agent computes it and `setup-nat64-jool.sh` re-publishes it; read the
   live value with `docker exec otbr sh -c "ot-ctl netdata show"`. Note this
   translates back to wyse itself (hairpin); whether Jool delivers that
   locally is unverified — that's what the test finds out.
3. The OpenThread CLI `ping` to both addresses, as a control.

On wyse: watch `docker logs mosquitto` (or `mosquitto_sub -v -t '#'`) for
the TCP/MQTT test, `nc -u -l -6 <port>` for UDP. Mosquitto must be listening
on IPv6 for target 1 — check its listener config in `setup-mosquitto.sh`
before concluding a failure is a routing problem.

**Built 2026-12-05** (`.uild.ps1 -Board firebeetle -Reach`, `main/reach_test.c`;
not run yet — the board was unplugged). Targets, all read from wyse that day:
wyse's mesh-local EID `fd1f:fc7c:a447:8dcd:2cbb:d195:a14c:25ef`, its OMR
address `fde9:1db9:683f:1:f4f1:dd5b:9a71:81aa` (wyse is the border router, so
it sits on the mesh's routable prefix — no NAT64 needed), and NAT64
`fde9:1db9:683f:2::c0a8:f1e`. mosquitto (docker-proxy) and the dashboard
server (8085) both listen on `[::]`. Each target gets MQTT CONNECT on 1883
(no credentials: a "not authorized" CONNACK still proves the path), UDP to
47001 (needs a responder on wyse during the test) and HTTP GET on 8085 (the
OTA download path). Dataset in gitignored `sdkconfig.defaults.secrets`.
Image with OpenThread: 0x98580 = 624 KB, 32 % of a 1.875 MB slot — two-slot
OTA fits.

**Result, measured 2026-12-06** (station 0.2.0 on the FireBeetle, on USB on
the bench, parent RLOC 0xe400, parent RSSI −43; probes run once after
joining):

| Target | MQTT 1883 | UDP 47001 | HTTP 8085 |
|---|---|---|---|
| 1. mesh-local EID `fd1f:…:25ef` | ok (CONNACK 5, not authorized) | FAIL* | ok (200) |
| 2. OMR `fde9:1db9:683f:1:…:81aa` | ok (CONNACK 5, not authorized) | ok | ok (200) |
| 3. NAT64 `fde9:1db9:683f:2::c0a8:f1e` | FAIL (connect timeout 15 s) | ok | FAIL (timeout) |

\* The echo responder on wyse started a few seconds after this probe; target
2's UDP proves the path, so this FAIL isn't a real result.
The name-lookup step is skipped (raw sockets, IPv6 literals), and **TCP to
mosquitto works directly from the mesh**. TCP through NAT64 hairpin doesn't,
and doesn't need to. **→ Option B1 (direct MQTT to the OMR address).** The
OTA check that followed fetched the manifest over Thread and got HTTP 404,
as expected (nothing published yet).

Picking the transport from the result:
- **TCP to 1883 works (either address) →** M4 Option B1: direct MQTT with a
  custom esp-mqtt transport. Preferred.
- **TCP fails but UDP works →** M4 Option B2: UDP relay on wyse.
- **Neither works →** stop and tell Mark; default to M4 Option A (Matter),
  the proven route in this house.

### M4 shared requirements (B1 and B2)
- **Thread:** OpenThread SED on `WilkieMatterNet`.
- **Home Assistant:** ~~MQTT discovery. Retained config at
  `homeassistant/sensor/weatherstation/<id>/config`~~ (superseded
  2026-12-06: YAML MQTT sensors in `homeassistant-config`, config as code)
  for every field, with device class and units (wind in **knots**, rain in **inches**, pressure,
  temperature, humidity, lux, UV index, battery V, charge cutoff), grouped
  under one HA device. State on `weatherstation/state` as one JSON object.
  Set `expire_after` so stale data shows unavailable. Republish discovery
  config on boot and when the firmware version changes, not every cycle.
- **Payload:** the fields from the old `/weather`, `/wind`, `/rain`, `/admin`
  posts minus PMS and cap/boost fields, plus battery voltage,
  charge-cutoff state, firmware version, reset reason, Thread
  RSSI/LQI and parent RLOC16.
- **Report interval:** `CYCLETIME` configurable via Kconfig and overridable
  remotely (B1: retained `weatherstation/cmd/config`, see M4c; relay reply in
  B2). **Default 120 s** (Decision 8).
- **Night interval (Decision 8):** 22:00–06:00 local, report every
  **600 s**. The device has no reliable clock (no SNTP: same name-lookup
  problem as MQTT), so **Home Assistant owns the schedule**: an automation
  publishes the retained config at the night start/end times (HA helpers,
  default 22:00/06:00, M4c), and once at HA start for whichever period it is. B2: the relay applies the
  same schedule in its reply. Matter fallback: HA writes the interval
  attribute instead. The device just uses the latest interval it was given.
- **Low-battery mode (Decision 10):** below a battery-voltage threshold
  (old firmware: 3.55 V → 1.5 h sleep), stretch the report interval; start
  with 3.55 V / 3600 s, hysteresis back to normal ~0.1 V higher, both
  Kconfig. The interval used is the **longest** of the remote (day/night)
  interval and the low-battery interval. LP-core counting continues regardless, so no wind/rain pulses
  are lost — they're reported in the next (longer) cycle. Report the mode.
- **Credentials:** dedicated mosquitto user for the station (see
  `setup-mosquitto.sh`; password from wyse's `.env`, never the repo or a
  placeholder). Stored in NVS or a gitignored sdkconfig fragment.

### M4 Option B1 — Direct MQTT, custom transport (preferred)
- Use `esp-mqtt`, but **not** its built-in `mqtt://` transport (that path
  goes through esp-tls → `getaddrinfo()` → the MiniSplit failure).
- Create a custom transport: `esp_transport_init()`, then
  `esp_transport_set_func()` with your own connect/read/write/poll/close
  callbacks. `connect` opens an `AF_INET6` socket and `connect()`s straight
  to the M4a-proven IPv6 literal (kept in Kconfig/NVS), no name lookup.
  Pass the handle in `esp_mqtt_client_config_t.network.transport`.
  Note: the client takes ownership and destroys it in
  `esp_mqtt_client_destroy()` — don't free it yourself. Verify the exact
  callback signatures against the ESP-IDF version in use.
- Per report cycle: connect → publish state (QoS 1) → read retained
  `weatherstation/cmd/config` (settings + OTA, M4c) → disconnect → sleep. Don't hold
  the TCP session across SED sleep. Measure how long the connect/publish
  cycle keeps the radio awake (it's several round trips over a sleepy
  link — temporarily raise the SED poll rate during the exchange if it's
  slow).
- ~~Device publishes its own HA discovery config.~~ Superseded 2026-12-06:
  HA sensors are YAML (config as code), see status below. No new service on wyse.

**Status 2026-12-06 (station 0.3.0):** `main/mqtt_report.c` does the
custom transport (raw `AF_INET6` socket to `CONFIG_WS_MQTT_HOST`, wyse's OMR
address) under esp-mqtt, `disable_auto_reconnect`, and per report:
connect → publish `weatherstation/state` (QoS 1, retained) → PUBACK →
disconnect. A new OTA image is confirmed once it has delivered a report.
Credentials: mosquitto user `weatherstation`, added by
`setup-mosquitto.sh --users-only` (password generated on wyse into
mosquitto's `config/users.env`, copied into the gitignored
`sdkconfig.defaults.secrets`). **Measured 2026-12-06** (FireBeetle on USB,
bench, parent RSSI ≈ −43): reports arrive on wyse every 120 s; one
connect → publish → PUBACK → disconnect takes **794 ms** (radio always on,
no SED polling yet). Image with esp-mqtt: 0xCC210 = 836 KB, 43 % of a slot.
Wind/rain counts from an undelivered report carry into the next one
(0.3.1). Not done yet: the retained `weatherstation/cmd/#` topics
(interval, OTA). **HA entities: config as code (Mark, 2026-12-06)** — MQTT
sensors defined in YAML in `Wyse5070DebSetup/homeassistant-config`, deployed
with its `deploy.sh`; the station publishes **no** discovery config
(replaces "Device publishes its own HA discovery config" above).
  **Deployed 2026-12-06:** `packages/weather_station.yaml` (33 entities,
  `sensor.weather_station_*`; rain total that skips the retained replay,
  rain rate, daily/monthly/yearly rain meters, online sensor) and the Weather
  dashboard (`dashboards/weather.yaml`, /dashboard-weather); device in the Roof
  area. All entities confirmed live via the HA API. The old SmartThings
  station (`sensor.roof_weather_device_*`) still feeds Home and the MiniSplit
  outdoor temperature until M8.

### M4c — Station settings and OTA trigger from HA (Mark, 2026-12-06)
Replaces `weatherstation/cmd/interval` above: every setting that controls
when the station reports or sleeps is set in Home Assistant, and the OTA
trigger rides on the same message. Built together.

**HA side** (`packages/weather_station.yaml`, config as code; the helper
*values* are HA state, not code, covered by the nightly HA backup per
`homeassistant-config/README.md`):
- Helpers, shown on the Weather dashboard:
  - `input_number`: day interval (default 120 s), night interval (600 s),
    low-battery threshold (3.55 V), low-battery interval (3600 s), and the
    SED poll period (default 30 s, Decisions).
  - `input_datetime` (time only): night start (22:00), night end (06:00).
  - OTA: the version to install (text), set when an image is published.
- One automation computes the settings that apply *now* and publishes them
  as one retained JSON message to `weatherstation/cmd/config`, e.g.
  `{"interval":600,"low_batt_mv":3550,"low_batt_interval":3600,"ota":"0.3.2"}`.
  Triggers: night start, night end, any helper change, HA start.

**Station side:**
- Each report's MQTT session subscribes to `weatherstation/cmd/config`
  (QoS 1) after the publish, waits briefly for the retained message, then
  disconnects. **Verify first:** that esp-mqtt reliably delivers the
  retained message inside this short session, and what the subscribe adds
  to the 794 ms cycle — measure both and record them here.
- **Clamp every value** to safe limits (intervals 60–3600 s, threshold
  3.3–3.9 V; bad or missing fields keep the previous value) so a typo in HA
  can't drain the battery. Report the values in use (`interval` already is;
  add the others) so the dashboard shows what the station actually applied.
- Keep the last values received in RAM (NVS optional, decide when built);
  Kconfig defaults only after a reboot with no broker.
- Interval used = the **longest** of the remote interval and the station's
  own low-battery interval. Low-battery detection stays on the station
  (only it knows its voltage); HA only sets the thresholds.
- OTA: when `ota` differs from the running version, read the manifest and
  update (as today). **Backstop:** also check the manifest after every
  Thread join and once a day (the 30 min poll goes away), so a broken
  command path can't strand the station (Decisions: OTA trigger).
- Changes take effect at the next report: up to the current interval
  (10 min at night, 1 h in low-battery mode).

**Built 2026-12-06 (0.4.0/0.4.1):** `main/settings.c` (clamps: intervals
60–3600 s, threshold 3300–3900 mV, poll 5–300 s; RAM only), subscription
in `main/mqtt_report.c` (waits ≤ 1.5 s after the SUBACK), OTA trigger in
`station.c` (`ota_maybe_check`: HA request once per version, backstop after
every Thread join and every `CONFIG_WS_OTA_BACKSTOP_H` = 24 h). HA:
helpers, `binary_sensor.weather_station_night_schedule`, automation
`weather_station_publish_settings`, "applied" sensors and a Settings
section on the Weather dashboard; initial helper values set once
(`history/weather-station-settings-2026-12-06.md`). `publish-ota.ps1` sets
the OTA helper after publishing.
**OTA rule fixed in 0.4.1:** install only a manifest version that is
*newer* than the running one, or exactly the version HA requested (so a
downgrade has to be asked for). 0.4.0 updated on any *different* version
and, flashed over USB, downgraded itself to the 0.3.1 still in the
manifest on its first Thread join (observed 2026-12-06).

 In light
sleep as a Thread SED the station stays attached; its parent holds frames
for it and delivers them at the next data poll. So a packet sent to the
station's IPv6 address (e.g. UDP from wyse) would reach a small listener
on the station within one poll period, and could trigger "report now" or
"apply config now". Unverified: wyse → station traffic (M4a only tested
station → wyse), and the cost of keeping a listener. Not possible if M5
picks deep sleep (detached between wakes). Revisit if the next-report
delay turns out to matter.

### M4 Option B2 — UDP relay (fallback if only UDP works)
- **Device:** each report cycle, send one JSON datagram (raw lwIP socket,
  IPv6 literal from M4a), wait briefly for the relay's reply, retry up to N
  times, then sleep. Keep the payload within one datagram — measure it.
- **Relay on wyse:** small service (Python, pinned versions) that receives
  the datagram, validates an HMAC in the payload (the relay port is on the
  LAN), publishes to mosquitto (including HA discovery), and replies with an
  ack + interval + "update available" flag.
- Deploy per repo `CLAUDE.md`: compose file written by a checked-in setup
  script, `restart: unless-stopped`, dashboard card and a port-table row in
  the same change; show logs before calling it live.

### M4 Option A — Matter over Thread (fallback if M4a fails)
- Commission with `Wyse5070DebSetup/commission-thread-device.sh`, not the
  phone (repo `CLAUDE.md`).
- Standard clusters: Temperature, Relative Humidity, Pressure, Illuminance
  Measurement, Power Source (battery).
- No standard clusters for wind speed, wind direction, rain or UV (as far as
  the M0 research found — re-verify against the current Matter spec). Ask
  Mark how to carry them before building: e.g. the MiniSplit trick of
  borrowing a writable numeric cluster per value, or HA template sensors.
- Check image size immediately; this decides whether OTA fits (OTA section).

### M5 — Sleep strategy and power (DevKitC, relative numbers)
- Default: light sleep + automatic power management with the LP core
  counting, per Espressif's guidance that a standard SED should use light
  sleep (deep sleep forces a reboot and Thread re-attach every wake).
- Measure average current on J5 for: light-sleep SED, and deep sleep with
  re-attach every cycle. Pick the lower one that keeps reports reliable.
  Record both numbers here.
- **Built 2026-12-06 (0.6.0–0.6.3, OTA'd):** SED (`mode 0x04`, rx-on:no) with
  the poll period from HA (default 30 s; **measured** idle polls every 30 s),
  100 ms fast polling during the MQTT session and OTA; automatic light sleep
  (`CONFIG_PM_ENABLE`, tickless idle, peripheral power-down, 802.15.4 sleep,
  flash power-down, 1000 Hz tick — as ESP-IDF's ot_sleepy_device example);
  no-light-sleep lock around the sensor read (MUX settle waits); I2C
  `allow_pd`; one long wait between reports. **Measured:** MQTT session
  1.6–1.9 s (was 1.3 s rx-on); OTA download 352 s (was 237 s rx-on).
  **Observed:** the USB console drops between reports even with
  `USJ_NO_AUTO_LS_ON_CONNECTION`, which suggests the chip light-sleeps with USB
  attached too (unverified; the console reconnects at each wake). Not yet
  measured: sleep current (needs the meter on battery, M7); deep sleep
  alternative.
- **Bug, 2026-12-06 (0.6.0–0.6.3, the sleep builds; 0.5.0 was fine):** with
  peripheral power-down, the ADC set up once at boot read full scale after
  a sleep: in HA, battery 8.19 V (meter: 4.16 V) and illuminance 100000 lux.
  **From HA history:** in each version the first report after boot was right
  and every later one wrong, consistent with the first light sleep breaking
  it (cause inferred, not traced in the driver). Fixed in 0.6.4: the ADC
  is set up before each sensor read and released after (sensors.c
  `adc_open`/`adc_close`). **Confirmed** (OTA'd 22:45 UTC): four reports in
  a row, three of them after sleeping, read 4.15–4.17 V and 23–26 lux.

### M6 — OTA (DevKitC)
- Implement per the OTA section (image served by an existing web server on wyse). Test: update, bad image rollback,
  power loss mid-download.

- **Status 2026-12-05:** OTA engine written (`main/ota.c`): HTTP GET over a
  raw IPv6 socket to `CONFIG_WS_OTA_HOST` (an IPv6 literal, never a name),
  streams into `esp_ota_write`, checks size and SHA-256 from the manifest,
  `esp_ota_end` validates the image, then reboots into it. Trigger: the
  station polls `http://[wyse]:8085/firmware/weatherstation/manifest.json`
  right after joining and every 15 reports (~30 min) and updates when the
  version differs. A new image is confirmed once it has joined Thread and
  read the manifest (stand-in for "delivered one report" until M4); if it
  can't within 10 min it reboots and the bootloader rolls back. Serving:
  the dashboard's nginx already serves `/mnt/data/appdata/dashboard/html`,
  so a `firmware/weatherstation/` folder there needs no config change
  (`setup-dashboard.sh` only copies index.html, so redeploys keep it).
  `publish-ota.ps1` copies the image + manifest there.
  **Update 2026-12-06:** confirmation is now "delivered one report over
  MQTT"; `publish-ota.ps1` approved and run; update 0.3.0 → 0.3.1 tested on
  the FireBeetle (Decisions: "OTA tested end to end"). Still to test: bad
  image rollback, power loss mid-download.
  **Tested 2026-12-06:** (1) bad image: 0.6.2 built with the test hook
  (gitignored `main/ota_test_break.h`, never reports) installed, rebooted
  after 10 min, the bootloader rolled back to 0.6.1, and 0.6.1 refused to
  reinstall 0.6.2 ("rolled back earlier") although HA still requested it.
  (2) reset mid-download: esptool reset ~100 s into the 0.6.3 download
  (~28 %); the board restarted (uptime reset), downloaded 0.6.3 again from
  0 % after rejoining (join backstop) and confirmed it. The console missed
  the boot right after the reset (USB re-enumerating), so "it booted the
  old image" is inferred from the restart and the fresh download. A real
  power cut wasn't tried (needs unplugging); a reset leaves flash in the
  same state.
  (3) power loss mid-download, by accident (2026-12-06, 0.6.3 → 0.6.4):
  the 0.6.4 download started 22:35:23 UTC (nginx log); Mark unplugged USB
  at ~22:39 and the board restarted (uptime 0, still 0.6.3), downloaded
  again from 22:39:36 and booted 0.6.4 at 22:45. **Observed once:**
  unplugging USB with the battery attached reset the board, where it should
  have carried on from the battery. Not yet known why (power-path dip at
  the switchover?); worth repeating with the meter on VCC.

### M7 — Port to FireBeetle
- Build with `sdkconfig.defaults.firebeetle`. Verify battery ADC on GPIO0
  against a multimeter and calibrate the divider factor.
  **Measured 2026-12-06:** meter 4.16 V on the battery; the station
  reported 4.16–4.17 V before the sleep bug (M5), with the default x2 and
  `WS_BATTERY_CAL_PERMILLE` 1000. That's within one 10 mV step, so no
  calibration needed (an assumption: the meter and the reports weren't
  taken at the same moment, and the reading is one point near full).
  **Sleep floor, measured 2026-12-06 (0.6.4):** **2 mA** between reports
  (µCurrent Gold 1mV/mA range + DMM, and the bench supply's own meter
  agree). Setup: bench supply 4.0 V into the battery connector (P4), USB
  unplugged, sensor board attached. ~10x the ~0.2 mA the Power estimate
  assumed (light sleep 180 µA, datasheet): ~48 mAh/day from the floor
  alone, ~2 weeks on 800 mAh with no sun (calculated). Cause not known yet;
  candidates: chip not light-sleeping (a held PM lock or periodic wake),
  the BME280 board's regulator, the FireBeetle's regulator or charger.
  Report-time current not measured (too short for the DMM).
  Setup problems on the way, for next time: with **5 V** into the battery
  connector the board reset about every 30 s and read "battery 5.0 V";
  at 4.0 V it stayed up. Earlier, pulling USB with the battery connected
  through the µCurrent also reset it (cause not pinned down).
  **Where the 2 mA goes (same setup, by elimination).** Update, same
  evening: **anemometer measured alone** (µCurrent in its brown 3V3
  lead): **0.1 mA idle, ~1.2 mA when the cups stop in an "on" position.**
  So it's confirmed as the position-dependent part. **Floor with the
  anemometer lead open: 0.4 mA (measured)** — board 0.3 + the rest of the
  sensor side ~0.1 (BME280 board LDO etc.). So there's no second drain; the
  earlier 1–2 mA totals were rough (partly read in V on auto-range).
  **Sleep floor = 0.4 mA + anemometer 0.1–1.2 mA = 0.5–1.6 mA.**
  Anemometer moved to GPIO6 power (0.6.5): floor moves with cup position
  again (Mark), and a spin between reports came through as wind 1.66 kn,
  gust 6.43 kn (23:50 UTC report) — **wind counting on the LP core across
  light sleep confirmed**, with real pulses (M3).
  **HA switch tested (0.6.6, 2026-12-07 00:13–00:20 UTC):** helper off →
  the next report still on (applied after it), the one after showed
  "anemometer": false and no wind speed/gust (HA: unknown); helper on →
  same one-report lag, then wind values again. The report carries
  `"anemometer"` (applied state); wind is left out whenever it was off for
  any part of the span, and turning it on restarts the wind span. Not
  measured: the floor while off (expected ~0.4 mA). Earlier steps:
  - Sensor board's 3V3 disconnected: floor ~0.3 mA (FireBeetle + chip in
    light sleep; close to the 257 µA estimate's chip + board part).
  - BME280 unplugged: still ~2 mA, so not the BME280.
  - GPIO22/23 (MUX SEL) 0 V, SDA/SCL 3.3 V, GPIO21 (MUX EN) 3.3 V, GPIO1
    (vane power) 0 V during sleep: all in their intended states.
  - Turning the anemometer cups moves the floor between ~1 and ~2 mA.
    So the anemometer draws ~1 mA extra in some rest positions (inferred:
    an internal pull-up or LED on its NPN output; our 1M pull-up only
    passes ~3 µA), and probably most of the remaining ~0.7 mA all the time
    (inferred, not separated: measure with the µCurrent in its 3V3 lead).
  - Cost (calculated): floor 1–2 mA → 24–48 mAh/day, ~2.5–5 weeks on
    800 mAh with no sun, instead of ~6.
- Wire the power path: panel → PlusRoc (5 V) → charge switch → VCC (P1
  pin 1); LiPo on battery connector (P4); sensors on 3V3.
- **Measure average current on battery** with a meter in series. This is the
  number that counts. Record it here.
- Confirm console via USB-Serial/JTAG reconnects after wake (or accept no
  console and rely on reported diagnostics).
- Weatherproof enclosure; reuse the existing sensor wiring harness where
  possible (see wiring section of the old readme).
- **Drawings:** schematic `docs/wiring/schematic.html` (https://claude.ai/artifact/V2VC1sKuLB2ycN9ddvPRSK) and protoboard layout `docs/wiring/protoboard.html` (https://claude.ai/artifact/3dSLxHkozqiZrfZhQFSF1c). The FireBeetle plugs into sockets on the protoboard as a backpack (2026-11-28):
  P2 socket in row b, P1 socket in row i, both straight female headers.
  Measured from Mark's photo of the FireBeetle on the board (2026-11-28): pin
  rows about 23.1 mm apart, board rows b to i about 22.4 mm (center gap about
  2.8 holes). The ~0.7 mm left over is taken up by leg play in the holes:
  plug the headers onto the FireBeetle, push the P1 legs outward, and tack
  before soldering. (DFRobot's dimension drawing shows 24.1 mm, but its pads
  overlap the board edge; the real board doesn't match it.)
  Rails (2026-11-28): both inner rails GND, both outer rails 3V3, each fed
  from the FireBeetle pin next to it through the strip's free hole outside
  the FireBeetle (row a/j). Pull resistors go straight from those holes to
  a rail. The three that cross the inner GND rail to reach 3V3 (a8, j17,
  j11) lie flat over Kapton tape on that rail (as built, Mark 2026-11-28):
  resistor coatings aren't rated insulation and the bare leads pass close
  to the rail. The harness comes in from underneath and lands straight in the
  FireBeetle strips (five of them under the FireBeetle, soldered with it
  unplugged), so only the charge gate (GPIO7) needs a jumper under the
  FireBeetle; the PlusRoc yellow goes straight into the VCC strip (j5).
- **Rewire list** (old FireBeetle ESP32 DFR0478 → FireBeetle 2 C6). Colors
  are from the old readme; confirm each one with a meter before moving it,
  and tag every wire with its old GPIO before pulling it off the header.
  The old board's header is labelled D/A numbers, not GPIOs (Arduino
  variant `firebeetle32`): D2=25, D3=26, D4=27, D7=13, D8=5, D9=2, A0=36,
  A1=39, A2=34, A3=35.

  | Wire (old readme) | Old | New | Change |
  |---|---|---|---|
  | BME280 Blue (SDA) | 21 | 19 | |
  | BME280 Blue/White (SCL) | 22 | 20 | |
  | BME280 Orange / Orange-White | VCC / GND | 3V3 / GND | Mark, 2026-11-27: was on the old board's VCC (battery-or-USB rail, 3.5–5 V), not 3.3 V as the readme says. Must move: the C6 board's VCC is the 5 V input only, 0 V on battery |
  | Anemometer Blue (NPN pulse) | 14 | 4 | Brown 3V3 (confirmed on the 3.3 V rail, Mark 2026-11-27), Black GND unchanged; Green unused |
  | Rain White (pulse) | 26 | 5 | Swap the 10K pull-down on the perma-proto for 1M |
  | Vane Yellow (signal) | 36 | 2 | |
  | Vane Blue (3.3 V, confirmed Mark 2026-11-27) | 3V3 | 1 (`PIN_VANE_PWR`) | Add an external pull-down (100K) |
  | Moisture White | 13 | 18 | 1M pull-down stays |
  | Moisture power | 3V3 | 1 (`PIN_VANE_PWR`) | No wire of its own: spliced to the vane Blue in the harness, so it already switches with the vane (bench test, Mark 2026-12-05; this is the old readme's "+ splice"). Nothing lands in d13 |
  | Sensor box Black (MUX EN) | 27 | 21 | Add 100K pull-up to 3V3 (none in the old wiring) |
  | Sensor box White (SEL0) / Yellow (SEL1) | 2 / 5 | 22 / 23 | White is on header label D9 = GPIO2 = old `MUX_SEL_0` (Mark, 2026-11-27); so Yellow is D8 = GPIO5 = SEL1 |
  | Sensor box Blue (MUX out) | 34 | 3 | |
  | Sensor box Red (power) | 3V3 | 3V3 | Already on 3.3 V (Mark, 2026-11-27; readme's "VIN" is wrong). No change |
  | Cap divider 10K/10K → 39 | 39 | — | Remove (caps gone) |
  | VCC divider 2K4/3K3 → 35 | 35 | — | Remove; C6 board has its own on GPIO0 (and the 2K4/3K3 divider draws ~0.7 mA) |
  | PMS5003 Brown, Green, Green/White | 5V, 16, 25 | — | Remove |
  | MiniBoost EN | 12 | — | Remove with the MiniBoost |
  | Charge switch gate | — | 7 | New (power §5) |

- **Bench test (2026-12-05).** `.uild.ps1 -Board firebeetle -Bench`, then
  `.lash.ps1 -Board firebeetle` (first flash reads the factory image back for
  `-Rollback`). `main/bench_test.c` prints one line a second (input levels,
  wind/rain counts raw and after a lockout, vane/mux/battery mV, BME280) and
  takes keys: `v` GPIO1 vane+moisture power, `e` mux enable, `0`-`3` mux
  channel, `c` charge switch, `t` auto charge toggle, `s` I2C scan, `r` reset
  counts, `p` pause. With no USB host at boot it toggles the charge switch
  every 10 s by itself, LED = switch state. Order:
  1. Unpowered: 3V3 and VCC must not beep to GND. PlusRoc and battery off.
  2. FireBeetle on USB in its sockets. Idle line: vpwr=0, wind in=1 (1M
     pull-up), rain in=0, moist=0, mux off, chg on. Both 3V3 rails ~3.3 V.
  3. `s`: device at 0x77; BME280 values near room.
  4. Spin the anemometer: wind count rises, stops with the cups.
  5. Rain, board side: tap a jumper from 3V3 to GPIO5's strip, one count per
     tap. Gauge side (no FireBeetle): meter beep across Red/White, one beep
     per tip. Then beep White to GPIO5's strip once.
  6. `v` on, turn the vane through each direction: record the mV table
     (start of the C6 calibration, M2). `v` off: near 0 mV.
  7. Moisture: wet it with `v` off. moist=1 means always-on power (Mark
     suspects this, 2026-12-05); moist=1 only after `v` means switched.
  8. `e` on, `0`-`3`, cover / light each sensor: each channel moves alone;
     `e` off drops all to ~0.
  9. Charge switch last: meter VCC (j5) on USB alone first (unknown whether
     USB 5 V reaches VCC). PlusRoc no-load ≤ 6.0 V. On: charge LED, record
     FET Vds. Off: charge LED out, board runs on. Battery mV vs meter.
  Record results here.
  **First run (2026-12-05 evening, FireBeetle MAC 10:BD:A3:A2:02:F0, on USB,
  sensors outdoors):**
  - Mux works: EN on, ch0-2 (UV) 1-5 mV (dark), ch3 (LDR; old code SEL0=SEL1
    high) 1614 mV; EN off floats. ch3 differing proves SEL0 and SEL1 both work.
  - Anemometer counts in real wind; raw edges ~1.4x counted (edges <1 ms
    apart): noise or bounce on the 1M pull-up — look at it in M3.
  - Battery reading 4230 mV (uncalibrated x2).
  - BME280: no answer. SDA=0 SCL=0 with internal pull-ups off, so the
    Adafruit board's own pull-ups aren't there: board unpowered or not
    connected.
    Fixed by Mark the same evening: found at 0x77 (chip id 0x60), SDA=SCL=1
    before the driver; 16.5 C, 1020.8 hPa, 93 %RH.
  - Vane: 560-940 mV drifting, no change with GPIO1 on/off: GPIO2 floating
    (Yellow not reaching it, or the vane not connected).
  - Moisture: moist=1 throughout, GPIO1 on or off. Old readme: the sensor
    has only Black (signal, 1M pull-down) and White, its top end on a
    "splice" in the vane cable — so its power shares another wire. Not yet
    proven which; check after the vane is fixed.
    Later that evening Mark fixed the vane wiring; vane and moisture both
    work. The moisture sensor is spliced to the vane Blue (GPIO1), so it is
    switched as planned; Mark: leave it that way.
  - Rain: board side works — Mark shorted the gauge's leads by hand, 20
    counts with the 50 ms lockout (raw edges far higher, as expected from a
    hand-made contact). The gauge's reed switch is bad: Mark is replacing it
    (2026-12-05). Retest with a real tip after, and check raw vs counted
    per tip to set the M3 debounce.
    Retest with the new reed (same evening): every tip closes it **twice**,
    the second closure 50–100 ms after the first (logged gaps 99, 53, 50, 68,
    67 ms). With a 50 ms lockout some tips counted double (5 tips → 8). With
    a **2 s lockout from the last counted edge**: 5 tips → 5 counts, raw 10.
    Mark: firmware fix, lockout can be huge since tips are very slow.
  - Charge switch (2026-12-05, PlusRoc on a supply + battery + USB).
    First try: FET gate not connected to GPIO7 (h28 read 0.5 V either way);
    Mark fixed it. Then toggling GPIO7 every 10 s: VCC 5 V with the FET on,
    4.1 V with it off — so the FET does switch the PlusRoc. But with the
    battery unplugged and the FET off, the battery sense still read 4.216 V:
    **USB feeds the charger** through an on-board diode (the 4.1 V on VCC is
    most likely USB minus that diode, not battery back-feed). So with USB
    attached, charging never stops; not yet shown that it stops without USB.
    Test: USB out, PlusRoc + battery in, RST (no host → 10 s auto toggle,
    LED = switch), meter VCC: ~5 V on, ≤ battery off.
    Still to measure: FET Vds while actually charging — M5.
  - Battery sense: 4.204–4.232 V (x2, uncalibrated) with a full battery, and
    4.216 V with the battery unplugged (charger output on USB). Compare
    with a meter on the battery connector to calibrate (M7).

### M8 — Deploy and retire the old station
- Run side-by-side with the old station for a few days if possible; compare
  temp, wind and rain.
- Then remove the SmartThings Edge weather driver usage, and move the old
  Arduino project to an `archive/` note or delete it — **ask Mark first.**
- **On the roof since 2026-12-07 ~00:05 UTC** (panel + battery; Mark).
  **Measured link** (parent RSSI in reports): bench -39 to -54 dBm on
  router 0xe409; roof -48 to -74 dBm (mostly ~-70) after switching to
  router 0x2801 at 00:38. Reports all arrive. 0x2801 is the station's own
  address, a child of router 0x2800 = the MiniSplit (found 2026-12-14,
  see 0.9.3 below).
- **OTA on the roof:** the 0.7.0 download (00:34) broke when the station
  switched parents mid-download (rloc 0xe409 → 0x2801, RSSI -69/-74), and
  0.6.6's one-try-per-version rule left it. **0.7.1** allows up to 3
  attempts per HA-requested version (one per report) after a failed
  download or no server; a version not offered / rolled back still isn't
  retried. 0.7.1 then installed in one go (00:46–00:52, RSSI -66/-67).
- **Wind counter not running on the roof (2026-12-07), fixed in 0.7.4:**
  wind read 0 since the move although the cups turned (Mark). 0.7.2 added
  report diagnostics (`diag`: pulse counts, LP-core running flag, pin
  levels): `lp_running` false, wind pin toggling 1/0, anemometer power pin
  1 — so the anemometer and wiring were fine and the LP core had never
  started. 0.7.3 (stop the LP core before loading, self-restart when found
  stopped) still failed: 4 restarts, none ran. 0.7.4 holds the
  no-light-sleep PM lock while the LP core is loaded/started (pulses_init,
  and pulses_take's self-restart): it started on the first try and counted
  1875 and 945 pulses in the next two reports, across light sleep.
  **Cause inferred, not traced:** automatic light sleep (on since
  power_init, before pulses_init) powered the peripheral domain down during
  pulses_init's short waits and the LP core start didn't take. 0.6.5's
  start worked by chance. Wind wasn't counted from ~00:05 to 02:40 UTC.
  Kept in 0.7.4+: the `diag` object in each report, the self-restart (count
  in `diag.lp_restarts`), and the boot log on `weatherstation/log`
  (retained, last ~1.5 KB; OpenThread lines left out from 0.7.5).
- **LDR and UV read 0 on the roof (2026-12-07), diagnosing in 0.7.7:** the
  first daylight on the roof (10:00 local, sun 15° up) still gave 0 lux and
  UV 0 on all three sensors; same since the move (measured, HA history).
  Lux 0 means the LDR channel read < ~170 mV (daylight should be ~1.5-3 V),
  UV 0 means < 100 mV: all four mux channels near 0 V. The mux code is
  unchanged since 0.6.4, which read 23-26 lux indoors, so the shared path
  (sensor-box cable: Black EN/power, White/Yellow SEL, Blue out) is the
  suspect (guess, not checked). 0.7.7 adds to `diag`: `ldr_mv`, `uv_mv`
  [UV1, UV2, UV3], and the LDR channel re-read with the internal pull-up
  (`mux_pu_mv`) and pull-down (`mux_pd_mv`). Reading them: ~3300 / ~0 = the
  line isn't driven (Blue open, or mux output open); both low = mux
  unpowered and clamping the line (EN/power); both near `ldr_mv` = the mux
  drives the line and the sensors themselves read ~0.
  **Result (0.7.7 installed 10:17 local, measured, two reports):** ldr_mv
  1-3, uv_mv 39-72, mux_pu_mv 764-779, mux_pd_mv 1-2. The pull-up only gets
  the line to ~0.77 V, so something loads it: either an unpowered mux
  clamping through its input diodes (~one diode drop), or a powered mux
  with the LDR's 10K bottom resistor and no supply at the LDR's top
  (10K vs the ~45K internal pull-up gives ~0.6 V). Both mean the sensor box
  has no supply when EN is low (**wrong, corrected below**).
  Later (11:40-11:52, measured): UV1 0.10-0.17, UV3 up to 0.07 (uv_mv
  98-115, just over the formula's 100 mV offset; 40-70 mV in the morning)
  while ldr_mv stayed 2 and mux_pu_mv 776.
  **Correction (Mark):** the UV channels follow the light (bench dark 1-5
  mV, roof night ~0, midday ~100 mV, each channel different), so the box
  is powered and the mux switches. Only the LDR channel is dead: ~0 V,
  and ~0.77 V with the pull-up, which fits the 10K bottom resistor still to
  ground with the LDR (top) open: LDR failed or its leg/supply connection
  broke on mounting (inferred; check the LDR's continuity). It read
  1614 mV indoors on the bench (2026-12-05).
  **Fixed (Mark, 2026-12-09):** station taken off the roof ~18:50 local,
  LDR repaired downstairs, back on the roof ~19:08. Indoors it read 3 / 16
  / 48 lx (18:59-19:03, measured), so the LDR channel works again;
  daylight reading still to check (it's dark on return). Reports kept
  coming every ~2 min throughout, no reboot (uptime continuous). The
  handling tipped the rain bucket 4 times (0.02 in at 18:51 and 18:53,
  0.04 in at 19:07 = **0.08 in of false rain**; first logged as 0.06 from
  state changes, which hid the 18:53 report). Removed 2026-12-09 ~19:35:
  today/month/year meters calibrated to 0.04 / 0.40 / 0.40 in (were 0.12 /
  0.48 / 0.48); `sensor.weather_station_rain_total` left at 0.48 (it's a
  running count), its long-term statistics sum lowered by 0.04 from the
  18:00 hour and 0.04 from the 19:00 hour (recorder adjust_sum_statistics)
  so the rain-per-day chart doesn't show them. The meters' calibrate looked
  like a meter reset to the recorder, which added the new value to their
  sums (month/year +0.40, today +0.04); those were taken out the same way.
  Checked after: all four sums 0.40 from 18:00 on, 12-09 daily change
  0.04 in (measured). The 5-min statistics for 18:00-19:05 dip a little
  (adjustments start on the hour); they expire after ~10 days. Direction after remounting: same spread of positions as
  before (eyeballed); vane alignment not re-checked.
- **Sensor box test (0.7.8 + HA, 2026-12-07):** Weather dashboard ->
  "Sensor box test" tab. Same plumbing and limits as vane calibration mode
  (shared 15-min session, starts at the next report; `mux_live` in the
  settings): the station holds EN low (box powered) for the whole session
  so the supply can be metered, and publishes `{"ldr_mv","uv_mv",
  "mux_pu_mv","mux_pd_mv","lux","uv"}` to `weatherstation/mux` every second
  (20 ms settle per channel instead of 100). EN is released when the
  session ends and after every report regardless.
- **Gusts look too high (Mark, 2026-12-07), diagnosing in 0.7.9** (all wind
  values in this entry are 2x; see the 0.8.1 entry below): over
  the first day the 3-s gust ran 2.3-3.4x the report's mean (median per
  wind band, measured from HA history), e.g. 2-min reports with mean 6.3-8.6
  kn and gust 19-24 kn (diag: 4553-6189 pulses, max3s 341-422, peak 31-44
  kn). Open exposed sites are usually ~1.4-2x (general figure, not
  measured here). Mount (Mark): on a pole on the chimney, cups ~6 ft above
  it, highest point for 200+ ft, so rooftop turbulence is unlikely. Same
  scaling as the old station (20 pulses/rev, 1.75 m/s per rev/s: Makerfabs
  demo comment; the wiki datasheet link is dead [2026-12-17: wiki moved to
  wiki.makerfabs.com/Anemometer.html, same figures]); the ratio doesn't depend
  on it. Ruled out: slot length (LP timer tracks wall time within 0.4%,
  from the last-boot drift), contact bounce (shortest gaps 4.6-6.7 ms).
  Not ruled out: dropped pulses (low mean), spurious pulse bursts (bench:
  raw edges ~1.4x counted on the 1M pull-up). Mean at 15:48 was about half
  of KWALAKEF40's (KWALAKEF40 turned out to be an outlier: see the
  2026-12-09 neighbour comparison below).
  **0.7.9 adds "Wind live"** (HA switch on the Weather dashboard's Sensor
  box test tab; same 15-min live session): the LP core logs every counted
  gap (LP ticks, uint16, 384-entry ring = what fits in the 4 KB LP memory)
  and the HP core sends them every second to `weatherstation/windlive` as
  `{"seq","ms","n","rej","lost","tps","g"}` (`g` = base64 uint16 LE gaps,
  `rej` = edges the 1 ms lockout ignored, `lost` = ring overruns). Every
  report's `diag` also gets `wind_rejected` (lockout rejects, ever). From the
  gaps: per-second counts, 3-s and one-revolution (20-gap) gusts, glitch
  patterns (alternating short/long gaps), and the true pulses per
  revolution (a gap pattern repeating every N pulses).
  **First wind live capture (0.7.9, 2026-12-07 16:12-16:16, measured):**
  12,774 gaps over 251 s, mean 8.4 kn. Counting is clean: no isolated
  short gaps, 1 gap ~2x its neighbours (a dropped pulse) in 12k, 2 lockout
  rejects. Gusts are real changes in rotation: max over 2 / 10 / 20 / 100
  pulses = 31.1 / 30.0 / 29.7 / 28.0 kn (a noise spike would only show in
  the shortest windows). 120-s windows: 3-s gust 2.2-2.6x mean, 5-s gust
  2.1-2.4x, 1-rev gust 2.7-2.9x. **Gaps alternate long/short** (~1.5:1;
  autocorrelation lag 1 = -0.80, lag 2 = +0.94): the signature of counting
  both edges of an uneven square wave, i.e. 40 counts per revolution and
  every speed 2x too high (inference). The old station counted edges and
  halved them (ULP.cpp `/ 2`); this code asks for falling edges only
  (LP_IO_INTR_NEGEDGE = 2, written straight to the pin's int_type), so if
  so, it's the chip. One ring overrun (402 gaps lost at one sample).
- **0.8.0 (2026-12-07, Mark: ASOS method, every gust shown, no filter):**
  gust = highest 5-s average in the report period (LP core: 5 x 1-s slots,
  `wind_max5s`); average = the last 2 minutes (LP core: 12 x 10-s bins
  tagged with their bin number, read against the LP timer from the HP
  core; whole-period average if unavailable). diag adds `gust3_kn`,
  `mean_period_kn`, `mean2_ms`, `max5s_pulses`, and **`wind_pin_high`**:
  counted pulses where the pin already read high again (~0 if only
  falling edges count; ~half if both edges do). Gap ring cut to 256
  (LP memory: 464 B left for the LP stack).
- **Both edges counted: every wind speed was 2x (0.5.0-0.8.0), fixed in
  0.8.1 (measured 2026-12-07 16:40):** 0.8.0's `wind_pin_high` found the
  pin already high at exactly half the counted pulses (2182 of 4364, 6763
  of 13527): the C6's LP IO interrupt fired on rising edges too despite
  LP_IO_INTR_NEGEDGE. 0.8.1 skips any wind edge that finds the pin high
  (`wind_pin_high` now counts the skipped rising edges). **All wind speeds,
  gusts and peaks in HA history and in the notes above from 0.5.0 to 0.8.0
  are double the true value**, including the M3 roof numbers, the 25.3 kn
  gust of 2026-12-06 20:52 (really ~12.6 kn) and the wind live capture.
  The gust-to-average ratios are unaffected (both halve). The long/short
  gap alternation was the low/high halves of the square wave (~40/60).
  Rain unchanged (Mark: don't adjust it twice): it counts rising edges
  with a 2 s lockout and 0.0204 in per count; a falling edge 50-100 ms
  after a closing one falls inside the lockout. Open question, not acted
  on: the bench's "two reed closures per tip, 50-100 ms apart" may have
  been the close and open edges of one closure; the per-tip value still
  needs checking in real rain (M8).
  **Confirmed (0.8.1 installed 16:56):** skipped rising edges match the
  counted pulses (3010 vs 2996 in one report; 6291 vs 6294 in total), LP
  counter running; first full reports: mean 4.0 / 4.8 kn, 5-s gust 12.6 /
  11.6 kn, 3-s 14.1 / 11.5, peak 19.1 / 15.8.
- **Rain per tip checked against airports (2026-12-08, measured):** 8
  tips 09:03-10:08 = 0.16 in at 0.0204 in/tip; Boeing Field / Renton /
  Sea-Tac / Paine 0.18 / 0.23 / 0.28 / 0.14 in over 08:53-10:53
  (api.weather.gov hourly precip). At 0.0102 it would read 0.08 in, below
  all four, so 0.0204 per counted tip looks right (one event; the open
  question above is answered for now).
- **Wind checked against neighbours and airports (2026-12-09, measured):**
  half-hour means/max gusts 12:00-14:30 local, S-SW wind. Yours: mean 2-6
  kn, gust 7-20 kn, 235-280°. Nine Weather Underground stations within
  1.2 km (api.weather.com pws observations; KWALAKEF29/KWAKENMO37 no
  data): mean 0-4 kn, gust 2-13 kn, mostly 150-225°. Airports (Boeing
  Field, Sea-Tac, Paine, Renton; api.weather.gov): mean 7-23 kn, gust
  16-31 kn, 160-200°. **KWALAKEF40 is the outlier:** mean 15-19 kn with
  gusts only ~1.4x the mean and direction 135-139° all day (00:00-14:30)
  while every neighbour's swung; reads like a stuck vane and a different
  speed calculation (guess), so don't use it as the reference. Yours reads
  highest of the real neighbours, as expected for the chimney pole, and
  well under the open airport sites; gust/mean ~2.5-3x is the same as the
  neighbours' (e.g. 2/13, 2/8 kn), so sheltered-site turbulence, not a
  counting fault (inference). Speed calibration (1.75 m/s per rev/s) still
  unverified: no nearby station is exposed like this one. **Direction runs
  ~40-60° clockwise of both neighbours and airports** (theirs agree with
  each other). This is with HA's +65° `weather_station_vane_offset`
  applied (set 2026-12-07 from one day's comparison; see the comment in
  homeassistant-config packages/weather_station.yaml), not the bare vane
  calibration. Against Boeing Field / Sea-Tac / Paine hourly obs (airport
  >= 8 kn, ours >= 3 kn, steady direction over the 30 min before), ours
  minus airport with the offset: 12-06 evening -40° (n=7), 12-07 +65°
  (n=23), 12-08 +34° (n=24), 12-09 +63° (n=2); median of all +44° (n=56,
  measured). So the +65° looks like an overcorrection since 12-07 (~+20°
  would centre it), but the first evening disagrees by ~100° and the daily
  spread is wide (8-position vane, local terrain). **Offset changed +65 ->
  +20 (Mark, 2026-12-09 ~14:50 local);** re-check against the airports after a
  few windy days.
- **Pulse counting and wind vs airports re-checked (2026-12-17 ~20:00 local,
  0.9.6, measured; Mark: wind feels low).** Three reports' diag: each
  report's counted pulses = its skipped rising edges (2079/2079,
  1867/1866), so no falling edges missed; since boot (31 h) 1,301,369
  counted vs 1,301,923 rising edges skipped (0.04 % apart);
  `wind_rejected` 37 ever, `lp_restarts` 0, no LP errors, anemometer power
  on. Counting is fine. Hourly mean vs median of Boeing Field / Sea-Tac /
  Paine / Renton (api.weather.gov), hours with airports >= 8 kn: ours ~0.19x
  the airports on 12-14 (n=20) and 12-17 (n=7), 0.11-0.55 on days with
  2-4 such hours; about the same as the 12-09 comparison (2-6 kn vs 7-23),
  so no drop. Low readings are the sheltered site. Speed calibration (1.75
  m/s per rev/s) still unverified, as above.
- **Anemometer datasheet (2026-12-17, read from wiki.makerfabs.com/Anemometer.html
  and the MSE02WIND store page):** power 5-30 V DC; NPN(R) pulse output
  (RL 5.1K), PNP output = inverse; 20 pulses = 1.75 m/s at 1 rev/s,
  resolution 0.0875 m/s per pulse/s (matches the firmware's scaling);
  accuracy +/-(0.2 + 0.03 V) m/s (V undefined, presumably the speed); range
  0-70 m/s; -20 to 60 C, 0-80 %RH. **Not given:** starting speed, minimum
  supply, sensor type. **This station runs it at ~3.3 V (GPIO6), below the
  5 V minimum.** It counts fine at 3.3 V; whether a low supply drops pulses
  isn't covered by the rising/falling edge check (that only sees pulses the
  sensor makes). Evidence against (measured 12-07 wind live, 0.7.9): 1 gap
  ~2x its neighbours in 12,774, i.e. no missing-pulse pattern. A capture now
  would re-check it on 0.9.6.
  **Re-checked (2026-12-17 20:13-20:28 local, 0.9.6 wind live, measured):**
  19,963 gaps over 880 s, 877 messages, no sequence gaps, 0 lockout rejects,
  0 ring overruns; mean 3.9 kn, single-gap speeds 1.7 / 4.8 / 11.6 kn
  (p5/median/p95), max 19.3 kn. **No gap over 1.4x or under 0.6x the mean
  of its two neighbours** (0 of 19,961), so not one missed pulse at 3.3 V;
  gaps 8.8-408 ms. No per-revolution pattern (autocorrelation has no peak
  at lag 20). The low readings aren't the supply voltage.
- **Rain rate (2026-12-08, Mark):** the HA per-report rate (rain x 3600 /
  120 s) could only read 0 or multiples of 0.61 in/h (one tip per 2-min
  report); real rates that morning were ~0.15 in/h (hour) to ~0.5 in/h
  (5 tips in 12 min). Replaced in HA by **"Rate (last 60 min)"** (sum of
  the last hour's reports, a trigger-template list). **0.8.2 adds "Rate
  (now)"**: the LP core keeps the LP-timer ms of the last two counted tips
  (`rain_last_ms`/`rain_prev_ms`, written before `rain_count` goes up; the
  HP core reads all three until two reads agree); the report sends
  `rain_rate_now` = 0.0204 in x 3600 / max(gap between the last two tips,
  time since the last), 0 when the last tip is 30 min old or the gap before
  it was over 30 min (first tip of a shower: bucket may have been part
  full), plus `rain_gap_s` / `rain_age_s` (-1 = not enough tips). The 2 s
  lockout caps it at ~36 in/h. LP memory after 0.8.2: .bss ends 0x50000E60,
  400 B left for the LP stack (was ~464).
- **0.9.0: averaged wind direction (Mark, 2026-12-10).** Until 0.8.2 the
  direction was one 5 ms vane snapshot per report, snapped to 8 points.
  0.9.0 reads the vane every 5 s (task in sensors.c, own no-light-sleep
  lock, ADC/vane power behind a mutex shared with the report read and the
  live modes) and reported the vector mean of the last 2 minutes' readings
  (24; since 0.9.2 the primary 8-point instead, see below), unweighted: the ASOS method as far as the NWS docs describe it
  ("2-minute average of 5-second average wind directions"; no mention of
  speed weighting, not confirmed either way). No speed-weighted variant
  (Mark, 2026-12-10; **reversed 2026-12-16, see 0.9.6**). Fewer than 6 readings (boot,
  low-battery mode, where sampling pauses) -> the snapshot as before.
  diag adds `dir_samples`, `dir_steadiness` (mean resultant length, 1 =
  vane didn't move) and `dir_now` (the snapshot). Cost (estimate, not
  measured): ~6 ms awake per read at ~20 mA + the vane's ~0.06-0.25 mA
  (assumes a 10K fixed resistor; the vane's table was never measured) ->
  ~0.01-0.03 mA, ~0.2-0.6 mAh/day. The moisture sensor shares the vane's
  power, so it is now powered ~0.1 % of the time (was ~0.004 %). The C6
  LP core can't do this: ESP-IDF 5.4.1 has the LP ADC only on the P4
  (SOC_LP_ADC_SUPPORTED). Build: one Device Guard block on
  riscv32-esp-elf-ranlib.exe, the retry built fine (892,832 B).
  **OTA failed 2026-12-10 08:39-08:45 local:** three downloads (nginx log
  shows the GETs at 16:39:42, 16:42:14, 16:45:11 UTC), each over within
  ~30 s of a 260 s transfer, then the 3-try limit; still on 0.8.2. Link
  (measured, HA): parent RSSI -67..-72 dBm the evening after remounting
  (20-22 h), worse from midnight, -84..-91 by 04-08 h; switched parent
  0x2801 -> 0xe401 at 06:37, still -83..-90. Reports (short) get
  through; the long download doesn't. Cause of the drop not known.
  **Installed as 0.9.1 (same code, new version for 3 fresh tries),
  2026-12-10 11:49 local**, once RSSI was back to a steady -64..-67 dBm
  (measured, HA): first report 11:55 (uptime 0, firmware 0.9.1), second
  11:57 with direction 213 (220 on the boot report's snapshot).
- **0.9.2/0.9.3: primary wind direction (Mark, 2026-12-14, issue #40).**
  Readings are 8-point (`vane_direction` returns `best * 45`), so the
  vector mean of a wind flipping between two points reported a third one
  the vane hardly visited (N/E -> NE). `sensors_wind_dir_avg` now returns
  the point read most often in the 2-minute window (same ring, window and
  `VANE_MIN_N` fallback); tie: the point nearer the vector mean (Mark).
  diag adds `dir_mean` (the vector mean) and `dir_share` (fraction of
  readings in the winning point). HA unchanged. Built as 0.9.2 (893,296
  B, measured; +464 B), never installed: OTA 08:45 local failed 3 tries
  at parent RSSI -86 (nginx GETs 16:47:53, 16:50:43, 16:53:54 UTC, ~3 min
  apart against ~260 s for a full transfer; nginx logs the full size
  either way, it hands off to a proxy). Why each download stopped isn't
  known: the station logs that only on the serial console.
- **Why the link was bad (measured 2026-12-14, HA history + wyse docker
  log + `ot-ctl meshdiag`):** Dec 10-12 the station was 0x2c01, a child of
  wyse's border router itself, at -63..-67 dBm. The `otbr` container
  crash-looped 2026-12-12 14:12-15:41 UTC (175+ restarts, exit code 1:
  the MG24 dongle hung, and after Mark's replug Docker had made the missing
  by-id link an empty folder; fixed by hand, recovery automated in 8ddd0d5a); at 15:42 the station re-attached as 0x1403,
  child of the Spa Monitor, at -80..-94 from then on. OpenThread picks a
  parent only at attach; periodic parent search is compiled out by
  default (ESP-IDF 5.4.1), so it never moved back. Route then: border
  router 0x2c00 -> ThreadRouter 0xe400 -> Spa Monitor 0x1400 -> station.
  Router <-> device (each Matter node's neighbor table lists every router
  but itself): **Spa Monitor 0x1400 (also the Thread leader), MiniSplit
  0x2800, ThreadRouter 0xe400**, border router 0x2c00.
- **0.9.3: periodic parent search below -70 dBm (Mark, 2026-12-14).**
  `CMakeLists.txt` sets `OPENTHREAD_CONFIG_PARENT_SEARCH_ENABLE=1` and
  `..._RSS_THRESHOLD=-70` on the openthread component; OpenThread's
  defaults otherwise (check every ~9 min, after a search no other for
  10 h). Includes the 0.9.2 change. Image 894,320 B (measured, 55 % of
  the app partition free); ParentSearch symbols confirmed in the ELF.
  First OTA (09:31 local) failed the same way at -85. **Installed
  2026-12-14 17:46 local (01:46:16 UTC)**, second try, after Mark
  power-cycled the Spa Monitor: the station re-attached to the MiniSplit
  (0x2802, -78..-75 dBm) and HA's OTA helper was set to `0.9.3-retry1`
  for 3 fresh tries (the try counter resets only on a new requested
  string; set back to `0.9.3` after). Rollback image: 0.9.1 in
  `%LOCALAPPDATA%\fw-archive\10BDA3A202F0\ota-0.9.1\` and on wyse (point
  the manifest and the HA helper back at it). **Verified (measured, MQTT
  `weatherstation/state`):** second report (uptime 125) `dir_samples` 24,
  `dir_steadiness` 0.85, `dir_mean` 158, `dir_share` 0.46,
  `wind_direction` 180 (S), `dir_now` 180, vane calibrated. Not yet seen:
  a parent search actually switching parent (the station is at -75, below
  the threshold, so it should search; OpenThread logs that only on the
  serial console, so it shows as a new rloc16/RSSI in HA).
- **UV sensors: sun position for the blinds (Mark, 2026-12-15, issue
  #55).** The three UV sensors aren't three copies of one reading: one
  faces sunrise, one midday, one sunset, so comparing them says where the
  sun is (and whether it's out) for blind control. Which is which,
  **inferred from hourly peaks 2026-12-10..14, not checked on the box:**
  UV1 (mux ch0) = midday (largest all day), UV3 (ch1) = sunrise (strongest
  relative to UV1 at 09-11 h: 0.5-0.86 of UV1 vs 0.4-0.55 at 14 h), UV2
  (ch2) = sunset (~0.05-0.2 of UV1 at 09 h, ~0.5 at 14 h). Constants
  `UV_MIDDAY/UV_SUNSET/UV_SUNRISE` in `sensors.h`; fix them there if the
  box says otherwise. All three drop to ~0 by ~15 h in December while the
  LDR still sees light (low sun, and the 0.1 V offset in the index
  formula), so use the raw mV for the blinds.
- **0.9.4 (2026-12-15): humidity uncapped, UV fixed (issues #54, #55).**
  Humidity: `bme280.c` no longer clamps to 0-100 % (the datasheet's cap
  hid how far over 100 this BME280 reads); the report adds
  `humidity_raw` (16-bit ADC count). Dew point and heat index still use RH
  capped at 100. Humidity has read 100 % since the roof (and mostly 100 %
  on the old station in Oct-Nov; issue #54): the driver matches the
  datasheet, so it's the sensor (guess: drift or wet board).
  UV: the old `x 1.61` is gone (no source anywhere; readings were ~2x the
  EPA forecast, e.g. 2.07 on mostly cloudy 12-12 vs EPA peak 1 on 12-15);
  `uv` is now the midday sensor, not the max of three; the report adds
  `uv_sunrise_mv`, `uv_midday_mv`, `uv_sunset_mv`. HA adds "Sun on
  sunrise/midday/sunset side" (mV) and "Sunniest side" (none below 20 mV,
  a first guess); their ids are `sensor.roof_weather_station_sun_on_*` and
  `sensor.roof_weather_station_sunniest_side` (new entities take the
  device's current name). Index calibration still unverified (clear day vs
  EPA).
  **Installed 2026-12-15 08:46 local** (third download; the first two died
  at -81..-95 dBm, then 3 fresh tries via HA helper `0.9.4-retry1`).
  **First report (measured):** humidity **194.6 %** uncapped (raw ADC
  47677) at 39.3 F: the sensor is far off, not a few points high (#54).
  UV midday 0.17, sunrise/midday/sunset 90 / 141 / 39 mV, sunniest side
  "midday" (08:46, overcast).
- **0.9.5 (2026-12-15): parent-search backoff 10 h -> 30 min (Mark).**
  0.9.3's parent search worked (measured, HA): 16:31 UTC the station left
  the MiniSplit (0x2802, -93..-95 during the 0.9.4 download) for the
  ThreadRouter (0xe402, -84), then OpenThread's default 10 h backoff
  (`config/parent_search.h`) would have kept it there. `CMakeLists.txt`
  adds `OPENTHREAD_CONFIG_PARENT_SEARCH_BACKOFF_INTERVAL=1800`. No flapping:
  in better-parent mode `Mle::IsBetterParent` compares link-quality level
  (0-3) first, so it only moves for a clearly better link (read in the
  ESP-IDF 5.4.1 source). Cost: one Parent Request + a short listen per
  search, at most ~48/day and only below -70 (estimate, not measured).
  Risk: a switch mid-OTA breaks the download (it retries). Image 894,496 B.
  **Installed 2026-12-15 09:03 local** (second download try; nginx GETs
  16:49:57 and 16:54:14 UTC). Verified (measured, HA): reports every ~2 min
  after (uptime 0 / 125 / 247), parent 0x2803 (MiniSplit) at -83 dBm.
  Rollback: 0.9.4 in `%LOCALAPPDATA%\fw-archive\10BDA3A202F0\ota-0.9.4\`
  and on wyse. Still to see: a search moving it to a better parent within
  ~30-40 min when one is heard.
- **0.9.6: wind-weighted direction, calm, variable (Mark, 2026-12-16).**
  Reverses "No speed-weighted variant" (0.9.0 entry): Mark asked for it
  because wind round the house is variable (topography). Measured over the
  24 h before (HA history): 78 % of reports under 1 kn (median 0.5 kn) and
  directions spread over all 8 points (SSE 21, WNW 21, NNW 18, ESE 17, ...);
  one live report had 24 readings, 71 % NE (MQTT diag). Change in
  `sensors.c` `sensors_wind_dir_weighted`: each 5-s vane reading also
  stores its own 5-s mean wind, from the LP core's running pulse count
  (`pulses_wind_total`, 1 pulse in 5 s = 0.034 kn). A reading counts in
  proportion to that wind; **under 0.5 kn it doesn't count** (Mark). Each
  of the 8 points scores its own weight plus half of each neighbour's (a
  vane swinging N/NE in gusts settles on the stronger one); tie: nearer the
  weighted vector mean. **Calm** = fewer than 4 measurable readings (20 s)
  in the 2 minutes: `wind_calm` true, `wind_direction` = the last measured
  direction, `wind_dir_age_s` its age (-1: none since boot). No speeds
  (anemometer off, first reading after boot, LP counter restart) -> the
  0.9.3 unweighted point, without the new fields. New: `wind_calm`,
  `wind_dir_share` (fraction of the counted wind in the winning point);
  diag `dir_mode` (unweighted point), `dir_wind_n`, `dir_w_mean`; the
  0.9.0-0.9.3 diag fields stay for comparison. **HA:** "Wind from" shows
  "Calm", or "<dir> (variable)" when `wind_dir_share` < 0.4 (Mark: yes),
  attributes `calm`, `share`, `measured_s_ago`; new template sensor
  `sensor.weather_station_wind_arrow` gives the dashboard's From tile an
  arrow pointing toward where the wind comes from (circle when calm; Mark
  asked for a direction icon; first drawn downwind, flipped the same day
  because it read backwards next to "From"). Thresholds 0.5 kn / 4 readings / 0.4 are first guesses: check
  against a few days of diag. Not built into HA history: whether the
  anemometer starts turning at 0.5 kn (spec not checked; 2026-12-17: the
  Makerfabs datasheet gives no starting speed, see the datasheet note under
  2026-12-17).
  **Installed 2026-12-16 12:40 local** (first try; image 896,624 B, built
  from 789f4c69, with the cold-charge cutoff in the same 0.9.6). Rollback:
  0.9.5 in `%LOCALAPPDATA%\fw-archive\10BDA3A202F0\ota-0.9.5\` and on
  wyse. **Verified (measured, MQTT):** uptime 125: 0.29 kn mean, 7 of 24
  readings measurable, weighted NW (315), share 0.73, unweighted mode also
  315; uptime 248: 0.17 kn, 2 measurable -> `wind_calm` true, direction
  kept at 315 (age 123 s) while the 24 calm readings all sat at NE (45,
  unweighted share 1.0) -- the drift this change is meant to ignore. HA:
  "Wind from" = Calm (335 deg with the +20 offset), From tile shows the
  calm circle.
- **Brightness instead of lux (HA, 2026-12-16, Mark: relative is enough,
  issue #56).** Lux reads 48-491 at best; bright sun on 12-15 (11-13 h)
  **plateaued at ~2900 mV** (425-474 "lux"), the same as mostly cloudy
  12-12 (491), so with the 10K below the LDR the reading tops out near
  2.9 V (measured, back-calculated from stored lux). Inferred, not
  measured: the box's supply at the LDR is ~2960 mV (the 2N2907's drop),
  taking the LDR at ~200 ohm in sun (old readme). HA's "Brightness"
  (`sensor.roof_weather_station_brightness`) = 100 x log10(100K / R) / 3,
  R from `diag.ldr_mv` with 2960 as the top: night 0, dawn ~17, heavy
  rain midday ~46, cloudy ~69, bright winter sun ~86-88 %. Replaces
  "Light" on the Home and Weather dashboards; Illuminance stays for its
  history. Bright sun vs bright cloud stays hard to tell apart at the top
  (hardware: ~2.2K under the LDR would fix it; not needed yet). The
  UV sides on 12-15 matched the orientation inference: sunrise peaked at
  11 h, midday 11-12 h, sunset 14 h.
- **Known:** the first report after a boot uses the old direction table:
  the calibration only arrives with the first settings message (RAM-only
  settings). Store it in NVS to fix.
- **Vane calibration mode (0.7.0/0.7.1 + HA, 2026-12-07):** Weather
  dashboard → "Vane calibration" tab. The switch arrives with the settings
  at a report; the station then keeps that MQTT session open and publishes
  `{"mv","deg","dir","calibrated"}` to `weatherstation/vane` every second
  (max 15 min per go, not again until HA sends it off; HA also turns it
  off after 15 min). "Save <dir>" buttons store the live mV in
  `input_number.weather_station_vane_cal_<dir>`; all eight go to the
  station as `"vane_cal"` and apply at once (nearest recorded value wins;
  no mounting offset once calibrated; any 0 = old table + offset).
  **Tested:** streaming started within seconds of turning it on at 00:53
  (2277–2295 mV, vane parked at "S" on the old table).
  **Calibrated on the roof 2026-12-07 ~00:55–01:06 UTC (Mark, phone
  compass, vane tip toward each point), measured mV:** N 1084, NE 1192,
  E 1643, SE 2176, S 2342, SW 2525, W 562, NW 854 — rising W→SW, closest
  pair N/NE 108 mV apart. First report after: 1766 mV → E (90°). Kept as
  HA helper values (`input_number.weather_station_vane_cal_*`, in HA's
  backup), sent to the station with every settings message.
  Lessons, fixed in HA the same evening: the mode had been switched on at
  00:42 (before 0.7.1), so HA's 15-min auto-off fired at 00:57 mid-session;
  the live sensor then kept its last value and four points were saved with
  a stale 815 mV. Saves now need a sample from the last 5 s (else a phone
  notification). Not yet checked: the old 8-point table never had a
  roof-measured basis; whether the vane gives 8 or 16 positions (only the
  eight points were recorded).
- **Cold-charge cutoff retuned (0.9.6, Mark 2026-12-16).** 4/7 °C had kept
  charging off from 23:01 on 12-15 (air ~38.6 °F) through at least 12:20
  on 12-16 (42.4 °F, under the 44.6 °F re-enable) although the night's
  low was only ~36.4 °F (HA history, measured). New rule (`main/charge.c`,
  Kconfig `WS_CHARGE_OFF_DECI_C` 11, `WS_CHARGE_ON_DECI_C` 44,
  `WS_CHARGE_ON_HOLD_MIN` 120): off below 34 °F air; on again only once the
  air has been above 40 °F for 2 h without a break. Reasoning (not
  measured): while the air cools the lagging box is warmer than the air,
  so cutting at 34 °F air keeps the cell above 0 °C; the risk is a sunny
  cold morning, when the cell is still at the night's temperature, which
  the 2-h hold covers; the panel only charges by day, so night radiative
  cooling of the box hardly matters. A failed BME280 read keeps the state
  and restarts the hold. After a boot charging is on only if the first
  good reading is above 40 °F (no history), otherwise off with the hold
  starting then. Report adds `charge_on_in_s` (0 = charging, -1 = not
  above 40 °F, else seconds left); HA "Charging back on in". Still not
  measured: cell vs BME280 temperature (a probe on the cell would settle
  the margin), and how often 34-40 °F days keep charging off this winter.
- **Pressure checked against airports, sea-level sensor added (Mark,
  2026-12-20; HA only, firmware unchanged).** The station sends raw station
  pressure (no sea-level reduction; HA's own elevation is 0). Compared 240
  hourly obs 2026-12-10..20 (HA history) with Sea-Tac and Paine Field
  altimeter settings (IEM ASOS archive), interpolated by latitude
  (**measured**): after the NWS altimeter reduction the best-fit height is
  47.8 m; residual sd 0.24 hPa (0.007 inHg), gain 0.9997, daily mean
  residuals within ±0.2 hPa, no drift seen. The raw reading ran 5.45 hPa
  (0.16 inHg) below the airports. Ground is 47.2 m (USGS EPQS); the sensor is
  ~10 m higher on the chimney (**guess**), so the BME280 probably reads ~1 hPa
  high — the fitted 47.8 m absorbs both. New `sensor.roof_weather_station_sea_level_pressure`
  (packages/weather_station.yaml) with a `label` attribute (High >= 30.12,
  Normal >= 29.80, Mildly low >= 29.53, Low >= 28.94, Deep low; replaced the
  barometer-dial words the same day);
  the Weather dashboard's Pressure tile and both pressure graphs use it, with
  constant lines at 29.53 / 29.80 / 30.12 inHg. The 3 h trend uses raw
  `sensor.weather_station_pressure` (same change either way). The storm alert
  uses the sea-level sensor: red on a > 6 hPa/3 h fall or below 29.38 inHg
  (995 hPa), chosen on last winter's Sea-Tac obs (weather_automations.yaml).

---

## Parts to buy

- [x] PlusRoc PR4A063 12/24 V → 5 V converter (arrived 2026-11-27)
- [x] RFP30N06LE N-FET, TO-220 (charge switch, power §5): in Mark's kit.
      Replaces the AO3401 + 2N7002 and their SOT-23 adapters (2026-11-28)
- [ ] 100K resistors ×3: charge switch gate pull-up, vane power pull-down,
      MUX EN pull-up
- [ ] 1M resistors ×3: rain pull-down (replaces the 10K), moisture
      pull-down, anemometer pull-up
- [ ] EPLZON half-size breadboard PCB (have one, photo 2026-11-27)
- [ ] Female headers for the FireBeetle backpack: 1×18 (top row, P2, in
      protoboard row b) and 1×14 (bottom row, P1, in row i), standard. Only
      18 of the 32 pins are used, so short header can be cut into five
      pieces, 19 sockets in all (`docs/wiring/firebeetle_pins.html`,
      https://claude.ai/artifact/XX64qCr28vprrVwP6kd8xd, 2026-11-28):
      P2 cols 13–6 (8) and 4–2 (3); P1 col 17 (1), 13–10 (4) and
      7–5 (3), printed board columns. Each cut loses one socket. Plus
      male headers on the FireBeetle if not already fitted (2× 20-pin come
      with it).
- [ ] Stainless screws for the enclosures. Lids thread into brass inserts;
      size and count still to be measured from the existing screws.

---

## Decisions (Mark, 2026-11-16)

1. **Transport:** originally "plain Thread + MQTT". Revised the same day
   after reviewing MiniSplit's failed direct-MQTT attempt: M4a reachability
   test decides. Order of preference (Mark, 2026-11-16): direct MQTT with a
   custom esp-mqtt transport that connects to an IPv6 literal (skips the
   failing lookup) → UDP relay → Matter.
2. **Units:** wind in knots, rain in inches (`RAINFACTOR 0.0102` per tip).
3. **Hardware:** same anemometer, wind vane and rain gauge as the old
   station. Their quiescent current, 3.3 V operation and the vane resistor
   table still have to be **measured** in M2/M3. Record the results here.
4. **Cold-charge cutoff: add it.** N-FET charge switch (RFP30N06LE in the
   PlusRoc's negative lead since 2026-11-28) on held LP IO GPIO7
   after the PlusRoc converter (Power §3, §5; was buck EN until the
   converter choice on 2026-11-25).
   Firmware-only cutoff accepted, no hardware cutoff. **Revised
   2026-11-25:** battery thermistor cut; the cutoff uses the BME280 air
   temperature with extra margin (off < 4 °C, on > 7 °C). **Revised
   2026-12-16 (0.9.6):** off < 34 °F, on after > 40 °F for 2 h.
5. **Sensors:** keep all three GY-8511 UV sensors (report each, plus the
   max as `uv`) and the moisture sensor. **Changed in 0.9.4 (2026-12-15):**
   `uv` is the midday-facing sensor, not the max; the three face sunrise /
   midday / sunset for the blinds (see M8 "UV sensors: sun position").
6. **OTA images:** served by an existing web server on wyse (was open item B).
7. **Thread network:** OTBR's `WilkieMatterNet`, the one HA uses (was open
   item D). The SmartThings hub's `ST-3011356111` is not an option.

8. **Report interval:** 120 s by day; less often 22:00–06:00 (600 s, set by
   an HA automation) and on low battery (Decision 10); the longest applies.
   Was open item A; if the measured battery draw in M7 is too high, raise
   the day value.
9. **Gust:** keep the old shortest-pulse method (Mark: "it's working pretty
   good now"); recalibrate the factor per M3. Was open item E.
   **Changed 2026-12-07:** WMO/NWS 3-second gust instead (Mark: "Switch to
   the three-second standard"); the old peak stays in `diag.peak_kn` (M3).
10. **Low-battery mode:** yes, longer report interval below a threshold (M4
    shared requirements). Was open item F.
- **Publishing OTA images (2026-12-06, Mark):** copy them to wyse with scp
  (`publish-ota.ps1`). The git-only rule covers source and config; binaries
  may be copied.
- **OTA tested end to end, measured 2026-12-06:** 0.3.0 → 0.3.1 over Thread
  (FireBeetle on USB, bench, parent RSSI ≈ −43). Manifest read, 836,208 B
  downloaded into ota_1 in **243 s (≈3.4 KB/s)**, SHA-256 OK, rebooted into
  ota_1, first report delivered 1.75 s after boot, image confirmed. Not yet
  tested: rollback of a bad image (one that never delivers a report).
- **Wind units: knots (Mark, 2026-12-06).** Firmware reports knots from
  1.75 m/s per rev/s (3.40 kn); the old `WindRain.h` WINDFACTOR 3.91 was mph.
- **OTA trigger (Mark, 2026-12-06):** both. The manifest on wyse stays the
  description of the image (version, path, size, SHA-256). The trigger is a
  retained `weatherstation/cmd/ota` topic, read with `weatherstation/cmd/#`
  in the same subscription as the interval (built together with the cmd
  topics). Backstop so a broken MQTT command path can't strand the station:
  check the manifest after every Thread join and once a day; the 30 min poll
  goes away. Measured before deciding: one manifest check ≈ 0.8 s, about one
  report cycle. Unverified until built: esp-mqtt delivering retained
  messages within the short per-report session, and the subscribe's cost.
- **SED poll period: 30 s default (Mark, 2026-12-06),** Kconfig, and settable
  from HA via M4c. Power estimate: ~19 µA at 30 s (Power §2).

## Still open
- **Anemometer sleep current (2026-12-06, M7):** measured 0.1–1.2 mA
  depending on where the cups stop; the rest of the floor is 0.4 mA.
  **Now on GPIO6 (0.6.5), switchable from HA (0.6.6, 2026-12-06):**
  "Anemometer power" on the Weather dashboard (`input_boolean.
  weather_station_anemometer`, sent as `"anemometer"` in the settings JSON,
  applied after the next report). Still to decide: when to switch it off
  (night, low-battery mode — HA automations could do either), or replace
  it with a reed-switch anemometer.
  Options: accept it (capacity isn't the constraint, Power §2); replace it
  with a reed-switch anemometer (no rest current, LP core counts it the
  same way); or switch it off at night or in low-battery mode (loses wind
  then). Mark to decide.


New questions go here — ask Mark, don't guess.
