// Thread networking, see thread_net.h. Based on ESP-IDF 5.4.1's
// examples/openthread/ot_sleepy_device/light_sleep, minus the CLI. The
// station joins as a sleepy end device (SED, PLAN.md M5): radio off between
// polls of its parent, poll period from HA's settings (default 30 s), fast
// polling while it talks (MQTT session, OTA). The reachability test joins
// rx-on so it isn't slowed by polling.
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_err.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_openthread.h"
#include "esp_openthread_lock.h"
#include "esp_openthread_netif_glue.h"
#include "esp_vfs_eventfd.h"
#include "nvs_flash.h"
#include "openthread/dataset.h"
#include "openthread/ip6.h"
#include "openthread/link.h"
#include "openthread/thread.h"
#include "sdkconfig.h"
#include "thread_net.h"

static const char *TAG = "thread";
static bool s_sleepy;
static uint32_t s_poll_ms = 30000;
static bool s_fast;

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// The dataset comes from Kconfig (sdkconfig.defaults.secrets, gitignored) and
// is applied on every boot, so a changed network only needs a rebuild.
static bool apply_dataset(otInstance *ot)
{
    const char *hex = CONFIG_WS_THREAD_DATASET;
    size_t n = strlen(hex);
    otOperationalDatasetTlvs tlvs = { 0 };
    if (n == 0 || n % 2 || n / 2 > sizeof tlvs.mTlvs) {
        ESP_LOGE(TAG, "no usable Thread dataset: create sdkconfig.defaults.secrets (see PLAN.md M4a)");
        return false;
    }
    for (size_t i = 0; i < n / 2; i++) {
        int hi = hexval(hex[2 * i]), lo = hexval(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) { ESP_LOGE(TAG, "Thread dataset is not hex"); return false; }
        tlvs.mTlvs[i] = (uint8_t)(hi << 4 | lo);
    }
    tlvs.mLength = n / 2;
    otError e = otDatasetSetActiveTlvs(ot, &tlvs);
    if (e != OT_ERROR_NONE) { ESP_LOGE(TAG, "otDatasetSetActiveTlvs: %d", e); return false; }
    return true;
}

static void ot_task(void *arg)
{
    esp_openthread_platform_config_t config = {
        .radio_config = { .radio_mode = RADIO_MODE_NATIVE },
        .host_config = { .host_connection_mode = HOST_CONNECTION_MODE_NONE },
        .port_config = { .storage_partition_name = "nvs", .netif_queue_size = 10, .task_queue_size = 10 },
    };
    ESP_ERROR_CHECK(esp_openthread_init(&config));

    esp_netif_config_t cfg = ESP_NETIF_DEFAULT_OPENTHREAD();
    esp_netif_t *netif = esp_netif_new(&cfg);
    ESP_ERROR_CHECK(esp_netif_attach(netif, esp_openthread_netif_glue_init(&config)));
    esp_netif_set_default_netif(netif);

    esp_openthread_lock_acquire(portMAX_DELAY);
    otInstance *ot = esp_openthread_get_instance();
    if (s_sleepy) {
        otLinkModeConfig mode = { .mRxOnWhenIdle = false, .mDeviceType = false, .mNetworkData = false };
        if (otLinkSetPollPeriod(ot, s_poll_ms) != OT_ERROR_NONE) ESP_LOGE(TAG, "otLinkSetPollPeriod failed");
        if (otThreadSetLinkMode(ot, mode) != OT_ERROR_NONE) ESP_LOGE(TAG, "otThreadSetLinkMode failed");
        ESP_LOGI(TAG, "sleepy end device, poll period %lu ms", (unsigned long)s_poll_ms);
    }
    if (apply_dataset(ot)) {
        otIp6SetEnabled(ot, true);
        otThreadSetEnabled(ot, true);
        ESP_LOGI(TAG, "joining Thread network");
    }
    esp_openthread_lock_release();

    esp_openthread_launch_mainloop();     // runs the stack; only returns on shutdown
    esp_openthread_netif_glue_deinit();
    esp_netif_destroy(netif);
    vTaskDelete(NULL);
}

