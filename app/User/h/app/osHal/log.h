/***************************************************************
 * @file    :  log.h
 * @brief   :  SPI log 分区上的环形日志
 *
 * 数据区布局（分区管理头之后）：
 *   第 0 扇区：日志头的磨损副本，写满再擦
 *   后 8 个扇区：每条 128 字节，满了回到第 1 个数据扇区
 ***************************************************************/

#ifndef __LOG_H__
#define __LOG_H__

#include <stdint.h>
#include <stdarg.h>

#ifndef SECTOR_SIZE
#define SECTOR_SIZE             4096
#endif

#define  LOG_MODULE_MAIC        0x34211234u

#define  LOG_UNIT_LEN           128u
#define  LOG_PREFIX_LEN         21u  /* "2001-01-03 07:41:00  " */
#define  LOG_INFO_LEN           (LOG_UNIT_LEN - LOG_PREFIX_LEN)

#define  LOG_CNT_PER_SECTOR     (SECTOR_SIZE / LOG_UNIT_LEN) /* 32 */
#define  LOG_SECTOR_COUNT       8u
#define  LOG_MAX_CNT            (LOG_CNT_PER_SECTOR * LOG_SECTOR_COUNT)
#define  LOG_BUF_MAX_SIZE       (LOG_UNIT_LEN * LOG_MAX_CNT)
/* 导出文本每条还要加 \r\n */
#define  LOG_TEXT_MAX           (LOG_MAX_CNT * (LOG_UNIT_LEN + 2u) + 1u)

#define  LOG_HEADER_CNT         32u

typedef struct {
    char byPrefix[LOG_PREFIX_LEN];
    char info[LOG_INFO_LEN];
} LOG_ENTRY_T;

typedef struct log_entry_hdr {
    uint32_t dwMagic;
    uint8_t  byCurIndex;
    uint8_t  byCurSector;
    uint8_t  byRes[2];
    uint32_t dwLogCnt;
    uint32_t dwLogSize;
    uint32_t dwCrc;
} LOG_ENTRY_HDR_T;

void log_init(void);
void log_reset(void);
int  writeLog(const char *format, ...);
int  readLogAll(char *outBuf, uint32_t bufSize);

#endif /* __LOG_H__ */
