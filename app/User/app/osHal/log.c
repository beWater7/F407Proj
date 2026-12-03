/***************************************************************
 * @file    :  log.c
 * @brief   : 把带类别的日志写进 SPI 的 log 分区，并给网页查询/导出。
 *
 * v2：每条 128B = type + mod + seq + 21B 时间戳 + 103B 文本。
 * 分区管理头不参与；每条日志只编程 128 字节；头扇区写满才擦一次。
 * 写入口做限频/去重，避免网页/网络高频日志把 Flash 磨坏。
 ***************************************************************/
#include "log.h"

#include "flash_manage.h"
#include "os_debug.h"
#include "os_mutex.h"
#include "os_log.h"      /* LOG_MOD_MAX / g_log_mods[] */
#include "sntp_api.h"    /* print_timestamp() */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define LOG_DATA_OFF   SECTOR_SIZE

/* 写日志限频：同 (type,mod) 最小间隔；相同内容去重窗口 */
#define LOG_RATE_MIN_MS   5000u
#define LOG_DEDUP_MS      60000u
#define LOG_DEDUP_SLOTS   8u

typedef struct {
    uint32_t hash;
    uint32_t ms;
} log_dedup_t;

static LOG_ENTRY_HDR_T g_hdr;
static uint32_t        g_hdr_off;
static os_mutex_t      g_log_lock;
static uint8_t         g_ready;
static uint8_t         g_ok;

static uint32_t        s_last_ms[LOG_TYPE_MAX][LOG_MOD_MAX];
static log_dedup_t     s_dedup[LOG_DEDUP_SLOTS];
static uint8_t         s_dedup_next;

static const char *const s_type_json[LOG_TYPE_MAX] = {
    "event", "operation", "exception"
};
static const char *const s_type_text[LOG_TYPE_MAX] = {
    "EVENT", "OP", "EXC"
};

static uint32_t now_ms(void)
{
    return (uint32_t)sys_jiffies() * (uint32_t)portTICK_PERIOD_MS;
}

static uint32_t msg_hash(uint8_t type, uint8_t mod, const char *s)
{
    uint32_t h = 2166136261u;

    h = (h ^ type) * 16777619u;
    h = (h ^ mod) * 16777619u;
    while (s && *s) {
        h = (h ^ (uint8_t)*s++) * 16777619u;
    }
    return h;
}

static void wait_log_ready(void)
{
    /* 不再阻塞等待：xplat_run 的 MIDWARE(network/spi) 早于 DEVICE(log_init)，
     * 早期日志若在这里 vTaskDelay 会把自己锁死。g_ok 未置位时调用方直接丢。 */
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

const char *log_type_name(uint8_t type)
{
    return (type < LOG_TYPE_MAX) ? s_type_json[type] : "unknown";
}

static void trim_tail(char *s)
{
    int n = (int)strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t')) {
        s[--n] = '\0';
    }
}

static void info_sanitize(char *s, uint32_t len)
{
    uint32_t i;
    int end;

    /* 单条日志一行：把 CR/LF 换成空格，去掉尾部空白 */
    for (i = 0; i < len && s[i] != '\0'; i++) {
        if (s[i] == '\r' || s[i] == '\n') {
            s[i] = ' ';
        }
    }
    end = (int)((i < len) ? i : len) - 1;
    while (end >= 0 && (s[end] == ' ' || s[end] == '\t')) {
        s[end--] = '\0';
    }
}

