# SmartThings routines inventory (2026-12-07)

All 31 routines on the "My home" location, read from my.smartthings.com/advanced/rules
(Mark signed in; the page reads them from the internal `cupcake-api/clientv1/rules`
endpoint). **The public API does not return app-made routines**: `GET /v1/rules?locationId=`
returned 0 items with both HA's SmartThings OAuth token and a personal access token,
both with `r:rules:*` (checked 2026-12-07). The SmartThings CLI uses that same public API.

Times are local (Pacific). Wind values in the conditions are the old station's numbers;
see "Old station units" below before reusing any threshold.

## Old station units (verified from SmartThings_Edge/ source)

- **Wind is mph labelled KTS.** `WindRain.h`: `WINDFACTOR 3.914639 // 1.75 m/s per
  revolution, 3.9mph`; the Edge driver shows the number with unit KTS. The Thread station
  reports real knots (1.75 m/s = 3.4017 kn). Old 13 "kn" = 13 mph = 11.3 kn.
- **Old gust was not a 3-s gust:** shortest single pulse low-time x two fudge factors
  (`GUSTFACTOR .225`, ULP `2.3`); see WeatherStationThread/PLAN.md M3. No fixed
  conversion to the Thread station's WMO 3-s gust exists; thresholds need retuning.
- **Wind Info `last12.gust`** = the highest gust in the last 12 h (Wind-Driver).
- **Weather Device UV components:** `uvmorning` = uv3, `uvmidday` = uv1, `uvevening` = uv2,
  main = max of the three (Weather-Driver init.lua, ADCHandler.ino). The Thread station
  kept the same sensors and mux order (PLAN.md: 0 = UV1, 2 = UV2, 1 = UV3), so
  `sensor.weather_station_uv_sensor_1..3` and `..._uv_index` map one to one. Assumes the
  sensors still face the same way on the new mount (not checked).
- **`lastHour.pressure`** = pressure now minus 1 h ago (inHg), signed (rise positive).
- **Rain Info `water`** = the same wet/dry moisture sensor as `binary_sensor.weather_station_raining`.

The old station's devices (Weather Device, Wind Info, Rain Info, Admin Device) froze on
2026-11-27 23:48 UTC when it came off the roof; last values: Rain "wet", gust 0.1,
last12 gust 6.6, UV 0, 49.3 F, 29.9 inHg. Routines trigger on changes, so the ones
below have not fired since.

## Use the old weather station (all broken since 2026-11-27)

| Routine | Status | Condition | Action |
|---|---|---|---|
| Auto awning down | Enabled, cloud, last 2026-11-16 | Awning State off AND Awning Up off AND rain rate 0 AND last-12 h gust <= 12.5 AND UV(max) >= 3 AND temp >= 55 F AND moisture dry AND **Nest thermostat (g4)** temp >= 62.5 | Awning Down on, Awning State on, wait 19 s, Awning Down off, push "Awning coming down" |
| Auto awning up | Enabled, local, last 2026-11-16 | Awning State on (no trigger) AND Awning Down off (no trigger) AND (gust >= 13 OR UV(max) <= 2.5 for 45 min OR wet) | Awning Up on, Awning State off, wait 60 s, Awning Up off, push "Awning coming up" |
| Lower side shades | Enabled, local, last 2026-10-28 | last-12 h gust <= 13 AND dry AND MQTT Side Shades open (no trigger) AND uvmidday >= 4 | push; close MQTT Side Shades + Left Side (5), Middle Side (3), Side Right (4) |
| Raise side shades | Enabled, local, last 2026-10-29 | MQTT Side Shades closed (no trigger) AND uvmidday <= 3.9 (no trigger) AND (gust >= 13.2 OR wet OR uvevening <= 1.5 for 30 min) | push; open the same four |
| Lower end shades | Enabled, local, last 2026-10-29 | last-12 h gust <= 13.1 AND dry AND uvmorning >= 2.4 AND MQTT End Shades open (no trigger) | push; close MQTT End Shades + End Left (2), End Right (1), Dormer Shade |
| Raise end shades | Enabled, local, last 2026-10-29 | MQTT End Shades closed (no trigger) AND (gust >= 13.2 OR wet OR uvmorning <= 1.9 for 30 min) | push; open the same four |
| High Wind Alert | Enabled, cloud, last 2026-09-25 | gust >= 20 | push "High Wind Alert" |
| Storm Alert | Enabled, cloud, last 2026-11-15 | pressure <= 29.4 OR last-hour pressure change >= +0.11 | push "Storm coming! (low atmos pressure)" |
| Deck lights awning down/dark | **Disabled**, last 2023-05-27 | Awning State on AND illuminance <= 5000 for 30 min | String lights on at 62 % |

## Use SmartThings' own forecast temperature (still working)

| Routine | Status | Condition | Action |
|---|---|---|---|
| Truck Heater (early) | Enabled, cloud | Sun/Thu/Sat 03:00, if location temp <= 55 F | Truck Heater on, off after 5 h |
| Truck Heater (later) | Enabled, cloud | Mon/Tue/Wed/Fri 07:00, if location temp <= 55 F | Truck Heater on, off after 5 h |
| Truck Heater, Power on | Enabled, local, last 2026-12-06 | every day 03:00 | Truck Heater on (no off) |

## No weather

| Routine | Status | Condition | Action |
|---|---|---|---|
| Set awning state to "up" | Enabled, local | Awning Up on for 10 s | Awning State off; after 60 s Awning Up off |
| Set awning state to "down" | Enabled, local | Awning Down on for 10 s | Awning State on; after 60 s Awning Down off |
| Garage button, pressed | Enabled, local | Garage Button pushed | Garage Door open |
| Auto close garage after 9 | Enabled, cloud | 21:00-06:00 and Garage Door open for 10 min | close it, push "Closing Garage" |
| Garage opened alert | Enabled, cloud | Garage Door (#2?) contact open | push "Garage Door" |
| Lock front door after opened | Enabled, cloud | 22:00-04:00 and FRONT DOOR unlocked for 10 min | lock |
| Lock door at ten | Enabled, cloud | 22:00 daily, if FRONT DOOR unlocked | lock |
| Turn off spa lights @10 | Enabled, cloud | 22:00 daily, if String lights level >= 1 or Landscape on | both off |
| Deck Lights, Power off | Enabled, local | 23:35 daily | Deck Lights off |
| Hottub Button, Pressed | Enabled, local | Hottub Button pushed | toggle Landscape |
| Living Room Lights Button, Pressed | Enabled, local | Deck Lights Button pushed | toggle two switches (ids 27e5d568 = Deck Lights, 11d844a0) |
| Smoke detector issue | Enabled, cloud | either smoke detector: smoke, CO, or battery <= 30 | SMS to Mark's phone + push |
| MiniSplit Cooling temp | Enabled, local, never run | Mini-Split temperature >= 72 | cooling setpoint 70 |
| Living room lights | Disabled | - | toggle |
| ORP below 500, pH above 7.8, pH below 7.2 | Disabled since 2021 | old spa probes | push |
| Soil online / Soil offline | Disabled since 2023 | soil sensor staleness | push |
