# Weather station history reset (2026-12-07 ~01:10 UTC)

Mark asked to clear the bench-test data once the station was on the roof
and calibrated, so it doesn't skew graphs and totals.

- Before: copy of the recorder DB at
  `/mnt/data/appdata/homeassistant/db-backups/home-assistant_v2-before-weather-purge-20261207.db`
  (sqlite online backup, quick_check ok). Restore = stop HA, copy it back
  over `config/home-assistant_v2.db`.
- `recorder.purge_entities` (keep_days 0) for `sensor.weather_station_*`,
  `sensor.roof_weather_station_*`, `binary_sensor.weather_station_*`,
  `binary_sensor.roof_weather_station_*` — 3245 state rows before.
- `recorder/clear_statistics` (websocket) for the station's 23 long-term
  statistics (the 7/30-day graphs).
- Rain reset to 0: `utility_meter.calibrate` on rain today / month / year,
  and the rain total's state set to 0 (its trigger template adds each
  report to its own state). First report after (01:12:15) kept it at 0.
- Not touched: the old SmartThings station (`sensor.roof_weather_device_*`),
  the settings helpers, and the vane calibration values.
