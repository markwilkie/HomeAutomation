// Weather station (Thread rewrite): boot banner, then one of three firmwares
// picked at build time (build.ps1): the station (default, station.c), the
// wiring bench test (-Bench) or the M4a reachability test (-Reach).
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "board.h"
#include "logbuf.h"
#include "status_led.h"
#if CONFIG_WS_BENCH_TEST
#include "bench_test.h"
#endif
#if CONFIG_WS_REACH_TEST
#include "reach_test.h"
#endif
#include "station.h"

static const char *TAG = "ws";

static const char *reset_reason_str(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON:   return "power-on";
    case ESP_RST_SW:        return "software";
    case ESP_RST_PANIC:     return "panic";
    case ESP_RST_INT_WDT:   return "interrupt watchdog";
    case ESP_RST_TASK_WDT:  return "task watchdog";
    case ESP_RST_WDT:       return "other watchdog";
    case ESP_RST_DEEPSLEEP: return "deep-sleep wake";
    case ESP_RST_BROWNOUT:  return "brownout";
    case ESP_RST_USB:       return "USB";
    case ESP_RST_JTAG:      return "JTAG";
    default:                return "other";
    }
}

void app_main(void)
{
    logbuf_init();
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_BASE);
    ESP_LOGI(TAG, "Weather station %s on %s", esp_app_get_description()->version, BOARD_NAME);
    ESP_LOGI(TAG, "MAC %02X:%02X:%02X:%02X:%02X:%02X, reset reason: %s",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
             reset_reason_str(esp_reset_reason()));

    status_led_init();
#if CONFIG_WS_BENCH_TEST
    bench_test_run();
#endif
#if CONFIG_WS_REACH_TEST
    reach_test_run();
#endif
    station_run();
}
