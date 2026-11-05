/***************************************************************
 * @file    :  log.c
 * @brief   :  把日志写进 SPI 的 log 分区，并给网页导出整段文本。
 *
 * 分区管理头不参与。每条日志只编程 128 字节；头扇区写满才擦一次。
 * 这样不会把 flash_manage 的 4KB 管理头跟着每条日志一起磨掉。
 ***************************************************************/
#include "log.h"

#include "flash_manage.h"
#include "os_debug.h"
#include "os_mutex.h"
#include "sntp_api.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define LOG_DATA_OFF   SECTOR_SIZE

static LOG_ENTRY_HDR_T g_hdr;
static uint32_t        g_hdr_off;
static os_mutex_t      g_log_lock;
static uint8_t         g_ready;
static uint8_t         g_ok;

static void wait_log_ready(void)
{
    while (!g_ready) {
        os_sleep_ms(20);
    }
}

static int log_read(uint32_t offset, void *buf, uint32_t len)
{
    return spi_part_read(PART_LOG, offset, (uint8_t *)buf, len);
}

static int log_prog(uint32_t offset, const void *buf, uint32_t len)
{
    return spi_part_program(PART_LOG, offset, (const uint8_t *)buf, len);
}

static int log_erase(uint32_t offset)
{
    return spi_part_erase(PART_LOG, offset, SECTOR_SIZE);
}

/* 头扇区里找最后一条有效头。下一条写在它后面；槽位用尽则下次先擦扇区。 */
static int log_load_hdr(void)
{
    LOG_ENTRY_HDR_T slot;
    uint32_t i;
    int last = -1;

    for (i = 0; i < LOG_HEADER_CNT; i++) {
        if (log_read(i * sizeof(slot), &slot, sizeof(slot)) < 0) {
            return -1;
        }
        if (slot.dwMagic == 0xFFFFFFFFu) {
            break;
        }
        if (slot.dwMagic != LOG_MODULE_MAIC) {
            return -1;
        }
        last = (int)i;
    }
    if (last < 0) {
        return -1;
    }

    if (log_read((uint32_t)last * sizeof(slot), &g_hdr, sizeof(g_hdr)) < 0) {
        return -1;
    }
    if (g_hdr.byCurSector >= LOG_SECTOR_COUNT) {
        g_hdr.byCurSector = 0;
    }
    if (g_hdr.byCurIndex >= LOG_CNT_PER_SECTOR) {
        g_hdr.byCurIndex = 0;
    }
    g_hdr_off = ((uint32_t)last + 1u) * sizeof(slot);
    return 0;
}

static int log_store_hdr(void)
{
    if (g_hdr_off + sizeof(g_hdr) > LOG_HEADER_CNT * sizeof(g_hdr)) {
        if (log_erase(0) != 0) {
            return -1;
        }
        g_hdr_off = 0;
    }
    g_hdr.dwMagic = LOG_MODULE_MAIC;
    if (log_prog(g_hdr_off, &g_hdr, sizeof(g_hdr)) != 0) {
        return -1;
    }
    g_hdr_off += sizeof(g_hdr);
    return 0;
}

/* 擦掉头扇区和 8 个数据扇区，再写下第一条头。 */
static int log_format(void)
{
    uint32_t s;

    memset(&g_hdr, 0, sizeof(g_hdr));
    g_hdr.dwMagic = LOG_MODULE_MAIC;
    g_hdr_off = 0;
    for (s = 0; s < 1u + LOG_SECTOR_COUNT; s++) {
        if (log_erase(s * SECTOR_SIZE) != 0) {
            return -1;
        }
    }
    return log_store_hdr();
}

void log_init(void)
{
    if (g_log_lock == NULL) {
        os_mutex_init(g_log_lock);
    }
    if (log_load_hdr() != 0) {
        if (log_format() != 0) {
            g_ready = 1;
            os_printf(KERN_ERROR "log format failed\r\n");
            return;
        }
        os_printf(KERN_WARN "log: formatted %u records x %u bytes\r\n",
                  (unsigned)LOG_MAX_CNT, (unsigned)LOG_UNIT_LEN);
    }
    g_ok = 1;
    g_ready = 1;
    os_printf(KERN_WARN "log ready sector=%u index=%u cnt=%lu\r\n",
              (unsigned)g_hdr.byCurSector, (unsigned)g_hdr.byCurIndex,
              (unsigned long)g_hdr.dwLogCnt);
}

void log_reset(void)
{
    wait_log_ready();
    if (!g_ok) {
        return;
    }
    os_mutex_lock(g_log_lock, OS_WAIT_FOREVER);
    if (log_format() != 0) {
        os_mutex_unlock(g_log_lock);
        os_printf(KERN_ERROR "log reset failed\r\n");
        return;
    }
    os_mutex_unlock(g_log_lock);
}

