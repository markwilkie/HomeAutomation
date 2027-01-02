
# Requirements / Components
- ESP32 Arduino Core **V3.x** (tested with 3.3.x).  V1.6 was unstable with I2C.  V2.x also works (tested through 2.0.17).  Serial2 pins are set explicitly in code to avoid the 3.x default-pin change.
    - ESP lives here when installed by the IDE: C:\Users\mark\AppData\Local\Arduino15\packages
    - Uses **no_ota** partition scheme (2MB APP / 2MB SPIFFS) since OTA is not used.
- FireBeetle ESP32 board.  Note that the board name is 'FireBeetle-ESP32 (esp32)' 
- Longan Canbed Dual board (https://docs.longan-labs.cc/1030019/)
- LCD screen (I'm using SK-pixxiLCD-39P4-CTP from 4D Systems)
- Pressure sensor for altitude and MAF.  (I'm using MPL3115A2 from Adafruit)
- Differential pressure sensor for pitot. (I'm using P1J-12.5MB-AX16PA https://www.sensata.com/products/pressure-sensors-switches/p1j-low-pressure-sensor-125-mbar-i2c-p1j-125mb-ax16pa)
- Real Time Clock (I'm using PCF8523 from Adafruit)
- GPS module for position tracking (DFRobot TEL0157 / Quectel L76K, I2C at 0x20)

### Arduino Libraries Required
| Library | Used By | Install Via |
|---------|---------|-------------|
| `Adafruit MPL3115A2` | Barometer/altimeter | Library Manager |
| `RTClib` | PCF8523 real-time clock | Library Manager |
| `genieArduino` | 4D Systems LCD | Library Manager |
| `ArduinoJson` | WiFi server responses | Library Manager |
| `DFRobot_GNSS` | TEL0157 GPS module | Library Manager |
| `LittleFS` | Track file storage | Built into ESP32 core |

## New Computer Setup

### 1. Install arduino-cli
```powershell
winget install ArduinoSA.ArduinoCLI
```
Or download from https://arduino.github.io/arduino-cli/latest/installation/

### 2. Configure board manager URLs
```powershell
arduino-cli config init
arduino-cli config add board_manager.additional_urls https://dl.espressif.com/dl/package_esp32_index.json
arduino-cli config add board_manager.additional_urls https://espressif.github.io/arduino-esp32/package_esp32_index.json
```

### 3. Install ESP32 core
```powershell
arduino-cli core update-index
arduino-cli core install esp32:esp32@3.3.7
```

### 4. Install required libraries
```powershell
arduino-cli lib install "Adafruit MPL3115A2 Library"
arduino-cli lib install "RTClib"
arduino-cli lib install "genieArduino"
arduino-cli lib install "ArduinoJson"
arduino-cli lib install "DFRobot_GNSS"
```

### 5. Create secrets.h
Copy `secrets.h.example` to `secrets.h` and fill in WiFi credentials and Papertrail/Traccar config.

### 6. Compile
```powershell
arduino-cli compile --fqbn esp32:esp32:firebeetle32 TripDisplay
```

#### Windows App Control note
On this machine, ESP32 core 3.3.7 helper tools such as `esptool.exe` and `gen_esp32part.exe` were blocked by Windows App Control because they are PyInstaller-packed executables that extract Python DLLs under `%LOCALAPPDATA%\Temp\_MEI...` at runtime.

If compile fails with an error like `Failed to load Python DLL ... LoadLibrary: An Application Control policy has blocked this file`, this workaround is known to work:

```powershell
winget install -e --id Python.Python.3.13 --scope user --accept-package-agreements --accept-source-agreements --silent
& "$env:LOCALAPPDATA\Programs\Python\Python313\python.exe" -m pip install --user esptool
```

Then create this file so the ESP32 platform uses plain Python invocations instead of the blocked helper executables:

`%LOCALAPPDATA%\Arduino15\packages\esp32\hardware\esp32\3.3.7\platform.local.txt`

```text
tools.esptool_py.network_cmd.windows="C:\Users\<your-user>\AppData\Local\Programs\Python\Python313\python.exe" "{runtime.platform.path}\\tools\\espota.py" -r
tools.esp_ota.cmd.windows="C:\Users\<your-user>\AppData\Local\Programs\Python\Python313\python.exe" "{runtime.platform.path}\\tools\\espota.py" -r
tools.gen_esp32part.cmd.windows="C:\Users\<your-user>\AppData\Local\Programs\Python\Python313\python.exe" "{runtime.platform.path}\\tools\\gen_esp32part.py"
tools.gen_insights_pkg.cmd.windows="C:\Users\<your-user>\AppData\Local\Programs\Python\Python313\python.exe" "{runtime.platform.path}\\tools\\gen_insights_package.py"
recipe.hooks.prebuild.4.pattern.windows=cmd /c IF EXIST "{build.source.path}\bootloader.bin" ( COPY /y "{build.source.path}\bootloader.bin" "{build.path}\{build.project_name}.bootloader.bin" ) ELSE ( IF EXIST "{build.variant.path}\{build.custom_bootloader}.bin" ( COPY "{build.variant.path}\{build.custom_bootloader}.bin" "{build.path}\{build.project_name}.bootloader.bin" ) ELSE ( "C:\Users\<your-user>\AppData\Local\Programs\Python\Python313\python.exe" -m esptool --chip {build.mcu} elf2image --flash-mode {build.flash_mode} --flash-freq {build.img_freq} --flash-size {build.flash_size} -o "{build.path}\{build.project_name}.bootloader.bin" "{compiler.sdk.path}\bin\bootloader_{build.boot}_{build.boot_freq}.elf" ) )
recipe.objcopy.bin.pattern="C:\Users\<your-user>\AppData\Local\Programs\Python\Python313\python.exe" -m esptool --chip {build.mcu} elf2image --flash-mode "{build.flash_mode}" --flash-freq "{build.img_freq}" --flash-size "{build.flash_size}" --elf-sha256-offset 0xb0 -o "{build.path}/{build.project_name}.bin" "{build.path}/{build.project_name}.elf"
recipe.hooks.objcopy.postobjcopy.3.pattern="C:\Users\<your-user>\AppData\Local\Programs\Python\Python313\python.exe" -m esptool --chip {build.mcu} merge-bin -o "{build.path}/{build.project_name}.merged.bin" --pad-to-size {build.flash_size} --flash-mode keep --flash-freq keep --flash-size keep {build.bootloader_addr} "{build.path}/{build.project_name}.bootloader.bin" 0x8000 "{build.path}/{build.project_name}.partitions.bin" 0xe000 "{runtime.platform.path}/tools/partitions/boot_app0.bin" 0x10000 "{build.path}/{build.project_name}.bin"
tools.esptool_py.erase.pattern="C:\Users\<your-user>\AppData\Local\Programs\Python\Python313\python.exe" -m esptool {erase.pattern_args}
tools.esptool_py.program.pattern="C:\Users\<your-user>\AppData\Local\Programs\Python\Python313\python.exe" -m esptool {program.pattern_args}
tools.esptool_py.upload.pattern="C:\Users\<your-user>\AppData\Local\Programs\Python\Python313\python.exe" -m esptool {upload.pattern_args}
tools.esptool_py_app_only.upload.pattern="C:\Users\<your-user>\AppData\Local\Programs\Python\Python313\python.exe" -m esptool --chip esp32 --port "{serial.port}" --baud 921600  --before default-reset --after hard-reset write-flash --flash-mode dio --flash-freq 80m --flash-size 4MB {build.flash_offset} "{build.path}/{build.project_name}.bin"
```

Replace `<your-user>` with your Windows username. After that, the normal `arduino-cli compile` and `arduino-cli upload` commands should work again.

### 7. Upload
Find the COM port (plug in the ESP32 via USB):
```powershell
arduino-cli board list
```
Then upload:
```powershell
arduino-cli upload --fqbn esp32:esp32:firebeetle32 -p COM5 TripDisplay
```
Replace `COM5` with the actual port shown by `board list`.

# Screens

#### Main Screen
- <img src="DocImages/nextform.png" alt="TripData" width="50"/> This button goes to the "trip summary forms" which are explained later.
- <img src="DocImages/wind-blowing-icon-9.jpg" alt="Wind" width="50"/> This gauge takes the current vehicle speed and subtracts the wind speed, as measured by the pitot and differential sensor.  The difference is the head/tail wind.
- <img src="DocImages/transmission-temperature-warning-light-icon-1024x654.jpg" alt="Transmission" width="50"/> This radial gauge shows the transmission temperature.
- <img src="DocImages/watertemp.png" alt="Coolant" width="50"/> This radial gauge shows the coolant temperature.
- <img src="DocImages/load.jpg" alt="Coolant" width="50"/> This radial gauge shows the calculated load from ECU.
- <img src="DocImages/turbo-icon-1.jpg" alt="Turbo" width="50"/> This radial gauge shows turbo boost.
- <img src="DocImages/avg_mpg.jpg" alt="Avg MPG" width="50"/> Digits show either real-time MPG, or average.  When early in the trip, it'll be real-time until there's enough miles driven to have a useful average.
- <img src="DocImages/milesleft.jpg" alt="Miles Left" width="50"/> Digits show miles left at the *current* instant MPG number.  (not average)
- <img src="DocImages/Elevation.jpg" alt="Elevation" width="50"/> Current Elevation
- <img src="DocImages/stopwatch.jpg" alt="Time Elapsed" width="50"/> Digits show time elapsed in tenths of an hour *since last stop*.  e.g. .5 is 30 minutes.
- <img src="DocImages/odometer.jpg" alt="Miles Driven" width="50"/> Digits show miles driven *since last stop*.  For other mile totals, see trip summary forms.

### Summary Forms
- There are three summary forms which show additional data: 1) Since last stop, 2) Current segment, and 3) Entire trip.
    - **Since Last Stop**: Is an expanded view of the main screen with data only since the last stop.  Stops are automatically calculated based on ignition on/off.
    - **Current Segment**: Shows information for the current segment.  New segments are created manually.  (see later in this doc)  If no new segment is created, the numbers will match full trip data.
    - **Full Trip**: The information will keep on aggregating until the user manually creates a new trip.  (keep reading to find out how to do this)
- <img src="DocImages/reload.png" alt="Cycle" width="50"/> This button cycles through the three different summary screens.
- <img src="DocImages/home.png" alt="Home" width="50"/> Always goes to the main screen.
- <img src="DocImages/menu.png" alt="Menu" width="50"/> This button goes to the the menu 

### Menu Form
- **Start New Trip**: Zeros out all data (including calibration factors) and gives a fresh start for a brand new trip.
- **Start Segment**: Starts a brand new segment.  This is often useful for tracking days in a multi-day trip.  Also, if you're stopping off somewhere to visit, perhaps you want a new segment for that.
- **Debug**: Does two things: 1) Tries to connect to Wifi if originally unable to on start, and 2) Dumps Trip Segments, Current Data, and the Property Bag to logs.  (see log section on more info)
- **Calib Pitot**: Creates a ratio of vehicle speed and wind speed which is then used to adjust the wind speed.  The implication is that this action is best done when a) you're going over 50mph, and b) there's no wind.  This value *does* persist until a new trip is created.

