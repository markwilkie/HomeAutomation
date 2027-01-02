#include "ShuntReader.h"

// 6597xxxx-4bda-4c1e-af4b-551c4cf74769
#define SHUNT_SERVICE_UUID   "65970000-4bda-4c1e-af4b-551c4cf74769"
#define SHUNT_SOC_UUID       "65970fff-4bda-4c1e-af4b-551c4cf74769"  // un16, 0.01 %
#define SHUNT_CURRENT_UUID   "6597ed8c-4bda-4c1e-af4b-551c4cf74769"  // sn32, 0.001 A
#define SHUNT_VOLTS_UUID     "6597ed8d-4bda-4c1e-af4b-551c4cf74769"  // sn16, 0.01 V
#define SHUNT_AHUSED_UUID    "6597eeff-4bda-4c1e-af4b-551c4cf74769"  // sn32, 0.1 Ah
#define SHUNT_KEEPALIVE_UUID "6597ffff-4bda-4c1e-af4b-551c4cf74769"  // un16, ms (write)

ShuntReader::ShuntReader(const char* name)
{
	peripheryName = name;
	lastHeardTime = millis();
}

/*
 * setup() - After connecting and discovering: pair, subscribe, first keep-alive and reads
 *
 * Pairing is attempted every time (the shunt is bonded after the first, so later
 * ones only encrypt). Whether the service needs it isn't known yet: if securing
 * fails, carry on and let the reads show whether it was needed.
 */
bool ShuntReader::setup(NimBLEClient* client, void (*notify)(NimBLERemoteCharacteristic*, uint8_t*, size_t, bool))
{
	bleClient = client;

	secured = false;
	if(client->secureConnection(true))
	{
		uint32_t start = millis();
		while(millis() - start < SHUNT_SECURE_TIMEOUT && client->isConnected())
		{
			if(client->getConnInfo().isEncrypted()) { secured = true; break; }
			delay(50);
		}
	}
	if(!client->isConnected())
	{
		logger.log(ERROR, "Shunt: disconnected while pairing (wrong PIN?)");
		return false;
	}
	logger.log(secured ? INFO : WARNING, "Shunt: %s", secured ? "paired/encrypted" : "not encrypted, trying without");

	NimBLERemoteService* svc = client->getService(SHUNT_SERVICE_UUID);
	if(!svc)
	{
		logger.log(ERROR, "Shunt: service 6597 not found (GATT service switched off?)");
		return false;
	}
	chSoc = svc->getCharacteristic(SHUNT_SOC_UUID);
	chCurrent = svc->getCharacteristic(SHUNT_CURRENT_UUID);
	chVolts = svc->getCharacteristic(SHUNT_VOLTS_UUID);
	chAhUsed = svc->getCharacteristic(SHUNT_AHUSED_UUID);
	chKeepAlive = svc->getCharacteristic(SHUNT_KEEPALIVE_UUID);
	logger.log(INFO, "Shunt: chars soc=%d cur=%d v=%d ah=%d ka=%d",
		chSoc != nullptr, chCurrent != nullptr, chVolts != nullptr, chAhUsed != nullptr, chKeepAlive != nullptr);
	if(!chSoc || !chKeepAlive)
		return false;

	// Keep-alive first: without it the shunt drops the connection after a minute
	if(!writeKeepAlive())
		logger.log(WARNING, "Shunt: keep-alive write failed");

	NimBLERemoteCharacteristic* values[4] = {chSoc, chCurrent, chVolts, chAhUsed};
	int subscribed = 0;
	for(int i = 0; i < 4; i++)
	{
		if(values[i] && values[i]->canNotify() && values[i]->subscribe(true, notify))
			subscribed++;
	}
	int read = 0;
	for(int i = 0; i < 4; i++)
		if(values[i] && readInto(values[i])) read++;
	logger.log(INFO, "Shunt: subscribed %d/4, read %d/4", subscribed, read);
	if(read == 0)
	{
		logger.log(ERROR, "Shunt: no value could be read (pairing needed and failed?)");
		return false;
	}

	lastRead = millis();
	setCharacteristics(client, chKeepAlive, chSoc);
	resetStale();
	return true;
}

