#!/bin/sh
# Pull spa history from Home Assistant on wyse into hall.json. The HA token stays on wyse.
# HA keeps ~10 days, so save runs.json (python runs.py) before older data is purged.
# Usage: ./fetch_history.sh 2026-11-26T00:00:00Z 2026-12-07T08:00:00Z
ssh mwilkie@192.168.15.30 "T=\$(sed -n 's/^HA_TOKEN=//p' /mnt/data/appdata/homeassistant/.env); curl -s -H \"Authorization: Bearer \$T\" 'http://localhost:8123/api/history/period/$1?end_time=$2&filter_entity_id=sensor.spa_ph,binary_sensor.spa_pump_running,sensor.spa_water_temperature,binary_sensor.smarterspa_generating&minimal_response&no_attributes'" > hall.json