### Stopped Form
- This form is shown automatically every time the ignition is turned off.  In addition, all persistent data is saved to the EEPROM at this time.
- The power is automatically turned off 30 seconds after the ignition is turned off.

### Starting Form
- This form is automatically shown after boot/validation sequence is completed upon vehicle start.
- There is opportunity here to start a new trip or a new segment.  (see Summary Forms section for more info on what these mean)
- If nothing is pressed, the main screen will be activated after going 5 MPH.

# Technical Notes:

### Overall software topology
- 'CanCapture.ino' is loaded onto the CanDual board and requests and listens for specific PIDs.  These PIDs are then sent via serial to the main ESP32 board driving the screen.
- 'TripDisplay.ino' is what runs on the ESP32 board, listens for incoming PIDs, and then drives the LCD screen with the info.

### Overall hardware topology
- There are two "boxes".  One is the power supply which switches power based on ignition presence, and provides a stable 5V for the processors. The other contains the sensors, ESP32, CanDual, and interconnections.
- Pitot is mounted on the front of the van, and static air is in the engine compartment.

### RTC Behavior (PCF8523)
The PCF8523 real-time clock starts at its default epoch (Jan 1, 2000, 00:00:00) on first power-up, and is then **synced to real time from GPS** once a satellite fix is obtained.

