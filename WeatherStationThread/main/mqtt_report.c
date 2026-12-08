// Direct MQTT over Thread (PLAN.md M4 Option B1). esp-mqtt does the protocol,
// but NOT through its built-in mqtt:// transport: that goes esp-tls ->
// getaddrinfo(), which fails on a Thread-only C6 even for IP literals (the
// MiniSplit failure, PLAN.md M4a). Instead a custom esp_transport opens an
// AF_INET6 socket straight to the IPv6 literal in CONFIG_WS_MQTT_HOST -- the
// path M4a proved on 2026-12-06. No name lookup anywhere.
//
// Each report: connect -> publish (QoS 1, retained) -> PUBACK -> subscribe to
// the retained settings topic (M4c) -> apply it -> disconnect.
// The TCP session isn't held between reports (it would not survive SED sleep
// once M5 adds sleep).
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_transport.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "mqtt_client.h"
#include "sdkconfig.h"
#include "mqtt_report.h"
#include "settings.h"

static const char *TAG = "mqtt";

// ---- Custom transport: raw IPv6 TCP socket --------------------------------

typedef struct { int fd; } v6_ctx_t;

static int v6_wait(int fd, int timeout_ms, bool for_write)
{
    fd_set set, err;
    FD_ZERO(&set); FD_SET(fd, &set);
    FD_ZERO(&err); FD_SET(fd, &err);
    struct timeval tv = { .tv_sec = timeout_ms / 1000, .tv_usec = (timeout_ms % 1000) * 1000 };
    int r = select(fd + 1, for_write ? NULL : &set, for_write ? &set : NULL, &err, timeout_ms < 0 ? NULL : &tv);
    if (r > 0 && FD_ISSET(fd, &err) && !FD_ISSET(fd, &set)) return -1;
    return r;   // >0 ready, 0 timeout, <0 error
}

static int v6_connect(esp_transport_handle_t t, const char *host, int port, int timeout_ms)
{
    v6_ctx_t *c = esp_transport_get_context_data(t);
    struct sockaddr_in6 sa = { .sin6_family = AF_INET6, .sin6_port = htons(port) };
    if (inet_pton(AF_INET6, host, &sa.sin6_addr) != 1) {
        ESP_LOGE(TAG, "broker must be an IPv6 literal, got \"%s\"", host);
        return -1;
    }
    int fd = socket(AF_INET6, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) { ESP_LOGE(TAG, "socket: errno %d", errno); return -1; }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0 && errno != EINPROGRESS) {
        ESP_LOGW(TAG, "connect: errno %d", errno);
        close(fd); return -1;
    }
    int err = 0; socklen_t len = sizeof err;
    if (v6_wait(fd, timeout_ms, true) <= 0) {
        ESP_LOGW(TAG, "connect to [%s]:%d timed out after %d ms", host, port, timeout_ms);
        close(fd); return -1;
    }
    getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len);
    if (err) { ESP_LOGW(TAG, "connect to [%s]:%d failed: errno %d", host, port, err); close(fd); return -1; }
    c->fd = fd;   // stays non-blocking; read/write wait with select
    return 0;
}

static int v6_poll_read(esp_transport_handle_t t, int timeout_ms)
{
    v6_ctx_t *c = esp_transport_get_context_data(t);
    return c->fd < 0 ? -1 : v6_wait(c->fd, timeout_ms, false);
}

static int v6_poll_write(esp_transport_handle_t t, int timeout_ms)
{
    v6_ctx_t *c = esp_transport_get_context_data(t);
    return c->fd < 0 ? -1 : v6_wait(c->fd, timeout_ms, true);
}

