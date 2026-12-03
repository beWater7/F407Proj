/***************************************************************
 * @file    :  os_task.c
 * @brief   :  FreeRTOS 后端实现（仅此文件及 os_hooks.c 应直接 include FreeRTOS）
 ***************************************************************/
#include <string.h>
#include "os_task.h"
#include "hal_cpu.h"
#include "os_debug.h"
#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"

/* 任务创建时登记栈大小（FreeRTOS 的 TaskStatus_t 只给剩余水位，不给总大小）。
 * 所有任务（应用任务、lwIP 的 sys_thread_new）都经过 os_task_spawn，够用。 */
#define OS_TASK_STACK_REG_MAX   32

typedef struct {
    os_task_handle handle;
    uint16_t stack_words;
} os_task_stack_reg_t;

static os_task_stack_reg_t s_stack_reg[OS_TASK_STACK_REG_MAX];

static void os_task_stack_register(os_task_handle handle, uint16_t stack_words)
{
    int i;

    if (handle == NULL || stack_words == 0U) {
        return;
    }
    for (i = 0; i < OS_TASK_STACK_REG_MAX; i++) {
        if (s_stack_reg[i].handle == handle) {
            s_stack_reg[i].stack_words = stack_words;
            return;
        }
    }
    for (i = 0; i < OS_TASK_STACK_REG_MAX; i++) {
        if (s_stack_reg[i].handle == NULL) {
            s_stack_reg[i].handle = handle;
            s_stack_reg[i].stack_words = stack_words;
            return;
        }
    }
}

static uint16_t os_task_stack_words_for(TaskHandle_t handle, const char *name)
{
    int i;

    for (i = 0; i < OS_TASK_STACK_REG_MAX; i++) {
        if (s_stack_reg[i].handle == (os_task_handle)handle) {
            return s_stack_reg[i].stack_words;
        }
    }
    /* 内核自己创建的任务没有经过 os_task_spawn */
    if (name != NULL) {
        if (strcmp(name, "IDLE") == 0) {
            return (uint16_t)configMINIMAL_STACK_SIZE;
        }
        if (strcmp(name, "Tmr Svc") == 0) {
            return (uint16_t)configTIMER_TASK_STACK_DEPTH;
        }
    }
    return 0;
}

os_task_handle os_task_spawn(const char *name, os_task_fn_t fn, void *arg,
                             uint16_t stack_words, uint8_t prio)
{
    TaskHandle_t handle = NULL;
    if (xTaskCreate((TaskFunction_t)fn, name, stack_words, arg, prio, &handle) != pdPASS) {
        return NULL;
    }
    os_task_stack_register((os_task_handle)handle, stack_words);
    return (os_task_handle)handle;
}

void os_task_suspend(os_task_handle task)
{
    if (task) {
        vTaskSuspend((TaskHandle_t)task);
    }
}

void os_task_resume(os_task_handle task)
{
    if (task) {
        vTaskResume((TaskHandle_t)task);
    }
}

void os_task_delete(os_task_handle task)
{
    vTaskDelete((TaskHandle_t)task);
}

void os_task_exit(void)
{
    vTaskDelete(NULL);
}

os_task_handle os_task_self(void)
{
    return (os_task_handle)xTaskGetCurrentTaskHandle();
}

os_task_handle os_task_find_by_name(const char *name)
{
    return (os_task_handle)xTaskGetHandle(name);
}

const char *os_task_name(os_task_handle task)
{
    if (!task) {
        return "";
    }
    return pcTaskGetName((TaskHandle_t)task);
}

uint16_t os_task_stack_free(os_task_handle task)
{
    if (!task) {
        return 0;
    }
    return (uint16_t)uxTaskGetStackHighWaterMark((TaskHandle_t)task);
}

int os_task_runtime_stats(char *buf, size_t len)
{
    if (!buf || len == 0) {
        return -1;
    }
    vTaskGetRunTimeStats(buf);
    return 0;
}

