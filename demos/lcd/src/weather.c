/**
 * weather.c — ESP8266(AT) + wttr.in 拉城市天气
 *
 * 为什么不复用 platform/.../ESP8266/bsp_esp8266.c：
 * 那个驱动依赖 devConfig / flashMng / os_log，编进来约 7~8KB，而 APP 槽只剩
 * 12KB。这里只实现本项目用到的最小 AT 子集（join AP + TCP + HTTP GET），
 * 大约 3KB，且不引入任何产品侧模块。
 *
 * 接线（野火 ESP8266 模块座）：
 *   USART3  TX=PB10  RX=PB11   CH_PD=PE2   RST=PG15   115200 8N1
 *
 * 数据源：http://wttr.in/<City>?format=... 纯 HTTP，不需要 API key。
 */

#include "weather.h"

#include "stm32f4xx.h"
#include "os_task.h"
#include "os_mutex.h"
#include "os_debug.h"
#include "hal_flash.h"
#include "hal_board.h"
#include "hal_rtc.h"
#include "flash_manage.h"
#include "crc.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

/* ---------------- 引脚 ---------------- */
#define ESP_USART        USART3
#define ESP_USART_CLK    RCC_APB1Periph_USART3
#define ESP_IRQn         USART3_IRQn

#define ESP_TX_PORT      GPIOB
#define ESP_TX_PIN       GPIO_Pin_10
#define ESP_TX_SRC       GPIO_PinSource10
#define ESP_RX_PORT      GPIOB
#define ESP_RX_PIN       GPIO_Pin_11
#define ESP_RX_SRC       GPIO_PinSource11
#define ESP_GPIO_CLK     RCC_AHB1Periph_GPIOB

#define ESP_CHPD_PORT    GPIOE
#define ESP_CHPD_PIN     GPIO_Pin_2
#define ESP_CHPD_CLK     RCC_AHB1Periph_GPIOE

#define ESP_RST_PORT     GPIOG
#define ESP_RST_PIN      GPIO_Pin_15
#define ESP_RST_CLK      RCC_AHB1Periph_GPIOG

/* ---------------- 缓冲 ---------------- */
#define ESP_RX_SZ        1024U
#define HTTP_BUF_SZ      1536U

static volatile uint8_t  s_rx[ESP_RX_SZ];
static volatile uint16_t s_rx_head;
static volatile uint16_t s_rx_tail;

static char     s_http[HTTP_BUF_SZ];
static uint16_t s_http_len;

/* ---------------- 状态 ---------------- */
static volatile weather_state_t s_state;
static weather_info_t s_info;
static char           s_err[32];

static char s_ssid[33] = "";
static char s_psk[65]  = "";
static char s_city[16] = WEATHER_DEFAULT_CITY;

/* 是否已经连上 AP。连上后后续抓取跳过 CWJAP，省 3~8 秒。 */
static uint8_t s_joined;

static os_task_handle s_task;
static os_sem_t       s_wake;

#define FETCH_TIMEOUT_MS  25000U

/* ---------------- 凭据持久化 ----------------
 * 放 PART_CUSTOM 的数据区（跳过 4KB 分区管理头）。相册在 PART_MEDIA，
 * 这里不会互相覆盖。掉电后 WiFi/城市仍然保留，开机可直接联网。
 * 密码是明文存的——这是 demo，不是产品；真产品应加密或放到受保护分区。 */
#define CRED_MAGIC   0x57494649u   /* 'WIFI' */

typedef struct {
    uint32_t magic;
    char     ssid[33];
    char     psk[65];
    char     city[16];
    uint32_t crc;
} cred_rec_t;

static uint32_t cred_addr(void)
{
    return spi_flash_table[PART_CUSTOM].start_addr + PARTITION_HEADER_SIZE;
}

int weather_cred_load(void)
{
    cred_rec_t r;

    memset(&r, 0, sizeof(r));
    hal_spi_flash_read(cred_addr(), (uint8_t *)&r, sizeof(r));

    if (r.magic != CRED_MAGIC ||
        r.crc != crc32_checksum((const unsigned char *)&r, sizeof(r) - sizeof(r.crc))) {
        return -1;
    }
    r.ssid[sizeof(r.ssid) - 1U] = '\0';
    r.psk[sizeof(r.psk) - 1U]   = '\0';
    r.city[sizeof(r.city) - 1U] = '\0';

    strncpy(s_ssid, r.ssid, sizeof(s_ssid) - 1U);
    strncpy(s_psk,  r.psk,  sizeof(s_psk)  - 1U);
    if (r.city[0] != '\0') {
        strncpy(s_city, r.city, sizeof(s_city) - 1U);
    }
    return 0;
}

int weather_cred_save(void)
{
    cred_rec_t r;

    memset(&r, 0, sizeof(r));
    r.magic = CRED_MAGIC;
    strncpy(r.ssid, s_ssid, sizeof(r.ssid) - 1U);
    strncpy(r.psk,  s_psk,  sizeof(r.psk)  - 1U);
    strncpy(r.city, s_city, sizeof(r.city) - 1U);
    r.crc = crc32_checksum((const unsigned char *)&r, sizeof(r) - sizeof(r.crc));

    hal_spi_flash_erase_sector(cred_addr());
    hal_spi_flash_write(cred_addr(), (uint8_t *)&r, sizeof(r));
    return 0;
}