- **On first power-up** (or after battery loss), the RTC `adjust()` method is called with a default `DateTime()` — which is Jan 1, 2000 00:00:00, i.e. `secondsSince2000 = 0`.  The RTC then counts up from zero until GPS provides real time.
- **GPS time sync** (one-time per boot): Once the GPS module gets a valid fix with a plausible date (`gps.year > 0`), the RTC is set to GPS time via `currentData.setTime()`.  This is a one-time operation — the `rtcSyncedFromGPS` flag prevents subsequent updates.
- **Trip time preservation**: When the RTC jumps from epoch-0 to real time (potentially ~26 years forward), all active `TripData` instances have their `startSeconds` and `ignOffSeconds` adjusted so that elapsed durations are preserved.  For example, if a trip started 30 seconds before the sync, `startSeconds` is shifted so that `newTime - startSeconds` still equals 30.
- **`currentData.currentSeconds`** holds the raw RTC value (seconds since Jan 1, 2000).  After GPS sync, this is real wall-clock time.  Before sync, it's a monotonic counter from zero.
- **Sanity checks**: `getSecondsSinc2000()` guards against the RTC jumping backwards or more than 1 hour forward in a single read — if that happens, it resets the RTC to the last known good value and logs an error.  The GPS sync bypasses this guard by calling `setTime()` directly (which calls `rtc.adjust()`) rather than going through the polling path.
- **Traccar uploads omit the timestamp**: The `&timestamp=` parameter was removed from the OsmAnd URL.  Traccar uses its own server time instead.  This avoids the problem where Traccar silently drops positions with timestamps older than existing ones.
- **GPX track files**: After GPS sync, TrackLogger timestamps in GPX files reflect real dates/times.  Before sync (or if GPS never gets a fix), they appear as early 2000.

