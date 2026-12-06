// M4a transport reachability test (PLAN.md M4a).
#pragma once

// The test firmware (build.ps1 -Reach, CONFIG_WS_REACH_TEST). Never returns.
void reach_test_run(void);
// One round of probes against CONFIG_WS_REACH_ADDRS (needs Thread attached).
// The station also runs it once after joining while CONFIG_WS_REACH_AT_BOOT is set.
void reach_probe_all(void);
