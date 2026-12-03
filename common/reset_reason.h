/***************************************************************
 * @file    : reset_reason.h
 * @author  : LDY
 * @version : 1.0
 * @date    : 2026-11-15
 * @brief   : 复位原因持久化（RTC 备份寄存器）
 *
 * RCC_CSR 里的复位标志是"粘滞"的：硬件在复位瞬间置位，之后只有
 *   ① 写 RMVF        ② 真正掉电(POR)
 * 会清除。谁先读谁拿到，谁先清谁让后面的人永远看不到。
 *
 * boot 是任何复位后跑的第一段代码，所以由它读一次、存一份到 RTC
 * 备份寄存器，loader / app 之后都能查到"上次是谁重启的"。
 *
 * 寄存器分配（DR0 已被 bsp_rtc.c 用作 RTC 初始化标记，不复用）：
 *   DR1  magic        DR2  本次 RCC_CSR
 *   DR3  上一次 RCC_CSR   DR4  启动计数
 *
 * ⚠ 能跨什么：
 *   - 跨复位（NRST / 看门狗 / 软复位 / BOR）：只要备份域有电就有效
 *   - 跨掉电：**要求 VBAT 独立供电**（纽扣电池/超级电容）。
 *     若原理图上 VBAT 直接接 VDD，VDD 掉电时备份域一起没电，
 *     记录同样丢失——那种情况要真正跨掉电只能写内部 Flash。
 *
 * @note 写 BKP 需要 PWR 时钟 + DBP 解锁；读不需要。
 *       写入采用"先失效 magic、再写数据、最后提交"的顺序，
 *       保证掉电打断时记录整体判无效，而不是读到半新半旧。
 * @copyright Copyright (c) [2026] [LDY/STM32F407]
 ***************************************************************/
#ifndef __RESET_REASON_H__
#define __RESET_REASON_H__

#include <stddef.h>
#include "stm32f4xx.h"

/* "RST1"：magic 变了就说明布局变了，旧记录自动作废 */
#define RESET_REC_MAGIC     0x52535431u

/* RCC_CSR 里 7 个复位标志的掩码（bit31..bit25，不含 bit24 RMVF） */
#define RESET_FLAG_MASK     0xFE000000u

typedef struct {
    uint32_t valid;       /* magic 匹配才有意义 */
    uint32_t last_csr;    /* 上一次复位的 RCC_CSR */
    uint32_t prev_csr;    /* 上上一次的 RCC_CSR */
    uint32_t boot_count;  /* 已记录的启动次数 */
} reset_record_t;

/* 读历史记录。只读，不需要 DBP 解锁，任何阶段都能调。 */
static inline void reset_record_read(reset_record_t *r)
{
    r->valid = 0u;
    r->last_csr = 0u;
    r->prev_csr = 0u;
    r->boot_count = 0u;

    if (RTC_ReadBackupRegister(RTC_BKP_DR1) != RESET_REC_MAGIC) {
        return;
    }
    r->last_csr   = RTC_ReadBackupRegister(RTC_BKP_DR2);
    r->prev_csr   = RTC_ReadBackupRegister(RTC_BKP_DR3);
    r->boot_count = RTC_ReadBackupRegister(RTC_BKP_DR4);
    r->valid = 1u;
}

/* 记录本次复位原因。必须在清 RCC_CSR 之前调用。 */
static inline void reset_record_write(uint32_t csr)
{
    reset_record_t old;
    uint32_t prev;

    RCC_APB1PeriphClockCmd(RCC_APB1Periph_PWR, ENABLE);
    PWR_BackupAccessCmd(ENABLE);          /* PWR_CR.DBP = 1 */

    reset_record_read(&old);
    prev = old.valid ? old.last_csr : 0u;

    /* 提交协议：magic 先清零 -> 写数据 -> 最后写 magic */
    RTC_WriteBackupRegister(RTC_BKP_DR1, 0u);
    RTC_WriteBackupRegister(RTC_BKP_DR3, prev);
    RTC_WriteBackupRegister(RTC_BKP_DR2, csr);
    RTC_WriteBackupRegister(RTC_BKP_DR4, old.valid ? (old.boot_count + 1u) : 1u);
    RTC_WriteBackupRegister(RTC_BKP_DR1, RESET_REC_MAGIC);
}

/* 把 RCC_CSR 解成可读字符串，如 "POR " / "IWDG " / "IWDG POR "
 * 手写拼接而不用 snprintf：boot 只有 16KB Flash，snprintf 会额外吃掉 ~1.6KB。 */
static inline void reset_reason_str(uint32_t csr, char *buf, size_t len)
{
    static const uint32_t bits[7] = {
        RCC_CSR_LPWRRSTF, RCC_CSR_WWDGRSTF, RCC_CSR_WDGRSTF, RCC_CSR_SFTRSTF,
        RCC_CSR_PORRSTF,  RCC_CSR_PADRSTF,  RCC_CSR_BORRSTF
    };
    static const char *const names[7] = {
        "LPWR ", "WWDG ", "IWDG ", "SW ", "POR ", "NRST ", "BOR "
    };
    size_t pos = 0u;
    int i;

    if ((buf == NULL) || (len < 2u)) {
        return;
    }
    if ((csr & RESET_FLAG_MASK) == 0u) {
        const char *p = "none";
        while ((*p != '\0') && ((pos + 1u) < len)) {
            buf[pos++] = *p++;
        }
        buf[pos] = '\0';
        return;
    }
    for (i = 0; i < 7; i++) {
        const char *p;
        if ((csr & bits[i]) == 0u) {
            continue;
        }
        for (p = names[i]; (*p != '\0') && ((pos + 1u) < len); p++) {
            buf[pos++] = *p;
        }
    }
    buf[pos] = '\0';
}

#endif /* __RESET_REASON_H__ */