/* ---------------- 内置城市 ---------------- */
static const char *const s_cities[] = {
    "Hangzhou", "Beijing", "Shanghai", "Shenzhen", "Guangzhou", "Chongqing"
};

int weather_city_count(void)              { return (int)(sizeof(s_cities) / sizeof(s_cities[0])); }
const char *weather_city_at(int idx)      { return (idx >= 0 && idx < weather_city_count()) ? s_cities[idx] : s_cities[0]; }

/* ---------------- USART3 ---------------- */
void USART3_IRQHandler(void)
{
    if (USART_GetITStatus(ESP_USART, USART_IT_RXNE) != RESET) {
        uint8_t b = (uint8_t)USART_ReceiveData(ESP_USART);
        uint16_t next = (uint16_t)((s_rx_head + 1U) % ESP_RX_SZ);

        if (next != s_rx_tail) {      /* 满了就丢新字节 */
            s_rx[s_rx_head] = b;
            s_rx_head = next;
        }
    }
    if (USART_GetFlagStatus(ESP_USART, USART_FLAG_ORE) != RESET) {
        (void)USART_ReceiveData(ESP_USART);
    }
}

static void esp_gpio_init(void)
{
    GPIO_InitTypeDef gpio;

    RCC_AHB1PeriphClockCmd(ESP_GPIO_CLK | ESP_CHPD_CLK | ESP_RST_CLK, ENABLE);
    RCC_APB1PeriphClockCmd(ESP_USART_CLK, ENABLE);

    /* TX / RX 复用 */
    GPIO_PinAFConfig(ESP_TX_PORT, ESP_TX_SRC, GPIO_AF_USART3);
    GPIO_PinAFConfig(ESP_RX_PORT, ESP_RX_SRC, GPIO_AF_USART3);

    gpio.GPIO_Mode  = GPIO_Mode_AF;
    gpio.GPIO_OType = GPIO_OType_PP;
    gpio.GPIO_PuPd  = GPIO_PuPd_UP;
    gpio.GPIO_Speed = GPIO_Speed_50MHz;
    gpio.GPIO_Pin   = ESP_TX_PIN;
    GPIO_Init(ESP_TX_PORT, &gpio);
    gpio.GPIO_Pin   = ESP_RX_PIN;
    GPIO_Init(ESP_RX_PORT, &gpio);

    /* CH_PD / RST */
    gpio.GPIO_Mode  = GPIO_Mode_OUT;
    gpio.GPIO_OType = GPIO_OType_PP;
    gpio.GPIO_PuPd  = GPIO_PuPd_UP;
    gpio.GPIO_Pin   = ESP_CHPD_PIN;
    GPIO_Init(ESP_CHPD_PORT, &gpio);
    gpio.GPIO_Pin   = ESP_RST_PIN;
    GPIO_Init(ESP_RST_PORT, &gpio);

    /* 先让模块保持关闭，等 USART 收包中断就绪后再上电，
     * 否则模块启动日志（74880bps）会以错误波特率灌进接收缓冲。
     * 这和产品版 bsp_esp8266.c 的 ESP8266_Init() 顺序一致。 */
    GPIO_ResetBits(ESP_CHPD_PORT, ESP_CHPD_PIN);
    GPIO_SetBits(ESP_RST_PORT, ESP_RST_PIN);
}

/* 硬复位：RST 拉低 500ms 再拉高。产品版的 ESP8266_Rst() 同样做法。
 * 这一步不能省：模块上电后如果停在透传模式，AT 指令会被当数据吞掉，
 * 不硬复位就永远等不到 "OK"。 */
static void esp_hw_reset(void)
{
    GPIO_SetBits(ESP_CHPD_PORT, ESP_CHPD_PIN);
    GPIO_ResetBits(ESP_RST_PORT, ESP_RST_PIN);
    os_sleep_ms(500);
    GPIO_SetBits(ESP_RST_PORT, ESP_RST_PIN);
    os_sleep_ms(2000);          /* 等模块启动完、能应答 AT */
}


static void esp_usart_init(void)
{
    USART_InitTypeDef u;
    NVIC_InitTypeDef  n;

    USART_DeInit(ESP_USART);
    u.USART_BaudRate            = 115200;
    u.USART_WordLength          = USART_WordLength_8b;
    u.USART_StopBits            = USART_StopBits_1;
    u.USART_Parity              = USART_Parity_No;
    u.USART_HardwareFlowControl = USART_HardwareFlowControl_None;
    u.USART_Mode                = USART_Mode_Rx | USART_Mode_Tx;
    USART_Init(ESP_USART, &u);

    USART_ITConfig(ESP_USART, USART_IT_RXNE, ENABLE);
    USART_Cmd(ESP_USART, ENABLE);

    n.NVIC_IRQChannel                   = ESP_IRQn;
    n.NVIC_IRQChannelPreemptionPriority = 6;
    n.NVIC_IRQChannelSubPriority        = 0;
    n.NVIC_IRQChannelCmd                = ENABLE;
    NVIC_Init(&n);
}

/* 串口发送必须带超时。
 * 这里原来是无界等待 TXE，一旦 USART3 没有真正工作（时钟没开、引脚被占、
 * 模块把 TX 拉死），任务会永久卡在这条 while 里 —— 界面上就是"点了城市
 * 之后再也没反应"，串口也不再输出任何 weather 日志。 */