uint8_t os_cpu_usage(void)
{
    TaskStatus_t *task_status;
    UBaseType_t num_tasks;
    configRUN_TIME_COUNTER_TYPE total_run_time = 0;
    uint32_t idle_run_time = 0;
    TaskHandle_t idle_handle;
    static configRUN_TIME_COUNTER_TYPE s_prev_total = 0;
    static uint32_t s_prev_idle = 0;
    static TickType_t s_last_ms = 0;
    static uint8_t s_last_pct = 0;
    static uint8_t s_armed = 0;   /* 已取过首帧基准 */
    static uint8_t s_warned = 0;  /* 时间基停摆只告警一次 */
    uint32_t d_total;
    uint32_t d_idle;
    uint32_t idle_pct;
    uint8_t cur_pct;

    num_tasks = uxTaskGetNumberOfTasks();
    if (num_tasks == 0) {
        return 0;
    }

    task_status = pvPortMalloc(num_tasks * sizeof(TaskStatus_t));
    if (task_status == NULL) {
        return s_last_pct;   /* 尽力而为：分配失败返回上次值 */
    }

    /* 采样窗口下限 200ms：调用比这更密(web 高频轮询)时直接复用上次结果，
     * 否则差分窗口太短，占用率会被周期性算成 0 或满格。 */
    {
        TickType_t now = xTaskGetTickCount();

        if (s_armed && (TickType_t)(now - s_last_ms) < pdMS_TO_TICKS(200U)) {
            vPortFree(task_status);
            return s_last_pct;
        }
        s_last_ms = now;
    }

    num_tasks = uxTaskGetSystemState(task_status, num_tasks, &total_run_time);
    idle_handle = xTaskGetIdleTaskHandle();
    for (UBaseType_t i = 0; i < num_tasks; i++) {
        if (idle_handle != NULL) {
            if (task_status[i].xHandle == idle_handle) {
                idle_run_time = (uint32_t)task_status[i].ulRunTimeCounter;
                break;
            }
        } else if (task_status[i].pcTaskName != NULL &&
                   task_status[i].pcTaskName[0] == 'I' &&
                   task_status[i].pcTaskName[1] == 'D') {
            idle_run_time = (uint32_t)task_status[i].ulRunTimeCounter;
            break;
        }
    }
    vPortFree(task_status);

    if (!s_armed) {
        /* 首帧只做基准，无窗口可算 */
        s_prev_total = total_run_time;
        s_prev_idle = idle_run_time;
        s_last_pct = 0;
        s_armed = 1;
        if (total_run_time == 0 && !s_warned) {
            s_warned = 1;
            os_debug("cpu stats: total=0 — run-time timer not running!\r\n");
        }
        return 0;
    }

    /* 差分：两次采样间的总时间与 idle 增量（无符号减法自动抗回绕） */
    d_total = (uint32_t)(total_run_time - s_prev_total);
    d_idle = idle_run_time - s_prev_idle;
    s_prev_total = total_run_time;
    s_prev_idle = idle_run_time;

    if (d_total == 0) {
        /* 时间基停摆：无新增刻度，读不出占用。首次打印一次便于定位
         * （历史教训：USB host 曾重配并停掉共享的 TIM2）。 */
        if (!s_warned) {
            s_warned = 1;
            os_debug("cpu stats: timer stalled (total=%lu idle=%lu)\r\n",
                     (unsigned long)total_run_time, (unsigned long)idle_run_time);
        }
        return s_last_pct;
    }

    idle_pct = d_idle * 100U / d_total;
    if (idle_pct > 100U) {
        idle_pct = 100U;
    }
    cur_pct = (uint8_t)(100U - idle_pct);
    s_last_pct = cur_pct;
    return cur_pct;
}

/* ------------------------------------------------------------------ */
/* 网页“任务检测”：每个任务的 CPU 占用 + 栈使用率                      */
/* ------------------------------------------------------------------ */
#define OS_TASK_CPU_PREV_MAX    32

typedef struct {
    TaskHandle_t handle;
    configRUN_TIME_COUNTER_TYPE counter;
    char name[configMAX_TASK_NAME_LEN];
} os_task_cpu_prev_t;

