# SmartThings -> Home Assistant: remaining migration plan (written 2026-12-11)

Goal: retire the SmartThings v3 hub. Everything local moves to HA's own radios on wyse
(Z-Wave JS UI + Z-Stick Gen5, Zigbee2MQTT + EmberZNet coordinator on channel 11, OTBR +
matter-server). Nothing stays on SmartThings (Mark, 2026-12-13): the **refrigerator and Arlo
come out of HA entirely**, the **Mysa baseboards move to mysa2mqtt** (a bridge on wyse publishing to wyse's broker), and
at the end HA's SmartThings integration itself is removed.

Who does what: **Claude** = everything that is config, code, deploys, CLI, and running
inclusion/exclusion from wyse. **Mark** = only what needs hands or a phone: pressing buttons
on devices, reading PINs off labels, the ST app's Matter "share" code, cloud logins,
unplugging the hub.

Evidence labels: **[measured]** = read from the live system on 2026-12-11 (SmartThings CLI
`devices -j`/`devices:health`/`devices:preferences`, HA `.storage` registries and `/api/states`,
OTBR `ot-ctl`, Z2M `bridge/info`, `ip -6 route` on wyse). **[guess]** = from memory or
inference, to confirm at that step.

## Inventory of what is still on SmartThings [measured]

| Protocol | Device | Make/model | Notes |
|---|---|---|---|
| Z-Wave | Kitchen Smoke Detector, TV Smoke Detector | First Alert ZCOMBO (0138-0001-0003) | S2 Authenticated: needs the DSK PIN; battery |
| Z-Wave | Garage Door #2 | Ecolink tilt sensor (014A-0004-0003) | non-secure; battery |
| Z-Wave | Garage Door | GoControl/Nortek garage opener (014F-4744-3531) | **S2 Access Control**: needs DSK PIN |
| Z-Wave | Truck Heater | Zooz ZEN15 (027A-0101-000D) | mains, repeater |
| Z-Wave | Master Awning (+ Awning Up/Down children) | Enerwave dual relay (011A-0111-0606) | mains, repeater; drives the awning motor |
| Z-Wave | Repeater | unknown (ids all 0, S2 failed) | OFFLINE flag since 2023-06-27: dead record, just delete |
| Zigbee | Hottub Button, Deck Lights Button | Third Reality 3RSB22BZ | battery |
| Zigbee | Garage Button | Samjin (SmartThings button, also temperature) | battery; fussy to pair off ST [guess] |
| Zigbee | Sengled Dimmer Switch | Sengled E1E-G7F remote | no ST routine uses it: still wanted? |
| Matter/Thread | 6 shades (End Left 2, End Right 1, Middle Side 3, Side Right 4, Left Side 5, Dormer) | JLM, sleepy | on ST's Thread network `ST-3011356111` |
| Matter/Wi-Fi | Deck Lights (+ Bug light = 2nd outlet), Landscape, living room light plug | TP-Link Tapo | Wi-Fi, easy to share |
| Matter/Wi-Fi | Mini-Split AC Bridge | our board | already in HA directly; only remove from ST |
| Cloud | FRONT DOOR (August), Downstairs door (Yale) | | -> HA August/Yale integration |
| Cloud | String lights | Kasa KP405 | -> HA TP-Link integration (local) |
| Cloud | Refrigerator, Arlo | Samsung, Arlo VMC2030A | **remove from HA entirely** (step 0) |
| Cloud | Baseboards | Mysa Baseboard V1 (ST name `MysaV1`) | -> mysa2mqtt container on wyse, MQTT discovery into HA (step 0) |
| LAN (ours) | MQTT Side Shades, MQTT End Shades | blind_controller via MQTTDevices driver | publishes `{"group":"sideblinds"/"endblinds","action":"up"/"down"}` to `blinds/control` on the **NAS broker 192.168.15.10** (port open from wyse) |
| LAN (ours) | Shade Checker | own `wilkie.shadechecker` driver | two switches remembering end/side shade state (RF is one-way) |
| LAN (ours) | 4 soil sensors + Soil Gateway | Soiler | OFFLINE (gateway since 2026-11-15, sensors since 2026-10-09)* |
| LAN (ours) | Weather Device, Wind/Rain Info, Admin Device | old roof station | dead since 2026-11-27; replaced by the Thread station |
| LAN (ours) | Spa, Spa View Device | old spa | replaced by SpaV2 Spa Monitor |
| LAN/virtual | Web Requestor, MQTT Device Creator, Awning State | helpers | retire / replace with HA helpers |

\* `/health` dates are when the online flag last flipped, not last data (see
`../smartthings-inventory.py` header); OFFLINE itself is current.

Facts that shape the plan [measured]:
- Z-Wave JS has **no nodes** yet besides the stick; Z2M has 3 devices and only **one router**
  (Third Reality plug, Dormer).
- wyse has an IPv6 route to `fd40:cb54:b1f7:1::/64` via the ST hub (MAC 28:6d:97 = Samjin), so
  HA's matter-server can reach devices on ST's Thread network **while the hub is up**. Shared
  shades will work in HA immediately but die when the hub is unplugged, so they need a final
  reset + recommission onto `WilkieMatterNet` (step 7).
- OTBR has 3 other routers on `WilkieMatterNet`; which one is near the deck (Spa Monitor?) is
  **[guess]**, checked at step 7.
- **SmartThings API goes paid on 2026-12-15** (SmartThings community post 311942 and
  home-assistant.io/integrations/smartthings, read 2026-12-13): after that date HA's SmartThings
  integration needs a paid SmartThings "Developer Plan" or it stops talking to SmartThings. Price
  not published by SmartThings (one forum user quotes GBP 59.88/year, unverified). The SmartThings
  app and the hub's local routines stay free. wyse runs HA 2026.8.0 with the cloud-linked
  SmartThings integration [measured], so everything HA sees through SmartThings goes dark on the
  15th unless the plan is bought or that device has already moved. ~~Open decision (Mark): buy
  the plan as a bridge, rush steps 1-4, or let it lapse.~~ **Decided 2026-12-27 (Mark): let it
  lapse.** HA's SmartThings integration has failed setup since 2026-12-20 14:30 (`subscription_id`
  missing from `create_subscription`, HA log) [measured]; whether that is the paywall is a
  [guess]. Its devices staying unavailable is expected until each is migrated; don't treat them as
  a fault (history/power-outage-2026-12-20.md). The SmartThings CLI used in this plan may be
  affected too [guess].