static int esp_putc(char c)
{
    uint32_t guard = 200000U;

    while (USART_GetFlagStatus(ESP_USART, USART_FLAG_TXE) == RESET) {
        if (--guard == 0U) {
            return -1;
        }
    }
    USART_SendData(ESP_USART, (uint16_t)(uint8_t)c);
    return 0;
}

static int esp_puts(const char *s)
{
    while (*s != '\0') {
        if (esp_putc(*s++) != 0) {
            return -1;
        }
    }
    return 0;
}

static void rx_flush(void)
{
    s_rx_tail = s_rx_head;
}

static int rx_byte(void)
{
    if (s_rx_tail == s_rx_head) {
        return -1;
    }
    {
        uint8_t b = s_rx[s_rx_tail];
        s_rx_tail = (uint16_t)((s_rx_tail + 1U) % ESP_RX_SZ);
        return b;
    }
}

/* 收包到 s_resp，最多 wait_ms。返回：
 *   1 = 命中 tok1/tok2
 *  -1 = 模块明确报错（FAIL / ERROR / DNS Fail / no ip），立即返回
 *   0 = 超时
 *
 * 为什么必须有 -1：CWJAP 密码错时模块几秒内就回 "FAIL"，CIPSTART 解析
 * 不了域名时回 "DNS Fail"。只等成功 token 的话，每次都要傻等满超时
 * （CWJAP 20s、CIPSTART 12s），界面上就是"卡住"。
 * 用 strstr 而不是流式逐字节匹配，是因为应答分多段，跨段匹配容易漏。 */
static char     s_resp[768];
static uint16_t s_resp_len;

/* 当前这次抓取的序号。用户中途换城市会增加 s_req_seq，
 * at_wait / 收包循环看到不一致就立刻停，避免旧请求再卡十几秒。 */
static volatile uint32_t s_req_seq;
static uint32_t          s_work_seq;

static int fetch_aborted(void)
{
    return (s_work_seq != 0U && s_work_seq != s_req_seq) ? 1 : 0;
}

/* 失败标记如果落在 HTTP 正文里（例如页面里出现 ERROR 这个词）不算 AT 失败。 */
static int hit_before_http(const char *s, const char *hit)
{
    const char *http;

    if (hit == NULL) {
        return 0;
    }
    http = strstr(s, "HTTP/1.");
    return (http == NULL || hit < http) ? 1 : 0;
}

static int at_failed(const char *s)
{
    static const char *bad[] = {
        "CONNECT FAIL", "SEND FAIL", "DNS Fail", "ERROR", "FAIL", "no ip", NULL
    };
    int i;

    for (i = 0; bad[i] != NULL; i++) {
        if (hit_before_http(s, strstr(s, bad[i]))) {
            return 1;
        }
    }
    return 0;
}

/* "CONNECT" 会命中失败应答 "CONNECT FAIL"，也会命中 "ALREADY CONNECTED"。
 * 前者要当失败；后者表示上一条 TCP 没拆掉，不能当成这次已经连上。 */
static int has_token(const char *s, const char *tok)
{
    const char *p;

    if (tok == NULL) {
        return 0;
    }
    p = strstr(s, tok);
    if (!hit_before_http(s, p)) {
        return 0;
    }
    if (strcmp(tok, "CONNECT") == 0 && p >= s + 8 &&
        strncmp(p - 8, "ALREADY ", 8) == 0) {
        return 0;
    }
    return 1;
}

static int at_wait(const char *tok1, const char *tok2, uint32_t wait_ms)
{
    uint32_t start = os_time();
    uint32_t spin  = 0U;

    s_resp_len = 0;
    s_resp[0]  = '\0';

    for (;;) {
        int c;

        if (fetch_aborted()) {
            strcpy(s_err, "aborted");
            return -2;
        }

        c = rx_byte();
        if (c >= 0) {
            if (s_resp_len + 1U < sizeof(s_resp)) {
                s_resp[s_resp_len++] = (char)c;
                s_resp[s_resp_len]   = '\0';
            }
            /* 先看失败。否则 "CONNECT FAIL" 会因为含有 "CONNECT" 被当成连上了，
             * 接着 CIPSEND 发出去没人接，界面就停在 Fetching。 */
            if (at_failed(s_resp)) {
                return -1;
            }
            if (has_token(s_resp, tok1) || has_token(s_resp, tok2)) {
                return 1;
            }
            /* 模块连续吐数据时这里不会 sleep，必须自己喂狗，
             * 否则空闲任务拿不到 CPU，8 秒后 IWDG 复位。 */
            /* 让一让 UI。天气任务优先级更高，这里不睡的话 GIF 会被饿死。 */
            if ((++spin & 0x1FU) == 0U) {
                hal_board_feed_watchdog();
                os_sleep_ms(1);
            }
        } else {
            hal_board_feed_watchdog();
            os_sleep_ms(2);
        }
        if ((os_time() - start) > wait_ms) {
            break;
        }
    }
    return 0;
}

/* 发 AT 命令并等应答 */
static int at_cmd(const char *cmd, const char *tok1, const char *tok2, uint32_t wait_ms)
{
    rx_flush();
    if (esp_puts(cmd) != 0 || esp_puts("\r\n") != 0) {
        strcpy(s_err, "uart tx stuck");
        return -1;
    }
    return at_wait(tok1, tok2, wait_ms);
}

/* AT 通不通。不通就硬复位重试，跟产品版 ESP8266_AT_Test() 一样。
 * 成功后置 s_at_ok，后续 wifi_join 不再重复探测（每次探测最坏要 2.5s）。 */
