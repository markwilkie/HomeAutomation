// Station settings from HA, see settings.h.
#include <ctype.h>
#include <string.h>
#include "cJSON.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include "settings.h"

static const char *TAG = "settings";

// Safe limits (PLAN.md M4c): a typo in HA must not drain the battery or
// stop the station reporting.
#define INTERVAL_MIN_S   60
#define INTERVAL_MAX_S   3600
#define LOW_BATT_MIN_MV  3300
#define LOW_BATT_MAX_MV  3900
#define POLL_MIN_S       5
#define POLL_MAX_S       300

static ws_settings_t s = {
    .interval_s = CONFIG_WS_REPORT_INTERVAL_S,
    .low_batt_mv = CONFIG_WS_LOW_BATT_MV,
    .low_batt_interval_s = CONFIG_WS_LOW_BATT_INTERVAL_S,
    .poll_period_s = CONFIG_WS_SED_POLL_PERIOD_S,
    .ota_version = "",
    .anemometer = true,
};

const ws_settings_t *settings_get(void) { return &s; }

static int clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

// One numeric field: clamp it, log when it changes or gets clamped.
static bool take_int(const cJSON *j, const char *key, int *dst, int lo, int hi)
{
    const cJSON *f = cJSON_GetObjectItem(j, key);
    if (!cJSON_IsNumber(f)) return false;
    int v = clamp((int)f->valuedouble, lo, hi);
    if (v != (int)f->valuedouble) ESP_LOGW(TAG, "%s %g out of range, using %d", key, f->valuedouble, v);
    if (v == *dst) return false;
    ESP_LOGI(TAG, "%s %d -> %d", key, *dst, v);
    *dst = v;
    return true;
}

static bool take_bool(const cJSON *j, const char *key, bool *dst)
{
    const cJSON *f = cJSON_GetObjectItem(j, key);
    if (!cJSON_IsBool(f)) return false;
    bool v = cJSON_IsTrue(f);
    if (v == *dst) return false;
    ESP_LOGI(TAG, "%s %s -> %s", key, *dst ? "on" : "off", v ? "on" : "off");
    *dst = v;
    return true;
}

static bool version_ok(const char *v)
{
    if (strlen(v) >= sizeof s.ota_version) return false;
    for (; *v; v++) if (!isalnum((unsigned char)*v) && *v != '.' && *v != '-' && *v != '_') return false;
    return true;
}

bool settings_apply_json(const char *json, int len)
{
    cJSON *j = cJSON_ParseWithLength(json, len);
    if (!cJSON_IsObject(j)) {
        ESP_LOGW(TAG, "settings message isn't a JSON object: %.*s", len > 80 ? 80 : len, json);
        cJSON_Delete(j);
        return false;
    }
    bool changed = false;
    changed |= take_int(j, "interval", &s.interval_s, INTERVAL_MIN_S, INTERVAL_MAX_S);
    changed |= take_int(j, "low_batt_mv", &s.low_batt_mv, LOW_BATT_MIN_MV, LOW_BATT_MAX_MV);
    changed |= take_int(j, "low_batt_interval", &s.low_batt_interval_s, INTERVAL_MIN_S, INTERVAL_MAX_S);
    changed |= take_int(j, "poll_period", &s.poll_period_s, POLL_MIN_S, POLL_MAX_S);
    changed |= take_bool(j, "anemometer", &s.anemometer);
    changed |= take_bool(j, "vane_live", &s.vane_live);
    changed |= take_bool(j, "mux_live", &s.mux_live);
    changed |= take_bool(j, "wind_live", &s.wind_live);
    const cJSON *vc = cJSON_GetObjectItem(j, "vane_cal");
    if (cJSON_IsArray(vc) && cJSON_GetArraySize(vc) == 8) {
        int v[8];
        for (int i = 0; i < 8; i++) {
            const cJSON *e = cJSON_GetArrayItem(vc, i);
            v[i] = cJSON_IsNumber(e) ? clamp((int)e->valuedouble, 0, 3300) : 0;
        }
        if (memcmp(v, s.vane_cal, sizeof v) != 0) {
            memcpy(s.vane_cal, v, sizeof v);
            ESP_LOGI(TAG, "vane_cal N..NW %d %d %d %d %d %d %d %d", v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
            changed = true;
        }
    }
    const cJSON *o = cJSON_GetObjectItem(j, "ota");
    if (cJSON_IsString(o)) {
        if (!version_ok(o->valuestring)) {
            ESP_LOGW(TAG, "ignoring bad ota version \"%.40s\"", o->valuestring);
        } else if (strcmp(o->valuestring, s.ota_version) != 0) {
            ESP_LOGI(TAG, "ota \"%s\" -> \"%s\"", s.ota_version, o->valuestring);
            strcpy(s.ota_version, o->valuestring);
            changed = true;
        }
    }
    cJSON_Delete(j);
    return changed;
}
