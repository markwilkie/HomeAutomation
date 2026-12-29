# Tire pressure over OBD: test plan

Status, 2026-12-29: **plan only**, nothing built or tried in the van. For a PC session to build; the wyse helper doesn't build or flash.

Labels: *checked* = read in our code, a capture or the named source. *Guess* = likely, not proven. *Unverified* = only the van can tell.

## Goal
Find out whether the 2008 Sprinter's (906 body, OM642) tire pressure module gives live pressures through the OBD port, using the CANBed Dual that is already plugged in. If it does, add them to the trip meter. This is a yes/no test, not the finished feature.

**Cheaper first check:** have a shop with a Mercedes-capable scanner open the tire pressure live data right after a drive. Four pressures there = build this. Only sensor IDs and set pressures = the test below will probably find no more.

## Why: the warning isn't trusted
Reported by the owner 2026-12-29: the system keeps reporting low pressure, and after a restart it's fine. So the **stored faults and set pressures matter as much as live pressure**: they can show which kind of false alarm this is, even if live pressure isn't available.

How the module decides (*checked*, slides 60, 67-69, 78; example for a 29 psi set pressure, the size of the margins at our pressures is not given):
- Soft warning, 25.4 psi, corrected for temperature. Shown at the end of a trip.
- Hard warning "check tires", 23.2 psi, **not** corrected for temperature.
- Fast loss, more than 3.6 psi in a minute.
- Fixed legal minimum, 21.7 / 24.9 psi.
- A missing sensor or system fault is a different signal: the lamp **flashes 60 s**, then stays on.

Candidate causes, none confirmed:

| Cause | Would look like | Check |
|---|---|---|
| Set pressures stored too high, or stored when the tires were warm | Steady lamp, mostly on cold starts, gone once the tires warm up | Read the set pressures; log outside temperature at each warning |
| One sensor sending wrong readings (fitted 2020-03) | Steady lamp at any temperature, tires fine on a gauge | Read each sensor with a tire shop tool and compare with a gauge |
| Real slow leak | One tire always lowest | Gauge all four, cold, weekly |
| Weak sensor battery, poor reception, low supply voltage | Flashing lamp or "NO TPMS", not a low pressure warning | Stored faults |

## What we know

| Finding | Label |
|---|---|
| Factory sensors: Siemens VDO, 315 MHz. Module N88/1 is in the driver's seat box, on the interior CAN bus; the ignition switch module (EZS) passes diagnostics to the OBD port | checked (Mercedes 2009 training slides) |
| Mercedes read requests pass through the OBD port with no session: `CANCapture` reads transmission temp with `0x7E1`, `21 30` and gets answers on `0x7E9` | checked (our code and candumps) |
| The tire module is at request `0x6B8`, reply `0x4F8` | **guess**. From a C-Class list (MBUX-Port). 9 of the 18 address pairs that the WiCAN project captured from the dealer tool on a 2016 EU 906 match that list exactly, but its van had no tire module in the table. The list isn't right for every module: steering column and instrument cluster have other 906 addresses |
| Scan tools list the 906 tire module "up to model year 2010" with live data | checked (iCarsoft, FCAR lists); neither says what the data is |
| The dealer tool shows sensor IDs, *set* pressures front/rear, minimum pressure, supply voltage and "vehicle stationary" | checked (slides 71-72, screenshots from an ML) |
| The module gives **live** pressures over OBD | **unverified, the main risk**. No live pressure appears on those slides |
| Sensors transmit about once a minute while driving (every 15 s at first) and stop about 15 min after parking | checked (slides) |
| The sensors can read the rear tires' pressure | One 2007 owner's VDO SE10003A set read correctly above 70 psi. **Corrected 2026-12-29:** this plan first said they top out near 50 psi; that owner withdrew it later in the same thread (their hand tool showed 50.5 as a default). Which part ours are is still unknown |

## The test sketch
New sketch `TirePressure/TirePressure.ino`. Don't change `CANCapture`. Log to USB serial (115200) and save it on a laptop. The sketch must **not** wait for the go-ahead from the trip meter on Serial1 as `CANCapture` does.

Reuse from `CANCapture`: Wire1 on SDA 6 / SCL 7, `CANBedDual CAN1(1)`, `CAN1.init(500000)`, 8-byte frames padded with 0. The library's default filter should accept every address (checked in `canbed_dual.cpp`: mask 0, filter 0; not tried).

Write a new receive loop instead of using `isotp.cpp` / `PID.ino` as they are (all checked):
- `PID.ino` only knows the reply addresses for `0x7DF` and `0x7E1`.
- `IsoTp::receive()` drops every other address silently, so a scan would find nothing.
- It returns on the first reply, so "please wait" (`7F xx 78`) would look like the answer.
- `rcv_ff()` takes a length up to 4095 but the buffer is 128 bytes.

The loop needs to:
1. Read raw frames with `CAN1.read()` and log time, address and bytes.
2. Ignore background traffic `0x001`, `0x200`, `0x208`, `0x2F3` (seen on the 2016 van; add others seen here).
3. Rebuild multi-frame replies: send flow control `30 00 00` to the **request** address, check frame order, cap the length at the buffer and log anything longer as cut off.
4. On `7F xx 78`, keep waiting (up to 2 s). Log any other `7F <service> <code>` as a refusal.
5. Match the reply to the request: service + 0x40, same item number.

Leave 25 ms between requests, as `CANCapture` does. Wait 500 ms for a reply in the sweep and 100 ms in the address scan (*guess*).