### Important classes
- **CurrentData** holds the live data from both the ECU and sensors.  It does no aggregation and very little calculation.
- **Sensors** is used by CurrentData
- **TripData** has three instances - since last stop, current segment, full trip.  Calculations are done on an as-needed basis when requested.
- **GPSModule** wraps the DFRobot TEL0157 (Quectel L76K) GPS over I2C.  Polls position/time registers periodically, caches lat/lon/alt/speed/satellites.
- **TrackLogger** writes GPX trackpoint files to LittleFS.  Manages file rotation (one per day), storage monitoring, and automatic thinning of older files when flash nears capacity.  Preserves start/end of each trip at full resolution.
- **TraccarUploader** sends positions to a remote Traccar server using the OsmAnd HTTP protocol.  Operates in live mode (immediate send when WiFi is up) and batch mode (replays stored GPX files when WiFi returns after offline driving).
- **ElevationAPI** auto-calibrates the barometric altimeter by querying the Open Topo Data public API (NED 10m DEM).  Computes an offset that corrects weather-induced barometric drift, persisted in PropBag/EEPROM.
- **Digits,Forms,Gauge,etc** are used to keep state and drive the LCD screen.
- **Logger** uses **PapertrailLogger** to log to the paper trails for remote viewing of the logs.  Does require internet.

