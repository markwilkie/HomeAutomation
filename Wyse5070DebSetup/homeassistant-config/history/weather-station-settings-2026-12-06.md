# Weather station settings helpers: initial values (2026-12-06)

`packages/weather_station.yaml` added the M4c settings helpers. A new
`input_number` / `input_datetime` starts at its minimum (60 s, 00:00), so
right after the first deploy their values were set once through the HA API
to the plan's defaults (WeatherStationThread/PLAN.md Decisions 8 and 10,
M4c): day interval 120 s, night interval 600 s, night 22:00-06:00,
low-battery threshold 3.55 V, low-battery interval 3600 s, Thread poll
period 30 s, OTA version empty. After that the values are HA state, changed
on the Weather dashboard.

## Anemometer power (later the same day)

`input_boolean.weather_station_anemometer` was added for firmware 0.6.6
(anemometer powered from GPIO6, switchable). A new input_boolean starts off,
so right after the deploy it was turned on once through the HA API; the
default is anemometer on. The settings automation sends `anemometer: false`
only when the helper is explicitly off.