// Same return contract as ESP-IDF's tcp transport (transport_ssl.c tcp_read):
// bytes read, ERR_TCP_TRANSPORT_CONNECTION_TIMEOUT (0) when nothing arrived,
// _CLOSED_BY_FIN on a clean close, _FAILED otherwise.
static int v6_read(esp_transport_handle_t t, char *buf, int len, int timeout_ms)
{
    v6_ctx_t *c = esp_transport_get_context_data(t);
    int p = v6_poll_read(t, timeout_ms);
    if (p < 0) return ERR_TCP_TRANSPORT_CONNECTION_FAILED;
    if (p == 0) return ERR_TCP_TRANSPORT_CONNECTION_TIMEOUT;
    int n = recv(c->fd, buf, len, 0);
    if (n > 0) return n;
    if (n == 0) return ERR_TCP_TRANSPORT_CONNECTION_CLOSED_BY_FIN;
    if (errno == EAGAIN || errno == EWOULDBLOCK) return ERR_TCP_TRANSPORT_CONNECTION_TIMEOUT;
    ESP_LOGW(TAG, "recv: errno %d", errno);
    return ERR_TCP_TRANSPORT_CONNECTION_FAILED;
}

static int v6_write(esp_transport_handle_t t, const char *buf, int len, int timeout_ms)
{
    v6_ctx_t *c = esp_transport_get_context_data(t);
    int sent = 0;
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (sent < len) {
        int left_ms = (int)((deadline - esp_timer_get_time()) / 1000);
        if (left_ms <= 0 || v6_poll_write(t, left_ms) <= 0) break;
        int n = send(c->fd, buf + sent, len - sent, 0);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
            ESP_LOGW(TAG, "send: errno %d", errno);
            return -1;
        }
        sent += n;
    }
    return sent ? sent : -1;
}

static int v6_close(esp_transport_handle_t t)
{
    v6_ctx_t *c = esp_transport_get_context_data(t);
    if (c->fd >= 0) { close(c->fd); c->fd = -1; }
    return 0;
}

static int v6_destroy(esp_transport_handle_t t)
{
    v6_close(t);
    free(esp_transport_get_context_data(t));
    return 0;
}

static esp_transport_handle_t v6_transport_new(void)
{
    v6_ctx_t *c = calloc(1, sizeof *c);
    esp_transport_handle_t t = esp_transport_init();
    if (!c || !t) { free(c); free(t); return NULL; }
    c->fd = -1;
    esp_transport_set_context_data(t, c);
    esp_transport_set_func(t, v6_connect, v6_read, v6_write, v6_close, v6_poll_read, v6_poll_write, v6_destroy);
    return t;
}

// ---- One report -------------------------------------------------------------

static const char *s_extra_topic, *s_extra_payload;

void mqtt_report_set_extra(const char *topic, const char *payload)
{
    s_extra_topic = topic;
    s_extra_payload = payload;
}

static const char *s_live_topic;
static int s_live_period_ms;
static mqtt_live_keep_fn s_live_keep;
static mqtt_live_sample_fn s_live_sample;

void mqtt_report_set_live(const char *topic, int period_ms, mqtt_live_keep_fn keep_going, mqtt_live_sample_fn sample)
{
    s_live_topic = topic;
    s_live_period_ms = period_ms;
    s_live_keep = keep_going;
    s_live_sample = sample;
}

#define BIT_CONNECTED  BIT0
#define BIT_PUBLISHED  BIT1
#define BIT_FAILED     BIT2
#define BIT_SUBSCRIBED BIT3
#define BIT_CMD        BIT4

// How long to wait for the retained settings message after the SUBACK. The
// broker sends retained messages right after the SUBACK; if HA has never
// published one there is nothing to wait for, so keep this short.
#define CMD_WAIT_MS    1500

