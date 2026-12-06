// Thread networking: OpenThread (MTD) on the C6's own 802.15.4 radio, joined
// to WilkieMatterNet with the dataset from sdkconfig.defaults.secrets, and an
// lwIP netif on top so ordinary BSD sockets work over the mesh.
#pragma once
#include <stdbool.h>
#include <stdint.h>

// Poll period while the station is talking (MQTT session, OTA download).
#define THREAD_FAST_POLL_MS 100

// Start the stack and join. Returns at once; the join happens in the
// background. sleepy: join as a sleepy end device polling every
// poll_period_ms (PLAN.md M5); false = rx-on (reachability test).
void thread_net_start(bool sleepy, uint32_t poll_period_ms);

// Sleepy device only: change the poll period (from HA's settings), and
// switch fast polling on around an exchange and off after it.
void thread_net_set_poll_period(uint32_t ms);
void thread_net_fast_poll(bool on);

// Wait until attached as child or router. Returns false on timeout.
bool thread_net_wait_attached(uint32_t timeout_ms);

// Log role, RLOC16, parent and every IPv6 address (for the console).
void thread_net_log_status(void);

// For reports: attached?, own RLOC16, parent's average RSSI.
bool thread_net_info(uint16_t *rloc16, int8_t *parent_rssi);