static uint8_t s_at_ok;

static int esp_at_probe(void)
{
    int i;

    if (s_at_ok) {
        return 0;
    }
    for (i = 0; i < 4; i++) {
        int r = at_cmd("AT", "OK", NULL, 600);

        if (r == -2) {
            return -2;
        }
        if (r == 1) {
            s_at_ok = 1U;
            os_printf(KERN_REPORT "weather: AT ok (try %d)\r\n", i + 1);
            return 0;
        }
        os_printf(KERN_WARN "weather: AT no reply (try %d), reset module\r\n", i + 1);
        esp_hw_reset();
    }
    return -1;
}

/* ---------------- HTTP ---------------- */

static int url_encode_city(const char *city, char *out, size_t cap)
{
    size_t n = 0;

    while (*city != '\0' && n + 4U < cap) {
        unsigned char c = (unsigned char)*city++;

        if (c == ' ') {
            out[n++] = '%'; out[n++] = '2'; out[n++] = '0';
        } else if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                   (c >= '0' && c <= '9') || c == '-' || c == '_') {
            out[n++] = (char)c;
        } else {
            static const char hex[] = "0123456789ABCDEF";
            out[n++] = '%';
            out[n++] = hex[c >> 4];
            out[n++] = hex[c & 0x0FU];
        }
    }
    out[n] = '\0';
    return (int)n;
}

/* 定位 HTTP 正文。
 * 透传模式下模块可能把请求本身回显到接收流里，所以不能直接找第一个
 * "\r\n\r\n"（那可能是我们发出去的请求头的结尾）。先找状态行 "HTTP/1."，
 * 再从它后面找头部结束标记。 */
static const char *find_body(void)
{
    const char *status = strstr(s_http, "HTTP/1.");
    const char *p;

    if (status == NULL) {
        return s_http;
    }
    p = strstr(status, "\r\n\r\n");
    return (p != NULL) ? (p + 4) : status;
}

/* 取字符串里第一个整数，跳过 + / 空格 / 非 ASCII 前缀 */
static int first_int(const char *s, const char *end)
{
    const char *p = s;

    while (p < end && !((*p >= '0' && *p <= '9') || *p == '-')) {
        p++;
    }
    if (p >= end) {
        return 0;
    }
    return (int)strtol(p, NULL, 10);
}

static void parse_weather(void)
{
    const char *body = find_body();
    const char *fields[7];
    const char *p = body;
    int         n = 0;

    memset(&s_info, 0, sizeof(s_info));
    strncpy(s_info.city, s_city, sizeof(s_info.city) - 1U);

    /* wttr.in 返回一行：Cond|Temp|Feels|Humidity|Wind|Pressure|UV */
    fields[n++] = p;
    while (*p != '\0' && *p != '\r' && *p != '\n' && n < 7) {
        if (*p == '|') {
            fields[n++] = p + 1;
        }
        p++;
    }
    if (n < 4) {
        strcpy(s_err, "bad reply");
        return;
    }

    {
        const char *e0 = (n > 1) ? fields[1] : p;
        size_t cl = (size_t)(e0 - fields[0]);

        if (cl >= sizeof(s_info.cond)) {
            cl = sizeof(s_info.cond) - 1U;
        }
        memcpy(s_info.cond, fields[0], cl);
        s_info.cond[cl] = '\0';
    }

    /* 每个字段都要先确认存在。之前 n==4 时直接读 fields[4..6]，
     * 那是栈上未初始化的指针，解引用就可能 HardFault。
     * wttr.in 正常返回 7 段，缺字段时按 0 处理，不整体判失败。 */
    s_info.temp     = (n > 1) ? (int16_t)first_int(fields[1], (n > 2) ? fields[2] : p) : 0;
    s_info.feels    = (n > 2) ? (int16_t)first_int(fields[2], (n > 3) ? fields[3] : p) : 0;
    s_info.humidity = (n > 3) ? (int16_t)first_int(fields[3], (n > 4) ? fields[4] : p) : 0;
    s_info.wind_x10 = (n > 4) ? (int16_t)(first_int(fields[4], (n > 5) ? fields[5] : p) * 10) : 0;
    s_info.pressure = (n > 5) ? (int16_t)first_int(fields[5], (n > 6) ? fields[6] : p) : 0;
    s_info.uv       = (n > 6) ? (int16_t)first_int(fields[6], p + strlen(p)) : 0;
    s_info.valid    = 1U;
}

/* ---------------- 从 HTTP 响应头取时间 ----------------
 *
 * 不需要额外开 NTP：wttr.in 的响应里自带标准头
 *     Date: Sat, 01 Nov 2026 00:11:22 GMT
 * 解析出来 +8 小时写入 RTC。好处是：
 *   - 不依赖 ESP8266 固件是否支持 AT+CIPSNTPCFG
 *   - 不需要额外一次网络往返
 *   - 只要天气抓成功，时间就是准的（秒级）
 * RTC 有电池/超级电容时，之后断网也继续走。
 */
static int parse_month(const char *s)
{
    static const char *m[12] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
    };
    int i;

    for (i = 0; i < 12; i++) {
        if (strncmp(s, m[i], 3) == 0) {
            return i + 1;
        }
    }
    return 0;
}

static int parse_wday(const char *s)
{
    static const char *d[7] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    int i;

    for (i = 0; i < 7; i++) {
        if (strncmp(s, d[i], 3) == 0) {
            return i;
        }
    }
    return 0;
}

