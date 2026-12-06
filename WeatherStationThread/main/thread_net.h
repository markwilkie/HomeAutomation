// Thread networking: OpenThread (MTD) on the C6's own 802.15.4 radio, joined
// to WilkieMatterNet with the dataset from sdkconfig.defaults.secrets, and an
// lwIP netif on top so ordinary BSD sockets work over the mesh.
#pragma once
#include <stdbool.h>
#include <stdint.h>

// Start the stack and join. Returns at once; the join happens in the background.
void thread_net_start(void);

// Wait until attached as child or router. Returns false on timeout.
bool thread_net_wait_attached(uint32_t timeout_ms);

// Log role, RLOC16, parent and every IPv6 address (for the console).
void thread_net_log_status(void);

// For reports: attached?, own RLOC16, parent's average RSSI.
bool thread_net_info(uint16_t *rloc16, int8_t *parent_rssi);
