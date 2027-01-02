#ifndef VAN_CONFIG_H
#define VAN_CONFIG_H

/*
 * Copy this file to VanConfig.h (same folder) and fill in the real token.
 * VanConfig.h is gitignored: this repo is public, and the token is the only thing that
 * keeps bots off this path on wyse (PLAN.md "Plan: van to wyse over DuckDNS").
 * The token is VAN_TOKEN in /mnt/data/appdata/caddy/.env on wyse (setup-caddy.sh makes it).
 * Without VanConfig.h the firmware builds without the direct report (Papertrail only).
 */

#define VAN_REPORT_URL "https://wilkiefamily.duckdns.org/van/<VAN_TOKEN>/checks"

#endif