/* 把 "Sat, 01 Nov 2026 00:11:22 GMT" 解析成 RTC 时间（+8 小时） */
static int set_rtc_from_date_header(void)
{
    const char *p = strstr(s_http, "\r\nDate: ");
    hal_rtc_time_t t;
    int day, year, hh, mm, ss;
    int mon;
    int wday;
    static const uint8_t mdays[12] = { 31, 28, 31, 30, 31, 30,
                                       31, 31, 30, 31, 30, 31 };
    int dim;

    if (p == NULL) {
        return -1;
    }
    p += 8;     /* 跳过 "\r\nDate: " */

    /* 格式： "Sat, 01 Nov 2026 00:11:22 GMT"
     *       0123456789...
     *       p[0..2] 星期  p[5..6] 日  p[8..10] 月  p[12..15] 年
     *       p[17..18] 时  p[20..21] 分  p[23..24] 秒
     * 之前按 +16/+19/+22 取，正好落在空格和冒号上，所以永远解析成 00:00:00。 */
    wday = parse_wday(p);
    day  = atoi(p + 5);
    mon  = parse_month(p + 8);
    year = atoi(p + 12);

    /* 头里偶发用单数字日期（"Sat, 1 Nov ..."），用 p[6] 是否为空格区分：
     * 单数字时 p[5]=数字、p[6]=空格；双数字时 p[6]=数字。 */
    if (p[6] == ' ') {
        day  = atoi(p + 5);
        mon  = parse_month(p + 7);
        year = atoi(p + 11);
        hh   = atoi(p + 16);
        mm   = atoi(p + 19);
        ss   = atoi(p + 22);
    } else {
        day  = atoi(p + 5);
        mon  = parse_month(p + 8);
        year = atoi(p + 12);
        hh   = atoi(p + 17);
        mm   = atoi(p + 20);
        ss   = atoi(p + 23);
    }

    if (mon == 0 || day < 1 || day > 31 || year < 2020 || hh > 23) {
        return -1;
    }

    /* GMT -> 东八区，跨日要做进位，否则月初/月末会错一天 */
    hh += 8;
    if (hh >= 24) {
        hh -= 24;
        day += 1;
        wday = (wday + 1) % 7;

        dim = mdays[mon - 1];
        if (mon == 2 && ((year % 4 == 0 && year % 100 != 0) || year % 400 == 0)) {
            dim = 29;
        }
        if (day > dim) {
            day = 1;
            mon += 1;
            if (mon > 12) {
                mon = 1;
                year += 1;
            }
        }
    }

    memset(&t, 0, sizeof(t));
    t.year   = (uint16_t)year;
    t.month  = (uint8_t)mon;
    t.day    = (uint8_t)day;
    t.wday   = (uint8_t)wday;
    t.hour   = (uint8_t)hh;
    t.minute = (uint8_t)mm;
    t.second = (uint8_t)ss;

    if (hal_rtc_set_time(&t) != 0) {
        return -1;
    }
    os_printf(KERN_REPORT "weather: rtc <- %04u-%02u-%02u %02u:%02u:%02u (UTC+8)\r\n",
              t.year, t.month, t.day, t.hour, t.minute, t.second);
    return 0;
}

/* 正文是否已经到手：头部结束 + 含 '|' 的天气行。
 * 不检查行尾换行 —— wttr.in 的响应最后一行不一定带 '\n'，
 * 靠它判断会一直等到超时。 */
static int http_body_ready(void)
{
    const char *hdr_end = strstr(s_http, "\r\n\r\n");

    if (hdr_end == NULL) {
        return 0;
    }
    return (strchr(hdr_end + 4, '|') != NULL) ? 1 : 0;
}

static char s_stage[20] = "-";

const char *weather_stage(void) { return s_stage; }

static void stage_set(const char *s)
{
    strncpy(s_stage, s, sizeof(s_stage) - 1U);
    s_stage[sizeof(s_stage) - 1U] = '\0';
    os_printf("weather: stage=%s\r\n", s_stage);
}

/* 连 AP。成功返回 0。已连过就直接返回，省掉 CWJAP 的 3~8 秒。
 * 流程照产品版 bsp_esp8266.c：
 *   AT 探测(失败就硬复位) → ATE0 → CWMODE=1 → CWJAP */
static int wifi_join(void)
{
    if (s_ssid[0] == '\0') {
        strcpy(s_err, "no wifi config");
        return -1;
    }
    if (s_joined) {
        return 0;
    }

    stage_set("probe AT");
    {
        int pr = esp_at_probe();

        if (pr == -2) {
            return -2;
        }
        if (pr != 0) {
            strcpy(s_err, "no AT reply");
            return -1;
        }
    }

    /* 关回显，减少接收缓冲里的干扰 */
    (void)at_cmd("ATE0", "OK", NULL, 500);

    stage_set("set mode");
    {
        int mr = at_cmd("AT+CWMODE=1", "OK", "no change", 2500);

        if (mr == -2) {
            return -2;
        }
        if (mr != 1) {
            strcpy(s_err, "CWMODE failed");
            return -1;
        }
    }

    /* 不再先 CWQAP：产品版也没有这一步。已连同一个 AP 时 CWJAP 会直接回
     * OK，比"断开再连"快几秒；CWQAP 只在连别的 AP 时由模块自己处理。 */
    stage_set("join wifi");
    os_printf("weather: joining AP \"%s\" ...\r\n", s_ssid);

    {
        char cmd[128];
        uint32_t t0 = os_time();
        int r;

        snprintf(cmd, sizeof(cmd), "AT+CWJAP=\"%s\",\"%s\"", s_ssid, s_psk);
        r = at_cmd(cmd, "WIFI GOT IP", "OK", 15000);
        if (r == -2) {
            return -2;
        }
        if (r != 1) {
            s_joined = 0U;
            os_printf(KERN_WARN "weather: CWJAP %s after %lu ms: %.100s\r\n",
                      (r < 0) ? "rejected" : "timeout",
                      (unsigned long)(os_time() - t0), s_resp);
            strcpy(s_err, "wifi join failed");
            return -1;
        }
        os_printf(KERN_REPORT "weather: wifi connected in %lu ms\r\n",
                  (unsigned long)(os_time() - t0));
    }

    s_joined = 1U;
    os_printf(KERN_REPORT "weather: wifi connected\r\n");
    return 0;
}