void thread_net_start(bool sleepy, uint32_t poll_period_ms)
{
    s_sleepy = sleepy;
    s_poll_ms = poll_period_ms;
    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        e = nvs_flash_init();
    }
    ESP_ERROR_CHECK(e);
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(esp_netif_init());
    // eventfds: netif, OpenThread task queue, radio driver
    esp_vfs_eventfd_config_t efd = { .max_fds = 3 };
    ESP_ERROR_CHECK(esp_vfs_eventfd_register(&efd));
    xTaskCreate(ot_task, "ot", 6144, NULL, 5, NULL);
}

static otDeviceRole role(void)
{
    esp_openthread_lock_acquire(portMAX_DELAY);
    otDeviceRole r = otThreadGetDeviceRole(esp_openthread_get_instance());
    esp_openthread_lock_release();
    return r;
}

bool thread_net_wait_attached(uint32_t timeout_ms)
{
    for (uint32_t t = 0; t < timeout_ms; t += 250) {
        otDeviceRole r = role();
        if (r == OT_DEVICE_ROLE_CHILD || r == OT_DEVICE_ROLE_ROUTER || r == OT_DEVICE_ROLE_LEADER) return true;
        vTaskDelay(pdMS_TO_TICKS(250));
    }
    return false;
}

void thread_net_log_status(void)
{
    esp_openthread_lock_acquire(portMAX_DELAY);
    otInstance *ot = esp_openthread_get_instance();
    otRouterInfo parent = { 0 };
    int8_t rssi = 0;
    otThreadGetParentInfo(ot, &parent);
    otThreadGetParentAverageRssi(ot, &rssi);
    ESP_LOGI(TAG, "role %s, RLOC16 0x%04x, parent 0x%04x (avg RSSI %d dBm)",
             otThreadDeviceRoleToString(otThreadGetDeviceRole(ot)), otThreadGetRloc16(ot),
             parent.mRloc16, rssi);
    for (const otNetifAddress *a = otIp6GetUnicastAddresses(ot); a; a = a->mNext) {
        char s[OT_IP6_ADDRESS_STRING_SIZE];
        otIp6AddressToString(&a->mAddress, s, sizeof s);
        ESP_LOGI(TAG, "  address %s/%u", s, a->mPrefixLength);
    }
    esp_openthread_lock_release();
}

bool thread_net_info(uint16_t *rloc16, int8_t *parent_rssi)
{
    esp_openthread_lock_acquire(portMAX_DELAY);
    otInstance *ot = esp_openthread_get_instance();
    otDeviceRole r = otThreadGetDeviceRole(ot);
    *rloc16 = otThreadGetRloc16(ot);
    *parent_rssi = 0;
    otThreadGetParentAverageRssi(ot, parent_rssi);
    esp_openthread_lock_release();
    return r == OT_DEVICE_ROLE_CHILD || r == OT_DEVICE_ROLE_ROUTER || r == OT_DEVICE_ROLE_LEADER;
}

static void set_poll(uint32_t ms)
{
    esp_openthread_lock_acquire(portMAX_DELAY);
    otError e = otLinkSetPollPeriod(esp_openthread_get_instance(), ms);
    esp_openthread_lock_release();
    if (e != OT_ERROR_NONE) ESP_LOGW(TAG, "otLinkSetPollPeriod(%lu): %d", (unsigned long)ms, e);
}

void thread_net_set_poll_period(uint32_t ms)
{
    if (!s_sleepy || ms == s_poll_ms) return;
    ESP_LOGI(TAG, "poll period %lu -> %lu ms", (unsigned long)s_poll_ms, (unsigned long)ms);
    s_poll_ms = ms;
    if (!s_fast) set_poll(ms);
}

void thread_net_fast_poll(bool on)
{
    if (!s_sleepy || on == s_fast) return;
    s_fast = on;
    set_poll(on ? THREAD_FAST_POLL_MS : s_poll_ms);
}