static int log_vwrite(log_type_t type, uint8_t mod, const char *fmt, va_list ap)
{
    LOG_ENTRY_T entry;
    uint32_t addr;
    uint32_t now;
    uint32_t h;
    uint32_t i;

    if (fmt == NULL || type >= LOG_TYPE_MAX) {
        return -1;
    }
    wait_log_ready();
    if (!g_ok) {
        return -1;
    }
    if (mod >= LOG_MOD_MAX) {
        mod = LOG_MOD_SYS;
    }

    memset(&entry, 0, sizeof(entry));
    entry.type = (uint8_t)type;
    entry.mod = mod;
    print_timestamp(entry.prefix);
    vsnprintf(entry.info, sizeof(entry.info), fmt, ap);
    info_sanitize(entry.info, sizeof(entry.info));

    /* 限频 + 去重：只保护 Flash，不丢首条 */
    now = now_ms();
    /* 只对异常做 (type,mod) 最小间隔：异常可能高频重复（阈值/链路抖动）。
     * 事件/操作靠下面的 60s 内容去重，否则启动时同一模块的连续事件
     * （reset + APP init、link up + IP）会被吞掉。 */
    if (type == LOG_TYPE_EXC && s_last_ms[type][mod] != 0u &&
        (uint32_t)(now - s_last_ms[type][mod]) < LOG_RATE_MIN_MS) {
        return 0;
    }
    h = msg_hash(entry.type, entry.mod, entry.info);
    for (i = 0; i < LOG_DEDUP_SLOTS; i++) {
        if (s_dedup[i].hash == h &&
            (uint32_t)(now - s_dedup[i].ms) < LOG_DEDUP_MS) {
            return 0;
        }
    }
    s_last_ms[type][mod] = now;
    s_dedup[s_dedup_next].hash = h;
    s_dedup[s_dedup_next].ms = now;
    s_dedup_next = (uint8_t)((s_dedup_next + 1u) % LOG_DEDUP_SLOTS);

    os_mutex_lock(g_log_lock, OS_WAIT_FOREVER);

    /* 环绕后，下一条要覆盖的扇区先擦成 0xFF，才能再编程 */
    if (g_hdr.byCurIndex == 0 && g_hdr.dwLogCnt >= LOG_MAX_CNT) {
        if (log_erase(LOG_DATA_OFF + (uint32_t)g_hdr.byCurSector * SECTOR_SIZE) != 0) {
            os_mutex_unlock(g_log_lock);
            return -1;
        }
    }

    entry.seq = (uint16_t)g_hdr.dwLogCnt;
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

int writeLog(const char *format, ...)
{
    va_list args;
    int r;

    va_start(args, format);
    r = log_vwrite(LOG_TYPE_EVENT, LOG_MOD_SYS, format, args);
    va_end(args);
    return r;
}

int log_event(log_type_t type, uint8_t mod, const char *fmt, ...)
{
    va_list args;
    int r;

    va_start(args, fmt);
    r = log_vwrite(type, mod, fmt, args);
    va_end(args);
    return r;
}

/* 按环形顺序（旧 -> 新）遍历；cb 返回 1 表示停止。 */
static int log_foreach(int (*cb)(const LOG_ENTRY_T *e, void *arg), void *arg)
{
    LOG_ENTRY_HDR_T hdr;
    LOG_ENTRY_T entry;
    uint32_t logsToRead;
    uint32_t startSector;
    uint32_t n;
    int wrapped;

    if (cb == NULL) {
        return -1;
    }
    wait_log_ready();
    if (!g_ok) {
        return -1;
    }

    os_mutex_lock(g_log_lock, OS_WAIT_FOREVER);
    hdr = g_hdr;
    os_mutex_unlock(g_log_lock);

    if (hdr.dwLogCnt == 0) {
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
        uint32_t j;
        int blank = 1;

        if (log_read(addr, &entry, sizeof(entry)) < 0) {
            break;
        }
        for (j = 0; j < LOG_UNIT_LEN; j++) {
            if (((const uint8_t *)&entry)[j] != 0x00 &&
                ((const uint8_t *)&entry)[j] != 0xFF) {
                blank = 0;
                break;
            }
        }
        if (blank || entry.type >= LOG_TYPE_MAX) {
            continue;
        }
        if (cb(&entry, arg)) {
            break;
        }
    }
    return 0;
}

typedef struct {
    char    *out;
    uint32_t cap;
    uint32_t pos;
    int      overflow;
} json_ctx_t;

static void jappend(json_ctx_t *c, const char *s)
{
    while (s && *s) {
        if (c->pos + 1u >= c->cap) {
            c->overflow = 1;
            return;
        }
        c->out[c->pos++] = *s++;
    }
    c->out[c->pos] = '\0';
}

static void jappend_esc(json_ctx_t *c, const char *s)
{
    char tmp[8];

    if (c->pos + 1u >= c->cap) {
        c->overflow = 1;
        return;
    }
    c->out[c->pos++] = '"';
    c->out[c->pos] = '\0';
    while (s && *s) {
        unsigned char ch = (unsigned char)*s++;
        if (ch == '"' || ch == '\\') {
            tmp[0] = '\\';
            tmp[1] = (char)ch;
            tmp[2] = '\0';
            jappend(c, tmp);
        } else if (ch < 0x20) {
            snprintf(tmp, sizeof(tmp), "\\u%04x", (unsigned)ch);
            jappend(c, tmp);
        } else {
            tmp[0] = (char)ch;
            tmp[1] = '\0';
            jappend(c, tmp);
        }
        if (c->overflow) {
            return;
        }
    }
    if (c->pos + 1u >= c->cap) {
        c->overflow = 1;
        return;
    }
    c->out[c->pos++] = '"';
    c->out[c->pos] = '\0';
}

typedef struct {
    int      type;
    uint32_t offset;
    uint32_t limit;
    uint32_t total;
    uint32_t emitted;
    json_ctx_t json;
} query_ctx_t;

static int query_cb(const LOG_ENTRY_T *e, void *arg)
{
    query_ctx_t *q = (query_ctx_t *)arg;
    char ts[LOG_PREFIX_LEN + 1];
    char msg[LOG_INFO_LEN + 1];
    char num[16];
    uint32_t match_idx;
    const char *mname;

    if (q->type >= 0 && (int)e->type != q->type) {
        return 0;
    }
    match_idx = q->total++;
    if (match_idx < q->offset) {
        return 0;
    }
    if (q->emitted >= q->limit) {
        return 0;
    }
    q->emitted++;

    memcpy(ts, e->prefix, LOG_PREFIX_LEN);
    ts[LOG_PREFIX_LEN] = '\0';
    trim_tail(ts);
    memcpy(msg, e->info, LOG_INFO_LEN);
    msg[LOG_INFO_LEN] = '\0';
    mname = (e->mod < LOG_MOD_MAX) ? g_log_mods[e->mod].name : "sys";

    jappend(&q->json, q->emitted > 1u ? ",{" : "{");
    jappend(&q->json, "\"time\":");
    jappend_esc(&q->json, ts);
    jappend(&q->json, ",\"type\":");
    jappend_esc(&q->json, log_type_name(e->type));
    jappend(&q->json, ",\"mod\":");
    jappend_esc(&q->json, mname ? mname : "sys");
    snprintf(num, sizeof(num), "%u", (unsigned)e->seq);
    jappend(&q->json, ",\"seq\":");
    jappend(&q->json, num);
    jappend(&q->json, ",\"msg\":");
    jappend_esc(&q->json, msg);
    jappend(&q->json, "}");
    return 0;
}

int log_query(int type, uint32_t offset, uint32_t limit,
              char *out, uint32_t out_sz, uint32_t *total)
{
    query_ctx_t q;
    int r;

    if (out == NULL || out_sz < 4u || total == NULL) {
        return -1;
    }
    memset(&q, 0, sizeof(q));
    q.type = type;
    q.offset = offset;
    q.limit = limit;
    q.json.out = out;
    q.json.cap = out_sz;
    jappend(&q.json, "[");
    r = log_foreach(query_cb, &q);
    jappend(&q.json, "]");
    *total = q.total;
    return (r == 0) ? 0 : -1;
}

typedef struct {
    uint32_t *cnt;
} stats_ctx_t;

static int stats_cb(const LOG_ENTRY_T *e, void *arg)
{
    stats_ctx_t *s = (stats_ctx_t *)arg;

    if (e->type < LOG_TYPE_MAX) {
        s->cnt[e->type]++;
    }
    return 0;
}

uint32_t log_used_size(void)
{
    uint32_t n;

    if (!g_ok) {
        return 0;
    }
    os_mutex_lock(g_log_lock, OS_WAIT_FOREVER);
    n = g_hdr.dwLogSize;
    os_mutex_unlock(g_log_lock);

    /* 头部字段异常时按条数换算，并限制在数据区大小内 */
    if (n == 0 && g_hdr.dwLogCnt) {
        n = g_hdr.dwLogCnt * LOG_UNIT_LEN;
    }
    if (n > LOG_BUF_MAX_SIZE) {
        n = LOG_BUF_MAX_SIZE;
    }
    return n;
}

int log_stats(uint32_t cnt[LOG_TYPE_MAX])
{
    stats_ctx_t s;

    if (cnt == NULL) {
        return -1;
    }
    memset(cnt, 0, sizeof(uint32_t) * LOG_TYPE_MAX);
    s.cnt = cnt;
    return log_foreach(stats_cb, &s);
}

typedef struct {
    char    *out;
    uint32_t cap;
    uint32_t pos;
} text_ctx_t;

static int text_cb(const LOG_ENTRY_T *e, void *arg)
{
    text_ctx_t *t = (text_ctx_t *)arg;
    char line[LOG_UNIT_LEN + 48];
    char ts[LOG_PREFIX_LEN + 1];
    char msg[LOG_INFO_LEN + 1];
    int n;

    memcpy(ts, e->prefix, LOG_PREFIX_LEN);
    ts[LOG_PREFIX_LEN] = '\0';
    trim_tail(ts);
    memcpy(msg, e->info, LOG_INFO_LEN);
    msg[LOG_INFO_LEN] = '\0';
    n = snprintf(line, sizeof(line), "%s[%s][%s] %s\r\n",
                 ts,
                 (e->type < LOG_TYPE_MAX) ? s_type_text[e->type] : "?",
                 (e->mod < LOG_MOD_MAX && g_log_mods[e->mod].name) ?
                     g_log_mods[e->mod].name : "sys",
                 msg);
    if (n <= 0) {
        return 0;
    }
    if (t->pos + (uint32_t)n + 1u >= t->cap) {
        return 1;
    }
    memcpy(t->out + t->pos, line, (uint32_t)n);
    t->pos += (uint32_t)n;
    t->out[t->pos] = '\0';
    return 0;
}

int readLogAll(char *outBuf, uint32_t bufSize)
{
    text_ctx_t c;

    if (outBuf == NULL || bufSize == 0u) {
        return 0;
    }
    c.out = outBuf;
    c.cap = bufSize;
    c.pos = 0;
    outBuf[0] = '\0';
    (void)log_foreach(text_cb, &c);
    return (int)c.pos;
}