typedef struct {
    EventGroupHandle_t bits;
    int msg_id, sub_id;
    char cmd[512];
    int cmd_len;
} report_ctx_t;

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    report_ctx_t *r = arg;
    esp_mqtt_event_handle_t e = data;
    switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
        xEventGroupSetBits(r->bits, BIT_CONNECTED);
        break;
    case MQTT_EVENT_PUBLISHED:
        if (e->msg_id == r->msg_id) xEventGroupSetBits(r->bits, BIT_PUBLISHED);
        break;
    case MQTT_EVENT_SUBSCRIBED:
        if (e->msg_id == r->sub_id) xEventGroupSetBits(r->bits, BIT_SUBSCRIBED);
        break;
    case MQTT_EVENT_DATA:
        // The settings message is small; take it whole (a fragment of a
        // larger one is ignored).
        if (e->current_data_offset == 0 && e->total_data_len == e->data_len &&
            e->data_len < (int)sizeof r->cmd) {
            memcpy(r->cmd, e->data, e->data_len);
            r->cmd_len = e->data_len;
            xEventGroupSetBits(r->bits, BIT_CMD);
        }
        break;
    case MQTT_EVENT_ERROR:
        if (e->error_handle->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED)
            ESP_LOGE(TAG, "broker refused the connection (code %d): check the user/password",
                     e->error_handle->connect_return_code);
        xEventGroupSetBits(r->bits, BIT_FAILED);
        break;
    case MQTT_EVENT_DISCONNECTED:
        xEventGroupSetBits(r->bits, BIT_FAILED);
        break;
    default:
        break;
    }
}

// OTA rollback test (PLAN.md M6): main/CMakeLists.txt defines OTA_TEST_BREAK
// when the untracked file main/ota_test_break.h exists; such a build never
// delivers a report, so a new image built with it stays unconfirmed and the
// bootloader rolls back after 10 minutes. The file is gitignored, so it
// can't reach a normal build by accident. (A compiler flag, not
// __has_include: ccache doesn't notice a header appearing.)

