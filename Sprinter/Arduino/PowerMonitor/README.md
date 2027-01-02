# Bluetooth power monitor
Arduino library to interrogate BT devices and display the results on a small touch screen

## BLE Library
This project uses **NimBLE-Arduino 2.x** for Bluetooth Low Energy communication. Key implementation notes:
- NimBLE runs as a FreeRTOS task - the main loop must call `delay(1)` to yield CPU time for BLE event processing
- Blocking operations (WiFi, HTTP requests, ADC reads) must stop BLE first to avoid notification timeouts
- SOK batteries use write-without-response (`writeValue(data, len, false)`) - the TX characteristic only supports `canWriteNoResponse`
- Sequential command pattern: only one command sent at a time, wait for response before sending next
- Connection parameters: 30-60ms interval, 0 latency, 4s supervision timeout

## BLE Architecture

### BLEManager
The `BLEManager` class handles all BLE operations including scanning, connections, reconnections, and device lifecycle:

**Initialization Flow:**
1. `init()` - Initializes NimBLE stack, creates scan object, sets up callbacks
2. `registerDevice()` - Registers BTDevice instances (BT2Reader, SOKReader) to manage
3. `startScanning()` - Begins continuous BLE scan for target devices

**Connection Flow:**
1. **Scan** - NimBLE scans for devices, `onScanResult()` callback checks each against registered device names
2. **Match Found** - When a target device is found, scan stops and `doConnect` flag is set
3. **Connect** - `poll()` detects `doConnect` flag, calls `connectToServer()`:
   - Checks for existing client to reuse (with 500ms delay before reconnect)
   - Creates new client if none exists
   - Initiates connection with 5-second timeout
4. **Service Discovery** - Device's `connectCallback()` discovers services/characteristics
5. **Notifications** - Subscribe to RX characteristic for incoming data
6. **Resume Scan** - After connection, scanning resumes to find remaining devices

**Reconnection & Backoff System:**
The BLEManager implements a per-device retry/backoff system to handle unreliable devices without constant restarts:

- `deviceRetryCount[MAX_DEVICES]` - Tracks connection attempts per device
- `deviceBackoffUntil[MAX_DEVICES]` - Timestamp when backoff ends for each device
- `BLE_MAX_RETRIES` (5) - Max attempts before entering backoff
- `BLE_BACKOFF_TIME` (3 minutes, all four devices, since 2027-01-01; was 30 min, shunt 2 min) - Duration of backoff period. Short because each device has a phone app, and while the app is connected the device refuses us (measured for the shunt), so a long backoff kept it off the screen after the app was closed. The backoff stops connect attempts, not scanning.
- Scan duty: full time only for the first 5 min after BLE starts while nothing is connected (`FULL_SCAN_TIME`); otherwise ~30% (`SCAN_WINDOW_LIGHT`, a guess), so connected devices keep the radio and an out-of-range van doesn't scan flat out. Was: full time unless only the shunt was missing.
- A failed connect blocks `loop()` for ~5-5.5 s (5 s connect timeout + 0.5 s delay), at most every 10 s per device, and only while it is seen advertising. Reads, the shunt keep-alive, the screen and the `Status:` line wait meanwhile (delayed, not lost; from reading the code). Notifications come in on the NimBLE task.

**checkForDisconnectedDevices() Logic (runs every 30 seconds):**
```
For each registered device:
  If not connected:
    If in backoff (backoffUntil > now):
      Skip - device is expected to be offline
    Else if backoff expired:
      Reset retry count, log "Backoff expired, will retry"
    Increment retry count
    If retryCount >= MAX_RETRIES:
      Enter backoff mode for 3 minutes
      Log "Device not found after X attempts, backing off"
    Else:
      Log "Device not connected, attempt X/5"
      Mark as needing reconnection
  Else if connected but data is stale:
    Disconnect device, mark for reconnection
    Reset retry count
  Else (connected and current):
    Reset retry count
```

**Key Methods:**
- `startScanning()` / `turnOn()` - Start BLE scan, reset all timers
- `turnOff()` - Stop scanning, disconnect all devices (keeps clients for reuse)
- `resetStack()` - Full BLE restart: turnOff, delay, turnOn
- `isDeviceInBackoff(index)` - Check if device is in backoff (used by UI)
- `poll()` - Called from main loop, processes connections and timeouts

### BTDevice Base Class
Abstract base class for BLE device readers (BT2Reader, SOKReader):
- `getPerifpheryName()` - Returns BLE device name to match during scan
- `isConnected()` - Returns true if currently connected
- `isCurrent()` - Returns true if recently received data (not stale)
- `scanCallback()` - Called when device is found in scan
- `connectCallback()` - Called after successful connection
- `disconnectCallback()` - Called on disconnection
- `notifyCallback()` - Called when data notification received