**Only these services may be sent:** `1A` (identification), `21` (read), `18` (read stored faults), `10 92` / `10 81` (start / end diagnostic session), `3E` (keep session alive). Build that list into the send function. Never send `11`, `14`, `27`, `2E`, `30`, `31` or `3B` (reset, clear, unlock, write, actuate), and never use a broadcast address with `10 92`.

## Rollback (before flashing)
The CANBed is an RP2040. Before the first flash, read back what is on it now (`picotool save -a`, board in BOOTSEL mode) and keep the file outside `build/`. Don't rely on the repo's `CANCapture` being the version installed: not checked. **Write the saved file back once and confirm the trip meter still works**, then flash the test sketch. After testing, restore it and confirm the trip meter gets data.

## In the van
Parked, engine off, ignition on. Laptop on the CANBed's USB. The trip meter shows no engine data during the test.

1. **Set up.** Measure all four tires with a gauge and write them down. Drive 10+ minutes. Start within 15 minutes of parking. The test sketch can already be loaded before the drive.
2. **Check the link.** `21 30` to `0x7E1`, expect `61 30 ...` on `0x7E9`. If not, stop: the fault is in the sketch or wiring.
3. **Find the module.** `1A 87`, then `1A 86`, to `0x6B8`. Any reply on `0x4F8`, even a refusal, means a module is there.
   - Silent: send `10 92` to `0x6B8` and try again.
   - Still silent: scan `0x5B0`-`0x7FF` with `1A 87` and log every reply address. Skip airbag `0x6BC` and ESP `0x784`, plus the known 906 modules below. Takes about 1 minute at 100 ms each.
4. **Read the stored faults** (do this before the sweep). `10 92`, then `18 02 FF 00`, then `10 81`: the sequence the dealer tool uses on the older-protocol 906 modules (WiCAN). Reply is `58 <count>` then 3 bytes per fault. Never send `14`, which clears them.
5. **Read everything.** `21 00` to `21 FF`, twice, logging all replies. Worst case just over 2 minutes a pass if every item is silent. If most are refused, send `10 92`, repeat with `3E` every 2 s, and finish with `10 81`.
6. **Confirm it's the tire module.** Look for four 4-byte sensor IDs (the slide examples start with `80B`) the supply voltage and the set pressures. Write down the set pressures and compare them with the door sticker.
7. **Find live pressure.** Let 5 psi out of one tire, measure it, drive 10+ minutes, repeat step 5 and compare. Refill the tire afterward.

**Set pressures are a trap:** they look like tire pressures but don't change. Only a value that follows the 5 psi change counts. Don't press the tire pressure reset during the test: it stores the current pressures as the new set values.

Known 906 modules (WiCAN, 2016 EU van), request -> reply:
`4E0->5FF` ignition switch, `7E0->7E8` engine, `7E1->7E9` transmission, `788->789` selector lever, `784->785` ESP, `662->4E2` SAM, `778->779` fuel pump, `730->4F0` trailer, `792->793` steering column, `667->4E7` overhead panel, `6A5->4E5` upper panel, `65E->48B` collision assist, `5D6->4F6` radio, `633->4C6` navigation, `796->797` instrument cluster, `791->4F1` air conditioning, `6BC->4FC` airbag, `6C8->4E8` driver door.

## What the result means

| Result | Next |
|---|---|
| A value follows the 5 psi change | Work out the scale from the gauge readings, change one tire at a time to learn which value is which wheel, then add the reads to `CANCapture` (with a `0x6B8` -> `0x4F8` mapping) and a tire entry to `TripDisplay` |
| Module found, only IDs, faults and set pressures | Use the faults and set pressures to pick the cause above. OBD won't give live pressure; for that: listen on the interior CAN bus, or a 315 MHz radio receiver. The sensor IDs help the radio route |
| No reply anywhere | Inconclusive. Have a shop scan tool confirm the module answers |

Fallbacks, not planned in detail:
- **Interior CAN:** 83.3 kbit/s, needs a low-speed fault-tolerant transceiver (TJA1055 type) in listen-only mode and no 120 ohm resistor. The C-Class list has a tire message `0x2FF` with one byte per wheel; the training slides say the basic dash shows no pressures, so those bytes may be empty (*unverified*).
- **Radio:** no confirmed decoder for this sensor. First try `rtl_433 -f 315M -s 1024k -Y minmax -M level -S unknown`.
- **Bluetooth valve caps** read by PowerMonitor: bypasses the factory system.

## Still open
- Build the sketch, save the CANBed's current program, run the test, record the results here as measured.
- Which sensor part did Les Schwab fit in 2020?

## Sources
- WiCAN W906: https://github.com/WrenchTime/WiCAN_W906/blob/main/W906.en.md
- iCarsoft list: https://assets.bucketcdn.com/Producten/iCarsoft/iCarsoft-MB-V1.0/SPRINTER_V01.15_Diagnostic_Function_List.pdf
- FCAR list: http://oss-public.fcar.com/public/car-file/a7/cf/cardb/europe/sprinter/v7.00/enfunc.pdf
- CANBed Dual library: https://github.com/Longan-Labs/CANBedDual_Arduino_Lib
- Owner reports: https://sprinter-source.com/forums/index.php?threads/106901/ (sensor range, withdrawn), https://sprinter-source.com/forums/index.php?threads/31094/ (warnings with unchanged pressures)
- C-Class address list: MBUX-Port on GitHub
- Mercedes 2009 Sprinter training slides (tire pressure: 59-78), from the web.archive.org copy of diysprinter.co.uk
