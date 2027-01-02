#ifndef SHUNT_READER_H
#define SHUNT_READER_H

/*
 * ShuntReader - Victron SmartShunt over its Bluetooth GATT service
 *
 * Measures the pair of batteries directly (both negatives go through it).
 * Protocol from Victron's own post (PLAN.md, "Shunt service"); not all of it is
 * confirmed on our shunt yet: the signs, and whether it demands pairing.
 *
 * - Service 65970000-4bda-4c1e-af4b-551c4cf74769, the characteristics differ only
 *   in the first 8 digits. Little-endian.
 * - It only notifies values that change, so the charge left is also read every
 *   SHUNT_READ_TIME, or a van at rest would look like a lost connection.
 * - It disconnects after a minute without a keep-alive write.
 *
 * setup() runs from BLEManager::handleConnection(); poll() from the main loop's
 * command step when BLEManager::isWaiting() is false. notifyCallback() runs in the
 * NimBLE task and only stores raw values.
 */

#include "BTDevice.hpp"
#include <NimBLEDevice.h>
#include "../logging/logger.h"

extern Logger logger;

#define SHUNT_STALE          60000   // Not heard for this long: not current
#define SHUNT_KEEPALIVE_TIME 20000   // Keep-alive write interval
#define SHUNT_KEEPALIVE_MS   60000   // Keep-alive value written: the shunt waits this long
#define SHUNT_READ_TIME      30000   // Read the charge left this often
#define SHUNT_SECURE_TIMEOUT 15000   // Give pairing this long
#define SHUNT_SYNC_EXPIRY    600000  // A sync asked for while disconnected is dropped after 10 min (a guess)

#define SHUNT_NA_SOC     0xFFFF
#define SHUNT_NA_CURRENT 0x7FFFFFFF
#define SHUNT_NA_VOLTS   0x7FFF

class ShuntReader : public BTDevice
{
public:
	ShuntReader(const char* name);

	// BTDevice: BLEManager does the scanning, so these two only keep the interface
	void scanCallback(NimBLEAdvertisedDevice *myDevice, BLE_SEMAPHORE *bleSemaphore) {}
	boolean connectCallback(NimBLEClient *myClient, BLE_SEMAPHORE* bleSemaphore) { return true; }
	void notifyCallback(NimBLERemoteCharacteristic *characteristic, uint8_t *pData, size_t length, BLE_SEMAPHORE* bleSemaphore);
	void disconnectCallback(NimBLEClient *myClient);
	bool isCurrent();
	void resetStale();

	bool setup(NimBLEClient* client, void (*notify)(NimBLERemoteCharacteristic*, uint8_t*, size_t, bool));
	void poll();            // Keep-alive and the periodic read
	void updateValues();    // Raw values -> getters, from the main loop
	void requestSync(const char* reason, float percent = 100.0f);  // Set the shunt's charge left (default 100%): done in poll(), when connected
	bool canWriteSoc() { return chSoc && chSoc->canWrite(); }
	// Bench test: set a register through VictronConnect's own service (306b0001), not documented by Victron
	void requestVregSet(uint16_t reg, uint32_t value, uint8_t len, uint8_t tag = 3);
	void requestRaw(char ch, const char* hex);  // Bench: send bytes to 306b000<ch> ('2'..'4'), or ch 'o' to redo the start sequence

	bool hasSoc() { return socKnown; }
	float getSoc() { return soc; }          // %
	bool hasAmps() { return ampsKnown; }
	float getAmps() { return amps; }        // + = charging (to be confirmed)
	bool hasVolts() { return voltsKnown; }
	float getVolts() { return volts; }
	bool hasAhUsed() { return ahUsedKnown; }
	float getAhUsed() { return ahUsed; }    // Since full, negative (to be confirmed)
	uint32_t getSampleCount() { return sampleCount; }  // Goes up by one per new current value
	uint32_t getSampleTime() { return sampleTime; }
	bool isSecured() { return secured; }
	bool hasData() { return ahUsedKnown || socKnown; }
	uint32_t getAgeMs() { return millis() - lastHeardTime; }  // Since last heard

private:
	NimBLERemoteCharacteristic* chSoc = nullptr;
	NimBLERemoteCharacteristic* chCurrent = nullptr;
	NimBLERemoteCharacteristic* chVolts = nullptr;
	NimBLERemoteCharacteristic* chAhUsed = nullptr;
	NimBLERemoteCharacteristic* chKeepAlive = nullptr;

	// Written by notifyCallback (NimBLE task), read in updateValues()
	volatile int32_t rawSoc = 0, rawCurrent = 0, rawVolts = 0, rawAhUsed = 0;
	volatile bool newSoc = false, newCurrent = false, newVolts = false, newAhUsed = false;
	volatile uint32_t lastHeardTime = 0;

	float soc = 0, amps = 0, volts = 0, ahUsed = 0;
	bool socKnown = false, ampsKnown = false, voltsKnown = false, ahUsedKnown = false;
	uint32_t sampleCount = 0, sampleTime = 0;
	bool secured = false;

	uint32_t lastKeepAlive = 0;
	uint32_t lastRead = 0;
	bool syncPending = false;
	uint32_t syncRequestTime = 0;
	const char* syncReason = "";
	uint16_t syncTarget = 10000;  // 0.01 %

	void store(NimBLERemoteCharacteristic* ch, const uint8_t* data, size_t length);
	bool writeKeepAlive();
	void syncToTarget();

	// VictronConnect's service (306b0001-b081-4037-83dc-e59fcc3cdfd0): frames as in
	// github.com/cyclemat/simple-open-camper src/victron_ctl.cpp (Orion/Phoenix, working there)
	NimBLERemoteCharacteristic* vcInit = nullptr;
	NimBLERemoteCharacteristic* vcCmd = nullptr;
	NimBLERemoteCharacteristic* vcBulk = nullptr;
	bool vcOpen = false;
	bool vregPending = false;
	uint16_t vregReg = 0;
	uint32_t vregValue = 0;
	uint8_t vregLen = 0;
	uint8_t vregTag = 0;
	char rawCh = 0;
	uint8_t rawData[64];
	uint8_t rawLen = 0;
	uint32_t lastVcKeep = 0;  // Second byte of a frame: 0x00 Orion, 0x03 Phoenix (simple-open-camper); shunt unknown
	bool openVictronConnect();
	void vregSet();
	void vcWrite(NimBLERemoteCharacteristic* ch, const uint8_t* data, size_t length);
	void vcDrain();
	bool vcTake(char* out, size_t size);
	uint32_t vcVerboseTime = 0;  // Log 306b traffic for 15 s after a bench command  // Log what came back on 306b (stored by the notify callback)
	bool readInto(NimBLERemoteCharacteristic* ch);
	static int32_t littleEndian(const uint8_t* data, size_t length, bool isSigned);
};

#endif