/* 保证模块在 AT 命令态。
 * 上一轮若用过透传（CIPMODE=1）又没成功 +++，AT 会被当成 TCP 数据吞掉，
 * 切城市时表现就是一直 FETCHING。先试 AT，不行再 +++，再不行硬复位。 */
static int sleep_abort(uint32_t ms)
{
    while (ms > 0U) {
        uint32_t step = (ms > 50U) ? 50U : ms;

        if (fetch_aborted()) {
            strcpy(s_err, "aborted");
            return -2;
        }
        os_sleep_ms(step);
        ms -= step;
        hal_board_feed_watchdog();
    }
    return 0;
}

static int esp_ensure_at(void)
{
    int r = at_cmd("AT", "OK", NULL, 400);

    if (r == -2) {
        return -2;
    }
    if (r == 1) {
        s_at_ok = 1U;
        return 0;
    }

    stage_set("exit passthrough");
    if (sleep_abort(1100) != 0) {
        return -2;
    }
    if (esp_puts("+++") != 0) {
        strcpy(s_err, "uart tx stuck");
        return -1;
    }
    if (sleep_abort(1200) != 0) {
        return -2;
    }
    rx_flush();
    r = at_cmd("AT", "OK", NULL, 500);
    if (r == -2) {
        return -2;
    }
    if (r == 1) {
        s_at_ok = 1U;
        (void)at_cmd("AT+CIPMODE=0", "OK", NULL, 800);
        return 0;
    }

    s_at_ok = 0U;
    s_joined = 0U;
    stage_set("reset module");
    esp_hw_reset();
    r = esp_at_probe();
    if (r == -2) {
        return -2;
    }
    if (r != 0) {
        strcpy(s_err, "no AT reply");
        return -1;
    }
    (void)at_cmd("ATE0", "OK", NULL, 500);
    return 0;
}

/* 0 = AT+CIPSEND=<len>；1 = 模块处于多连接，要用 AT+CIPSEND=0,<len> */
static uint8_t s_mux;

static int tcp_start(uint8_t mux)
{
    if (mux) {
        return at_cmd("AT+CIPSTART=0,\"TCP\",\"wttr.in\",80", "CONNECT", NULL, 8000);
    }
    return at_cmd("AT+CIPSTART=\"TCP\",\"wttr.in\",80", "CONNECT", NULL, 8000);
}

static int tcp_open(void)
{
    int r;
    uint32_t t0 = os_time();
    int pass;

    /* 不要在这里发 AT+CIPMUX。部分固件一切这个命令就丢掉 IP，
     * 而 s_joined 还是 1，后面不再重新连 WiFi，于是每次抓天气都失败。 */
    (void)at_cmd("AT+CIPMODE=0", "OK", NULL, 800);
    (void)at_cmd("AT+CIPCLOSE", "OK", "CLOSED", 1000);
    if (sleep_abort(200) != 0) {
        return -2;
    }

    for (pass = 0; pass < 2; pass++) {
        r = tcp_start(s_mux);
        if (r == -2) {
            return -2;
        }
        if (r == 1) {
            break;
        }
        os_printf(KERN_WARN "weather: CIPSTART try %d: %.80s\r\n", pass, s_resp);
        /* 单连接语法被拒时，改用链接号 0（多连接模式）。 */
        if (!s_mux && strstr(s_resp, "ERROR") != NULL) {
            s_mux = 1U;
        }
        if (strstr(s_resp, "no ip") != NULL ||
            strstr(s_resp, "WIFI DISCONNECT") != NULL) {
            s_joined = 0U;
            r = wifi_join();
            if (r != 0) {
                return r;
            }
        }
        (void)at_cmd("AT+CIPCLOSE", "OK", "CLOSED", 800);
        if (sleep_abort(300) != 0) {
            return -2;
        }
    }
    if (r != 1) {
        os_printf(KERN_WARN "weather: CIPSTART %s after %lu ms: %.100s\r\n",
                  (r < 0) ? "failed" : "timeout",
                  (unsigned long)(os_time() - t0), s_resp);
        strcpy(s_err, (r < 0) ? "tcp connect failed" : "tcp timeout");
        return -1;
    }
    os_printf(KERN_REPORT "weather: tcp connected in %lu ms\r\n",
              (unsigned long)(os_time() - t0));
    return 0;
}