### Display Status Colors
The ScreenController uses device status to color-code the display:
- **White (DEVICE_ONLINE)** - Device connected and receiving current data
- **Red with grey fill (DEVICE_STALE or DEVICE_OFFLINE)** - Device is disconnected, stale, or in backoff mode. Grey meter fill indicates not receiving current data. Last known values displayed.

## Screen Interface

The screen is pretty self explanatory, but a few notes:
- Top wifi indicator is white if connected, or black (invisible) if not
- Top BLE indicator is:  Black=off, Grey=scanning, Yellow=partially connected, Blue=fully connected
- The two big rings are the current charge (outer) and draw (inner) in amps.  Charge could be solar or alternater.
- Big number in the middle is the current net flow.  e.g. if 4A draw, and 3A charge, then the number would show 1A.
- Below the big graph is current battery volts
- The battery area on the left shows **one battery**, the pair together: the bar, the percent, and under it the time left at the 24 h average load and at the current draw, side by side ("12d | 3.4d", labelled "avg | now"; "est" after the percent, e.g. "81% est", while the shunt isn't heard), or while charging the time to full ("to full" = Ah missing / charge amps; "full" when at 100%). " est" = from the battery gauge, not the shunt. Grey = last known value, red = low voltage. (Since 2027-01-01; volts, Ah and "full Nd" moved to the battery screen.)
- Pressing it opens the **battery screen**: the pair on top (volts, amps, Ah left), then Bat1 and Bat2 side by side from their BMSs: charge, "Est" in grey (the gauge's corrected percent: BMS percent minus the Ah the BMS hides by reading 0 A; the two add up to the pair's "est" Ah), volts, amps, temperature F, cycles, capacity, charge/discharge switches (orange if one is off), heater, protection, when last heard, and the four cell voltages small ("--" until the 0xF4 packet arrives; its layout is from the sok-ble library, not yet confirmed on our batteries). Red = that BMS isn't current (last values). Red = that BMS isn't current. On the main screen, when the shunt isn't heard (gauge estimate shown), the pair is drawn the same way as other devices that aren't current: red text, grey bar. A touch anywhere goes back; it also goes back by itself after 2 minutes. The BMS percentages read high (see "Checking the BMS charge counters")

- **Health checks** (PLAN.md "Health checks"): a yellow or red warning triangle left of the BT icon when the SOKs, the shunt and the charger disagree or something needs attention. Tap it for the fault screen: each fault with the evidence for it. The battery screen's title row names the fault ("Bat2 bad connection"). Red also sends one phone alert (via Papertrail, wyse and HA) when the van is online, with the fault and the evidence for it; yellow goes in the Sunday email the same way. The board also POSTs the same state straight to wyse over HTTPS (Caddy `/van/<VAN_TOKEN>/checks` -> HA `sensor.van_battery_checks_direct`), running alongside Papertrail until a trip shows they agree (PLAN.md "Plan: van to wyse over DuckDNS").

### Touch Interactions
- **Short tap anywhere** - Increases screen brightness (resets dim timer)
- **Long press center of screen** - Reset display (recovers from brownout/corruption)
- **Long press BLE region (top right)** - Toggle BLE on/off
- **Tap van/charger icon (bottom right)** - Show BT2 charge controller detail view with all properties:
  - Solar: voltage, current, power
  - Alternator: voltage, current, power
  - Battery: SOC, voltage, max charge current, controller temperature
  - Today's stats: amp hours, watt hours, peak current, peak power
  - Tap again to return to main screen
- **Tap the battery area or the battery icon** - Open the battery screen; tap anywhere to go back (replaced the Bat1/Bat2 view, 2027-01-01)
- The shunt is set to 100% by itself when both batteries report full (PLAN.md "Shunt sync"). The long press that did this by hand was removed on 2027-01-01 (owner's choice); by hand now only over USB serial (`soc <percent>`).

### USB serial commands (115200)
- `soc <percent>` - set the shunt's charge left, e.g. `soc 81`. Logs `Shunt sync: ... acked=1` when the shunt takes it.
- Bench only: `vset <reg hex> <value> <bytes> [instance]` (0 bytes = read) and `vraw <2|3|4> <hex>` / `vraw o` send frames on VictronConnect's service; replies are logged as `Shunt VC rx:` for 15 s.

### Tank Monitoring
- Two bar graphs show water and gas tank levels with days remaining (D) below each
- **Tank usage tracking**: Both water and gas tanks track usage patterns to predict remaining days
  - Updates every hour using weighted average (70% previous, 30% new measurement)
  - Calculates days remaining = current level / hourly percent used
  - More responsive to usage changes while filtering noise
- **Water tank**: Uses resistive sender (33Ω full → 240Ω empty) with 5V rail and 240Ω voltage divider on GPIO10
  - Auto-calibrates on fill detection (>0.3V increase in 5 seconds)
  - Applies calibration offset to both full and empty points for consistent accuracy
  - Compensates for voltage rail variations, resistor tolerances, and ADC reference drift
  - 10-sample averaging reduces noise from electrical interference
- **Gas tank**: Uses Force Sensing Resistor (FSR) with 1lb disposable propane bottles on GPIO13
  - Direct ADC-to-percentage mapping (ADC 1779=empty, ADC 2349=full, includes 379 offset for plumbing weight)
  - 40-sample averaging for stable readings, filters out failed reads

### Sparklines (Power Usage History)
Two sparkline graphs display power flow history:

**Night Sparkline** (moon icon, purple):
- Tracks overnight power usage from 10pm to 7am
- 54 data points at 10-minute intervals (9 hours total)
- Resets at 10pm each night to start fresh
- Shows net amp flow: positive = charging, negative = discharging
- The "Ah" number shows total amp-hours for the displayed period

**Day Sparkline** (calendar icon, yellow):
- Rolling 24-hour window of power usage
- 72 data points at 20-minute intervals
- Continuously shifts as new data arrives (no daily reset)
- Shows net amp flow pattern over the last 24 hours
- The "Ah" number shows total amp-hours for the displayed period

**How data is collected:**
1. Every second, the current net amps (charge - draw) is accumulated
2. At each interval (10 or 20 min), the average is calculated and added to the sparkline
3. When the sparkline is full, old data shifts out the left side as new data enters

### Other Display Elements
- Bottom icons are battery and charger controller (van icon).
- Charge controller shows solar and alternater amps - plus temperature of the controller itself
- Battery icon shows the pair: amps draw/charge (both batteries added), plus average temperature. White = both batteries current, red = not.
- There are two small circles in the battery icon: CMOS and DMOS, the Charge and Discharge "switch". Green = on in both batteries, orange = on in only one (press the battery to see which), grey = off in both.
- Below the battery icon a heater icon will appear if either battery's heater is on

## Hardware

**ESP32S3 Dev Notes:**
- Due to the LovyanGFX library, ESP32 2.x core is needed (not 3.x)
- Be sure to enable USB CDC on boot if you want to print to serial
- Uses NimBLE-Arduino 2.x (not ArduinoBLE) for better ESP32-S3 compatibility
- Compile with: `arduino-cli compile --fqbn esp32:esp32:esp32s3:CDCOnBoot=cdc PowerMonitor.ino`

**Building without touching a 3.x core install (measured 2026-12-12):**
- Core 2.0.11 + libraries live in a separate arduino-cli setup: `%LOCALAPPDATA%\A15c2\arduino-cli.yaml` (data `A15c2\d`, libraries `A15c2\user`). Keep the path short: under `%LOCALAPPDATA%\Arduino15-esp32core2\data` the 2.0.11 toolchain fails with `bits/c++config.h: No such file or directory` (most likely the Windows 260-char path limit; not confirmed).
- Libraries that build: NimBLE-Arduino **2.3.9**, LovyanGFX 1.3.1, ESP32Time 2.0.6, FixedPoints 1.1.2, ArduinoJson 7.4.3. NimBLE-Arduino 2.6.0 does **not** build: `BTDevice.hpp` uses `boolean` and gets `Arduino.h` only through NimBLE, which 2.6.0 no longer includes.
- Build (output kept in `%LOCALAPPDATA%\arduino-builds\PowerMonitor`, outside the repo):
  ```
  arduino-cli --config-file %LOCALAPPDATA%\A15c2\arduino-cli.yaml compile --fqbn "esp32:esp32:esp32s3:PSRAM=disabled,FlashMode=qio,FlashSize=4M,LoopCore=1,EventsCore=1,USBMode=hwcdc,CDCOnBoot=cdc,PartitionScheme=default,CPUFreq=240" --build-property "compiler.cpp.extra_flags=-DCONFIG_BT_NIMBLE_MAX_CONNECTIONS=4" --build-property "compiler.c.extra_flags=-DCONFIG_BT_NIMBLE_MAX_CONNECTIONS=4" --build-path %LOCALAPPDATA%\arduino-builds\PowerMonitor --jobs 4 PowerMonitor.ino
  ```
- The two `extra_flags` raise NimBLE's connection limit from 3 to 4 (BT-2, two SOKs, shunt), from the stage 2 build (2027-01-01). Both are needed because the library has C and C++ files; `BLEManager.h` has an `#error` if they're missing. Set on the command line, not in the library folder, so reinstalling the library can't undo it. Changing them rebuilds everything.
- Shunt: copy `src/ble/ShuntConfig.example.h` to `src/ble/ShuntConfig.h` and put in its Bluetooth name and PIN. That file is gitignored (this repo is public). Without it the firmware builds with three connections and no shunt.
- WiFi and wyse: copy `src/wifi/VanConfig.example.h` to `src/wifi/VanConfig.h` and put in the WiFi password, the RapidAPI key (time API) and the van token (`VAN_TOKEN` in `/mnt/data/appdata/caddy/.env` on wyse). Also gitignored; the firmware won't build without it. Without the `VAN_REPORT_URL` line the board reports through Papertrail only.
- Flash offsets (core 2.0.11): `0x0` bootloader.bin, `0x8000` partitions.bin, `0xe000` `tools/partitions/boot_app0.bin` from the core, `0x10000` PowerMonitor.ino.bin.

**Manual flashing / recovery:**
- The DEBUG connector (MX1.25 7-pin) per RIOT-OS docs: 1 5V, 2 3V3, 3 TxD, 4 RxD, 5 EN, 6 BOOT (GPIO0), 7 GND. Pin 1's end isn't documented: find GND (pin 7) by continuity to the USB-C shell before shorting anything.
- The only button on the back is reset. Download mode: hold pin 6 to pin 7 while powering up (or pressing reset).
- With a DFRobot FTDI breakout at 3.3 V, the working wiring was FTDI GND→7, TX→3, RX→4 (measured: the ROM log came through only in this order). DTR isn't needed when BOOT/reset are done by hand.
- 2026-12-12: the van's board failed. It boot-looped, its USB failed enumeration, and over UART its ROM printed `Download boot modes disabled` with continuous `RTC_SW_SYS_RST` resets once, then nothing at all, with 3.3 V and EN high (measured). esptool never connected. The cause is unknown; the board was set aside for replacement.
- 2026-12-16: replacement board (MAC 90:70:69:90:5C:B8, 16 MB flash, measured) flashed over its own USB-C (COM7, no BOOT/reset needed) with the core-2.0.11 build at the offsets above. It booted, joined WiFi and started BLE (measured on serial). The flashed image is archived in `%LOCALAPPDATA%\fw-archive\907069905CB8\`; the factory firmware was not saved.

**WT32-SC01 Plus Touch Screen (by Wireless-Tag):**
- ESP32S3 processor  (use esp32s3 dev module for Arduino IDE)
- ST7796UI touch panel
- Uses library https://github.com/lovyan03/LovyanGFX with an update (LGFX_ST32-SC01Plus.hpp)
- Includes built in Wifi and BLE

**Supported BT devices as of 1/2026:**
- Renogy BT2 (BT-TH-xxxxxxxx)
- SOK BMS that ships with their batteries (SOK-xxxxxxx) - supports multiple batteries simultaneously

From [neilsheps Renogy-BT2-Reader](https://github.com/neilsheps/Renogy-BT2-Reader/tree/main) who's great work I've built on top of:

Renogy make a number of solar MPPT controllers, DC:DC converters and other devices.   Their more recent products use a bluetooth dongle known as a [BT2](https://www.renogy.com/bt-2-bluetooth-module/), but Renogy has never released any documentation on how to interrogate these devices.  By using Wireshark on an Android Phone and Renogy's BT app, I was able to decrypt the protocol used.  I built an Arduino library compatible with Adafruit's nrf52 series devices.  This library has been tested successfully with a [Renogy DCC30S device](https://www.renogy.com/dcc30s-12v-30a-dual-input-dc-dc-on-board-battery-charger-with-mppt/), and may work with other Renogy devices if the registers are known and decribed in the library header file.

## The Renogy BT2 Protocol

First, a BLE Central device scans for service 0xFFD0 and a manufacturer ID 0x7DE0 and attempts a connection.   There are two services and two characteristics that need to be set up
```
txService        0000ffd0-0000-1000-8000-00805f9b34fb     // Tx service
txCharacteristic 0000ffd1-0000-1000-8000-00805f9b34fb     // Tx characteristic. Sends data to the BT2

rxService        0000fff0-0000-1000-8000-00805f9b34fb     // Rx service
rxCharacteristic 0000fff1-0000-1000-8000-00805f9b34fb     // Rx characteristic. Receives notifications from the BT2
```
The data format is relatively simple once you read enough data.  All 2 byte numbers are big endian (MSB, then LSB).  A full list of registers and their functions is available [here](/resources).  An example data handshake looks like this:
```
ff 03 01 00  00 07 10 2a                                     Command sent to BT2 on characteristic FFD1
[]                                                           All commands seem to start with 0xFF
   []                                                        0x03 appears to be the command for "read"
      [___]                                                  Starting register to read (0x0100)
             [___]                                           How many registers to read (7)
                   [___]                                     Modbus 16 checksum, MSB first on bytes 0 - 5 inclusive

ff 03 0e 00 64 00 85 00 00 10 10 00 7a 00 00 00 00 31 68     Data response from BT2 through notification on characteristic FFF1
[]                                                           Replies also start with 0xFF
   []                                                        Acknowledges "read", I believe
      []                                                     Length of data response in bytes (usually 2x registers requested, so 14 here)
         [___]                                               Contents of register 0x0100 (Aux batt SOC, which is 100%)
               [___]                                         Contents of register 0x0101 (Aux batt voltage * 10, so 13.3v)
                     [___] [___] [___] [___] [___]           Contents of registers 0x0102 through 0x0106
                                                   [___]     Modbus 16 checksum on bytes 0 - 16 inclusive (in this case)


6d 61 69 6e 20 72 65 63 76 20 64 61 74 61 5b 66 66 5d 20 5b  20 byte ACK sent to BT2 on characteristic FFD1
 m  a  i  n     r  e  c  v     d  a  t  a  [  f  f  ]     [  it reads "main recv data[ff] [" and the ff corresponds to the first byte
                                                             of every 20 byte notification received; so a 50 byte datagram (3 notifications)
                                                             might trigger an ack sequence like "main recv data[ff] [", "main recv data[77] [",
                                                             and "main recv data[1e] [" depending on data received.  
                                                             The BT2 seems to respond OK without this ACK, but I do it also, as that's what the
                                                             Renogy BT app does
```

## Checking the BMS charge counters

`tools/battery_count_check.py` checks whether Bat1 and Bat2's percentages are being counted properly. It reads the 10-minute `Status:` lines from Papertrail, adds up each battery's logged amps and compares the total with how far its percentage moved.

- Start it after a full charge (both at 100%) and give it at least 48 hours, better 5 days or more:
  `PAPERTRAIL_TOKEN=... python3 tools/battery_count_check.py --csv log.csv --since 2026-12-28T18:00`
- The main test is Bat1 against Bat2. One battery against its own amps isn't reliable alone: in simulation, a fridge cycling in step with the 10-minute snapshots made a healthy battery look 20-30 Ah off, while the Bat1/Bat2 comparison stayed within about 3 Ah.
- It can't see an error that is also in the BMS's reported amps, or one that both counters share. Those need a shunt.
- The token is on wyse in `~/.config/powermonitor/.env`. The search API returns about an hour of logs per request, so long ranges are slow; Papertrail also has hourly archives going back a year.

**Findings, 2026-12-23 to 12-27** (Bat1 is the 2023 battery, Bat2 the 2025 one; Bat1 read 69% and Bat2 31% at the end):
- Both read 100% at 14.6 V on 12-23, so the gap built up in under four days (measured).
- Neither BMS reports small currents: the smallest discharge logged was 0.89 A on Bat1 and 0.78 A on Bat2 (measured). While Bat2 was discharging, Bat1 read exactly 0 A in 242 of 387 readings since that full charge.
- Why they show 0 A: reported current moves in fixed steps, 0.223 A on Bat1 and 0.194 A on Bat2 (measured; every logged small current is within about 1% of a step). The smallest non-zero reading is exactly 4 steps on both, charging and discharging; 1, 2 and 3 steps never appear. So the BMS most likely sets anything under 4 steps to 0 (inferred; SOK doesn't document it).
- The percentage counter ignores that current too: on 12-23 Bat1 read 0 A for 10 hours and stayed at 97% while Bat2 went from 90% to 81% (measured).
- The hidden current looks real: over 12-23 00:08-12:58 the fill-in method (see "Battery gauge firmware") gives 5-6 Ah hidden on Bat1, and the charge right after took about 6 Ah more than Bat1's percentage implied (rough check: one charge, 10-minute snapshots).
- Bat1's percentage reads high. On 12-23 it went from 96% to 100% within 30 minutes, then kept taking 7-8 A for most of an hour; it took about 10 Ah in total where its percentage implied 4 (measured, from 10-minute snapshots).
- Under loads of 3 A or more, Bat1 supplies about 40% and Bat2 about 60% (measured), so part of the gap is real. Cause not known: age or connection resistance are guesses.
- True Bat1 level on 12-27 was estimated at 40-60%, not 69%. The 12-28 charge fits the low end (about 25 Ah hidden by 12-28 09:49, see "Battery gauge firmware").
- The "hours remaining" figure doesn't use the charge left: it showed 90.9 h and 91.0 h while the percentages were 70% and 31%. It fits full capacity instead: 1.12 A and 1.16 A (steps each BMS reports) give 102 Ah and 106 Ah, and their 2.28 A total matches the -2 A on screen (inferred from one photo). An earlier version of this note said 81 and 88 Ah; that was wrong, because those amps total 1.86 A, which the screen would show as -1 A. What bytes 11-13 of the 0xF0 packet really hold isn't confirmed.
- Capacity: use the rated 100 Ah each, 200 Ah for the pair, until a full rundown measures it.

## Battery gauge firmware

Next: SmartShunt as a 4th connection and a one-battery screen, planned in [PLAN.md](PLAN.md).

**Status, 2026-12-28: Step 1 has been running in the van since about 21:10 on 12-27, and Step 2 is done: `HIDDEN_FILL` stays 1.0.** Code: `src/battery/BatteryGauge.*`; the tunable numbers are together at the top of `BatteryGauge.h`.

**Result of the first full charge, 2026-12-28.** Both batteries were detected full by the `cmos` signal at 17:34, 9 seconds apart, at 14.4 V or more. Ah from the `Gauge` lines (measured); levels assume 100 Ah each:

| At 09:49, before charging | Bat1 | Bat2 | Pair |
|---|---|---|---|
| BMS percentage | 46 | 16 | 62 |
| Gauge estimate | 18.7 | 9.7 | 28.4 |
| Real level: 100 minus the net Ah it then took to full | 21 | 7.5 | 28.5 |

- The hidden current is real. Bat1 went on taking about 27 Ah after its BMS read 100%, at under 13.75 V until the last 20 minutes or so.
- The pair total matched within 1 Ah. The split was off by about 2 Ah each way, so the match is partly luck: it is one charge, and the starting values were fitted by hand from the logs.
- **Bug, fixed in the stage 1 build (2027-01-01, not flashed yet):** Ah left was too low late in a charge. The BMS stops at 100% while the battery keeps charging, and `hidden` only reset at full, so the screen showed 166 Ah at 17:29 when about 193 was in (estimate). Fix: while battery i reads 100% and is charging, the Ah it gains come off `hidden[i]`, not below 0. A replay of that charge from the 10-minute logs gives 187 Ah at 17:29 (rough; PLAN.md "Stage 1: as built").

**Why hidden Ah.** Neither BMS reports small currents, and which battery's current is hidden changes with charge level. From 12-23 to 12-27 Bat1 mostly read 0 A while Bat2 discharged; since about 16:59 on 12-27 Bat1 reads a steady -0.89 A while Bat2 reads 0 A (measured). An earlier version of this spec used Ah left = 200 - 1.9 x (100 - Bat2%) and multiplied Bat2's amps by 1.67; both assumed Bat1 is always the hidden one, so they were dropped. The charge on 12-28 confirmed the hidden current is real, so `HIDDEN_FILL` is 1.0.

**Step 1, as implemented**
1. **One Ah and hours figure for the pair**, replacing the per-battery hours.
   - `hidden[i]`: Ah battery i probably supplied while its BMS read 0 A, since its last full charge. When battery i reads exactly 0 A and the other discharges at x amps: `hidden[i] += min(x * share, CUTOFF[i]) * HIDDEN_FILL * dt`. CUTOFF is 0.89 A (Bat1) and 0.78 A (Bat2), the smallest discharge each has reported. Both at 0: nothing is added.
   - `share` is r for Bat1 and 1/r for Bat2, where r = Bat1 amps / Bat2 amps: median of the last 10 samples, at most one per 10 minutes, taken when both discharge, the total is 2.5 A or more and charge amps are below 0.5. The 10 slots start at 0.9 (estimate); r is clamped to 0.4-2.0.
   - `ahLeft = max(0, soc1 - hidden[0]) + max(0, soc2 - hidden[1])`, 100 Ah each. Check: 63% / 28% with hidden 27 / 4 gives 60.
   - `hours = ahLeft / average load`: rolling 24 h of pair discharge with the same fill, only while charge amps are below 0.5. Starts at 1.9 A until there is an hour of data; after a reboot it starts at the last saved average. Samples are skipped when the BT2 isn't current or the pair is net charging (another charger). When both read 0 A the load counts as 0, so the average can read a little low.
   - Pair math only uses readings less than 10 s apart and skips steps over 30 s.
   - First boot with nothing in NVS starts `hidden` at 27 / 4 Ah: estimates from the logs as of 2026-12-27 19:59. **If flashing is delayed, update `HIDDEN_SEED_AH_1` / `_2` first.**
2. **Running totals per battery** since its last full charge: Ah in, Ah out, hours covered, and hours at exactly 0 A while the other discharges. Added up on every new 0xF0 packet.
3. **Extra log lines** every 10 minutes, each under 180 characters. The `Status:` line is unchanged.
   - `Gauge SOK1:` / `Gauge SOK2:` with `in`, `out`, `z` (hours at 0 A), `h` (hours covered), `mv`, `c`/`d` (CMOS/DMOS, -1 = not received yet), `p` (combined protection flag), `t`, `cyc`, `r8`/`r11` (raw 0xF0 bytes 8-10 and 11-13) and `f9` (each 0xF9 flag byte in hex, starting at byte 2; aiobmsble lists byte 3 as "fully charged", not confirmed here).
   - `Gauge pair:` with Ah left, hours, load, hidden Ah of both, r, low-voltage flag and days since full (-1 = unknown).
   - From the stage 1 build: `BT2:` with the charger's raw battery volts and solar / alternator volts, amps and watts, to check whether solar amps are panel-side (PLAN.md "Solar amps").
4. **Full-charge detection, per battery.** The percentage isn't used: Bat1 reads 100% early.
   - `cmos`: the BMS turns charging off (CMOS 1 to 0) and the battery was at 14.4 V or more within the last 60 s. The look-back is there because the voltage sags once charging stops. SOK's manual defines full this way; the voltage check excludes faults (cold, overcurrent, overtemperature).
   - `taper`: 14.4 V or more, under 4 A and CMOS on for 3 minutes. If CMOS turns off later in the same charge, that is logged as `cmos-after-taper`.
   - Each one logs a `Gauge full:` line with the totals and hidden Ah, then resets them. Up to 6 of these lines are kept (also in NVS) until WiFi is up, because the van is often offline when it charges.
   - The pair counts as full when both have been full in the same charge. A battery stops counting as full once the pair has discharged 5 Ah (a guess).
   - State is saved in NVS (`Preferences`, namespace `batgauge`) at most every 10 minutes, so a reboot can lose up to 10 minutes. Times are kept as uptime until the clock is set.
5. **Low-voltage warning**: the Ah and hours turn red when both batteries read under 12.5 V for 5 minutes (threshold is a guess).
6. **Logger fix**: `Logger::log(const char[])` checked the pointer size instead of the line length, so a long line could write past `logCache` with WiFi down.

**Step 2 (done 2026-12-28, result above)**: compare the Ah each battery took (`in` on the `Gauge full:` lines) with what it said it had used plus `hidden`, and set `HIDDEN_FILL` from that. If the hidden current turns out not to be real, set it to 0. That line's `in` only covers the time since the last full charge or since this firmware was first flashed.

Not planned: switching batteries through the BMS (no documented output on/off command).

There is no OTA, so flashing needs USB. Read back the running flash first, and afterwards confirm that both batteries, the BT2 and the log lines come back.

## The SOK BMS Protocol

SOK batteries ship with a Bluetooth-enabled BMS (Battery Management System). The protocol was reverse-engineered by capturing traffic from the SOK mobile app.

### BLE Services and Characteristics
Unlike the BT2, SOK uses a single service with two characteristics:
```
service          0000ffe0-0000-1000-8000-00805f9b34fb     // Main service for both TX and RX
txCharacteristic 0000ffe2-0000-1000-8000-00805f9b34fb     // TX - send commands (write without response only)
rxCharacteristic 0000ffe1-0000-1000-8000-00805f9b34fb     // RX - receive notifications
```

**Important:** The TX characteristic only supports `writeNoResponse` mode. Using `write` with response will fail.

### Command Format
Commands follow a simple structure:
```
ee <cmd> 00 00 00 <checksum>

ee       Prefix byte (all commands start with 0xEE)
<cmd>    Command byte (C1, C2, or C4)
00 00 00 Padding/parameters (always zeros in current implementation)
<checksum> Single-byte checksum (differs per command)
```

**Supported Commands:**
| Command | Bytes | Purpose | Response Packets |
|---------|-------|---------|------------------|
| C1 | `ee c1 00 00 00 ce` | Read CMOS/DMOS status and temperature | 2 (0xF0 + 0xF2) |
| C2 | `ee c2 00 00 00 46` | Read heating status | 2 (0xF0 + 0xF3) |
| C4 | `ee c4 00 00 00 4f` | Read protection status | 1 (0xF9) |

**Important:** Commands C1 and C2 each return **two separate notification packets** - you must wait for both before sending the next command. The first packet (0xF0) contains the base battery data (SOC, voltage, current), and the second packet contains command-specific data. This is unusual for BLE protocols where typically one command = one response.

Commands must be sent **sequentially** - wait for all response packets before sending next command. The code cycles through C1 → C2 → C4 repeatedly.

### Response Format
Responses come as notifications on the RX characteristic. All response packets start with `0xCC`:
```
cc <type> <data...>

cc       Response prefix
<type>   Packet type identifier
<data>   Variable length payload
```

**Two-Packet Response Pattern:**
Commands C1 and C2 return **two packets** each:
1. **Base packet (0xF0)** - Contains SOC, voltage, current, capacity, cycles
2. **Secondary packet (0xF2 or 0xF3)** - Contains command-specific data

Command C4 returns a **single packet (0xF9)** with protection status.

### Packet Types

#### Base Packet (0xF0) - Returned with C1 and C2
Contains primary battery data. All multi-byte values are **little-endian**.
```
Offset  Bytes  Description
------  -----  -----------
0       1      0xCC prefix
1       1      0xF0 packet type
2-3     2      Unknown/reserved
4       1      SOC (State of Charge) as percentage (0-100)
5-8     4      Voltage in 0.0001V units (divide by 10000 for volts)
9-12    4      Current in 0.001A units, signed (divide by 1000 for amps, negative = discharge)
13-16   4      Capacity in 0.001Ah units (divide by 1000 for amp-hours)
17-20   4      Cycle count
```

Example parsing:
```cpp
int soc = basePacketData[4];                                    // Direct percentage
float volts = bytesToInt(&basePacketData[5], 4, false) / 10000.0;   // e.g., 136500 → 13.65V
float amps = bytesToInt(&basePacketData[9], 4, true) / 1000.0;      // Signed, negative = discharging
float capacity = bytesToInt(&basePacketData[13], 4, false) / 1000.0; // e.g., 206000 → 206Ah
int cycles = bytesToInt(&basePacketData[17], 4, false);             // Charge/discharge cycles
```

#### CMOS/DMOS Packet (0xF2) - Response to C1
Contains charge/discharge MOSFET status and temperature.
```
Offset  Bytes  Description
------  -----  -----------
0       1      0xCC prefix
1       1      0xF2 packet type
2-18    17     Unknown/cell data
19-20   2      Temperature in 0.1°C units (divide by 10)
21      1      DMOS flag (discharge MOSFET: 1 = enabled)
22      1      CMOS flag (charge MOSFET: 1 = enabled)
```

#### Heating Packet (0xF3) - Response to C2
Contains heater status (SOK batteries have built-in heaters for cold weather).
```
Offset  Bytes  Description
------  -----  -----------
0       1      0xCC prefix
1       1      0xF3 packet type
2       1      Heating flag (1 = heater active)
```

#### Protection Packet (0xF9) - Response to C4
Contains protection status flags. This packet is monitored with a counter - if no 0xF9 packets received for 50+ read cycles, protection is assumed inactive.
```
Offset  Bytes  Description
------  -----  -----------
0       1      0xCC prefix
1       1      0xF9 packet type
2       1      Protection flag (non-zero = protection triggered)
```

### Timing and Sequence
```
1. Connect to SOK device (matches "SOK-" prefix during scan)
2. Discover service 0xFFE0
3. Subscribe to notifications on 0xFFE1
4. Send C1 command on 0xFFE2
5. Wait for 0xF0 base packet + 0xF2 secondary packet
6. Send C2 command
7. Wait for 0xF0 base packet + 0xF3 secondary packet  
8. Send C4 command
9. Wait for 0xF9 packet
10. Repeat from step 4
```

The code validates responses by:
- Checking 0xCC prefix byte
- Matching expected secondary packet type (0xF2 after C1, 0xF3 after C2)
- Tracking two-packet sequences (must receive both before sending next command)

### Data Freshness
- `SOK_BLE_STALE` (120 seconds) - Data considered stale if no updates received
- `lastHeardTime` updated on each successful notification
- `isCurrent()` returns false if data is stale