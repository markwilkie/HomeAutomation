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

	// Once per boot: list every service and characteristic with its flags (what can be written)
	static bool listed = false;
	if(!listed)
	{
		listed = true;
		for(NimBLERemoteService* s : client->getServices(true))
		{
			logger.log(INFO, "Shunt GATT: service %s", s->getUUID().toString().c_str());
			for(NimBLERemoteCharacteristic* c : s->getCharacteristics(true))
				logger.log(INFO, "Shunt GATT:   %s r=%d w=%d wnr=%d n=%d i=%d", c->getUUID().toString().c_str(),
					c->canRead(), c->canWrite(), c->canWriteNoResponse(), c->canNotify(), c->canIndicate());
		}
	}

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
	// Whether the monitor can sync the shunt depends on these (not documented by Victron)
	logger.log(INFO, "Shunt: writable soc=%d ah=%d",
		chSoc && chSoc->canWrite(), chAhUsed && chAhUsed->canWrite());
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
	uint32_t now = millis();
	if(syncPending && now - syncRequestTime > SHUNT_SYNC_EXPIRY)
	{
		syncPending = false;
		logger.log(WARNING, "Shunt sync: %s dropped, not connected for 10 min", syncReason);
	}
	vcDrain();
	if(!connected) { vcOpen = false; return; }
	if(vcOpen && now - lastVcKeep > 3000)
	{
		// VictronConnect's keep-alives while the 306b session is open, as the phone sends them (silent: no log)
		lastVcKeep = now;
		static const uint8_t KEEP[] = {0xF9, 0x41}, PING[] = {0x06, 0x00, 0x82, 0x18, 0x93, 0x42, 0x10, 0x27};
		if(vcCmd) vcCmd->writeValue(PING, sizeof(PING), false);
		if(vcInit) vcInit->writeValue(KEEP, sizeof(KEEP), false);
	}
	if(rawCh)
	{
		char ch = rawCh;
		rawCh = 0;
		if(ch == 'o') { vcOpen = false; openVictronConnect(); }
		else if(openVictronConnect())
			vcWrite(ch == '2' ? vcInit : ch == '4' ? vcBulk : vcCmd, rawData, rawLen);
	}
	else if(vregPending)
	{
		vregPending = false;
		vregSet();
	}
	else if(syncPending)
	{
		syncPending = false;
		syncToTarget();
	}
	else if(now - lastKeepAlive >= SHUNT_KEEPALIVE_TIME)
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

void ShuntReader::requestSync(const char* reason, float percent)
{
	syncPending = true;
	syncRequestTime = millis();
	syncReason = reason;
	syncTarget = (uint16_t)(constrain(percent, 0.0f, 100.0f) * 100.0f + 0.5f);
	logger.log(INFO, "Shunt sync: asked (%s) to %f", reason, syncTarget / 100.0);
}

/*
 * syncToTarget() - Set the shunt's charge left to syncTarget (0.01 %; 100.00 % for a sync)
 *
 * The readings service (6597) has no writable charge left, so this goes through
 * VictronConnect's own service, the way the app does it (Pixel HCI capture 2027-01-01):
 *   06 03 82 19 0f ff 42 <value LE>   set register 0x0FFF on instance 3
 *   08 03 19 0f ff 42 <value LE>      the shunt's acknowledgement
 * Bench-tested on the SmartShunt 300A, firmware 4.2: 75% and 81% set, Ah used
 * followed (-50.0 / -38.0 Ah on 200 Ah). Not documented by Victron.
 */