bool mqtt_report_send(const char *json)
{
#ifdef OTA_TEST_BREAK
    ESP_LOGW(TAG, "OTA ROLLBACK TEST BUILD: not sending reports");
    (void)json;
    return false;
#endif
    if (!CONFIG_WS_MQTT_PASSWORD[0]) {
        ESP_LOGE(TAG, "no CONFIG_WS_MQTT_PASSWORD (sdkconfig.defaults.secrets): not sending");
        return false;
    }
    esp_transport_handle_t t = v6_transport_new();
    if (!t) return false;
    // On the heap: the 512 B settings buffer shouldn't sit on the caller's stack.
    report_ctx_t *r = calloc(1, sizeof *r);
    if (!r || !(r->bits = xEventGroupCreate())) { free(r); esp_transport_destroy(t); return false; }
    r->msg_id = r->sub_id = -1;
    const esp_mqtt_client_config_t cfg = {
        .broker.address = {
            .hostname = CONFIG_WS_MQTT_HOST,
            .port = CONFIG_WS_MQTT_PORT,
            .transport = MQTT_TRANSPORT_OVER_TCP,   // only names the scheme; the socket is ours
        },
        .credentials = {
            .client_id = CONFIG_WS_MQTT_USER,
            .username = CONFIG_WS_MQTT_USER,
            .authentication.password = CONFIG_WS_MQTT_PASSWORD,
        },
        .session.keepalive = 60,
        .buffer.size = 2048,                // wind live messages reach ~1.3 KB (0.7.9)
        .network = {
            .transport = t,                 // the client owns it from here (destroys it)
            .timeout_ms = 15000,            // several round trips over the mesh
            .disable_auto_reconnect = true,
        },
    };
    esp_mqtt_client_handle_t client = esp_mqtt_client_init(&cfg);
    if (!client) { esp_transport_destroy(t); vEventGroupDelete(r->bits); free(r); return false; }
    esp_mqtt_client_register_event(client, ESP_EVENT_ANY_ID, on_event, r);

    int64_t t0 = esp_timer_get_time();
    bool ok = false;
    esp_mqtt_client_start(client);
    EventBits_t b = xEventGroupWaitBits(r->bits, BIT_CONNECTED | BIT_FAILED, pdFALSE, pdFALSE, pdMS_TO_TICKS(30000));
    if (b & BIT_CONNECTED) {
        xEventGroupClearBits(r->bits, BIT_FAILED);
        r->msg_id = esp_mqtt_client_publish(client, CONFIG_WS_MQTT_TOPIC, json, 0, 1, 1);
        if (r->msg_id >= 0) {
            b = xEventGroupWaitBits(r->bits, BIT_PUBLISHED | BIT_FAILED, pdFALSE, pdFALSE, pdMS_TO_TICKS(20000));
            ok = b & BIT_PUBLISHED;
        }
        if (ok && s_extra_topic && s_extra_payload)
            esp_mqtt_client_publish(client, s_extra_topic, s_extra_payload, 0, 0, 1);
        // Settings from HA (M4c): subscribe, take the retained message.
        if (ok) {
            int64_t ts = esp_timer_get_time();
            r->sub_id = esp_mqtt_client_subscribe(client, CONFIG_WS_MQTT_CMD_TOPIC, 1);
            EventBits_t sb = r->sub_id >= 0
                ? xEventGroupWaitBits(r->bits, BIT_SUBSCRIBED | BIT_FAILED, pdFALSE, pdFALSE, pdMS_TO_TICKS(10000)) : 0;
            if (sb & BIT_SUBSCRIBED) {
                sb = xEventGroupWaitBits(r->bits, BIT_CMD | BIT_FAILED, pdFALSE, pdFALSE, pdMS_TO_TICKS(CMD_WAIT_MS));
                int ms = (int)((esp_timer_get_time() - ts) / 1000);
                if (sb & BIT_CMD) {
                    ESP_LOGI(TAG, "settings received (%d ms after subscribing)", ms);
                    settings_apply_json(r->cmd, r->cmd_len);
                } else {
                    ESP_LOGW(TAG, "no retained settings on %s within %d ms", CONFIG_WS_MQTT_CMD_TOPIC, ms);
                }
            } else {
                ESP_LOGW(TAG, "subscribe to %s failed", CONFIG_WS_MQTT_CMD_TOPIC);
            }
            // Live mode: keep the session, stream samples, take settings
            // changes as they come.
            if ((sb & BIT_SUBSCRIBED) && s_live_keep && s_live_sample && s_live_keep()) {
                ESP_LOGI(TAG, "live mode: streaming to %s", s_live_topic);
                xEventGroupClearBits(r->bits, BIT_CMD);
                static char buf[1800];   // wind live: up to 600 gaps in base64 plus a header
                int n = 0;
                while (s_live_keep()) {
                    const char *t = s_live_sample(buf, sizeof buf);
                    esp_mqtt_client_publish(client, t ? t : s_live_topic, buf, 0, 0, 0);
                    n++;
                    EventBits_t lb = xEventGroupWaitBits(r->bits, BIT_CMD | BIT_FAILED, pdTRUE, pdFALSE,
                                                         pdMS_TO_TICKS(s_live_period_ms));
                    if (lb & BIT_FAILED) { ESP_LOGW(TAG, "live mode: connection lost"); break; }
                    if (lb & BIT_CMD) settings_apply_json(r->cmd, r->cmd_len);
                }
                ESP_LOGI(TAG, "live mode: ended after %d samples", n);
            }
        }
        esp_mqtt_client_disconnect(client);
    }
    esp_mqtt_client_stop(client);
    esp_mqtt_client_destroy(client);
    vEventGroupDelete(r->bits);
    free(r);
    int ms = (int)((esp_timer_get_time() - t0) / 1000);
    if (ok) ESP_LOGI(TAG, "report published to %s (%d ms)", CONFIG_WS_MQTT_TOPIC, ms);
    else ESP_LOGW(TAG, "report NOT delivered (%s, %d ms)", (b & BIT_CONNECTED) ? "no PUBACK" : "no connection", ms);
    return ok;
}
