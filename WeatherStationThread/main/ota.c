// OTA over Thread, see ota.h.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "mbedtls/sha256.h"
#include "sdkconfig.h"
#include "ota.h"

static const char *TAG = "ota";

bool ota_pending_verify(void)
{
    esp_ota_img_states_t st;
    const esp_partition_t *run = esp_ota_get_running_partition();
    return esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY;
}

void ota_mark_valid(void)
{
    if (ota_pending_verify()) {
        esp_ota_mark_app_valid_cancel_rollback();
        ESP_LOGI(TAG, "new image confirmed, rollback cancelled");
    }
}

// Connect to [CONFIG_WS_OTA_HOST]:CONFIG_WS_OTA_PORT, send GET path, read the
// headers. Returns the socket positioned at the body, or -1. *len = Content-Length (or -1).
static int http_get(const char *path, int *len)
{
    struct sockaddr_in6 sa = { .sin6_family = AF_INET6, .sin6_port = htons(CONFIG_WS_OTA_PORT) };
    if (inet_pton(AF_INET6, CONFIG_WS_OTA_HOST, &sa.sin6_addr) != 1) {
        ESP_LOGE(TAG, "CONFIG_WS_OTA_HOST is not an IPv6 literal: %s", CONFIG_WS_OTA_HOST);
        return -1;
    }
    int fd = socket(AF_INET6, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) return -1;
    struct timeval tv = { .tv_sec = 20 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
        ESP_LOGW(TAG, "connect [%s]:%d failed: errno %d", CONFIG_WS_OTA_HOST, CONFIG_WS_OTA_PORT, errno);
        close(fd); return -1;
    }
    char req[256];
    int n = snprintf(req, sizeof req, "GET %s HTTP/1.0\r\nHost: wyse\r\nConnection: close\r\n\r\n", path);
    if (send(fd, req, n, 0) != n) { close(fd); return -1; }

    // Read the header one byte at a time: simple, and it's only a few hundred bytes.
    char hdr[1024]; int h = 0;
    while (h < (int)sizeof hdr - 1) {
        if (recv(fd, &hdr[h], 1, 0) != 1) { close(fd); return -1; }
        h++;
        if (h >= 4 && memcmp(&hdr[h - 4], "\r\n\r\n", 4) == 0) break;
    }
    hdr[h] = 0;
    int status = 0;
    sscanf(hdr, "HTTP/%*s %d", &status);
    if (status != 200) {
        ESP_LOGW(TAG, "GET %s: HTTP %d", path, status);
        close(fd); return -1;
    }
    *len = -1;
    for (char *l = hdr; l && *l; l = strstr(l, "\r\n") ? strstr(l, "\r\n") + 2 : NULL) {
        if (strncasecmp(l, "Content-Length:", 15) == 0) *len = atoi(l + 15);
    }
    return fd;
}

static bool hex_to_bin(const char *hex, uint8_t *out, size_t n)
{
    if (!hex || strlen(hex) != n * 2) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned v;
        if (sscanf(hex + 2 * i, "%2x", &v) != 1) return false;
        out[i] = (uint8_t)v;
    }
    return true;
}

static bool download(const char *path, int size, const uint8_t want[32])
{
    int len;
    int fd = http_get(path, &len);
    if (fd < 0) return false;
    if (len != size) {
        ESP_LOGE(TAG, "%s: Content-Length %d, manifest says %d", path, len, size);
        close(fd); return false;
    }
    const esp_partition_t *dst = esp_ota_get_next_update_partition(NULL);
    esp_ota_handle_t ota;
    if (!dst || esp_ota_begin(dst, size, &ota) != ESP_OK) { close(fd); return false; }
    ESP_LOGI(TAG, "downloading %d bytes into %s", size, dst->label);

    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    mbedtls_sha256_starts(&sha, 0);
    static uint8_t buf[2048];
    int got = 0, last_pct = -1;
    int64_t t0 = esp_timer_get_time();
    bool ok = true;
    while (got < size) {
        int r = recv(fd, buf, sizeof buf, 0);
        if (r <= 0) { ESP_LOGE(TAG, "download stopped at %d of %d bytes (errno %d)", got, size, errno); ok = false; break; }
        mbedtls_sha256_update(&sha, buf, r);
        if (esp_ota_write(ota, buf, r) != ESP_OK) { ESP_LOGE(TAG, "flash write failed"); ok = false; break; }
        got += r;
        int pct = (int)(100LL * got / size);
        if (pct / 10 != last_pct / 10) { ESP_LOGI(TAG, "%d%%", pct); last_pct = pct; }
    }
    close(fd);
    uint8_t sum[32];
    mbedtls_sha256_finish(&sha, sum);
    mbedtls_sha256_free(&sha);
    if (ok && memcmp(sum, want, 32) != 0) { ESP_LOGE(TAG, "SHA-256 mismatch: not installing"); ok = false; }
    if (!ok) { esp_ota_abort(ota); return false; }
    if (esp_ota_end(ota) != ESP_OK) { ESP_LOGE(TAG, "image failed validation"); return false; }
    if (esp_ota_set_boot_partition(dst) != ESP_OK) return false;
    ESP_LOGI(TAG, "%d bytes in %lld s, SHA-256 ok; rebooting into %s", size,
             (esp_timer_get_time() - t0) / 1000000, dst->label);
    return true;
}