### Other Notes:
- Software updates require USB flashing (OTA removed to use the no_ota partition scheme for more app/storage space).

## GPS Tracking & TripTracker Integration

### Overview
The system logs GPS position data to the ESP32's flash storage (LittleFS) as standard GPX files, and uploads positions directly to [TripTracker](https://github.com/markwilkie/TripTracker)'s own ingestion API when connectivity is available. The plan was to reach the home server over a Tailscale tunnel, with the van's GL-iNet GL-X750 travel router as a tailnet node, so the ESP32 would POST to the server's Tailscale IP like any LAN address, with no port-forwarding, DDNS, or public exposure. **Not working (owner, 2027-01-02):** the Tailscale tunnel was only the plan. The van's GL-X750 isn't on the tailnet (checked 2027-01-02: wyse sees only itself, the Pixel and the PC), and GL.iNet lists the X750 as not supporting Tailscale on 4.x firmware. So uploads to TripTracker didn't arrive. **Replaced (2027-01-02):** the board now posts over HTTPS to `https://wilkiefamily.duckdns.org/van/<VAN_TOKEN>/api/v1/positions`, which Caddy on wyse passes to TripTracker (shared with the PowerMonitor: `../../PowerMonitor/PLAN.md`, "Plan: van to wyse over DuckDNS"). Built, not yet flashed or seen working on a trip. (This replaced an earlier design that relayed through a separate Traccar server; TripTracker does its own complete home-geofence trip detection from the raw position stream, so there's no trip-boundary state to track in firmware at all anymore - every point is just reported as it comes in.)

### I2C Bus
All sensors share a single I2C bus:
| Address | Device | Data |
|---------|--------|------|
| `0x20` | **DFRobot TEL0157** (Quectel L76K GPS) | Latitude, longitude, GPS altitude, speed, satellites |
| `0x28` | **Sensata P1J** (pitot pressure) | Differential pressure for airspeed |
| `0x60` | **Adafruit MPL3115A2** (barometer) | Barometric altitude (feet), atmospheric pressure |
| `0x68` | **PCF8523** (RTC) | Time (seconds since 2000) |

### How It Works

