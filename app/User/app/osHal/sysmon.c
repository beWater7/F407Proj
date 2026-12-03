/***************************************************************
 * @file    : sysmon.c
 * @brief   : CPU / 内存阈值监控，异常时落一条 EXCEPTION 日志。
 *
 *   - CPU > 95% 连续 3 次采样（约 15s）触发，< 90% 解除；
 *   - 内存 > 90% 连续 3 次采样触发，< 85% 解除；
 *   - 触发期间最多每 60s 记一条；
 *   - malloc 失败由 os_hooks.c 累计，这里统一落盘。
 ***************************************************************/
#include "sysmon.h"

#include "FreeRTOS.h"
#include "os_task.h"
#include "os_mutex.h"   /* sys_jiffies / os_sleep_ms / portTICK_PERIOD_MS */
#include "os_log.h"
#include "log.h"

extern volatile uint32_t g_malloc_fail_cnt;

#define SYSMON_PERIOD_MS    5000u
#define SYSMON_HOLD_CNT     3u
#define SYSMON_LOG_GAP_MS   60000u

static void sysmon_task(void *arg)
{
    uint8_t cpu_hi = 0;
    uint8_t mem_hi = 0;
    uint32_t last_cpu_log = 0;
    uint32_t last_mem_log = 0;

    (void)arg;

    for (;;) {
        uint32_t now = (uint32_t)sys_jiffies() * (uint32_t)portTICK_PERIOD_MS;
        uint8_t cpu = os_cpu_usage();
        uint8_t mem = os_heap_usage_percent();

        if (cpu > 95u) {
            if (cpu_hi < 255u) {
                cpu_hi++;
            }
        } else if (cpu < 90u) {
            cpu_hi = 0;
        }
        if (cpu_hi >= SYSMON_HOLD_CNT &&
            (uint32_t)(now - last_cpu_log) >= SYSMON_LOG_GAP_MS) {
            log_event(LOG_TYPE_EXC, LOG_MOD_SYS, "cpu high %u%%", (unsigned)cpu);
            last_cpu_log = now;
        }

        if (mem > 90u) {
            if (mem_hi < 255u) {
                mem_hi++;
            }
        } else if (mem < 85u) {
            mem_hi = 0;
        }
        if (mem_hi >= SYSMON_HOLD_CNT &&
            (uint32_t)(now - last_mem_log) >= SYSMON_LOG_GAP_MS) {
            log_event(LOG_TYPE_EXC, LOG_MOD_SYS, "heap high %u%%", (unsigned)mem);
            last_mem_log = now;
        }

        if (g_malloc_fail_cnt != 0u) {
            uint32_t n = g_malloc_fail_cnt;
            g_malloc_fail_cnt = 0u;
            log_event(LOG_TYPE_EXC, LOG_MOD_SYS, "malloc failed x%lu",
                      (unsigned long)n);
        }

        os_sleep_ms(SYSMON_PERIOD_MS);
    }
}

void sysmon_start(void)
{
    os_task_spawn("sysmon", sysmon_task, NULL, 512, 1);
}
