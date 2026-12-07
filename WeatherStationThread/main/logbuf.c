// See logbuf.h.
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "esp_log.h"
#include "logbuf.h"

static char s_buf[LOGBUF_SIZE];
static size_t s_head;        // next write position
static bool s_wrapped;
static vprintf_like_t s_prev;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

static int hook(const char *fmt, va_list ap)
{
    char line[192];
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(line, sizeof line, fmt, ap2);
    va_end(ap2);
    // OpenThread's info logging would fill the buffer within seconds and push
    // out the station's own boot lines: keep those out of the buffer (they
    // still go to the console).
    if (n > 0 && strstr(line, "OPENTHREAD") == NULL) {
        if (n >= (int)sizeof line) n = sizeof line - 1;
        portENTER_CRITICAL(&s_lock);
        for (int i = 0; i < n; i++) {
            char c = line[i];
            if (c == '\033') continue;          // drop colour escapes' ESC byte
            s_buf[s_head++] = c;
            if (s_head == LOGBUF_SIZE) { s_head = 0; s_wrapped = true; }
        }
        portEXIT_CRITICAL(&s_lock);
    }
    return s_prev ? s_prev(fmt, ap) : vprintf(fmt, ap);
}

void logbuf_init(void)
{
    s_prev = esp_log_set_vprintf(hook);
}

size_t logbuf_copy(char *dst, size_t len)
{
    if (!len) return 0;
    size_t n = 0;
    portENTER_CRITICAL(&s_lock);
    if (s_wrapped)
        for (size_t i = s_head; i < LOGBUF_SIZE && n + 1 < len; i++) dst[n++] = s_buf[i];
    for (size_t i = 0; i < s_head && n + 1 < len; i++) dst[n++] = s_buf[i];
    portEXIT_CRITICAL(&s_lock);
    dst[n] = 0;
    return n;
}
