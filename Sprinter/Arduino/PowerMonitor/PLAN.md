# PowerMonitor plan: SmartShunt and one-battery screen

Status, 2027-01-01: stage 0 is done (running in the van, checked over one full charge). **Stage 1 is flashed (2027-01-01 15:51) but not yet confirmed in the van** (see "Stage 1: as built" below). Stage 2 is built, not flashed (see "Stage 2: as built"). The owner has bought a Victron SmartShunt 300A (2027-01-01); not installed in the van yet, on the bench at the PC. Firmware 4.2 (owner, 2027-01-01), Bluetooth GATT service turned on, Instant readout left on. For a PC session to build; the wyse helper doesn't build or flash.

Labels: *checked* = read in our code, the library source or Victron's own post. *Guess* = a starting number to tune. *Unverified* = needs the real device.

## Goal
- The main screen shows **one battery**: the pair's charge left, measured by the shunt.
- Pressing it shows **the two batteries separately**, like today, with each one's temperature and whether it accepts charge. Pressing again goes back.
- Four Bluetooth connections, held open: Renogy BT-2, SOK 1, SOK 2, SmartShunt. The SOK connections stay because the shunt can't see each battery's temperature, charge/discharge switches, heater or protection.

## Stages
Each stage is its own build and can be flashed alone.

| Stage | What | Needs the shunt? |
|---|---|---|
| 0 | Done 2026-12-28: battery gauge build (4e3ab020) flashed and checked, result in README | No |
| 1 | Flashed 2027-01-01 15:51 (build of d76633b4), reconnect in the van not yet confirmed: one-battery screen, using the gauge's estimate, marked "est"; fix the gauge reading low late in a charge; `BT2:` log line for the solar check | No |
| 2 | Fourth connection and shunt reader; the screen switches to measured values | Yes |
| 3 | Compare the shunt with the gauge and the BMSs | Yes, and one full charge |

## Stage 1: screen

**Pair view (default)**, in the space of the two bars (x 0-94, y 45-319; the sparkline and battery icon start to the right of it):
- One bar 63 px wide, title "Battery", percent above it.
- Below it: volts, Ah left, hours left, "full Nd". The last three are there today.
- "est" next to the Ah when the value is the gauge's estimate and not from the shunt.
- Before the shunt is in: percent = gauge Ah left / 200.

**Two-battery view**, after a press (*replaced 2027-01-01 by the battery screen, see "Screen rework" below*):
- Bat1 and Bat2 bars and percent as today. These are the BMS percentages, which miss small currents and read high (README, "Checking the BMS charge counters"), so title the view "BMS".
- Under each bar, one column per battery in font 1 (30 px fits 5 characters): volts, amps, temperature in F, then two dots: C (accepts charge) and D (can discharge). Green = on, grey = off, no dot = not received yet. "HEAT" in red if its heater is on.
- The pair's Ah and hours aren't shown here; there's no room.
- Goes back on a second press, or by itself after 2 minutes (guess).

**Touch**
- New `isBatteryRegion()`: the bar area (x < 95, y 45-319) **and** the battery icon at the bottom. Both switch the view.
- This replaces the icon's combined/1/2 cycling (`BatteryDisplayMode`), because the two-battery view shows the same facts at once. The icon always shows the pair: amps, average temperature, heater if either is on.
- The icon's C and D dots: green = both on, **orange = only one is on**, grey = both off. Today one battery refusing charge looks the same as both.

**Drawing**
- On a switch: clear x 0-94, y 45-319 and draw that view's titles and bar outlines again. Check whether `BarMeter` and `Text` remember their last value and skip redrawing; reset them if so.
- Returning from the BT2 detail screen or a long-press reset (`drawInitialScreen()`) must draw the view that was showing.
- Fix on the way: `batteryTemp` and `batteryAmps` are colored by the BT-2's status (Layout.cpp `updateLCD`). Use the shunt's or the SOKs' status.

**Solar amps** (do in stage 1, after the check)
- Charge = Renogy solar amps + alternator amps, and load = charge minus battery amps (`ScreenController::loadValues()`). Solar amps probably read low: on 2026-12-28 at 12:09, engine off, solar showed 4.13 A while the batteries took 4.34 A, so the load came out at -0.2 A. Likely cause (guess): register 0x0108 is the current at the panel's voltage, not the battery's.
- Check in good sun on the BT2 detail screen: solar volts well above the battery's, and volts x amps close to the watts shown.
- If so: solar amps = solar watts (0x0109) / battery volts (0x0101), skipped when battery volts is 0. Check the alternator the same way (0x0104-0x0106) before changing it; on 12-28 its amps roughly matched what the batteries took.
- This raises the charge, load and solar figures and the `Status:` line's solar amps, so note the date in the README.