// a > b for dotted numeric versions ("0.10.0" > "0.9.3"); non-numeric parts compare as 0.
static bool version_newer(const char *a, const char *b)
{
    while (*a || *b) {
        long x = strtol(a, (char **)&a, 10), y = strtol(b, (char **)&b, 10);
        if (x != y) return x > y;
        while (*a && *a != '.') a++;
        while (*b && *b != '.') b++;
        if (*a == '.') a++;
        if (*b == '.') b++;
    }
    return false;
}

// True if `ver` is the image the bootloader marked invalid (rolled back from).
static bool rolled_back_from(const char *ver)
{
    const esp_partition_t *bad = esp_ota_get_last_invalid_partition();
    esp_app_desc_t d;
    return bad && esp_ota_get_partition_description(bad, &d) == ESP_OK && strcmp(d.version, ver) == 0;
}

ota_result_t ota_check(const char *requested)
{
    int len;
    int fd = http_get(CONFIG_WS_OTA_MANIFEST_PATH, &len);
    if (fd < 0) return OTA_NO_SERVER;
    char body[512]; int got = 0, r;
    while (got < (int)sizeof body - 1 && (r = recv(fd, body + got, sizeof body - 1 - got, 0)) > 0) got += r;
    close(fd);
    body[got] = 0;

    cJSON *j = cJSON_Parse(body);
    const cJSON *ver = cJSON_GetObjectItem(j, "version"), *path = cJSON_GetObjectItem(j, "path"),
                *size = cJSON_GetObjectItem(j, "size"), *sha = cJSON_GetObjectItem(j, "sha256");
    ota_result_t res = OTA_UP_TO_DATE;
    uint8_t want[32];
    const char *running = esp_app_get_description()->version;
    if (!cJSON_IsString(ver) || !cJSON_IsString(path) || !cJSON_IsNumber(size) ||
        !hex_to_bin(cJSON_GetStringValue(sha), want, 32)) {
        ESP_LOGW(TAG, "manifest unreadable: %.120s", body);
        res = OTA_NO_SERVER;
    } else if (strcmp(ver->valuestring, running) == 0) {
        ESP_LOGI(TAG, "up to date (%s)", running);
    } else if (rolled_back_from(ver->valuestring)) {
        // The bootloader already rolled back from this version (it never
        // delivered a report). Installing it again would loop: download,
        // fail, roll back, every time HA's request or a backstop check
        // comes round. Publish a fixed build under a new version instead.
        ESP_LOGW(TAG, "manifest offers %s, which was rolled back earlier: not reinstalling", ver->valuestring);
        res = OTA_FAILED;
    } else if (!version_newer(ver->valuestring, running) &&
               !(requested && strcmp(requested, ver->valuestring) == 0)) {
        // Only upgrade on our own; a downgrade has to be asked for by HA.
        // (Without this, a newer build flashed over USB downgrades itself to
        // whatever the manifest still offers.)
        ESP_LOGI(TAG, "manifest offers %s, older than running %s and not requested: ignoring",
                 ver->valuestring, running);
    } else {
        ESP_LOGI(TAG, "update offered: %s -> %s", running, ver->valuestring);
        if (download(path->valuestring, size->valueint, want)) {
            cJSON_Delete(j);
            vTaskDelay(pdMS_TO_TICKS(500));
            esp_restart();
        }
        res = OTA_FAILED;
    }
    cJSON_Delete(j);
    return res;
}
