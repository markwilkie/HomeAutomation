#ifndef BLE_MANAGER_H
#define BLE_MANAGER_H

/*
 * BLEManager - Centralized BLE connection manager for ESP32-S3 with NimBLE 2.x
 * 
 * ARCHITECTURE OVERVIEW:
 * -----------------------
 * This manager handles multiple BLE peripheral devices (BT2 charge controller, SOK batteries).
 * It uses a single scan + connect pattern with per-device retry tracking and backoff.
 * 
 * CONNECTION FLOW:
 * 1. startScanning() begins continuous BLE scan
 * 2. onScanResult() matches found devices against registered targets
 * 3. When target found, sets doConnect=true flag (callback context, can't connect directly)
 * 4. poll() (called from main loop) processes doConnect and calls connectToServer()
 * 5. connectToServer() establishes connection and sets up notifications
 * 6. checkForDisconnectedDevices() monitors health and handles stale/offline devices
 * 
 * RETRY & BACKOFF SYSTEM:
 * -----------------------
 * checkForDisconnectedDevices() is the SINGLE SOURCE OF TRUTH for retry counting.
 * It runs every 30 seconds and handles ALL offline scenarios:
 * 
 * SCENARIO A: Device never found by scanner (powered off, out of range)
 *   - Device stays offline, retry count increments each 30-second check
 *   - After 5 checks (~2.5 min), enters a 3-minute backoff (all four devices, 2027-01-01)
 * 
 * SCENARIO B: Device found but connection fails
 *   - poll() logs the failure but does NOT increment retry count
 *   - Device stays offline, checkForDisconnectedDevices() increments on next check
 *   - Same path as Scenario A from there
 * 
 * SCENARIO C: Device was connected, then disconnects mid-session
 *   - onClientDisconnect() callback fires, device marked offline
 *   - Scan restarts via BLE_RECONNECT_TIME timer (60s)
 *   - If reconnection fails, retry count increments each check
 * 
 * SCENARIO D: Device goes stale (connected but no data)
 *   - checkForDisconnectedDevices() detects via isCurrent() check
 *   - Forces disconnect, resets retry count (device WAS reachable)
 *   - Reconnection proceeds normally
 * 
 * Why short: each device has a phone app, and while the app is connected the device
 * refuses us (measured for the shunt). A long backoff kept a device off the screen for
 * up to 30 min after its app was closed. The backoff stops connect attempts only; it
 * does not stop scanning (the scan runs until all four are connected).
 *
 * SCAN DUTY (startScan):
 *   - Full (100%) only while nothing is connected, for FULL_SCAN_TIME after BLE starts
 *   - Otherwise light (SCAN_WINDOW_LIGHT): connected devices keep the radio most of the
 *     time, and an out-of-range van doesn't mean scanning flat out for hours
 *
 * BACKOFF EXPIRATION:
 *   - When backoff expires, counters reset and scanning restarts if needed
 *   - First check cycle after backoff gives scanner a chance before counting
 */

#include <NimBLEDevice.h>
#include "BTDevice.hpp"
#include "BT2Reader.h"
#include "SOKReader.h"
#include "ShuntReader.h"
#include "../logging/logger.h"

// Four connections (BT-2, two SOKs, shunt). NimBLE defaults to 3; set it with build flags for
// both the C and C++ compilers (README, "Building"), not in the library folder.
#if NIMBLE_MAX_CONNECTIONS < 4
#error "Build with -DCONFIG_BT_NIMBLE_MAX_CONNECTIONS=4 in compiler.c.extra_flags and compiler.cpp.extra_flags (README)"
#endif

// Device indexes are fixed by registration order in PowerMonitor.ino
#define BT2_INDEX   0
#define SOK1_INDEX  1
#define SOK2_INDEX  2
#define SHUNT_INDEX 3   // Registered last

extern Logger logger;

// ============================================================================
// TIMING CONSTANTS - Tune these to adjust BLE behavior
// ============================================================================
#define BT_TIMEOUT_MS       15000   // Max time to wait for BLE response before giving up
#define BLE_RECONNECT_TIME  60000   // Restart scan every 60s if not all devices connected
#define BLE_STARTUP_TIMEOUT 120000  // Full stack reset if no connections after 2 minutes
#define BLE_CONNECT_THROTTLE_MS 10000 // Min 10 seconds between connection attempts PER DEVICE
                                      // Prevents rapid retry loops when device is found but
                                      // connection fails repeatedly
#define BLE_IS_ALIVE_TIME   30000   // Run health check every 30 seconds
#define BLE_MAX_RETRIES     5       // Max failed attempts before entering backoff
#define BLE_BACKOFF_TIME    180000  // 3 minutes, all devices. Back within ~3 min of closing a phone app;
                                    // a device that advertises but refuses blocks loop() ~5 s per try,
                                    // so it tries ~2.5 of every ~5.5 min rather than more
#define SCAN_INTERVAL       100
#define SCAN_WINDOW_LIGHT   30      // Scan ~30% of the time once anything is connected (a guess)
#define FULL_SCAN_TIME      300000  // Full-time scanning for the first 5 min, while nothing is connected

// Forward declaration
class BLEManager;

// Scan callbacks - NimBLE 2.x API
class BLEMgrScanCallbacks : public NimBLEScanCallbacks {
public:
    BLEMgrScanCallbacks(BLEManager* manager) : bleManager(manager) {}
    void onResult(const NimBLEAdvertisedDevice* advertisedDevice) override;
    void onScanEnd(const NimBLEScanResults& results, int reason) override;
private:
    BLEManager* bleManager;
};