int os_task_stats(os_task_stat_t *out, int max)
{
    TaskStatus_t *status;
    UBaseType_t num_tasks;
    UBaseType_t i;
    configRUN_TIME_COUNTER_TYPE total = 0;
    static os_task_cpu_prev_t s_prev[OS_TASK_CPU_PREV_MAX];
    static configRUN_TIME_COUNTER_TYPE s_prev_total;
    static uint8_t s_armed;
    uint32_t d_total;
    int out_n = 0;

    if (out == NULL || max <= 0) {
        return 0;
    }

    num_tasks = uxTaskGetNumberOfTasks();
    if (num_tasks == 0U) {
        return 0;
    }

    /* uxArraySize 必须 >= 当前任务数，否则直接返回 0 */
    status = (TaskStatus_t *)pvPortMalloc((size_t)num_tasks * sizeof(TaskStatus_t));
    if (status == NULL) {
        return 0;
    }

    num_tasks = uxTaskGetSystemState(status, num_tasks, &total);

    /* 无符号减法：时间基 119 小时回绕也不会算错 */
    d_total = (uint32_t)(total - s_prev_total);

    for (i = 0; i < num_tasks && out_n < max; i++) {
        TaskStatus_t *ts = &status[i];
        os_task_stat_t *st = &out[out_n];
        uint32_t task_cnt = (uint32_t)ts->ulRunTimeCounter;
        uint32_t pct = 0;
        uint16_t stack_words;
        int slot = -1;
        int have_prev = 0;
        int p;

        memset(st, 0, sizeof(*st));
        if (ts->pcTaskName != NULL) {
            strncpy(st->name, ts->pcTaskName, sizeof(st->name) - 1U);
        }
        st->prio = (uint8_t)ts->uxCurrentPriority;

        /* 找上次采样：handle 相同且名字相同才算同一个任务（防止句柄复用） */
        for (p = 0; p < OS_TASK_CPU_PREV_MAX; p++) {
            if (s_prev[p].handle == ts->xHandle) {
                slot = p;
                break;
            }
        }
        if (slot >= 0 &&
            strncmp(s_prev[slot].name, st->name, configMAX_TASK_NAME_LEN) == 0) {
            have_prev = 1;
        }

        if (have_prev && s_armed && d_total > 0U) {
            /* 本窗口增量 */
            uint32_t d_task = task_cnt - (uint32_t)s_prev[slot].counter;
            pct = (uint32_t)(((uint64_t)d_task * 100U) / (uint64_t)d_total);
        } else if ((uint32_t)total > 0U) {
            /* 首次调用 / 新任务 / 窗口内无新增刻度：用开机累计平均 */
            pct = (uint32_t)(((uint64_t)task_cnt * 100U) / (uint64_t)(uint32_t)total);
        }
        if (pct > 100U) {
            pct = 100U;
        }
        st->cpu_pct = (uint8_t)pct;

        if (slot < 0) {
            for (p = 0; p < OS_TASK_CPU_PREV_MAX; p++) {
                if (s_prev[p].handle == NULL) {
                    slot = p;
                    break;
                }
            }
        }
        if (slot < 0) {
            slot = 0;   /* 表满：覆盖第一项，最坏只影响这一次采样 */
        }
        s_prev[slot].handle = ts->xHandle;
        s_prev[slot].counter = ts->ulRunTimeCounter;
        strncpy(s_prev[slot].name, st->name, configMAX_TASK_NAME_LEN - 1U);
        s_prev[slot].name[configMAX_TASK_NAME_LEN - 1U] = '\0';

        /* 栈：usStackHighWaterMark 是历史最小剩余，单位是字 */
        stack_words = os_task_stack_words_for(ts->xHandle, st->name);
        if (stack_words > 0U) {
            uint32_t hw = (uint32_t)ts->usStackHighWaterMark;
            uint32_t used;

            if (hw > stack_words) {
                hw = stack_words;
            }
            used = (uint32_t)stack_words - hw;
            st->stack_size = (uint16_t)(stack_words * (uint16_t)sizeof(StackType_t));
            st->stack_used = (uint16_t)(used * (uint32_t)sizeof(StackType_t));
            st->stack_pct = (uint8_t)((used * 100U) / stack_words);
        }

        out_n++;
    }

    vPortFree(status);

    s_prev_total = total;
    s_armed = 1;
    return out_n;
}

os_queue_t os_queue_create(uint32_t length, uint32_t item_size)
{
    return (os_queue_t)xQueueCreate((UBaseType_t)length, (UBaseType_t)item_size);
}

os_status_t os_queue_send(os_queue_t queue, const void *item, uint32_t timeout_ms)
{
    TickType_t ticks = (timeout_ms == 0U) ? 0U : pdMS_TO_TICKS(timeout_ms);
    if (xQueueSend((QueueHandle_t)queue, item, ticks) == pdTRUE) {
        return OS_OK;
    }
    return OS_ERR;
}

os_status_t os_queue_recv(os_queue_t queue, void *item, uint32_t timeout_ms)
{
    TickType_t ticks = (timeout_ms == 0U) ? 0U : pdMS_TO_TICKS(timeout_ms);
    if (xQueueReceive((QueueHandle_t)queue, item, ticks) == pdTRUE) {
        return OS_OK;
    }
    return OS_TIMEOUT;
}

size_t os_heap_free(void)
{
    return (size_t)xPortGetFreeHeapSize();
}

size_t os_heap_largest(void)
{
    HeapStats_t stats;
    size_t largest;

    vPortGetHeapStats(&stats);
    largest = stats.xSizeOfLargestFreeBlockInBytes;
    /* 块头占在这块里面，调用方拿到的是能交给 os_malloc 的长度 */
    if (largest > 32U) {
        return largest - 32U;
    }
    return 0;
}

size_t os_heap_min_free(void)
{
    return (size_t)xPortGetMinimumEverFreeHeapSize();
}

uint8_t os_heap_usage_percent(void)
{
    size_t free_heap = os_heap_free();
    free_heap *= 100U;
    return (uint8_t)(100U - (free_heap / (size_t)configTOTAL_HEAP_SIZE));
}

void *os_mem_alloc(size_t size)
{
    return pvPortMalloc(size);
}

void os_mem_free(void *ptr)
{
    if (ptr) {
        vPortFree(ptr);
    }
}

void os_scheduler_start(void)
{
    vTaskStartScheduler();
}

int os_scheduler_running(void)
{
    return xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED;
}

void os_reboot_delay_sec(uint32_t sec)
{
    if (sec == 0U) {
        sec = 1U;
    }
    vTaskDelay(pdMS_TO_TICKS(sec * 1000U));
    hal_cpu_reset();
}
