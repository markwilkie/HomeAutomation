// M4a transport reachability test (build.ps1 -Reach). Joins WilkieMatterNet,
// then from the mesh tries each address in CONFIG_WS_REACH_ADDRS with raw lwIP
// sockets only -- inet_pton into a sockaddr_in6, never getaddrinfo or esp-tls,
// because MiniSplit's direct MQTT died in the name-lookup step (PLAN.md M4a):
//   MQTT  TCP connect to 1883 + a hand-built MQTT 3.1.1 CONNECT. Any CONNACK,
//         even "not authorized" (no credentials are sent), proves the path.
//   UDP   one datagram to CONFIG_WS_REACH_UDP_PORT, waits for any reply
//         (run a responder on wyse for the test).
//   HTTP  GET / on CONFIG_WS_REACH_HTTP_PORT (the dashboard's server, where
//         OTA images would be served from).
// Repeats every 60 s. Results go to the console; record them in PLAN.md.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "sdkconfig.h"
#include "status_led.h"
#include "thread_net.h"
#include "reach_test.h"

static const char *TAG = "reach";

static bool parse_addr(const char *s, struct sockaddr_in6 *sa, uint16_t port)
{
    memset(sa, 0, sizeof *sa);
    sa->sin6_family = AF_INET6;
    sa->sin6_port = htons(port);
    return inet_pton(AF_INET6, s, &sa->sin6_addr) == 1;
}

static void set_timeouts(int fd, int ms)
{
    struct timeval tv = { .tv_sec = ms / 1000, .tv_usec = (ms % 1000) * 1000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
}

// Non-blocking connect with a timeout. Returns the socket or -1 (and logs why).
static int tcp_connect(const char *addr, uint16_t port, int timeout_ms)
{
    struct sockaddr_in6 sa;
    if (!parse_addr(addr, &sa, port)) { ESP_LOGE(TAG, "  bad address %s", addr); return -1; }
    int fd = socket(AF_INET6, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) { ESP_LOGE(TAG, "  socket: errno %d", errno); return -1; }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    int r = connect(fd, (struct sockaddr *)&sa, sizeof sa);
    if (r < 0 && errno != EINPROGRESS) {
        ESP_LOGW(TAG, "  connect failed at once: errno %d", errno);
        close(fd); return -1;
    }
    fd_set w; FD_ZERO(&w); FD_SET(fd, &w);
    struct timeval tv = { .tv_sec = timeout_ms / 1000, .tv_usec = (timeout_ms % 1000) * 1000 };
    r = select(fd + 1, NULL, &w, NULL, &tv);
    if (r <= 0) { ESP_LOGW(TAG, "  connect timed out after %d ms", timeout_ms); close(fd); return -1; }
    int err = 0; socklen_t len = sizeof err;
    getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len);
    if (err) { ESP_LOGW(TAG, "  connect refused/failed: errno %d", err); close(fd); return -1; }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) & ~O_NONBLOCK);
    set_timeouts(fd, 10000);
    return fd;
}

static bool test_mqtt(const char *addr)
{
    int fd = tcp_connect(addr, 1883, 15000);
    if (fd < 0) return false;
    ESP_LOGI(TAG, "  TCP 1883 connected; sending MQTT CONNECT (no credentials)");
    static const uint8_t pkt[] = {
        0x10, 20,                                  // CONNECT, remaining length
        0, 4, 'M', 'Q', 'T', 'T', 4, 0x02, 0, 60,  // MQTT 3.1.1, clean session, keepalive 60 s
        0, 8, 'w', 's', '-', 'r', 'e', 'a', 'c', 'h',
    };
    bool ok = false;
    if (send(fd, pkt, sizeof pkt, 0) != sizeof pkt) {
        ESP_LOGW(TAG, "  send failed: errno %d", errno);
    } else {
        uint8_t r[4] = { 0 };
        int n = recv(fd, r, sizeof r, MSG_WAITALL);
        if (n == 4 && r[0] == 0x20) {
            static const char *rc[] = { "accepted", "bad protocol", "id rejected", "server unavailable",
                                        "bad user/password", "not authorized" };
            ESP_LOGI(TAG, "  CONNACK return code %d (%s): MQTT over this path WORKS", r[3], r[3] < 6 ? rc[r[3]] : "?");
            ok = true;
        } else {
            ESP_LOGW(TAG, "  no CONNACK (recv %d, errno %d)", n, errno);
        }
    }
    close(fd);
    return ok;
}