/*
 * poll() - One operation per call: keep-alive every 20 s, else read the charge left every 30 s
 */
void ShuntReader::poll()
{
	if(!connected) return;
	uint32_t now = millis();
	if(now - lastKeepAlive >= SHUNT_KEEPALIVE_TIME)
	{
		if(!writeKeepAlive())
			logger.log(WARNING, "Shunt: keep-alive write failed");
	}
	else if(now - lastRead >= SHUNT_READ_TIME)
	{
		lastRead = now;
		readInto(chSoc);
	}
}

bool ShuntReader::writeKeepAlive()
{
	lastKeepAlive = millis();
	if(!chKeepAlive) return false;
	uint8_t value[2] = {(uint8_t)(SHUNT_KEEPALIVE_MS & 0xFF), (uint8_t)(SHUNT_KEEPALIVE_MS >> 8)};
	return chKeepAlive->writeValue(value, 2, true);
}

bool ShuntReader::readInto(NimBLERemoteCharacteristic* ch)
{
	if(!ch) return false;
	NimBLEAttValue value = ch->readValue();
	if(value.size() == 0) return false;
	store(ch, value.data(), value.size());
	return true;
}

// NimBLE task: store only
void ShuntReader::notifyCallback(NimBLERemoteCharacteristic *characteristic, uint8_t *pData, size_t length, BLE_SEMAPHORE* bleSemaphore)
{
	store(characteristic, pData, length);
}

void ShuntReader::store(NimBLERemoteCharacteristic* ch, const uint8_t* data, size_t length)
{
	if(length < 2 || length > 4) return;
	if(ch == chSoc)          { rawSoc = littleEndian(data, length, false); newSoc = true; }
	else if(ch == chCurrent) { rawCurrent = littleEndian(data, length, true); newCurrent = true; }
	else if(ch == chVolts)   { rawVolts = littleEndian(data, length, true); newVolts = true; }
	else if(ch == chAhUsed)  { rawAhUsed = littleEndian(data, length, true); newAhUsed = true; }
	else return;
	lastHeardTime = millis();
	newDataAvailable = true;
}

/*
 * updateValues() - Convert the raw values. "Not available" keeps the value unknown.
 * NA is the largest positive value for the field's width (0xFFFF, 0x7FFF, 0x7FFFFFFF).
 */
void ShuntReader::updateValues()
{
	if(newSoc)
	{
		newSoc = false;
		int32_t raw = rawSoc;
		socKnown = raw != SHUNT_NA_SOC;
		if(socKnown) soc = raw / 100.0f;
	}
	if(newCurrent)
	{
		newCurrent = false;
		int32_t raw = rawCurrent;
		ampsKnown = raw != SHUNT_NA_CURRENT && raw != 0x7FFFFF;
		if(ampsKnown)
		{
			amps = raw / 1000.0f;
			sampleCount++;
			sampleTime = millis();
		}
	}
	if(newVolts)
	{
		newVolts = false;
		int32_t raw = rawVolts;
		voltsKnown = raw != SHUNT_NA_VOLTS;
		if(voltsKnown) volts = raw / 100.0f;
	}
	if(newAhUsed)
	{
		newAhUsed = false;
		int32_t raw = rawAhUsed;
		ahUsedKnown = raw != 0x7FFFFFFF;
		if(ahUsedKnown) ahUsed = raw / 10.0f;
	}
}

int32_t ShuntReader::littleEndian(const uint8_t* data, size_t length, bool isSigned)
{
	uint32_t value = 0;
	for(size_t i = 0; i < length; i++)
		value |= (uint32_t)data[i] << (8 * i);
	if(isSigned && length < 4 && (data[length - 1] & 0x80))
		value |= 0xFFFFFFFFu << (8 * length);  // Sign-extend
	return (int32_t)value;
}

void ShuntReader::disconnectCallback(NimBLEClient *myClient)
{
	connected = false;
	secured = false;
	memset(peripheryAddress, 0, 6);
	bleClient = nullptr;
}

bool ShuntReader::isCurrent()
{
	return (millis() - lastHeardTime) < SHUNT_STALE;
}

void ShuntReader::resetStale()
{
	lastHeardTime = millis();
}