**Check from the logs, 2027-01-01: not settled, so the fix is not in the stage 1 build.** From the `Status:` lines of 12-24 to 12-28 (measured; daytime, engine off, solar 1 A or more, all three devices current; 50 samples): the load came out negative in 2 samples, by 0.09 A (12-27 11:59) and 0.21 A (12-28 12:09), and positive in the other 48. Both are within one BMS current step (0.19-0.22 A) plus the time between the SOK and BT-2 readings in one snapshot, so a register that is right would give them too. The line has no solar volts or watts, so volts x amps vs watts can't be checked from it. Winter sun only reached 1-4.5 A.
- Stage 1 adds a `BT2:` line every 10 minutes: `bat=` (0x0101), `sol=` volts/amps/watts (0x0107-0x0109), `alt=` the same (0x0104-0x0106). One sunny day of it settles the question without standing at the screen: if `sol` volts are well above `bat` and volts x amps is close to watts, the amps are panel-side; then make the fix above (solar amps = watts / battery volts) in the next build.
- Found while checking (*checked*, by running the table setup): `BT2Reader`'s register table is indexed by description number instead of register count, so the table isn't sorted and registers from 0x010F up (today's Ah and Wh, charging mode, error flags, capacity, battery type) are never found and read 0 on the detail screen. 0x0100-0x010D, everything the main screen uses, are found. Not fixed in stage 1.

## Stage 1: as built (flashed 2027-01-01 15:51)
- Flashed over COM7 at the PC, MAC 90:70:69:90:5C:B8 checked, all four hashes verified. It booted, joined WiFi and restored the gauge from NVS (`hidden=11.43/0.12Ah`). At the PC none of the three devices connected in 3 minutes and all went into the 30-minute backoff (measured, serial). Probably out of range: the last `Status:` line before the board was unplugged (15:07, old build) had SOK2 and the BT-2 connected, and **SOK1 already disconnected**. Not confirmed until it reports from the van.
- Pair view as planned: one 63 px bar, "Battery", percent = gauge Ah left / 200, volts, Ah with a grey "est", hours, "full Nd". Bar and text grey unless both SOKs are current.
- Two-battery view: "BMS" title above Bat1 / Bat2 (y 46), then the bars as before. Columns: volts, amps (no decimal from 10 A up, to fit 5 characters), temperature F, C and D dots (green on, grey off, none before the first 0xF2 packet), "HEAT". A battery that isn't current keeps its last values in red, grey bar.
- Switching: a short press on x 0-94, y 45-319, or on the battery icon. Back on a second press, or after 2 minutes (`SPLIT_VIEW_TIME`, a guess). The view survives the BT2 detail screen and the long-press reset.
- Battery icon: always the pair (amps summed, temperature averaged, heater if either). C/D dots green = both, orange = one, grey = neither. Its amps and temperature are white only when both SOKs are current (was: the BT-2's status).
- Gauge fix from README "Bug, still open": while a battery reads 100% and charges, what it takes comes off its `hidden` Ah, not below 0. Replaying the 12-28 charge from the 10-minute `Status:` lines (rough: snapshots, and the replay only applies the new rule) gives 187 Ah at 17:29 where the firmware showed 166 and about 193 was in. What's left is mostly Bat2's 6 Ah hidden, which only goes once Bat2 reads 100%, and at full both reset to 0 anyway.
- Size (measured): 1,169,729 of 1,310,720 bytes (89%), 1.6 KB more than the gauge build. Output in `%LOCALAPPDATA%\arduino-builds\PowerMonitor` (PowerMonitor.ino.bin 1,172,160 bytes, 2027-01-01 15:14). Not yet checked on the screen: pixel positions, and 100 presses back and forth.
- The touch area x 0-94 includes the night sparkline's "Ah" number (it extends left of x 95), so a press there switches the view too. Harmless.

## Screen rework (2027-01-01)
- Main screen: bar + percent, and under it only the time left ("left"), or while charging (pair amps above `PAIR_CHARGING_AMPS`, 0.3 A, a guess) the time to full = Ah missing / charge amps ("to full"). " est" when from the gauge.
- A short press on the battery area or icon opens `BATTERY_DETAIL_SCREEN` (replaces the Bat1/Bat2 view): pair volts/amps/Ah on top, both BMSs side by side (charge, volts, amps, temp, cycles, capacity, C/D switches, heater, protection, last heard) and the four cell voltages small. Values redraw every second without clearing; a touch anywhere or 2 minutes returns. The BT2 detail screen also returns by itself after 2 minutes now.
- Cells: the 0xCC 0xF4 packet, parsed as 4 entries of `<cell 1-4> <mV u16 LE> <1 byte>` from byte 2 (from the sok-ble library; *not confirmed on our batteries*). The first one per boot is logged raw (`SOK<n> cells raw:`) to check it at the van.
- Flashed to the desk board: boots, WiFi up, no crash (serial).
- At the van (measured, serial + owner's photo, 17:40): BT-2 and both SOKs connect. **0xF4 cell layout confirmed**: SOK1 raw `ccf401eb0c0002ea0c0003ea0c0004ea0c000031` = 3.307/3.306/3.306/3.306 V, which adds up to its 13.225 V; SOK2 4 x 3.312 V vs 13.247 V. Pair volts and amps on the screen match the two BMSs (average, sum). Cycles, capacity (101.3 / 106.0 Ah), switches and protection are shown as the BMS sends them; not checked against anything else.
- BT icon fix: `setBLEIndicator(int)` passed BLEManager's 24-bit colors to LovyanGFX, which reads a plain int as RGB565 (colortype.hpp `get_fp_convert_src`, checked). Now mapped to the library's 565 colors and the first change logged; the log shows 0xFFFF00 (yellow) sent once the BT-2 connects (measured). Owner saw grey before; the new build's colour on screen not yet confirmed.
- "est" moved to after the percent ("81% est", only while the shunt isn't heard). Owner checked the main screen: "looks good"; BT icon yellow with the shunt missing ("icon is fixed").
- Time left: the 24 h average and the current draw side by side in font 2 ("avg | now"); time to full stays one value (no average charge rate exists). The "12d" at a 2 A draw came from the gauge's `load=0.56A` 24 h average (Papertrail, 17:19): 161 / 0.56 = 288 h.
- Then: the pair drawn red / grey bar when the shunt isn't heard (owner: "make the indication the same"); an "Est" line per battery (gauge percent = BMS percent minus hidden Ah); the long press that synced the shunt removed (owner). The automatic sync at both-full stays.

## Backoff and scan duty (2027-01-01)
From reading `BLEManager.cpp` before the change (not measured):
- The scan runs non-stop until all four are connected; a backoff only stops connect attempts, not scanning. So the 30-minute backoff saved no radio time, it only delayed reconnecting.
- Scan window was 100% unless only the shunt was missing (30%).
- A failed connect blocks `loop()` ~5-5.5 s, at most every 10 s per device, only while the device is seen advertising. SOK/BT-2 reads, the shunt keep-alive (3 s; drops after ~10 s, measured), the screen and the `Status:` line wait meanwhile: delayed, not lost. Notifications arrive on the NimBLE task.
- Unknown: whether a 100% scan window makes connected devices miss connection events (4 s supervision timeout). Needs a test with all four connected.

Change:
- All four devices: 3-minute backoff after the same 5 checks. Each has a phone app and refuses us while it is connected (measured for the shunt), so this brings a device back within ~3 min of closing its app. 3 rather than 2: a device that advertises but refuses costs ~5 s of blocked loop per try, so it now tries ~2.5 of every ~5.5 min.
- Scan duty: 100% only for the first 5 min after BLE starts while nothing is connected (`FULL_SCAN_TIME`), otherwise 30% (`SCAN_WINDOW_LIGHT`, a guess). Check at the van: all four connect at 30%, and how long a device takes to come back after its app closes.

## Health checks (2027-01-01)
Compare the SOKs, the shunt and the charger to catch something wrong (owner: "set this up using history you already have"). `src/battery/HealthChecks.cpp`. Each check is green / yellow (worth a look) / red (act now); yellow must hold 10 min, red 2 min, and either clears after 5 min of green.

**Where it shows**
- **The monitor is the requirement; HA and the email are additions** (owner, 2027-01-01). Every fault must fire and show on the board ("!!" + fault screen with evidence) with no WiFi, wyse or HA. The phone alert and Sunday email only add reach when the van is online.
- Each check is reported as **the fault, then the evidence** (owner, 2027-01-01): "Bat2 bad connection: gave 18% of a 9.1 A load (normal 42-75%); reads +45 mV vs Bat1 under load, +12 at rest".
- Screen: a warning triangle with "!" left of the BT icon, yellow or red (was a dot, then "!!"; owner 2027-01-01/02). Tap it (main or battery screen) for the **fault screen**: every active fault, red first, its name in its color and the evidence under it; a tap goes back, as does 2 minutes. The battery screen's title row also names the worst fault ("Bat2 bad connection +1").
- Papertrail: `Check: worst=<level> active=<id>:<level>,...` on every change and every 10 min (first one a minute after boot); `Check: <id> <level> <fault> | <evidence>` when one changes, and again for each active one every 10 min so wyse always has fresh evidence; `Check values: ...` every 10 min with the raw differences, to review the thresholds.
- wyse: the board POSTs the state over HTTPS on every change and every 10 min (see "Plan: van to wyse over DuckDNS"; until 2027-01-02 `Wyse5070DebSetup/setup-van-checks.sh` relayed it from Papertrail); HA `sensor.van_battery_checks` (packages/van_power_checks.yaml) sends one phone alert per red episode; `home_health_check.py` "Van batteries" lists yellow in the Sunday email. The van is online on trips and offline while parked (owner), so this works when it matters and is quiet otherwise.

**History used** (measured: Papertrail archives 2026-12-16 to 2027-01-01, 1,122 `Status:` snapshots, 377 with `Gauge` volts; script on wyse `/mnt/data/tmp/pm-history/analyze.py`):
- Bat1 - Bat2 volts, both under 1 A: median 15 mV, p95 21 mV. Everything over 50 mV (max 136) was at full, 14.4-14.5 V, where the batteries part normally. So volts checks only run below 13.6 V.
- BT-2 battery volts read 0.12 V **below** the SOKs at rest (median -120 mV, p95 of the scatter 88 mV; BT-2 seems to report in 0.1 V steps, a guess), and 0.13-0.30 V above them while charging at 28-36 A (cable drop).
- Bat1's share of a discharge over 3 A: median 40 %, p1 26 %, p99 57 %.
- Batteries taking more than the charger reports: 3 snapshots, up to 11.6 A, all while charging on the alternator, where the 10-minute snapshot's readings aren't taken at the same moment. Hence a generous limit and a 10 min hold.
- "Protected" (p=1, 0xF9 byte 2 = 01): all 14 samples were at 14.4-14.5 V with charging off, i.e. the end of a charge. Normal, not red.
- Temperatures 7-17 C; SOK1 not current in 87 of 1,122 snapshots (8 %).
- No history for: the shunt (never in the van yet), the cells (logged since today), charging in the cold.

**Faults** (id: fault -> what it's based on -> level; source of the limit). The evidence line gives the numbers behind each.
- `link` **Bat1-Bat2 not connected** (fuse, cable or lug between them): at rest below 13.6 V the two differ by > 50 mV yellow, > 150 mV red. Connected batteries read the same at rest; Monday 2026-12-28 measured 2-21 mV at both 12.6 and 13.3 V, 2-28 mV while charging (hist).
- `open1/2` **BatN disconnected** (red): it reads ~0 A (under 0.5) while the other gives over 4 A, with its own switch on. Connected, it would carry ~40 % of that, well over the BMS's 0.8 A dead band (guess; never seen in history).
- `conn1/2` **BatN bad connection** or **BatN weak (aging)** (yellow): Bat1's median share of a discharge over 3 A is outside 25-58 % (hist p1/p99), so the battery doing less is named. Which fault: a bad connection makes it sag less, so under load it reads > 30 mV higher vs the other than it does at rest -> connection; otherwise the battery itself (guess, the 30 mV; Monday: no change between load and rest).
- `bms1/2` **BatN switched itself off** (red): discharge switch off; charge switch off below 14.0 V; protection below 14.2 V (hist: at full these are normal).
- `nocharge1/2` **BatN not taking charge** (yellow): the charger gives over 5 A, the other battery takes over 3 A, this one under 0.5 A, it's below 14.0 V and 98 %, and its charge switch is on (owner asked, 2027-01-01; replayed over the history: never fired, 42 charging samples).
- `nocharge` **Charge not reaching batts** (yellow): the charger gives 10 A or more but the batteries take under 1 A and neither is full: the cable or fuse from the charger. 10 A so a big house load while driving doesn't trip it (guess; replay: never fired).
- `cells1/2` **BatN cells out of balance** (yellow, spread > 30 mV) or **BatN weak cell** (red, > 100 mV), with all cells 3.20-3.35 V and under 2 A (guesses; 1 mV on both on 2027-01-01).
- `freeze1/2` **BatN charging in freezing** (red): over 1 A in at 0 C or below.
- `overcharge` **Charger over-charging**: a pack over 14.65 V or a cell over 3.65 V yellow, a pack over 14.8 V red (guess; hist max 14.54 V).
- `bt2_volts` / `charger` **Charger reporting wrong** (yellow): its battery volts off the SOKs by > 300 mV after its usual -120 mV (hist); or the batteries take more than it says it gives, by > 2 A or 15 % (hist + guess).
- `shunt_volts` / `shunt_amps` **Shunt reading wrong** (yellow): > 100 mV off the SOKs at rest; amps off Bat1 + Bat2 by > 1.5 A or 10 % when either is over 3 A (guesses). Assumes the shunt's sign matches the SOKs' (+ = charging), **not yet confirmed**: if the first trip shows it yellow with the two mirror-imaged, flip the shunt's sign. Either could also be a BMS reading wrong; the evidence shows both numbers.
- `cellsum1/2` **BatN BMS reporting wrong** (yellow): its cells add up to > 50 mV off its pack volts at rest (guess; 0-1 mV on 2027-01-01).
- `wifi` **WiFi disconnected** (yellow, **screen only**): not connected for 10 min. Never logged as a `Check:` line: while it's raised nothing reaches HA anyway, and it would only arrive stale after it cleared (owner asked for it on the monitor, 2027-01-01). From HA's side the monitor is silent unless the van is on a trip (owner); WiFi itself is no different parked or not.
- `stale` **<devices> gone quiet** (yellow): every one of Bat1, Bat2, the shunt and the charger not heard for 30 min, listed in one fault. Also when none is heard (was: only while another one is): the board lives in the van, so hearing nothing means all are off or its Bluetooth stopped (owner 2027-01-02); on the bench it shows all the time ("Bat1, Bat2, Charger gone quiet"; owner 2027-01-01). Until the shunt lives in the van this shows "Shunt gone quiet" whenever the board is in the van.

**More faults (2027-01-01, owner: "add all")**. History replay = the 287 snapshots with both SOKs current, 2026-12-28 to 2027-01-01 (`/mnt/data/tmp/pm-history/replay2.py` on wyse).
- `flat` **Batteries nearly flat**, while discharging with no charger: Ah left (shunt, else the gauge) under 30 (15 %) or the gauge's low-volts warning (12.5 V for 5 min) yellow; under 14 Ah (7 %) or packs under 12.0 V red (guesses). Evidence has the hours left at the usual load.
- `counters` **Charge counters disagree** (yellow): the gauge's corrected Bat1 and Bat2 percents more than 40 points apart. Replay: up to 34 (p95 31), from the known BMS counting error ("Checking the BMS charge counters" in README), so 40 only flags it getting worse.
- `hot1/2` **BatN running hot**: over 45 C, or 8 C warmer than the other, yellow; over 55 C red. Replay max 17 C, 2 C apart.
- `heater1/2` **BatN heater not working** (at 2 C or below, charger over 5 A, heater off for 15 min) or **heater stuck on** (on above 15 C), yellow. SOK's heater thresholds aren't documented here: guesses. Assumes the heater flag (0xF3 packet) is read correctly.
- `capacity1/2` **BatN lost capacity** (yellow): in a charge, the battery that's full first (14.2 V, or its charge switch off from 14.0 V) while the other still takes over 10 Ah more. Judged once per charge, kept until the next (guess; both were full in the same 10-minute snapshot on 12-28). Logs `Check capacity:` each charge.
- `drain` **Something left on** (yellow): over 6 h with no charging, averaging over 3.5 A out. Replay: a normal night (12-28) averaged 2.1 A over 8.5 h.
- `nofull` **Not reaching full** (yellow): 15 h of charging over 10 A since both were last full. Replay max 6.3 h. Resets on reboot.
- `chargerhot` **Charger running hot**: its own temperature over 60 C yellow, 70 C red (guess).
- `chargerfault` **Charger reports a fault** (yellow): any bit of its error registers 0x0121/0x0122 (names from the Renogy table in BT2Reader.h; not yet seen set on ours).
- `alternator` **Alternator not charging** (yellow): register 0x0104 (alternator/starter side) over 13.3 V, i.e. engine running, for 20 min but under 1 A from it, batteries not full. **Register unconfirmed**: `Check values2: altV=` logs it every 10 min; check on the next drive that it reads ~14 V running and ~12.6 V off.
- `solar` **Solar panel disconnected** (panel under 5 V) or **Solar not charging** (over 16 V, under 0.2 A, not full, no alternator), for 20 min between 10:00 and 15:00 local, only when the clock is set (yellow). Register 0x0107 unconfirmed, logged as `solarV=`. Parked in a garage during a trip would show "disconnected".

**Flashed 2027-01-02** (build of 7c2897ce, 1,203,617 bytes, 91 %) at the PC bench: boots, WiFi, `Check: worst=` a minute after boot (measured). Seen on the screen: a yellow fault mark for "gone quiet" (owner photo, previous build's "!!"). Not yet checked: the triangle on screen, a tap opening the fault screen, the "nothing heard" case (due ~40 min after boot), and everything at the van.
## Plan: van to wyse over DuckDNS, not Papertrail (2027-01-02, done; relay retired)
Why: the faults now reach HA through Papertrail (the wyse relay searches it every 10 min). Its cost isn't known (the API won't show usage for accounts moved to SolarWinds Observability), and the TripDisplay's planned Tailscale route never worked: the van's GL-X750 isn't on the tailnet (checked 2027-01-02) and GL.iNet lists the X750 as not supporting Tailscale. One route for both van boards replaces both. Owner: no encryption needed, but no spam or bots on wyse.

**Shape** (the pattern wyse already uses for the MCP servers: DuckDNS -> pfSense -> Caddy, secret path, 404 for everything else)
- Host `wilkiefamily.duckdns.org` (already in Caddy).
- One new van token (128 bits or more), separate from the MCP token: in Caddy's `.env` on wyse and each board's gitignored secrets file, never in git. Any other path: 404.
- `/van/<token>/checks` -> an HA webhook; an HA automation republishes the body to MQTT `van/powermonitor/checks`, so the sensor, phone alert, Sunday email and dashboard card don't change (during the parallel run: its own topic, see below). The PowerMonitor posts the JSON the relay builds today (`worst`, `active`, `detail`, `evidence`, `logged`) on every change and every 10 min; the last one is kept and resent when WiFi comes back.
- `/van/<token>/positions...` -> TripTracker's own ingestion API (it also checks its per-device `X-Device-Key`). TripDisplay's `TRIPTRACKER_HOST` changes from the Tailscale IP to this URL (`TRIPTRACKER_URL_BASE`).
- Then retire the Papertrail relay (`setup-van-checks.sh`, its cron line, dashboard card, README row). Papertrail stays for logs.

**Security** (it's not security by obscurity: the token is a password-strength secret, the same protection the MCP servers have)
- Bots: can't guess a 128-bit token; every other path gets 404.
- Leaked, the token allows only fake faults (and positions, which also need the device key) on those two endpoints, nothing else on wyse or HA.
- HTTPS (chosen) keeps it off the wire; the boards don't check the certificate, so a man in the middle could still read it (not a worry against bots).

**Set up (2027-01-02)** -- decided: HTTPS on 443 (no router change), host `wilkiefamily.duckdns.org` (the existing one, no new cert).
- wyse: `VAN_TOKEN` (64 hex) in `/mnt/data/appdata/caddy/.env`, made by `setup-caddy.sh`; route `/van/{$VAN_TOKEN}/*` in the Caddyfile. Caddy drops `X-Forwarded-For` for HA (no `trusted_proxies`, it would answer 400). Rollback copies: `/mnt/data/appdata/caddy/rollback-202701012141/`.
- HA (`homeassistant-config/packages/van_power_checks.yaml`): webhook `van_powermonitor_checks` (POST, local only) publishes to `van/powermonitor/checks` = `sensor.van_battery_checks` (alert, Sunday email, dashboard unchanged). A parallel run on `checks_direct` was planned until a trip; the owner retired the relay the same day (2027-01-02) instead, so the two routes were never compared on a trip.
- PowerMonitor: `src/wifi/CheckReporter` POSTs `HealthChecks::buildReport()` (the relay's JSON; `logged` = board UTC) on every summary (each change and every 10 min), retrying every minute with the latest until it gets 2xx. URL in gitignored `src/wifi/VanConfig.h` (template `VanConfig.example.h`). Flash 92 % (1,207,269 bytes).
- TripDisplay: `TRIPTRACKER_URL_BASE` in its gitignored `secrets.h` (`https://wilkiefamily.duckdns.org/van/<token>`), HTTPS without a certificate check, task stack 8 KB -> 12 KB for TLS. Builds (93 %, +780 bytes). **Not flashed:** needs the board on USB.

**Checked** (measured, 2027-01-02, from the PC on the LAN through the public name)
- Good token `/checks`: 200 and the HA sensor took the body. Wrong token, or any other path under the token: 404.
- `/api/v1/positions` under the token reaches TripTracker: 401 with a wrong device key, 422 (body check) with the real one.
- PowerMonitor flashed (MAC-checked): its first summary after boot arrived in HA (`logged` 2027-01-02T05:50:09Z).

**Not checked yet**
- From outside: all tests ran from the home LAN (hairpin through pfSense). The first trip is the real test.
- TripDisplay on the board (flash, then see positions arrive in TripTracker); whether it has other problems is still unknown.
- Whether the 8 s HTTPS request ever stalls the PowerMonitor's loop on a slow cellular link (the BLE stack runs in its own task; the screen would pause).

**Done 2027-01-02 (owner: "turn off papertrail path")**
- Relay out of crontab (`setup-van-checks.sh --remove`; re-run the script to bring it back). Its files stay in `/mnt/data/appdata/van-checks/`. Papertrail stays for logs.
- Webhook now publishes to `van/powermonitor/checks`; the `checks_direct` sensor is gone. Dashboard card and README row updated.

## Shunt drop-outs at the bench (2027-01-02, open)
Measured from Papertrail, board on the PC bench, the other three devices out of range:
- 03:00-03:58 UTC: no connect attempt for an hour. The board only tries after a scan sees the device, so the shunt wasn't seen: not advertising, or missed by the scan. Which one isn't known.
- After reboots (03:58-04:10): the shunt was seen, but `connect()` failed within the same second (not the 5 s timeout) in 5 of 7 tries, then it connected (04:10:35) and stayed.
- Owner's idea: the shunt goes to sleep and needs waking. Not supported or ruled out yet.
- Logging added to tell them apart: `BLE: ... offline, check n/5 (adverts seen N, rssi R)` (N = adverts from it since the last check; 0 = not advertising or not heard) and `Failed to connect (NimBLE error E)`. Also `BLE: <device> disconnected N s ago (reason R)` (520 signal lost, 531 device ended it, 534 we ended it).
- **First result (measured, 2027-01-02 after a reflash):** the shunt was advertising (adverts seen 2, RSSI -64 dBm) and the connect failed instantly with **NimBLE error 574 = 0x23E, "connection failed to be established"**: the board sent the connect request and the shunt didn't answer in the first few packets. So it is awake, not asleep, at least in this case. Causes not known; guesses: the shunt still holds the link from before the board's reset, or WiFi and Bluetooth sharing the ESP32's one radio right after boot.

## Stage 2: fourth connection

**Connection limit** (*checked*)
- NimBLE-Arduino 2.3.9 defaults to 3 (`nimconfig.h`), and its client list has the same size, so a 4th client can't even be created. The define is guarded by `#ifndef`.
- Set it on the build command, not in the library folder, so a library reinstall can't undo it. Both properties are empty in core 2.0.11, and both are needed because the library has C and C++ files:
  ```
  --build-property "compiler.cpp.extra_flags=-DCONFIG_BT_NIMBLE_MAX_CONNECTIONS=4"
  --build-property "compiler.c.extra_flags=-DCONFIG_BT_NIMBLE_MAX_CONNECTIONS=4"
  ```
  This rebuilds everything once. Add it to the README build command, and add an `#error` in `BLEManager.h` if the value is below 4 so a build without it fails.
- The radio firmware in core 2.0.11 allows 6 activities at once (`CONFIG_BT_CTRL_BLE_MAX_ACT=6`). Four connections plus a scan is 5.

**Shunt service** ([Victron's post](https://communityarchive.victronenergy.com/questions/93919/victron-bluetooth-ble-protocol-publication.html), *checked* there, *unverified* on ours). Service `65970000-4bda-4c1e-af4b-551c4cf74769`; the others differ only in the first 8 digits. Little-endian.

| First 8 digits | Value | Type | Unit | Not available |
|---|---|---|---|---|
| `65970fff` | Charge left | un16 | 0.01 % | 0xFFFF |
| `6597ed8c` | Current | sn32 | 0.001 A | 0x7FFFFFFF |
| `6597ed8d` | Voltage | sn16 | 0.01 V | 0x7FFF |
| `6597eeff` | Ah used since full | sn32 | 0.1 Ah | |
| `6597ffff` | Keep-alive (write) | un16 | 0.001 s | 0xFFFF = forever |

- Subscribe to the first four. Values are only sent when they change, so also **read** the charge left every 30 s. Otherwise a van at rest would look like a lost connection.
- Write the keep-alive (60000 = 60 s) right after connecting and then every 20 s. The shunt disconnects after a minute without it. Victron advises against "forever": the timeout is what clears a stuck connection.
- Signs to confirm: discharge negative, Ah used negative.
- Do the 20 s write and 30 s read from the main loop's command step, only when `isWaiting()` is false, like the SOK commands. The callback only stores values.

**Pairing** (*unverified*: whether the service demands it; people in that thread did pair)
- `setSecurityAuth(true, true, true)`, `setSecurityIOCap(BLE_HS_IO_KEYBOARD_ONLY)`, and `onPassKeyEntry` answers with `injectPassKey(connInfo, SHUNT_PIN)`. The library's default answer is 123456.
- Only call `secureConnection()` for the shunt. The SOKs and BT-2 must keep connecting without pairing: test this first, because these settings are global.
- The pairing is saved in NVS, which the normal flash offsets don't touch.
- **The PIN must not be committed: this repo is public.** Put `SHUNT_NAME` and `SHUNT_PIN` in `src/ble/ShuntConfig.h`, add that path to `.gitignore` before creating the file, and commit a `ShuntConfig.example.h`. Without the file (`__has_include`), build with no shunt.

**Code**
- New `src/ble/ShuntReader.{h,cpp}`, a `BTDevice`: `getSoc()`, `getAmps()`, `getVolts()`, `getAhUsed()`, `isCurrent()` (heard within 60 s), `resetStale()`.
- `PowerMonitor.ino`: register it **last, as index 3**. Indexes 0-2 are hard-coded in `ScreenController`, `BLEManager` and the loop. The command cycle becomes `% 4`.
- `BLEManager::handleConnection()`: add a shunt branch, chosen by device index and not by name, since the shunt can be renamed. Today an unknown type falls through and leaves `waitingForConnection` set until the 15 s timeout.
- **Backoff** (*superseded 2027-01-01: all four devices now get 3 minutes, see "Backoff and scan duty"*): the shunt gets 2 minutes, not 30. It accepts one connection at a time, so using the Victron app would otherwise keep the screen off the shunt for half an hour.
- **Scanning while only the shunt is missing:** scan about 30% of the time, not 100% as now (window = interval = 100), so a dead shunt doesn't crowd out the other three (guess).
- The BLE icon is blue only when all four are connected.

**Values on screen**
- Capacity 200 Ah, one constant, which must match the capacity set in the Victron app. Ah left = 200 + Ah used (which is negative), clamped to 0-200.
- Hours left = Ah left / average load over 24 h, from shunt amps while discharging. Reuse the gauge's hourly buckets. Don't use Victron's own time-left figure.
- Volts and net amps come from the shunt. Draw = charge amps from the BT-2 minus shunt amps, not below 0.
- Feed `powerLogger` the shunt's amps directly. It now gets charge minus draw, which would be wrong when draw is clamped.
- Shunt not heard for 60 s: grey, last value. After 5 minutes: the gauge's estimate, marked "est". Keep `BatteryGauge` running for this and for full-charge detection.
- "Charge left" not available, or never synced: show "--", not 0 or 100.
- Red at 20% or less (guess), or when the existing low-voltage check trips.

**Log:** add a `Shunt:` line every 10 minutes: percent, amps, volts, Ah used, connected, current. Don't change the `Status:` line; `tools/battery_count_check.py` reads it.

**Size:** the gauge build uses 1,168,125 of 1,310,720 bytes (89%). Stage 2 should fit, but only a build will tell.

## Stage 2: as built (2027-01-01; flashed to the desk board only, see bench results)
- Size (measured): 1,174,993 of 1,310,720 bytes (89%), with the 4-connection flags and a `ShuntConfig.h` present. The flags reached both compilers (`build.options.json`).
- `ShuntReader` as planned. Pairing: `secureConnection()` only for the shunt, async, waiting up to 15 s for encryption; if it fails it still tries the reads, and fails the connection only if none can be read. The passkey callback answers with the PIN only for the shunt's address. The security settings are only set when `ShuntConfig.h` exists.
- `SHUNT_PIN` is a quoted string (a bare 012345 would be octal).
- On screen: percent = the shunt's own state of charge; Ah left = 200 + Ah used, 0-200; hours = that / the gauge's 24 h load, fed from shunt amps once a second while discharging with the charger off (the estimate stops feeding it then). Center number, sparklines and the icon's amps use shunt amps; draw = charge minus shunt amps, not below 0. Icon temperature and dots stay from the SOKs.
- Also done: a long press that turns Bluetooth off now keeps it off (health checks and scan restarts skip while off); an unknown device type no longer leaves `waitingForConnection` set.
- `Shunt:` log line every 10 minutes: soc, amps, volts, ahused, which are known, conn, curr, sec (encrypted).
- Not verified on the shunt yet: the signs, and the 4 connections together in the van. Pairing and the service are confirmed on the bench (see below). Ah used follows a set percent (see "Shunt sync").

## Stage 2: bench results (2027-01-01, desk board and bench shunt, van devices out of range)
*Measured* on the SmartShunt 300A, firmware 4.2, over serial:
- Name `SmartShunt HQ…` (exact name in the gitignored `ShuntConfig.h`). Pairs with the PIN (`sec=1`), all 5 characteristics found, subscribed 4/4, read 4/4, and the keep-alive holds the connection (2.5 min seen, then the board was reflashed).
- Bench values: 100.00%, 0.00 A, 11.83 V, 0.0 Ah used. Signs not checked yet (needs a load).
- The readings service is read/notify only; only the keep-alive is writable. So a write to `65970fff` fails (`write=0`). Full list of the shunt's services logged once per boot (`Shunt GATT:` lines): 1800, 1801, `68c10001…`, `97580001…`, `306b0001…` (VictronConnect's), `65970000…`.
- An earlier log line showed "soc=81 ahused=100" after the failed write: a logger bug (it can't print `%.2f`, so values shifted), not the shunt. The logger handles `%d %u %ld %lu %f %s` only.

## Shunt sync (built 2027-01-01, bench-tested)
The monitor sets the shunt's charge left through **VictronConnect's own service** (`306b0001-b081-4037-83dc-e59fcc3cdfd0`), the way the app does it. Not documented by Victron.
- How it was found: the owner set 81% in VictronConnect on a Pixel with the Bluetooth HCI snoop log on; the log was decoded (*measured*). Frame format also matches [simple-open-camper](https://github.com/cyclemat/simple-open-camper/blob/main/src/victron_ctl.cpp) (Orion/Phoenix).
- Characteristics: `306b0002` start/keep-alive, `306b0003` commands and replies, `306b0004` bulk. All write-without-response + notify.
- Start: `fa80ff`, `f980` on 0002; `01`, `0300`, `060082189342102703010303` on 0003. `03 0x` opens instance x; **the battery monitor's registers are on instance 3**. Without `0303` every read got `09 … 01` (refused), except the product id.
- Set: `06 03 82 19 <reg hi> <reg lo> 42 <u16 LE>` (41 = 1 byte, 44 = 4 bytes). Read: `05 03 81 19 <reg hi> <reg lo>`. Reply `08 03 19 <reg> 4x <value LE>`; `09 … <code>` = refused.
- Keep-alive while the session is open: `0600821893421027` on 0003 and `f941` on 0002 every ~3 s, as the phone does. Without it the shunt drops the whole connection about 10 s after the start sequence.
- Bench (*measured*): register 0x1000 capacity read 200 Ah. Set 0x0FFF to 75% → acknowledged, Ah used −50.0; 81% → −38.0; 100% → acknowledged. So Ah used follows the percent.
- In the firmware: `ShuntReader::requestSync(reason, percent)`; used by the gauge's "both batteries full" event (100%), a long press on the battery area (100%; *removed 2027-01-01, owner's choice*), and the USB serial command `soc <percent>`. It logs `Shunt sync: <reason> target= acked= now soc= ahused=`.
- Bench commands kept in the firmware for more of this: `vset <reg hex> <value> <bytes> [instance]` (0 bytes = read only) and `vraw <2|3|4> <hex>` / `vraw o`; replies are logged as `Shunt VC rx:` for 15 s after a command.
- Not done: zero current (wired doc: register 0x1029, write-only) and other settings. The Victron doc lists the same register numbers for the wired port ([BMV-7xx HEX protocol](https://www.victronenergy.com/upload/documents/BMV-7xx-HEX-Protocol.pdf)), so other settings very likely work the same way, untested.

## Setup on the shunt (owner)
1. Install it with **both battery negatives on the battery side** and everything else (loads, chargers, chassis ground) on the system side.
2. In VictronConnect: update the firmware (2.31 or later is needed), set the capacity and other battery settings, and change the PIN from the default.
3. Turn on the Bluetooth GATT service in the product info page, then power-cycle the shunt. If that switch isn't there, stop: use the fallback below.
4. Charge both batteries fully and check that it reads 100%.
5. Close the app. While the screen is connected the app probably can't connect; a long press on the screen's BLE icon turns the screen's Bluetooth off, and another turns it back on. Check that Bluetooth stays off: `checkForDisconnectedDevices()` looks as if it restarts scanning within a minute or two (from reading the code). Fix that in stage 2.

## Tests before calling stage 2 done
- All four connect after a cold start, and again after each one is powered off and on, including the shunt.
- 24 hours with no more SOK or BT-2 disconnects in Papertrail than the day before.
- Screen matches the Victron app: percent, amps, volts. Check with a load on, and while charging.
- A load of about 0.5 A shows on the screen. The BMSs report 0 for that.
- Shunt off: grey, then "est"; back on: measured again.
- Two-battery view: temperatures and C/D dots match the SOK app for each battery.
- 100 presses back and forth leave no leftover pixels and don't restart the board.

## Rollback
The owner decided on 2027-01-01 not to read back the flash before flashing this board (it takes over 10 minutes over its USB serial). The way back is to rebuild the commit that was running and flash it at the README offsets: before stage 1 that was the gauge build, `4e3ab020`. The archive in `%LOCALAPPDATA%\fw-archive\907069905CB8\` only holds the 12-16 build. There is no OTA: flashing needs USB. Check the MAC is 90:70:69:90:5C:B8. If any device doesn't come back, roll back first and investigate after.

## If four connections turn out unreliable
Owner, 2027-01-01: GATT only for now; don't build this fallback unless asked.

Read the shunt's encrypted broadcasts instead: a 2 s scan every 30 s, no 4th connection, and the Victron app keeps working. It needs the shunt's key from the app (keep it out of git like the PIN). Format: [victron-ble](https://github.com/keshavdv/victron-ble/blob/main/victron_ble/devices/battery_monitor.py). Only `ShuntReader` and the scan code change; the screen doesn't.

## Stage 3: after the next full charge
Compare the shunt's Ah with the gauge and the two BMSs over the same days, adjust `HIDDEN_FILL` in `BatteryGauge.h` if needed (the 12-28 charge supports 1.0), and update the README findings that are marked as inferred. The shunt also settles the pair's real capacity if it's ever run down to empty.
