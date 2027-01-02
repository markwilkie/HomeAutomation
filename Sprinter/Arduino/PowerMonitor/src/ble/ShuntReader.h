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

	void store(NimBLERemoteCharacteristic* ch, const uint8_t* data, size_t length);
	bool writeKeepAlive();
	bool readInto(NimBLERemoteCharacteristic* ch);
	static int32_t littleEndian(const uint8_t* data, size_t length, bool isSigned);
};

#endif