int writeLog(const char *format, ...)
{
    LOG_ENTRY_T entry;
    va_list args;
    uint32_t addr;

    if (format == NULL) {
        return -1;
    }
    wait_log_ready();
    if (!g_ok) {
        return -1;
    }

    memset(&entry, 0, sizeof(entry));
    print_timestamp(entry.byPrefix);
    va_start(args, format);
    vsnprintf(entry.info, sizeof(entry.info), format, args);
    va_end(args);

    os_mutex_lock(g_log_lock, OS_WAIT_FOREVER);

    /* 环绕后，下一条要覆盖的扇区先擦成 0xFF，才能再编程 */
    if (g_hdr.byCurIndex == 0 && g_hdr.dwLogCnt >= LOG_MAX_CNT) {
        if (log_erase(LOG_DATA_OFF + (uint32_t)g_hdr.byCurSector * SECTOR_SIZE) != 0) {
            os_mutex_unlock(g_log_lock);
            return -1;
        }
    }

    addr = LOG_DATA_OFF
         + (uint32_t)g_hdr.byCurSector * SECTOR_SIZE
         + (uint32_t)g_hdr.byCurIndex * LOG_UNIT_LEN;
    if (log_prog(addr, &entry, LOG_UNIT_LEN) != 0) {
        os_mutex_unlock(g_log_lock);
        return -1;
    }

    g_hdr.byCurIndex++;
    g_hdr.dwLogCnt++;
    g_hdr.dwLogSize = g_hdr.dwLogCnt * LOG_UNIT_LEN;
    if (g_hdr.byCurIndex >= LOG_CNT_PER_SECTOR) {
        g_hdr.byCurIndex = 0;
        g_hdr.byCurSector = (uint8_t)((g_hdr.byCurSector + 1u) % LOG_SECTOR_COUNT);
    }
    if (log_store_hdr() != 0) {
        os_mutex_unlock(g_log_lock);
        return -1;
    }

    os_mutex_unlock(g_log_lock);
    return 0;
}

int readLogAll(char *outBuf, uint32_t bufSize)
{
    LOG_ENTRY_HDR_T hdr;
    uint8_t logBuf[LOG_UNIT_LEN];
    uint32_t totalWritten = 0;
    uint32_t logsToRead;
    uint32_t startSector;
    uint32_t n;
    int wrapped;

    if (outBuf == NULL || bufSize == 0) {
        return 0;
    }
    wait_log_ready();

    os_mutex_lock(g_log_lock, OS_WAIT_FOREVER);
    hdr = g_hdr;
    os_mutex_unlock(g_log_lock);

    if (hdr.dwLogCnt == 0) {
        outBuf[0] = '\0';
        return 0;
    }

    wrapped = (hdr.dwLogCnt >= LOG_MAX_CNT);
    if (wrapped) {
        startSector = ((uint32_t)hdr.byCurSector + 1u) % LOG_SECTOR_COUNT;
        logsToRead = LOG_MAX_CNT;
    } else {
        startSector = 0;
        logsToRead = (uint32_t)hdr.byCurSector * LOG_CNT_PER_SECTOR + hdr.byCurIndex;
    }

    for (n = 0; n < logsToRead; n++) {
        uint32_t sector = (startSector + n / LOG_CNT_PER_SECTOR) % LOG_SECTOR_COUNT;
        uint32_t index = n % LOG_CNT_PER_SECTOR;
        uint32_t addr = LOG_DATA_OFF + sector * SECTOR_SIZE + index * LOG_UNIT_LEN;
        uint32_t valid_len = LOG_UNIT_LEN;
        uint32_t j;
        int blank = 1;

        if (log_read(addr, logBuf, LOG_UNIT_LEN) < 0) {
            break;
        }
        for (j = 0; j < LOG_UNIT_LEN; j++) {
            if (logBuf[j] != 0x00 && logBuf[j] != 0xFF) {
                blank = 0;
                break;
            }
        }
        if (blank) {
            continue;
        }
        while (valid_len > 0 && logBuf[valid_len - 1] == 0) {
            valid_len--;
        }
        if (totalWritten + valid_len + 2u >= bufSize) {
            break;
        }
        memcpy(outBuf + totalWritten, logBuf, valid_len);
        totalWritten += valid_len;
        outBuf[totalWritten++] = '\r';
        outBuf[totalWritten++] = '\n';
    }

    outBuf[totalWritten] = '\0';
    return (int)totalWritten;
}