- ST app-made routines are invisible to the public API (history/smartthings-routines-2026-12-07.md),
  so turning them off is done on my.smartthings.com (Claude via Chrome if signed in) or in the app.

## Rules for every step

- **Keep entity_ids.** For each device: delete the ST entity, then give the new entity the old
  entity_id in `registry/registry.yaml`. Dashboards and automations (e.g. weather_automations.yaml
  uses `light.deck_awning_down/up`, `switch.hidden_awning_state_on_down`) keep working unchanged.
  Long-term statistics should continue under the same id if units match **[guess]**.
- **Swap routine and automation together:** enable the HA automation and turn off the ST routine
  in the same step, never both live (a button toggle run twice cancels itself).
- **Rollback:** the hub stays plugged in until step 8; any device can be re-paired to it. Config
  rollback is the previous commit + `./deploy.sh`.
- Each step ends with a check that the device reports in HA and its automation fires.

## Steps

### Step 0: upgrade Home Assistant, drop the fridge and Arlo, add Mysa
1. *Claude:* **upgrade HA** from 2026.8.0 to the current stable (2026.12.2 or later; the HA docs
   flag a critical security fix). Not needed for Mysa any more (0.3 uses MQTT), only for the
   security fix, so it can go anywhere in the plan. wyse never pulls images on its own
   [measured: no Watchtower, cron or timer], so: tag the running image `home-assistant:2026.8.0`
   (the no-download rollback), confirm last night's backup, read the 2026.9-2026.12 breaking
   changes for the integrations in use, pull + recreate, then check devices, automations,
   dashboards and `./deploy.sh --registry-check`. HA is down a few minutes; done when Mark says.
