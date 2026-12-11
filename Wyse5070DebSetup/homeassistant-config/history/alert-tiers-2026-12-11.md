# Alert tiers: green / yellow / red (2026-12-11)

Owner's rule: HA alerts are urgent only and go to the phone **once** per
episode; "fine but not ideal" goes to the weekly health email.

- Green = ideal (between the "green" helpers, the Spa graph target lines).
- Yellow = between green and red: weekly email only, no HA alert.
- Red = urgent: one phone alert + HA persistent notification, latched by
  `input_boolean.alert_sent_*`; re-armed after 6 h straight out of red.

Why: the logbook for Dec 4-10 showed the spa pH alert fired 9 times (pH ~8.0
against a 7.8 alert line) and high wind 5 times (1 h cooldown).

Live helper values changed (values aren't in git, so recorded here):

| Helper | Before | After |
|---|---|---|
| `input_number.spa_ph_low` (red below) | 7.5 | 7.0 |
| `input_number.spa_ph_high` (red above) | 7.8 | 8.4 |
| `input_number.spa_orp_urgent_mv` (new, red below) | - | 600 |
| `input_number.spa_orp_high_mv` (was label High, yellow; now red above) | 800 | 850 |

Red values are general spa-chemistry guesses (eyeballed), not tuned on this
spa. Rollback: revert the commit, `./deploy.sh`, set the two pH helpers back.

Removed: `automation.spa_alert_salt_low` (salt low is yellow now); its
orphaned entity-registry entry was deleted after the deploy.

Same day, second change (owner): chlorine too high is red too
(`automation.spa_alert_chlorine_high`, ORP > 850 mV for 3 h, skipped for 24 h
after Boost or MPS is logged). 850 because the daily ORP high stayed at or
below 795 mV since calibration (~Nov 23; measured, HA statistics). The spa
settings moved from the Config dashboard's Under Deck view to tabs on the Spa
dashboard (Settings, Calibration, Device), like Weather.
