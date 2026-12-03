#ifndef PWR_POLICY_H
#define PWR_POLICY_H

#include <stdint.h>

/* 谁还要全速跑，谁就占一个名额。名额不是 0，空闲任务不许睡。 */
typedef enum {
    PWR_CLIENT_WORK = 0,
    PWR_CLIENT_NUM
} pwr_client_t;

void pwr_policy_init(void);

void pwr_hold(pwr_client_t who);
void pwr_release(pwr_client_t who);
int pwr_is_held(pwr_client_t who);
uint32_t pwr_hold_total(void);

void pwr_sleep_set(int enable);
int pwr_sleep_enabled(void);
uint32_t pwr_sleep_count(void);

/* 空闲任务里调用：没人占用且允许浅睡时，内核停到下一个中断。 */
void pwr_idle(void);

/*
 * 停主时钟，直到 KEY1（PA0）按下。
 * 有人占用时拒绝进入。RTC 大约每 2 秒叫醒一次，只为了喂看门狗，然后继续停。
 * 返回 0 表示已经回来；-1 表示因为还有占用而没进。
 */
int pwr_enter_stop(void);
uint32_t pwr_stop_wakes(void);

#endif
