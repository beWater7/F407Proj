#include "web_term.h"

#include <string.h>

#include "malloc.h"
#include "os_mutex.h"
#include "os_task.h"
#include "shell.h"
#include "upgrade.h"

/* 4KB 放外部 PSRAM。.exram 是 NOLOAD，启动代码不清零，init 里自己擦。 */
#define WEBTERM_RING 4096U
#define WEBTERM_IN   256U

static __EXRAM unsigned char s_ring[WEBTERM_RING];
static uint32_t s_w;
static unsigned char s_in[WEBTERM_IN];
static uint16_t s_in_r;
static uint16_t s_in_w;
static uint16_t s_in_n;
static os_mutex_t s_lock;
static os_mutex_t s_shell_lock;
static os_sem_t s_sem;
static volatile int s_ready;

void webterm_capture(const void *data, unsigned len)
{
    const unsigned char *p = (const unsigned char *)data;
    unsigned i;

    if (!s_ready || p == NULL || len == 0) {
        return;
    }
    if (!os_scheduler_running() || os_in_isr()) {
        return;
    }

    os_mutex_lock(s_lock);
    for (i = 0; i < len; i++) {
        s_ring[s_w & (WEBTERM_RING - 1U)] = p[i];
        s_w++;
    }
    os_mutex_unlock(s_lock);
}

unsigned webterm_copy(uint32_t *cursor, unsigned char *dst, unsigned cap, int *skipped)
{
    uint32_t oldest;
    uint32_t end;
    uint32_t cur;
    unsigned n;
    unsigned i;

    if (skipped) {
        *skipped = 0;
    }
    if (!s_ready || cursor == NULL || dst == NULL || cap == 0) {
        return 0;
    }

    os_mutex_lock(s_lock);
    end = s_w;
    oldest = (end > WEBTERM_RING) ? (end - WEBTERM_RING) : 0;
    cur = *cursor;
    if (cur > end) {
        cur = end;
    }
    if (cur < oldest) {
        cur = oldest;
        if (skipped) {
            *skipped = 1;
        }
    }
    n = (unsigned)(end - cur);
    if (n > cap) {
        n = cap;
    }
    for (i = 0; i < n; i++) {
        dst[i] = s_ring[(cur + i) & (WEBTERM_RING - 1U)];
    }
    *cursor = cur + n;
    os_mutex_unlock(s_lock);
    return n;
}

int webterm_type(const char *data, unsigned len)
{
    unsigned i;

    if (!s_ready || data == NULL || len == 0) {
        return -1;
    }
    if (len > 64U) {
        len = 64U;
    }

    os_mutex_lock(s_lock);
    if ((unsigned)s_in_n + len > WEBTERM_IN) {
        os_mutex_unlock(s_lock);
        return -1;
    }
    for (i = 0; i < len; i++) {
        s_in[s_in_w] = (unsigned char)data[i];
        s_in_w = (uint16_t)((s_in_w + 1U) % WEBTERM_IN);
    }
    s_in_n = (uint16_t)(s_in_n + len);
    os_mutex_unlock(s_lock);
    os_sem_give(s_sem);
    return 0;
}

void webterm_shell_enter(void)
{
    if (!s_shell_lock || !os_scheduler_running() || os_in_isr()) {
        return;
    }
    os_mutex_lock(s_shell_lock);
}

void webterm_shell_leave(void)
{
    if (!s_shell_lock || !os_scheduler_running() || os_in_isr()) {
        return;
    }
    os_mutex_unlock(s_shell_lock);
}

static void webterm_task(void *arg)
{
    char buf[64];

    (void)arg;
    for (;;) {
        os_sem_take(s_sem, OS_WAIT_FOREVER);
        for (;;) {
            unsigned n = 0;

            os_mutex_lock(s_lock);
            while (n < sizeof(buf) && s_in_n) {
                buf[n++] = (char)s_in[s_in_r];
                s_in_r = (uint16_t)((s_in_r + 1U) % WEBTERM_IN);
                s_in_n--;
            }
            os_mutex_unlock(s_lock);
            if (n == 0) {
                break;
            }
            /* 锁只包住 shell_input。里面会打印，打印再抄进环形缓冲，不能反过来拿 s_lock。 */
            webterm_shell_enter();
            shell_input(&shellx, buf, (int)n);
            webterm_shell_leave();
        }
    }
}

void webterm_init(void)
{
    if (s_ready) {
        return;
    }
    memset(s_ring, 0, sizeof(s_ring));
    s_w = 0;
    s_in_r = 0;
    s_in_w = 0;
    s_in_n = 0;
    os_mutex_init(s_lock);
    os_mutex_init(s_shell_lock);
    os_sem_init(s_sem);
    s_ready = 1;
}

void webterm_start(void)
{
    os_task_handle h;

    webterm_init();
    h = os_task_spawn("webterm", webterm_task, NULL, 512, TASK_PRIORITY_NORMAL);
    if (h) {
        ota_register_background_task(h);
    }
}
