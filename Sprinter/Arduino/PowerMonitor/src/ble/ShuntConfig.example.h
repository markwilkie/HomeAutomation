#ifndef SHUNT_CONFIG_H
#define SHUNT_CONFIG_H

/*
 * Copy this file to ShuntConfig.h (same folder) and fill in the real values.
 * ShuntConfig.h is gitignored: this repo is public, so the PIN must never be committed.
 * Without ShuntConfig.h the firmware builds without the shunt (three connections).
 */

#define SHUNT_NAME "SmartShunt HQxxxxxxxxx"  // Bluetooth name, as VictronConnect lists it
#define SHUNT_PIN  "000000"                  // Its Bluetooth PIN, in quotes (a bare 012345 would be read as octal)

#endif