2. *Claude:* **remove the refrigerator and Arlo** from HA: their devices in
   `registry/registry.yaml` (`Refrigerator`, `Arlo`), the fridge cards in `dashboards/home.yaml`
   and `dashboards/config.yaml`, and their entities in `dashboards/system.yaml`
   (`sensor.deck_arlo_battery`, `switch.deck_arlo`, `binary_sensor.deck_arlo_motion`,
   `sensor.kitchen_refrigerator_fridge_temperature`). They stay in the SmartThings app; they
   just aren't in HA.
3. **Mysa baseboards -> mysa2mqtt** (github.com/bourquep/mysa2mqtt; Mark chose it 2026-12-13).
   Why this one (read 2026-12-13): its table lists `BB-V1-X` "Tested and working"; latest
   release 3.3.1 on 2026-11-14, the most active of the three Mysa options; commands fall back
   to Mysa's REST API when its cloud MQTT drops them. The alternatives: kgelinas/Mysa_HA (BB-V1
   still "call for testers", open issue #12 "BB-V1 ... not updating temperature in HA", last
   release March) and axelrtgs/mysa (claims BB-V1 verified, no users visible). Risks [guess,
   from its issues]: open #323, cloud connection hangups with memory growth; and every option
   depends on Mysa's undocumented cloud API and the internet.
   - *Claude:* `setup-mysa2mqtt.sh` writing a compose file (`restart: unless-stopped`, image
     pinned to a version tag, memory limit because of #323), env file on the host only
     (Mysa login + wyse MQTT user; mind its README note that `$`/`#` in the password get mangled
     by Compose/dotenv), pointed at wyse's mosquitto. Dashboard card (8085) + README port/service
     row in the same change.
   - *Mark:* give the Mysa account login (typed into the host's env file, not into chat or git).
   - *Claude:* check the thermostat appears via MQTT discovery, set a setpoint from HA and see it
     on the thermostat, keep `sensor.upstairs_baseboards_temperature` / `_heating_setpoint` ids
     (or update dashboards), add the thermostat to the Home dashboard (read-only today, per
     dashboards/config.yaml), remove the SmartThings copy. Rollback: stop the container; the
     SmartThings copy keeps working until the 2026-12-15 API change.

### Step 1: no hands needed except the phone (~20 min of Mark's time)
1. **Kasa string lights** -> TP-Link integration. *Claude.*
2. **Locks** -> August/Yale integration. *Mark:* sign in when the HA login page opens (Claude
   sends the link). *Claude:* "Lock door at ten", "Lock front door after opened" automations.
3. **Tapo plugs** (Deck Lights/Bug light, Landscape, living room plug). *Mark, per device in the
   ST app:* device -> menu -> share with another service/Matter -> read Claude the pairing code.
   *Claude:* commissions it into HA via matter-server, renames entities to the old ids.
4. **The 6 Thread shades, same share** (interim, works while the hub is up).
5. *Claude:* "Turn off spa lights @10", "Deck Lights, Power off" automations; turn off those ST
   routines.

### Step 2: Z-Wave mains devices (Mark at each device for ~1 min)
Order: Truck Heater, awning relay, garage opener (mains first so the mesh exists for the battery
devices). Per device: *Claude* starts exclusion on Z-Wave JS (any controller can exclude, so the
ST app isn't needed) -> *Mark* presses the device's button -> *Claude* starts S2 inclusion ->
*Mark* presses again and reads the 5-digit DSK PIN (opener only) -> *Claude* renames, deletes
the ST record with the CLI, heals the network.
- Button presses **[guess, confirmed from the manual at the step]**: ZEN15 = 3 quick presses;
  Enerwave = program button; GoControl opener = button on its Z-Wave module.
- *Claude:* Awning State -> `input_boolean` + the two "Set awning state" automations; truck
  heater schedules (met.no/station temperature instead of ST's forecast); garage auto-close after
  21:00 and "garage opened" alert. *Mark:* watch one awning up/down test.
- Delete the dead "Repeater" record.

### Step 3: Z-Wave battery sensors (~15 min, loud)
Tilt sensor, then both smoke detectors in one sitting. *Claude* deploys the smoke/CO/low-battery
alert (critical phone notification) **before** moving them. *Mark:* wake/press per the manual,
read the DSK PIN (on the detector, often in the battery compartment **[guess]**), then press each
detector's test button to prove the alert arrives.

### Step 4: Zigbee buttons (~10 min)
*Mark:* hold each button to factory-reset it near the TV Room. *Claude:* permit-join in Z2M,
rename, delete the ST record, rebuild "Hottub Button" (toggle Landscape), "Deck Lights Button"
(toggle Deck Lights + living room plug), "Garage button" (open door). Then check link quality:
if the basement Hottub button is weak, buy one more Zigbee router plug. Sengled remote: migrate
or retire (Mark's call).

### Step 5: A-OK blinds, and one MQTT broker (Mark: plug in the controller, watch the blinds)
Goal (Mark, 2026-12-13): **one MQTT broker, the mosquitto on wyse**; the NAS broker
(192.168.15.10) is retired. Checked 2026-12-13 [measured]: listening to everything on the NAS
broker for 25 s showed only the blind controller's retained `blinds/status` (online, IP
192.168.15.151); the NAS hides `$SYS`, so its full client list is unknown. In the repos only
blind_controller (firmware + `mqtt_pub.py`) points at the NAS.
1. *Claude:* MQTT covers for the side and end groups in a package, plus `input_boolean`s that
   replace Shade Checker; weather_automations.yaml re-pointed at them.
2. *Mark:* bring the blind controller (ESP32 DevKit at .151, no OTA in its firmware) to the PC
   on USB. *Claude:* read back its current flash with esptool (the rollback), write
   `credentials.h` (not in this checkout) pointing at wyse 192.168.15.30 with the wyse MQTT
   user, flash, check `blinds/status` arrives on wyse. *Mark:* put it back, watch both groups go
   down/up once from HA. Wi-Fi SSID/password: reuse MiniSplit's `secrets.h` if it's the same
   network **[guess]**, else Mark supplies them.
3. *Claude:* point `mqtt_pub.py` and blind_controller/README.md at wyse.
4. After step 8 (ST's MQTTDevices driver gone): *Mark:* stop the MQTT broker package on the NAS
   (DSM). *Claude* first listens on it again to confirm nothing else is connected.

### Step 6: Soiler (separate project, does not block retiring the hub)
It's already offline in ST, so nothing is lost meanwhile. Its unflashed firmware points at
`192.168.15.24` (`SoilerGateway/MyMqtt.h`), which no longer answers [measured 2026-12-13]:
change it to wyse 192.168.15.30 before flashing. Needs: HA MQTT sensor package, Rachio
integration (*Mark:* API key/login), and flashing the gateway (*Mark:* plug the Heltec into the PC;
*Claude* reads back the current flash first as rollback). See ../../Soiler/HOME_ASSISTANT_MIGRATION_PLAN.md.

### Step 7: Thread shades onto HA's own network
Factory-reset each shade and commission it from wyse with `commission-thread-device.sh`.
Open problem: that needs the shade within Bluetooth range of wyse (TV Room). Try the Dormer shade
first; if deck shades are out of range, options are a USB Bluetooth extension cable to wyse or
phone commissioning once ST's Thread network is gone. *Mark:* press each shade's reset (method
from the JLM manual) and read the pairing code. *Claude:* runs the script, verifies OTBR
partition `0x2d2f19a4`, restores entity ids.

### Step 8: Cleanup and unplug
*Claude:* delete retired ST devices (old weather x4, Spa, Spa View, Web Requestor, MQTT Device
Creator, Shade Checker, Awning State, soil devices once step 6 is done), remove the Mini-Split's ST
copy, turn off the old weather routines and the rest, update registry/dashboards and notes.
*Mark:* unplug the hub and keep it in a drawer for ~2 weeks as the rollback. *Claude:* remove
HA's SmartThings integration (nothing is left on it after step 0) and the `SmartThings Stream
Watchdog` automation in automations.yaml.