static int http_get(const char *city)
{
    char url[48];
    char req[192];
    char cmd[32];
    uint32_t start;
    uint16_t req_len;
    int n;
    int r;

    url_encode_city(city, url, sizeof(url));

    r = esp_ensure_at();
    if (r != 0) {
        return r;
    }
    r = wifi_join();
    if (r != 0) {
        return r;
    }

    stage_set("tcp connect");
    r = tcp_open();
    if (r != 0) {
        return r;
    }

    n = snprintf(req, sizeof(req),
                 "GET /%s?format=%%C|%%t|%%f|%%h|%%w|%%p|%%u&lang=en HTTP/1.0\r\n"
                 "Host: wttr.in\r\n"
                 "Connection: close\r\n"
                 "\r\n", url);
    if (n <= 0 || n >= (int)sizeof(req)) {
        strcpy(s_err, "request too long");
        return -1;
    }
    req_len = (uint16_t)n;

    stage_set("send request");
    if (s_mux) {
        snprintf(cmd, sizeof(cmd), "AT+CIPSEND=0,%u", (unsigned)req_len);
    } else {
        snprintf(cmd, sizeof(cmd), "AT+CIPSEND=%u", (unsigned)req_len);
    }
    /* 标准应答是 '>'。有的固件只回 OK，等不到 '>' 也会把后面的数据收走。 */
    r = at_cmd(cmd, ">", NULL, 1500);
    if (r != 1 && r != -2 && strstr(s_resp, "OK") != NULL && !at_failed(s_resp)) {
        r = 1;
    }
    if (r == -2) {
        return -2;
    }
    if (r != 1) {
        os_printf(KERN_WARN "weather: CIPSEND reply: %.80s\r\n", s_resp);
        strcpy(s_err, "CIPSEND failed");
        return -1;
    }
    if (sleep_abort(50) != 0) {
        return -2;
    }
    if (esp_puts(req) != 0) {
        strcpy(s_err, "uart tx stuck");
        return -1;
    }
    r = at_wait("SEND OK", NULL, 4000);
    if (r == -2) {
        return -2;
    }
    if (r != 1) {
        os_printf(KERN_WARN "weather: no SEND OK: %.80s\r\n", s_resp);
        strcpy(s_err, "send failed");
        return -1;
    }

    s_http_len = 0;
    s_http[0]  = '\0';
    if (s_resp_len > 0U) {
        uint16_t n = s_resp_len;
        if (n >= HTTP_BUF_SZ) {
            n = HTTP_BUF_SZ - 1U;
        }
        memcpy(s_http, s_resp, n);
        s_http[n] = '\0';
        s_http_len = n;
    }

    stage_set("download");
    start = os_time();
    {
        uint32_t spin = 0U;
        uint32_t last_rx = start;

        for (;;) {
            int c;

            if (fetch_aborted()) {
                strcpy(s_err, "aborted");
                (void)at_cmd("AT+CIPCLOSE", "OK", "CLOSED", 800);
                return -2;
            }

            c = rx_byte();
            if (c >= 0) {
                last_rx = os_time();
                if (s_http_len + 1U < HTTP_BUF_SZ) {
                    s_http[s_http_len++] = (char)c;
                    s_http[s_http_len]   = '\0';
                }
                /* CLOSED 可能比正文先到一截。正文里的 '|' 到了再停，
                 * 否则这次解析失败，界面还停在上一座城市。 */
                if (http_body_ready() && strstr(s_http, "CLOSED") != NULL) {
                    break;
                }
                if ((++spin & 0x1FU) == 0U) {
                    hal_board_feed_watchdog();
                    os_sleep_ms(1);
                }
            } else {
                hal_board_feed_watchdog();
                os_sleep_ms(2);
                if (http_body_ready() && (os_time() - last_rx) > 400U) {
                    break;
                }
            }
            if ((os_time() - start) > 12000U) {
                break;
            }
        }
    }

    stage_set("cleanup");
    (void)at_cmd("AT+CIPCLOSE", "OK", "CLOSED", 1500);
    (void)sleep_abort(200);

    if (s_http_len < 16U) {
        os_printf(KERN_WARN "weather: empty http (%u bytes)\r\n", (unsigned)s_http_len);
        strcpy(s_err, "empty reply");
        return -1;
    }

    (void)set_rtc_from_date_header();

    os_printf(KERN_REPORT "weather: http %u bytes: %.60s\r\n",
              (unsigned)s_http_len, s_http);
    return 0;
}

/* ---------------- 工作线程 ---------------- */

static int do_fetch(void)
{
    int r;

    s_err[0] = '\0';
    s_work_seq = s_req_seq;

    if (s_ssid[0] == '\0') {
        strcpy(s_err, "no wifi config");
        return -1;
    }
    r = http_get(s_city);
    if (r != 0) {
        return r;
    }
    parse_weather();
    if (!s_info.valid) {
        if (s_err[0] == '\0') {
            strcpy(s_err, "parse failed");
        }
        return -1;
    }
    os_printf(KERN_REPORT "weather: %s %s %dC\r\n",
              s_info.city, s_info.cond, (int)s_info.temp);
    stage_set("done");
    return 0;
}

/* 界面用这个数判断“有一次抓取结束了”，避免状态从 OK 回到 OK 时漏刷新。 */
static volatile uint32_t s_epoch;

uint32_t weather_epoch(void)
{
    return s_epoch;
}

