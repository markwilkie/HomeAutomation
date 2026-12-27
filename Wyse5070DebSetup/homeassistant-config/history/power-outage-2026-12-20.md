# Grid outage, Dec 20-23 2026, and the house generator

## Generator

The house has a generator; when it runs, only some circuits are powered (Mark, 2026-12-27).
What is on it, from this outage [inferred from HA history + wyse boot log, not checked
circuit by circuit]:

| Device | On generator? |
|---|---|
| wyse (HA, OTBR, every container) | yes |
| MiniSplit | no, grid only |
| Spa | no, grid only |

Anything else: unknown, ask Mark.

**Reading an outage:** MiniSplit and spa unavailable while wyse is up = grid out,
generator on. wyse down too = grid out and generator off. Neither is a device fault.

## Timeline (times PT)

Cause: the Dec 20 snowstorm (wet snow bringing branches onto lines). Seattle City Light
reported about 60,000 customers out at the peak, with the Lake Forest Park area one of
the main clusters (Seattle Times, KIRO 7). Nearly everyone was back by Dec 24.

Measured: wyse boot log (`last`/journal, as listed in the 2026-12-27 weekly health
report) and HA history of `climate.mini_split_ac_bridge_thermostat_1` and
`binary_sensor.spa_readings_live`. Which source was on is inferred.

| When | Grid | Generator | Evidence |
|---|---|---|---|
| Sun Dec 20 ~17:02-17:07 | out | - | wyse stops uncleanly; MiniSplit and spa unavailable from 17:15 |
| Mon Dec 21 01:15-01:17 | brief return | - | MiniSplit reports, then everything drops |
| Mon Dec 21 06:03-06:10 | brief return | - | MiniSplit 06:04, spa 06:06 (pump running) |
| Mon Dec 21 07:18-21:57 | out | on | wyse up, MiniSplit and spa unavailable |
| Mon 21:57 - Tue Dec 22 03:59 | out | off | wyse down too |
| Tue Dec 22 03:59 - Wed | out | on | wyse up, MiniSplit and spa unavailable |
| Wed Dec 23 05:21 | back | - | MiniSplit returns (its "Setpoint mismatch" outage at 05:22 is this restart) |
| Wed Dec 23 07:42 | back | - | Spa returns |

wyse did not reboot when the grid came back on Wed, so the switch from generator to grid
did not interrupt it [measured: no boot listed Dec 23].

Spa water cooled with the heater off: 101.3 F before, 95.45 F on Mon 06:06, 92.75 F on
Wed 07:42 [measured].

## Effect on the 2026-12-27 weekly health report

- The 6 unexpected wyse reboots, the MiniSplit outage and the ~158 h offline list all
  come from this outage.
- Spa pH/ORP for that week cover only Wed onward, after a cold restart [guess that this
  is why they read high].
- SmartThings devices stayed offline after the grid came back: HA's SmartThings
  integration has failed setup since Dec 20 14:30 with `Field "subscription_id" ... is
  missing` from `create_subscription` [measured, HA log]. Not caused by the outage. Mark
  (2026-12-27): fine to leave them out, the plan is to migrate them
  (SMARTTHINGS_MIGRATION_PLAN.md).