// Client callbacks - NimBLE 2.x API
class BLEMgrClientCallbacks : public NimBLEClientCallbacks {
public:
    BLEMgrClientCallbacks(BLEManager* manager) : bleManager(manager) {}
    void onConnect(NimBLEClient* pClient) override;
    void onDisconnect(NimBLEClient* pClient, int reason) override;
    void onPassKeyEntry(NimBLEConnInfo& connInfo) override;
private:
    BLEManager* bleManager;
};

class BLEManager {
public:
    BLEManager();
    
    // Initialization
    void init();
    void registerDevice(BTDevice* device);
    void enableShuntPairing(const char* pin);  // Global security settings: call only with a shunt
    void answerPassKey(NimBLEConnInfo& connInfo); // From the client callback
    
    // Main loop functions
    void poll();                    // Call from loop() - handles connections, timeouts, device cycling
    bool isWaiting();               // True if waiting for connection or response
    
    // Control functions
    void startScanning();
    void stopScanning();
    void turnOff();
    void turnOn();
    void resetStack();
    
    // Status
    bool allDevicesConnected();
    bool isScanning() { return scanningEnabled; }
    bool isDeviceInBackoff(int deviceIndex);  // Check if device is in backoff mode
    uint32_t getCurrentIndicatorColor();  // Get current BLE indicator color based on state
    
    // Indicator callback for UI updates
    typedef void (*IndicatorCallback)(uint32_t color);
    void setIndicatorCallback(IndicatorCallback cb) { indicatorCallback = cb; }
    
    // Called by callbacks (public for callback access)
    void onScanResult(const NimBLEAdvertisedDevice* device);
    void onScanEnd(int reason);
    void onClientConnect(NimBLEClient* pClient);
    void onClientDisconnect(NimBLEClient* pClient, int reason);
    
    // Semaphore access for device readers
    BLE_SEMAPHORE* getSemaphore() { return &bleSemaphore; }
    
    // Renogy command sequence (BT2 specific)
    int renogyCmdSequence = 0;

private:
    bool connectToServer();
    void handleConnection(NimBLEClient* pClient, NimBLEAddress address);
    void checkForDisconnectedDevices();
    bool isTimedOut();
    
    // Notify callbacks - static so NimBLE can call them
    static void bt2NotifyCallback(NimBLERemoteCharacteristic* pChar, uint8_t* pData, size_t length, bool isNotify);
    static void sok1NotifyCallback(NimBLERemoteCharacteristic* pChar, uint8_t* pData, size_t length, bool isNotify);
    static void sok2NotifyCallback(NimBLERemoteCharacteristic* pChar, uint8_t* pData, size_t length, bool isNotify);
    static void shuntNotifyCallback(NimBLERemoteCharacteristic* pChar, uint8_t* pData, size_t length, bool isNotify);
    void startScan(bool continueScan);   // Sets the scan window, then starts
    
    // Device management
    static const int MAX_DEVICES = 10;
    BTDevice* devices[MAX_DEVICES];
    int deviceCount = 0;
    int deviceCycle = 0;            // For cycling through devices when sending commands
    
    // ========================================================================
    // PER-DEVICE RETRY TRACKING
    // These arrays are indexed by device registration order (same as devices[])
    // ========================================================================
    int deviceRetryCount[MAX_DEVICES] = {0};           // Failed connection attempts (resets on success)
    unsigned long fullScanStart = 0;                     // When BLE started: full-time scan for FULL_SCAN_TIME
    unsigned long deviceBackoffUntil[MAX_DEVICES] = {0}; // millis() timestamp when backoff ends (0 = not in backoff)
    unsigned long deviceLastAttempt[MAX_DEVICES] = {0};  // millis() of last connection attempt
    // Adverts seen per device since the last offline check, and the last one's RSSI: tells
    // "not advertising" (asleep, out of range) from "seen but the connect fails". Set in the scan callback.
    volatile uint16_t advSeen[MAX_DEVICES] = {0};
    volatile int8_t advRssi[MAX_DEVICES] = {0};
    int lastConnectError = 0;                             // NimBLE error of the last failed connect
    volatile int discReason[MAX_DEVICES] = {0};           // Set by the disconnect callback, logged from the loop (0 = none)
    volatile unsigned long discTime[MAX_DEVICES] = {0};
                                                         // Used by: 1) throttle in onScanResult
                                                         //          2) checkForDisconnectedDevices to know
                                                         //             if scanner is finding device
    
    // BLE state
    BLE_SEMAPHORE bleSemaphore = {nullptr, 0, 0, false, false};
    NimBLEScan* pBLEScan = nullptr;
    bool scanningEnabled = false;
    bool bleDisabled = false;       // Turned off by a long press: no health checks, no scans
    uint32_t shuntPin = 0;
    bool shuntPinSet = false;
    
    // Connection state - matches official NimBLE example pattern
    NimBLEAddress advAddress;       // Copied address of device to connect to
    std::string advName;            // Copied name of device to connect to
    bool haveAdvDevice = false;     // True when advAddress/advName are valid
    volatile bool doConnect = false;// Flag to trigger connection from loop
    BTDevice* targetDevice = nullptr;
    int targetDeviceIndex = -1;     // Index of device being connected
    
    // Timing
    unsigned long lastBleIsAliveTime = 0;
    unsigned long lastBleReconnectTime = 0;
    unsigned long lastConnectAttempt = 0;
    unsigned long bleStartupTime = 0;
    unsigned long lastPollTime = 0;
    
    // Callbacks
    BLEMgrScanCallbacks scanCallbacks;
    BLEMgrClientCallbacks clientCallbacks;
    IndicatorCallback indicatorCallback = nullptr;
    
    // Static instance pointer for static callbacks
    static BLEManager* instance;
};

#endif