**Every loop iteration:**
1. `gpsModule.update()` reads position data from the TEL0157 over I2C
2. When GPS has a fix, a trackpoint is logged combining:
   - **Lat/lon** from GPS (horizontal position)
   - **Elevation** from the MPL3115A2 barometer, not GPS (barometric altitude has ~1m resolution vs GPS's ~10-30m)
   - **Speed** from OBD-II via CAN bus (more accurate than GPS-derived speed)
   - **Timestamp** from the PCF8523 RTC
3. The trackpoint is written to a GPX file on LittleFS (one file per calendar day, e.g. `/tracks/2026-02-18.gpx`)
4. If connected, the current position is also sent live to TripTracker, and any previously buffered files are uploaded as batches

### Data Flow
```
TEL0157 GPS  ──→ lat/lon          ─┐
MPL3115A2   ──→ elevation (feet)  ├──→ TrackLogger ──→ LittleFS (/tracks/*.gpx)
OBD-II/CAN  ──→ speed (mph)      │                         │
PCF8523 RTC ──→ timestamp        ─┘                         │
                                              Connected? ──→ TripTrackerUploader ──→ TripTracker (HTTPS via DuckDNS + Caddy)
                                                         └──→ ElevationAPI  ──→ barometer offset ──→ EEPROM
```

### Storage & Space Management (TrackLogger)
- **Storage**: LittleFS partition on ESP32 flash (~1.5 MB usable)
- **Write interval**: Every 5 seconds while GPS has a fix
- **File format**: Standard GPX 1.1 — compatible with Google Earth, Google Maps, Gaia GPS, CalTopo, QGIS, Strava, etc.
- **Capacity**: ~15,000 trackpoints = ~20 hours of driving
- **File rotation**: New file at midnight (UTC) each day

**When storage fills up**, the system preserves trip endpoints and reduces midpoint resolution:
- At **85% full**: Thins completed day files by keeping every 2nd point in the middle, while preserving the first and last 20 points of each file
- At **95% full**: More aggressive — keeps every 4th middle point
- The **current day's file** is never thinned (always full resolution)
- This means trip start and end locations/times are always preserved at full accuracy

### TripTracker Upload (TripTrackerUploader)
- **Protocol**: plain JSON over HTTP, matching TripTracker's own ingestion API (`POST /api/v1/positions` and `/api/v1/positions/batch`), authenticated with an `X-Device-Key` header
- **Transport**: HTTPS to `wilkiefamily.duckdns.org` (no certificate check), Caddy passes `/van/<VAN_TOKEN>/api/v1/positions*` to TripTracker; every other path is 404. (The Tailscale tunnel first planned never worked, see above.)
- **Live mode**: sends current position every 30 seconds when connected
- **Batch mode**: while connected, uploads the stored GPX files, oldest first, as JSON array POSTs to `/positions/batch` (`BATCH_POINTS_PER_UPLOAD` = 20 points per call, at most one call per 5 s since each blocks the main loop for the TLS handshake). How far it got is kept in `/upload_progress.txt`, so a power-off resumes where it stopped. A file is deleted only when TripTracker has every point in it, and today's file (still being written) never; today's points go up 20 at a time, live mode covers the present. TripTracker drops points it already has, so resends are harmless.
  - **Fixed 2027-01-02:** before, it deleted each file as soon as it had read 20 points from it, before the POST and whatever its result. So every connected GPS update deleted today's file, and stored tracks from offline driving were lost on the first (failing) upload. Tracks recorded before the fix are most likely gone (not checked: needs the board).
  - Thinning (storage over 85 %) rewrites old files; if it hits the file being uploaded, a few points may be skipped.
- **Error handling**: on HTTP failure, keeps the points and pauses batch uploads for 60 seconds before retrying
- **Timestamp**: sent as a plain Unix timestamp number (`recorded_at`) - TripTracker's ingestion schema accepts this directly, no ISO8601 formatting needed on-device
- **Configuration**: edit defines in `secrets.h` (see `secrets.h.example`):
  - `TRIPTRACKER_URL_BASE` — `https://wilkiefamily.duckdns.org/van/<VAN_TOKEN>`; the token is `VAN_TOKEN` in `/mnt/data/appdata/caddy/.env` on wyse (without it the code falls back to `http://TRIPTRACKER_HOST:TRIPTRACKER_PORT`)
  - `TRIPTRACKER_DEVICE_KEY` — the device's API key, issued from TripTracker's `/admin/devices` page

### Trip Detection
TripTracker infers trip boundaries itself, server-side, purely from the raw position stream (distance from a configurable home location, debounced - see TripTracker's own README) - it does **not** use ignition events, and there's no trip-boundary state kept in this firmware at all. Every position is just reported as it comes in, tagged with the actual physical ignition pin state (`currentIgnState`) for informational/storage purposes only. The "Start New Trip" button on the LCD only resets the on-device trip counters (`sinceLastStop`/`currentSegment`/`fullTrip` - the driver-facing mileage/fuel display) and has no effect on TripTracker's own trip detection.

### HTTP Endpoints for Track Files
These are available when connected to the same WiFi network as the ESP32:
| Endpoint | Description |
|----------|-------------|
| `GET /tracks` | Lists all GPX files with download/delete links, storage usage, and TripTracker upload stats |
| `GET /tracks/download?file=2026-02-18.gpx` | Downloads a GPX file (with proper XML footer appended) |
| `GET /tracks/delete?file=2026-02-18.gpx` | Deletes a specific GPX file |
| `GET /tracks/storage` | Shows LittleFS total/used bytes and file count |
| `GET /elevation` | Altitude auto-calibration status: offset, API elevation, raw baro, calibration count |
| `GET /elevation?recalibrate=1` | Forces an immediate recalibration on next loop iteration |

### Viewing Your Tracks
Downloaded `.gpx` files can be opened in:
- **Google Earth** (desktop or web) — 3D terrain with elevation profile
- **Google My Maps** — shareable, layered maps
- **CalTopo / Gaia GPS** — topographic maps
- **QGIS** — full GIS analysis
- **Strava / Komoot** — if you want route stats
- Any GPX-compatible mapping tool

## Altitude Auto-Calibration (ElevationAPI)

### The Problem
The MPL3115A2 barometric altimeter assumes standard atmosphere (1013.25 hPa at sea level).  Real atmospheric pressure varies with weather, causing the raw reading to drift by 50–200+ feet on a given day.

### The Solution
When WiFi and GPS are both available, the system queries the [Open Topo Data](https://www.opentopodata.org/) public API to look up the true ground elevation at the current GPS position from a Digital Elevation Model (NED 10m, ~10m horizontal resolution covering CONUS).

The difference between the DEM elevation and the raw barometer reading gives a correction offset, which is applied to all subsequent barometer readings:
```
correctedElevation = rawBaroElevation + elevationOffset
```

### Calibration Schedule
- **On boot**: The last saved offset is restored from EEPROM immediately, so altitude readings are reasonable from the start
- **First calibration**: As soon as WiFi + GPS fix are both available after boot
- **Re-calibration**: Every 30 minutes while WiFi + GPS are up (~48 calls/day, well under the 1000/day free limit)
- **Persistence**: The offset is saved to EEPROM (PropBag) on every successful calibration

### Safety Guards
- Ignores API results if GPS is at 0,0 (cold start / bad fix)
- Rejects offsets larger than ±2000 feet (protects against API errors, tunnels, garages)
- Falls back to the original "poor man's calibration" (prevent-negative) if no API calibration has occurred

### API Details
- **Endpoint**: `https://api.opentopodata.org/v1/aster30m?locations={lat},{lon}`
- **Rate limit**: 1 request/second, 1000 requests/day (free, no API key required)
- **Dataset**: ASTER 30m (~30m resolution, near-global coverage 83°N–83°S)
- **Response**: `{"results":[{"elevation":815.0,...}],"status":"OK"}`

### HTTP Diagnostics
Visit `http://<ESP32_IP>/elevation` to see calibration status, or `http://<ESP32_IP>/elevation?recalibrate=1` to force a recalibration.

## Traccar Server Setup (Azure) — historical, no longer used

The firmware no longer sends anything to Traccar (see "GPS Tracking &
TripTracker Integration" above) - it now posts directly to TripTracker over
Tailscale. This section is kept only as a record of the Azure resources
below, in case you want to decommission them (they'll otherwise keep
costing/running with no new data arriving).

The Traccar server runs as an Azure Container Instance.  Here are the steps taken to set it up.

### Azure Resources Created

All resources live in the **sprinter-rg** resource group in **West US 2**.

| Resource | Type | Name |
|----------|------|------|
| Resource Group | `Microsoft.Resources/resourceGroups` | `sprinter-rg` |
| Container Registry | `Microsoft.ContainerRegistry` | `sprintertraccar` (Basic SKU) |
| Storage Account | `Microsoft.Storage` | `sprintertraccar` (Standard_LRS, StorageV2) |
| File Share | Azure Files | `traccar-data` (in the storage account above) |
| Container Instance | `Microsoft.ContainerInstances` | `sprinter-traccar` |

### Step 1 — Create the Resource Group
```bash
az group create --name sprinter-rg --location westus2
```

### Step 2 — Create the Azure Container Registry (ACR)
A private registry to hold the Traccar Docker image.
```bash
az acr create --name sprintertraccar --resource-group sprinter-rg --sku Basic --admin-enabled true
```

### Step 3 — Push the Traccar Image to ACR
Pull the official Traccar image from Docker Hub, tag it for the private registry, and push it.
```bash
docker pull traccar/traccar:latest
docker tag traccar/traccar:latest sprintertraccar.azurecr.io/traccar:latest
az acr login --name sprintertraccar
docker push sprintertraccar.azurecr.io/traccar:latest
```

### Step 4 — Create a Storage Account and File Share
The file share persists Traccar's H2 database and config across container restarts.
```bash
az storage account create --name sprintertraccar --resource-group sprinter-rg --location westus2 --sku Standard_LRS
az storage share create --name traccar-data --account-name sprintertraccar
```

### Step 5 — Create the Container Instance
The container mounts the Azure Files share at `/opt/traccar/data` (where Traccar keeps its database) and exposes ports 8082 (web UI) and 5055 (OsmAnd GPS protocol).
```bash
# Get the storage account key
STORAGE_KEY=$(az storage account keys list --account-name sprintertraccar --resource-group sprinter-rg --query "[0].value" -o tsv)

# Get the ACR password
ACR_PASSWORD=$(az acr credential show --name sprintertraccar --query "passwords[0].value" -o tsv)

az container create \
  --name sprinter-traccar \
  --resource-group sprinter-rg \
  --image sprintertraccar.azurecr.io/traccar:latest \
  --registry-login-server sprintertraccar.azurecr.io \
  --registry-username sprintertraccar \
  --registry-password "$ACR_PASSWORD" \
  --cpu 1 \
  --ports 8082 5055 \
  --dns-name-label sprinter-traccar \
  --azure-file-volume-account-name sprintertraccar \
  --azure-file-volume-account-key "$STORAGE_KEY" \
  --azure-file-volume-share-name traccar-data \
  --azure-file-volume-mount-path /opt/traccar/data
```

### Step 6 — Initial Traccar Configuration
Once the container is running, open the web UI to create the admin account and device:
1. Browse to `http://sprinter-traccar.westus2.azurecontainer.io:8082`
2. Register a new account (first registration creates the admin)
3. Add a device — the **Identifier** must match `TRACCAR_DEVICE_ID` in `TraccarUploader.h`

### Current Configuration
| Setting | Value |
|---------|-------|
| Web UI | `http://<TRACCAR_HOST>:8082` |
| GPS Ingest | Port 5055 (OsmAnd HTTP GET, no auth) |
| FQDN | See `TRACCAR_HOST` in `secrets.h` |
| Device ID | See `TRACCAR_DEVICE_ID` in `secrets.h` (UUID for security) |
| Login | *(see secrets.h / Traccar web UI)* |

### Useful Azure CLI Commands
```bash
# Check container status
az container show --name sprinter-traccar --resource-group sprinter-rg --query "{state:instanceView.state, fqdn:ipAddress.fqdn}" -o table

# View container logs
az container logs --name sprinter-traccar --resource-group sprinter-rg

# Restart the container
az container restart --name sprinter-traccar --resource-group sprinter-rg

# Update to a newer Traccar image
docker pull traccar/traccar:latest
docker tag traccar/traccar:latest sprintertraccar.azurecr.io/traccar:latest
az acr login --name sprintertraccar
docker push sprintertraccar.azurecr.io/traccar:latest
az container restart --name sprinter-traccar --resource-group sprinter-rg
```

## Paper Trails Logging
- Current URL is https://my.papertrailapp.com/systems/tripdisplay/events to see logging events 
- Sadly, these values are hard coded.....