static bool test_udp(const char *addr)
{
    struct sockaddr_in6 sa;
    if (!parse_addr(addr, &sa, CONFIG_WS_REACH_UDP_PORT)) return false;
    int fd = socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) return false;
    set_timeouts(fd, 5000);
    char msg[48];
    int n = snprintf(msg, sizeof msg, "ws-reach to %s", addr);
    bool ok = false;
    if (sendto(fd, msg, n, 0, (struct sockaddr *)&sa, sizeof sa) != n) {
        ESP_LOGW(TAG, "  UDP send failed: errno %d", errno);
    } else {
        char buf[64]; struct sockaddr_in6 from; socklen_t fl = sizeof from;
        int r = recvfrom(fd, buf, sizeof buf - 1, 0, (struct sockaddr *)&from, &fl);
        if (r > 0) { buf[r] = 0; ESP_LOGI(TAG, "  UDP %d sent, reply \"%s\": UDP WORKS", CONFIG_WS_REACH_UDP_PORT, buf); ok = true; }
        else ESP_LOGW(TAG, "  UDP %d sent, no reply in 5 s (is the responder running on wyse?)", CONFIG_WS_REACH_UDP_PORT);
    }
    close(fd);
    return ok;
}

static bool test_http(const char *addr)
{
    int fd = tcp_connect(addr, CONFIG_WS_REACH_HTTP_PORT, 15000);
    if (fd < 0) return false;
    static const char req[] = "GET / HTTP/1.0\r\nHost: wyse\r\nConnection: close\r\n\r\n";
    bool ok = false;
    if (send(fd, req, sizeof req - 1, 0) == sizeof req - 1) {
        char buf[64] = { 0 };
        int n = recv(fd, buf, sizeof buf - 1, 0);
        if (n > 0) {
            buf[n] = 0;
            char *eol = strpbrk(buf, "\r\n"); if (eol) *eol = 0;
            ESP_LOGI(TAG, "  HTTP %d: \"%s\": HTTP (OTA download path) WORKS", CONFIG_WS_REACH_HTTP_PORT, buf);
            ok = true;
        } else {
            ESP_LOGW(TAG, "  HTTP %d connected but no reply (errno %d)", CONFIG_WS_REACH_HTTP_PORT, errno);
        }
    }
    close(fd);
    return ok;
}

void reach_probe_all(void)
{
    thread_net_log_status();
    char list[sizeof CONFIG_WS_REACH_ADDRS];
    strcpy(list, CONFIG_WS_REACH_ADDRS);
    int i = 0;
    for (char *save, *a = strtok_r(list, ",", &save); a; a = strtok_r(NULL, ",", &save), i++) {
        while (*a == ' ') a++;
        ESP_LOGI(TAG, "target %d: %s", i + 1, a);
        bool m = test_mqtt(a), u = test_udp(a), h = test_http(a);
        ESP_LOGI(TAG, "RESULT target %d %s: MQTT %s, UDP %s, HTTP %s", i + 1, a,
                 m ? "ok" : "FAIL", u ? "ok" : "FAIL", h ? "ok" : "FAIL");
    }
}

void reach_test_run(void)
{
    ESP_LOGI(TAG, "M4a reachability test");
    thread_net_start(false, 0);
    status_led_set(true);
    while (!thread_net_wait_attached(30000)) {
        ESP_LOGW(TAG, "not attached to Thread after 30 s, still trying");
    }
    status_led_set(false);
    ESP_LOGI(TAG, "attached");
    vTaskDelay(pdMS_TO_TICKS(5000));     // let SLAAC (OMR address) and routes settle
    for (int round = 1;; round++) {
        ESP_LOGI(TAG, "round %d", round);
        reach_probe_all();
        for (int s = 0; s < 60; s++) {   // LED blink = alive between rounds
            status_led_set(s % 2 == 0 && s < 2);
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }
}