/* 把一次抓取的结果写回共享状态，带 seq 检查 */
static void publish(uint32_t my_seq, int r)
{
    if (my_seq != s_req_seq || r == -2) {
        os_printf("weather: stale result dropped (seq %lu now %lu)\r\n",
                  (unsigned long)my_seq, (unsigned long)s_req_seq);
        return;
    }
    s_state = (r == 0) ? WEATHER_OK : WEATHER_FAIL;
    s_epoch++;
    if (r != 0) {
        os_printf(KERN_WARN "weather: fail: %s\r\n", s_err);
    }
}

static void weather_task(void *arg)
{
    (void)arg;

    if (s_ssid[0] != '\0') {
        /* 开机探测：模块可能停在上一轮的透传模式，必须先硬复位。 */
        os_printf("weather: boot: reset module\r\n");
        esp_hw_reset();
        if (esp_at_probe() != 0) {
            os_printf(KERN_WARN "weather: ESP8266 no reply "
                      "(USART3 PB10/PB11, CH_PD PE2, RST PG15)\r\n");
        } else {
            (void)at_cmd("ATE0", "OK", NULL, 500);
            os_printf(KERN_REPORT "weather: ESP8266 ready\r\n");
        }

        os_printf("weather: boot fetch for %s\r\n", s_city);
        s_req_seq++;
        s_state = WEATHER_FETCHING;
        if (s_wake != NULL) {
            (void)os_sem_give(s_wake);
        }
    } else {
        s_state = WEATHER_IDLE;
        os_printf("weather: no credentials, use \"wifi <ssid> <psk>\"\r\n");
    }

    for (;;) {
        /* FreeRTOS 的 xSemaphoreTake 成功返回 pdTRUE(1)，不是 OS_OK(0)。
         * 原来的判断把每次成功唤醒都当成失败 continue，导致只打印
         * "boot fetch"，永远进不到下面的 "fetch start"。 */
        if (os_sem_take(s_wake, OS_WAIT_FOREVER) != pdTRUE) {
            continue;
        }
        /* 抓取过程中用户又点了城市：不要等下一次信号量。
         * 二进制信号量只能记一次，第二次点击会丢唤醒，界面就停在 Fetching。 */
        for (;;) {
            uint32_t seq = s_req_seq;
            int r;

            os_printf("weather: fetch start seq=%lu city=%s\r\n",
                      (unsigned long)seq, s_city);
            r = do_fetch();
            if (seq != s_req_seq || r == -2) {
                os_printf("weather: newer city %s, fetch again\r\n", s_city);
                continue;
            }
            publish(seq, r);
            if (seq != s_req_seq) {
                continue;
            }
            break;
        }
    }
}

int weather_init(void)
{
    esp_gpio_init();
    esp_usart_init();

    /* 只做硬件准备，不做 AT 探测：weather_init() 由 UI 任务调用，
     * 而复位+探测最长要 20 多秒，会把第一帧界面拖住。
     * 探测放到 weather_task 里，界面照常启动。 */

    /* 凭据优先级：flash 里存的 > 编译期默认值 */
    if (weather_cred_load() != 0) {
        if (WEATHER_DEFAULT_SSID[0] != '\0') {
            weather_set_credentials(WEATHER_DEFAULT_SSID, WEATHER_DEFAULT_PSK);
            os_printf("weather: using built-in credentials for \"%s\"\r\n",
                      WEATHER_DEFAULT_SSID);
        }
    } else {
        os_printf("weather: creds from flash (ssid=\"%s\", city=\"%s\")\r\n",
                  s_ssid, s_city);
    }

    if (s_wake == NULL) {
        os_sem_init(s_wake);
    }
    s_state = WEATHER_IDLE;

    if (s_task == NULL) {
        /* 比 UI 高一档，避免 GIF 刷屏时把串口应答饿掉。 */
        s_task = os_task_spawn("weather", weather_task, NULL, 1600, TASK_PRIORITY_ABOVE_NORMAL);
    }
    return (s_task != NULL) ? 0 : -1;
}

int weather_has_credentials(void)
{
    return (s_ssid[0] != '\0') ? 1 : 0;
}

void weather_set_credentials(const char *ssid, const char *psk)
{
    if (ssid != NULL) {
        strncpy(s_ssid, ssid, sizeof(s_ssid) - 1U);
        s_ssid[sizeof(s_ssid) - 1U] = '\0';
    }
    if (psk != NULL) {
        strncpy(s_psk, psk, sizeof(s_psk) - 1U);
        s_psk[sizeof(s_psk) - 1U] = '\0';
    }
}

void weather_set_city(const char *city)
{
    if (city != NULL && city[0] != '\0') {
        strncpy(s_city, city, sizeof(s_city) - 1U);
        s_city[sizeof(s_city) - 1U] = '\0';
    }
}

const char *weather_get_city(void)   { return s_city; }

void weather_fetch_async(const char *city)
{
    if (city != NULL && city[0] != '\0') {
        weather_set_city(city);
    }
    s_info.valid = 0U;
    s_err[0]     = '\0';
    s_req_seq++;
    s_state      = WEATHER_FETCHING;
    os_printf("weather: queued %s seq=%lu\r\n", s_city, (unsigned long)s_req_seq);
    if (s_wake != NULL) {
        (void)os_sem_give(s_wake);
    }
}

weather_state_t weather_state(void)          { return s_state; }
const weather_info_t *weather_info(void)     { return &s_info; }
const char *weather_error(void)              { return s_err; }
