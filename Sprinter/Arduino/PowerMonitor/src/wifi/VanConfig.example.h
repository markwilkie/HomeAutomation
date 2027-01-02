#ifndef VAN_CONFIG_H
#define VAN_CONFIG_H

/*
 * Copy this file to VanConfig.h (same folder) and fill in the real token.
 * VanConfig.h is gitignored: this repo is public, and the token is the only thing that
 * keeps bots off this path on wyse (PLAN.md "Plan: van to wyse over DuckDNS").
 * The token is VAN_TOKEN in /mnt/data/appdata/caddy/.env on wyse (setup-caddy.sh makes it).
 * It also holds the WiFi password and the time API key: the firmware doesn't build without it.
 * To build without the direct report, delete the VAN_REPORT_URL line.
 */

#define VAN_REPORT_URL "https://wilkiefamily.duckdns.org/van/<VAN_TOKEN>/checks"

// WiFi password (SPRINKLE and WILKIE-LFP share it) and the RapidAPI key for the time API
#define WIFI_PASSWORD  "your-wifi-password"
#define RAPIDAPI_KEY   "your-rapidapi-key"

#endif
