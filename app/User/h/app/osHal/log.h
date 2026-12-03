/***************************************************************
 * @file    :  log.h
 * @brief   :  SPI log 分区上的环形日志（格式 v2）
 *
 * 数据区布局（分区管理头之后）：
 *   第 0 扇区：日志头的磨损副本，写满再擦
 *   后 8 个扇区：每条 128 字节，满了回到第 1 个数据扇区
 *
 * v2 记录：显式 type(EVENT/OP/EXC) + mod + seq + 时间戳 + 文本。
 * 旧格式（无 type）启动时自动格式化一次。
 ***************************************************************/

#ifndef __LOG_H__
#define __LOG_H__

#include <stdint.h>
#include <stdarg.h>

#ifndef SECTOR_SIZE
#define SECTOR_SIZE             4096
#endif

/* v2 magic：与旧 0x34211234 不同，读不到就重新格式化 */
#define  LOG_MODULE_MAIC        0x34211235u

#define  LOG_UNIT_LEN           128u
#define  LOG_PREFIX_LEN         21u  /* "2026-12-02 16:11:57  " */
/* v2 头部：type(1) + mod(1) + seq(2) = 4 字节 */
#define  LOG_META_LEN           4u
#define  LOG_INFO_LEN           (LOG_UNIT_LEN - LOG_META_LEN - LOG_PREFIX_LEN)

#define  LOG_CNT_PER_SECTOR     (SECTOR_SIZE / LOG_UNIT_LEN) /* 32 */
#define  LOG_SECTOR_COUNT       32u
#define  LOG_MAX_CNT            (LOG_CNT_PER_SECTOR * LOG_SECTOR_COUNT)
#define  LOG_BUF_MAX_SIZE       (LOG_UNIT_LEN * LOG_MAX_CNT)
/* 导出文本每条还要加 \r\n；v2 还多出 [TYPE][mod] 前缀 */
#define  LOG_TEXT_MAX           (LOG_MAX_CNT * (LOG_UNIT_LEN + 24u) + 1u)

#define  LOG_HEADER_CNT         32u

/* 日志类别 */
typedef enum {
    LOG_TYPE_EVENT = 0,   /* 事件：启动、网络、时间同步 */
    LOG_TYPE_OP,          /* 操作：升级、配置修改、日志清空 */
    LOG_TYPE_EXC,         /* 异常：故障、阈值、网络错误 */
    LOG_TYPE_MAX
} log_type_t;

typedef struct __attribute__((packed)) {
    uint8_t  type;                     /* log_type_t */
    uint8_t  mod;                      /* LOG_MOD_*（os_log.h） */
    uint16_t seq;                      /* 递增序号，16 位回绕 */
    char     prefix[LOG_PREFIX_LEN];   /* 时间戳 */
    char     info[LOG_INFO_LEN];       /* 内容 */
} LOG_ENTRY_T;                         /* 1+1+2+21+103 = 128 */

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

/* 兼容旧接口：等价于 log_event(EVENT, SYS, ...) */
int  writeLog(const char *format, ...);

/* 统一入口：按类别写一条日志（内部限频/去重，保护 Flash） */
int  log_event(log_type_t type, uint8_t mod, const char *fmt, ...);

/* 查询：type=-1 表示全部；返回 [ ... ] JSON 数组到 out；
 * total 返回匹配总数（用于分页）。返回 0 成功。 */
int  log_query(int type, uint32_t offset, uint32_t limit,
               char *out, uint32_t out_sz, uint32_t *total);

/* 统计各类别条数 */
int  log_stats(uint32_t cnt[LOG_TYPE_MAX]);

/* 日志区已用字节数（条数 * 128B，上限为环形缓冲大小）。
 * 未就绪返回 0；分区表 size_used 用它覆盖。 */
uint32_t log_used_size(void);

/* 类别名（JSON 用）：event / operation / exception */
const char *log_type_name(uint8_t type);

/* 导出全量文本（保留旧接口） */
int  readLogAll(char *outBuf, uint32_t bufSize);

#endif /* __LOG_H__ */