void ShuntReader::syncToTarget()
{
	if(!openVictronConnect())
	{
		logger.log(ERROR, "Shunt sync: %s, VictronConnect service not available", syncReason);
		return;
	}
	uint8_t lo = (uint8_t)(syncTarget & 0xFF), hi = (uint8_t)(syncTarget >> 8);
	char ack[32];
	sprintf(ack, "0803190fff42%02x%02x", lo, hi);
	vcTake(nullptr, 0);  // Drop what came before
	uint8_t m[] = {0x06, 0x03, 0x82, 0x19, 0x0F, 0xFF, 0x42, lo, hi};
	vcWrite(vcCmd, m, sizeof(m));
	bool acked = false;
	char rx[768];  // Same size as vcRx (declared further down)
	for(uint32_t start = millis(); !acked && millis() - start < 3000; )
	{
		delay(100);
		if(vcTake(rx, sizeof(rx)) && strstr(rx, ack)) acked = true;
	}
	delay(1500);  // Ah used follows about a second later (bench: read at 0.3 s was the old value)
	readInto(chSoc);
	readInto(chAhUsed);
	updateValues();
	logger.log(acked ? INFO : ERROR, "Shunt sync: %s target=%f acked=%d now soc=%f ahused=%f",
		syncReason, syncTarget / 100.0, (int)acked, soc, ahUsed);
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


// ===== VictronConnect service (bench test, not documented by Victron) =====

#define VC_SERVICE_UUID "306b0001-b081-4037-83dc-e59fcc3cdfd0"
#define VC_INIT_UUID    "306b0002-b081-4037-83dc-e59fcc3cdfd0"
#define VC_CMD_UUID     "306b0003-b081-4037-83dc-e59fcc3cdfd0"
#define VC_BULK_UUID    "306b0004-b081-4037-83dc-e59fcc3cdfd0"

// Notifications on 306b, hex, filled in the NimBLE task and logged from poll()
static char vcRx[768];
static volatile size_t vcRxLen = 0;
static portMUX_TYPE vcMux = portMUX_INITIALIZER_UNLOCKED;

static void vcNotify(NimBLERemoteCharacteristic* ch, uint8_t* data, size_t length, bool isNotify)
{
	char tag = ch->getUUID().toString().c_str()[7];  // '2', '3' or '4': which 306b characteristic
	portENTER_CRITICAL(&vcMux);
	if(vcRxLen + 4 + length * 2 < sizeof(vcRx) - 1)
	{
		vcRx[vcRxLen++] = tag;
		vcRx[vcRxLen++] = ':';
		for(size_t i = 0; i < length; i++)
		{
			static const char hex[] = "0123456789abcdef";
			vcRx[vcRxLen++] = hex[data[i] >> 4];
			vcRx[vcRxLen++] = hex[data[i] & 0xF];
		}
		vcRx[vcRxLen++] = ' ';
	}
	portEXIT_CRITICAL(&vcMux);
}

// Copy out (when out isn't null) and clear what the notify callback stored; false if there was nothing
bool ShuntReader::vcTake(char* out, size_t size)
{
	portENTER_CRITICAL(&vcMux);
	size_t n = vcRxLen;
	if(out && size)
	{
		size_t k = n < size - 1 ? n : size - 1;
		memcpy(out, vcRx, k);
		out[k] = 0;
	}
	vcRxLen = 0;
	portEXIT_CRITICAL(&vcMux);
	return n > 0;
}

// The shunt sends counters on 306b every second while the session is open: log them only for a bench command
void ShuntReader::vcDrain()
{
	char copy[sizeof(vcRx)];
	if(!vcTake(copy, sizeof(copy))) return;
	if(millis() - vcVerboseTime > 15000) return;
	size_t len = strlen(copy);
	// Logger lines are limited: print in pieces
	for(size_t i = 0; i < len; i += 200)
	{
		char piece[201];
		strncpy(piece, copy + i, 200);
		piece[200] = 0;
		logger.log(INFO, "Shunt VC rx: %s", piece);
	}
}

void ShuntReader::vcWrite(NimBLERemoteCharacteristic* ch, const uint8_t* data, size_t length)
{
	if(!ch) return;
	bool ok = ch->writeValue(data, length, !ch->canWriteNoResponse());
	char hex[64] = {0};
	for(size_t i = 0; i < length && i * 2 < sizeof(hex) - 2; i++)
		sprintf(hex + i * 2, "%02x", data[i]);
	char tag[2] = {ch->getUUID().toString().c_str()[7], 0};
	logger.log(INFO, "Shunt VC tx %s: %s ok=%d", tag, hex, (int)ok);
}

// Start sequence as VictronConnect sends it to this shunt (Pixel HCI capture, 2027-01-01). The battery
// monitor's registers are on instance 3: frames 05 03 ... / 06 03 ...
bool ShuntReader::openVictronConnect()
{
	if(vcOpen) return true;
	NimBLERemoteService* svc = bleClient ? bleClient->getService(VC_SERVICE_UUID) : nullptr;
	if(!svc)
	{
		logger.log(WARNING, "Shunt VC: service 306b0001 not found");
		return false;
	}
	vcInit = svc->getCharacteristic(VC_INIT_UUID);
	vcCmd = svc->getCharacteristic(VC_CMD_UUID);
	vcBulk = svc->getCharacteristic(VC_BULK_UUID);
	if(!vcInit || !vcCmd)
	{
		logger.log(WARNING, "Shunt VC: characteristics missing init=%d cmd=%d", vcInit != nullptr, vcCmd != nullptr);
		return false;
	}
	NimBLERemoteCharacteristic* chars[3] = {vcInit, vcCmd, vcBulk};
	for(int i = 0; i < 3; i++)
		if(chars[i] && chars[i]->canNotify()) chars[i]->subscribe(true, vcNotify, true);
	static const uint8_t I1[] = {0xFA, 0x80, 0xFF}, I2[] = {0xF9, 0x80}, C1[] = {0x01}, C2[] = {0x03, 0x00},
		C3[] = {0x06, 0x00, 0x82, 0x18, 0x93, 0x42, 0x10, 0x27, 0x03, 0x01, 0x03, 0x03};  // + open instances 1 and 3 (phone capture 2027-01-01)
	vcWrite(vcInit, I1, sizeof(I1)); delay(300);
	vcWrite(vcInit, I2, sizeof(I2)); delay(300);
	vcWrite(vcCmd, C1, sizeof(C1)); delay(200);
	vcWrite(vcCmd, C2, sizeof(C2)); delay(200);
	vcWrite(vcCmd, C3, sizeof(C3)); delay(300);
	vcOpen = true;
	return true;
}

void ShuntReader::requestRaw(char ch, const char* hex)
{
	rawLen = 0;
	while(hex[0] && hex[1] && rawLen < sizeof(rawData))
	{
		if(hex[0] == ' ') { hex++; continue; }
		char b[3] = {hex[0], hex[1], 0};
		rawData[rawLen++] = (uint8_t)strtoul(b, nullptr, 16);
		hex += 2;
	}
	rawCh = ch;
	vcVerboseTime = millis();
}

void ShuntReader::requestVregSet(uint16_t reg, uint32_t value, uint8_t len, uint8_t tag)
{
	vregReg = reg;
	vregValue = value;
	vregLen = len > 4 ? 4 : len;  // 0: only read it
	vregTag = tag;
	vcVerboseTime = millis();
	vregPending = true;
	logger.log(INFO, "Shunt VC: asked reg=%d value=%d bytes=%d (0 bytes = read only)", (int)reg, (int)value, (int)len);
}

// Set: 06 00 82 19 <reg hi> <reg lo> 4<len> <value LE>; then read it back: 05 00 81 19 <reg hi> <reg lo>
void ShuntReader::vregSet()
{
	if(!openVictronConnect()) return;
	uint8_t m[12] = {0x06, vregTag, 0x82, 0x19, (uint8_t)(vregReg >> 8), (uint8_t)(vregReg & 0xFF), (uint8_t)(0x40 + vregLen)};
	for(uint8_t i = 0; i < vregLen; i++)
		m[7 + i] = (uint8_t)(vregValue >> (8 * i));
	if(vregLen > 0) vcWrite(vcCmd, m, 7 + vregLen);
	static const uint8_t KEEP[] = {0xF9, 0x41};
	for(int i = 0; i < 3; i++) { delay(700); vcWrite(vcInit, KEEP, sizeof(KEEP)); }
	uint8_t r[6] = {0x05, vregTag, 0x81, 0x19, (uint8_t)(vregReg >> 8), (uint8_t)(vregReg & 0xFF)};
	vcWrite(vcCmd, r, sizeof(r));
	delay(1000);
	vcDrain();
	readInto(chSoc);
	readInto(chAhUsed);
	updateValues();
	logger.log(INFO, "Shunt VC: after reg=%d: gatt soc=%f ahused=%f raw=%d/%d", (int)vregReg, soc, ahUsed,
		(int)rawSoc, (int)rawAhUsed);
}