/***************************************************************
 * @file    :  os_task.h
 * @brief   :  任务 / 队列 / 堆 抽象（应用层只依赖本头文件，不直接 include FreeRTOS）
 ***************************************************************/
#ifndef __OS_TASK_H__
#define __OS_TASK_H__

#include "os_types.h"

typedef void (*os_task_fn_t)(void *arg);

typedef enum {
    OS_OK = 0,
    OS_ERR = 1,
    OS_TIMEOUT = 2,
} os_status_t;

/* 任务 */
os_task_handle os_task_spawn(const char *name, os_task_fn_t fn, void *arg,
                             uint16_t stack_words, uint8_t prio);
void os_task_suspend(os_task_handle task);
void os_task_resume(os_task_handle task);
void os_task_delete(os_task_handle task);
void os_task_exit(void);
os_task_handle os_task_self(void);
os_task_handle os_task_find_by_name(const char *name);
const char *os_task_name(os_task_handle task);
uint16_t os_task_stack_free(os_task_handle task);
int os_task_runtime_stats(char *buf, size_t len);
uint8_t os_cpu_usage(void);

/* 单个任务的运行状态（用于网页“任务检测”） */
typedef struct {
    char     name[17];      /* 任务名（configMAX_TASK_NAME_LEN=16） */
    uint8_t  cpu_pct;       /* 本窗口 CPU 占用 0-100 */
    uint16_t stack_used;    /* 栈已用字节数（历史最高水位） */
    uint16_t stack_size;    /* 栈总字节数，0 表示未知 */
    uint8_t  stack_pct;     /* 栈使用率 0-100 */
    uint8_t  prio;          /* 当前优先级 */
} os_task_stat_t;

/* 采集所有任务状态，返回写入 out 的条数（按内部顺序，未排序）。
 * 首次调用没有差分窗口，CPU 用开机累计平均值；之后用两次调用的增量。 */
int os_task_stats(os_task_stat_t *out, int max);

/* 队列 */
os_queue_t os_queue_create(uint32_t length, uint32_t item_size);
os_status_t os_queue_send(os_queue_t queue, const void *item, uint32_t timeout_ms);
os_status_t os_queue_recv(os_queue_t queue, void *item, uint32_t timeout_ms);

/* 堆 */
size_t os_heap_free(void);
size_t os_heap_min_free(void);
/* 当前能一次分到的最大块（字节）。总空闲够、最大块不够时，大块 malloc 仍会失败。 */
size_t os_heap_largest(void);
uint8_t os_heap_usage_percent(void);
void *os_mem_alloc(size_t size);
void os_mem_free(void *ptr);

/* 调度器（仅平台入口 main 使用） */
void os_scheduler_start(void);
int os_scheduler_running(void);

/* 延时后复位（OTA / 配置保存等） */
void os_reboot_delay_sec(uint32_t sec);

#endif /* __OS_TASK_H__ */
