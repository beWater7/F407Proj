#include <stdio.h>
#include <string.h>
#include "node_tree.h"
#include "cJSON.h"
#include "safe_utils.h"
#include "lwip/def.h"
#include "lwip/apps/fs.h"
#include "lwip/altcp.h"
#include "lwip/altcp_tcp.h"
#include "httpd_structs.h"
#include "httpd.h"
#include "os_mutex.h"
#include "flash_manage.h"
#include "upgrade.h"
#include "node_tree.h"
#include "log.h"
#include "os_log.h"
#include "devConfig.h"
#if defined(CONFIG_APP_ESP8266)
#include "drv_esp8266.h"
#endif
#include "sntp_api.h"
#include "log.h"
#include "web_term.h"
#include "net_api.h"
#include "weather.h"
#include "hal_uart.h"

const char *http_header_strings[] = {
    [HTTP_OK] = "HTTP/1.1 200 OK\r\n",
    [HTTP_NOT_FOUND] = "HTTP/1.1 404 File not found\r\n",
    [HTTP_BAD_REQUEST] = "HTTP/1.1 400 Bad Request\r\n",
    [HTTP_NOT_IMPL] = "HTTP/1.1 501 Not Implemented\r\n"
};

const char *http_content_strings[] = {
    [HTTP_FILE_TYPE_LOG] = HTTP_CONTENT_DISPO_LOG,
    [HTTP_FILE_TYPE_JSON] = HTTP_HDR_JSON
};

#if !defined(CONFIG_APP_ESP8266)
static void getWeather(char *data, uint8_t len)
{
    if (!data || !len) {
        return;
    }
    data[0] = '\0';
}

static int getTemperature(void)
{
    return 0;
}
#endif

void format_uptime(uint64_t ms, char *buf, size_t buf_size);
u8_t http_send(struct altcp_pcb *pcb, struct http_state *hs);
err_t http_init_file(struct http_state *hs, struct fs_file *file, int is_09, const char *uri,
               u8_t tag_check, char *params);
uint8_t getCpuUsage(void);
uint8_t getMemUsage(void);

static node_t systems[];
static node_t log[];
static node_t logConfig[];
static node_t wifi[];
static node_t telnet_nodes[];

void sendCallback(void *conn, char *resp, HTTP_CODE code)
{
    struct http_state *hs = (struct http_state *)conn;
    cJSON *root = NULL;
    char *reply = NULL;
    char *body = resp;
    char *body_alloc = NULL;
    uint32 dwLen = 0;
    uint16 wHttpStatus = 0;
    uint16 wType = 0;
    const char *hdr;
    const char *ctype;

    CUSTOM_ASSERT(NULL == hs || NULL == hs->pcb, return);

    wHttpStatus = (uint16)GET_HTTP_STATUS(code);
    wType = (uint16)GET_HTTP_FILE_TYPE(code);
    if (0 == wHttpStatus) {
        wHttpStatus = HTTP_OK;
    }
    if (0 == wType) {
        wType = HTTP_FILE_TYPE_JSON;
    }

    if (NULL == body) {
        body_alloc = (char *)os_malloc(160);
        if (NULL == body_alloc) {
            return;
        }
        memset_s(body_alloc, 160, 0, 160);
        root = cJSON_CreateObject();
        if (NULL == root) {
            os_free(body_alloc);
            return;
        }
        cJSON_AddNumberToObject(root, "status", wHttpStatus);
        cJSON_AddStringToObject(root, "code", "0x00000000");
        cJSON_AddStringToObject(root, "errorMsg", (HTTP_OK == wHttpStatus) ? "ok" : "fail");
        cJSON_PrintPreallocated(root, body_alloc, 160, 0);
        cJSON_Delete(root);
        root = NULL;
        body = body_alloc;
    }

    hdr = http_header_strings[wHttpStatus];
    ctype = http_content_strings[wType];
    if (NULL == hdr) {
        hdr = "HTTP/1.1 200 OK\r\n";
    }
    if (NULL == ctype) {
        ctype = HTTP_HDR_JSON;
    }

    dwLen = 192U + (uint32)strlen(body);
    reply = (char *)os_malloc(dwLen);
    if (NULL == reply) {
        if (body_alloc) {
            os_free(body_alloc);
        }
        return;
    }
    memset_s(reply, dwLen, 0, dwLen);

    snprintf(reply, dwLen,
             "%s"
             "Connection: close\r\n"
             "%s"
             "Content-Length: %d\r\n"
             "\r\n"
             "%s",
             hdr, ctype, (int)strlen(body), body);

    altcp_write(hs->pcb, reply, (u16_t)strlen(reply), TCP_WRITE_FLAG_COPY);
    altcp_output(hs->pcb);

    os_free(reply);
    if (body_alloc) {
        os_free(body_alloc);
    }
}

/* 统一信封：{status, code, errorMsg, data}。data 所有权转给本函数。 */
static int protocol_send_json(struct http_state *hs, HTTP_CODE status,
                              const char *errmsg, cJSON *data)
{
    char *resp = NULL;
    cJSON *root = NULL;
    uint16_t st = (uint16_t)GET_HTTP_STATUS(status);
    HTTP_CODE code = status;

    CUSTOM_ASSERT(NULL == hs, {
        if (data) {
            cJSON_Delete(data);
        }
        return HTTP_BAD_REQUEST;
    });

    if (0 == st) {
        st = HTTP_OK;
    }
    if (!errmsg) {
        errmsg = (HTTP_OK == st) ? "ok" : "fail";
    }

    root = cJSON_CreateObject();
    if (!root) {
        if (data) {
            cJSON_Delete(data);
        }
        return HTTP_BAD_REQUEST;
    }
    cJSON_AddNumberToObject(root, "status", st);
    cJSON_AddStringToObject(root, "code", (HTTP_OK == st) ? "0" : "1");
    cJSON_AddStringToObject(root, "errorMsg", errmsg);
    if (data) {
        cJSON_AddItemToObject(root, "data", data);
        data = NULL;
    } else {
        cJSON_AddObjectToObject(root, "data");
    }

    resp = (char *)os_malloc(PROTOCOL_SEND_BUF_SIZE);
    if (!resp) {
        cJSON_Delete(root);
        return HTTP_BAD_REQUEST;
    }
    memset_s(resp, PROTOCOL_SEND_BUF_SIZE, 0, PROTOCOL_SEND_BUF_SIZE);
    if (!cJSON_PrintPreallocated(root, resp, PROTOCOL_SEND_BUF_SIZE, 0)) {
        cJSON_Delete(root);
        os_free(resp);
        return HTTP_BAD_REQUEST;
    }
    cJSON_Delete(root);

    hs->send_flag = 1;
    code = SET_HTTP_FILE_TYPE(st, HTTP_FILE_TYPE_JSON);
    sendCallback(hs, resp, code);
    os_free(resp);
    return (int)st;
}


int systemConfig(void *conn, void *args)
{
    printf("[%s:%d]\n",__FUNCTION__,__LINE__);
    return HTTP_OK;
}

/* GET/POST /protocol/system/weather — 天气地区选择 */
int systemWeather(void *conn, void *args)
{
    struct http_state *hs = (struct http_state *)conn;
    weather_loc_t loc;
    cJSON *data = NULL;

    (void)args;
    CUSTOM_ASSERT(NULL == hs, return HTTP_BAD_REQUEST);

    if (hs->http_method != METHOD_POST &&
        !(hs->pkt && hs->pkt[0] && (hs->pkt[0] == '{' || hs->pkt[0] == '['))) {
        memset(&loc, 0, sizeof(loc));
        if (getWeatherLocation(loc.city, sizeof(loc.city),
                               loc.lat, sizeof(loc.lat),
                               loc.lon, sizeof(loc.lon)) != RET_OK ||
            loc.city[0] == '\0') {
            snprintf(loc.city, sizeof(loc.city), "自动");
        }
        data = cJSON_CreateObject();
        if (!data) {
            return HTTP_BAD_REQUEST;
        }
        cJSON_AddStringToObject(data, "city", loc.city);
        cJSON_AddStringToObject(data, "lat", loc.lat);
        cJSON_AddStringToObject(data, "lon", loc.lon);
        {
            weather_loc_t al;
            if (weather_get_auto_location(&al) == 0) {
                cJSON_AddBoolToObject(data, "auto_resolved", 1);
                cJSON_AddStringToObject(data, "resolved_city", al.city);
                cJSON_AddStringToObject(data, "resolved_lat", al.lat);
                cJSON_AddStringToObject(data, "resolved_lon", al.lon);
            } else {
                cJSON_AddBoolToObject(data, "auto_resolved", 0);
            }
        }
        return protocol_send_json(hs, HTTP_OK, "ok", data);
    }

    {
        cJSON *root = cJSON_Parse(hs->pkt);
        cJSON *d;
        cJSON *city;
        cJSON *lat;
        cJSON *lon;
        if (!root) {
            return protocol_send_json(hs, HTTP_BAD_REQUEST, "JSON parse error", NULL);
        }
        d = cJSON_GetObjectItem(root, "data");
        if (!d) {
            d = root;
        }
        city = cJSON_GetObjectItem(d, "city");
        lat = cJSON_GetObjectItem(d, "lat");
        lon = cJSON_GetObjectItem(d, "lon");
        if (!city || !cJSON_IsString(city) || !city->valuestring) {
            cJSON_Delete(root);
            return protocol_send_json(hs, HTTP_BAD_REQUEST, "missing city", NULL);
        }
        if (strcmp(city->valuestring, "自动") != 0 &&
            strcmp(city->valuestring, "auto") != 0 &&
            (!lat || !cJSON_IsString(lat) || !lat->valuestring ||
             !lon || !cJSON_IsString(lon) || !lon->valuestring)) {
            cJSON_Delete(root);
            return protocol_send_json(hs, HTTP_BAD_REQUEST, "missing lat/lon", NULL);
        }
        if (weather_set_location(city->valuestring,
                                 (lat && cJSON_IsString(lat) && lat->valuestring) ? lat->valuestring : "",
                                 (lon && cJSON_IsString(lon) && lon->valuestring) ? lon->valuestring : "") != RET_OK) {
            cJSON_Delete(root);
            return protocol_send_json(hs, HTTP_BAD_REQUEST, "bad weather location", NULL);
        }
        data = cJSON_CreateObject();
        if (data) {
            cJSON_AddStringToObject(data, "city", city->valuestring);
            cJSON_AddStringToObject(data, "lat", (lat && cJSON_IsString(lat) && lat->valuestring) ? lat->valuestring : "");
            cJSON_AddStringToObject(data, "lon", (lon && cJSON_IsString(lon) && lon->valuestring) ? lon->valuestring : "");
        }
        cJSON_Delete(root);
        return protocol_send_json(hs, HTTP_OK, "accepted", data);
    }
}

/* GET /protocol/system/ota  — 升级状态(裁包/差分的地基)
 * 返回当前运行槽 active、新固件应写入的目标槽 target、以及 staging
 * (上次 upgrade 写入 PART_APP 的镜像)长度/CRC32。
 * 用途: host 据此"只发对侧槽那份"(裁包), 差分时用对侧槽旧版做 base 校验。
 * 数据源: ota_flag_t(PART_OTA) + ota_get_active_slot()。
 */
static int read_slot_state(uint32_t *len_out, uint32_t *crc_out)
{
    uint32_t crc = 0;

    /* 分区表里 PART_APP 即暂存区；镜像长度由 ota_flag.len 记录 */
    ota_flag_t flag;
    memset(&flag, 0, sizeof(flag));
    SPI_FLASH_READ(PART_OTA, 0, (uint8_t *)&flag, sizeof(flag));

    if (len_out) {
        *len_out = (flag.magic == OTA_FLAG_MAGIC) ? flag.len : 0;
    }
    if (crc_out) {
        if (flag.magic == OTA_FLAG_MAGIC) {
            /* ota_flag 记的是 staging 的 crc;若为 0 或 magic 异常,退回读扇区算 */
            crc = flag.crc32;
        }
        *crc_out = crc;
    }
    return (flag.magic == OTA_FLAG_MAGIC) ? 0 : -1;
}

int systemOtaStatus(void *conn, void *args)
{
    cJSON *data = NULL;
    struct http_state *hs = NULL;
    uint8_t active;
    uint8_t target;
    uint32_t slot_len = 0;
    uint32_t slot_crc = 0;
    int have_flag = 0;

    (void)args;
    hs = (struct http_state *)conn;
    CUSTOM_ASSERT(NULL == hs, return HTTP_BAD_REQUEST);

    active = ota_get_active_slot();   /* 0=APP1, 1=APP2 */
    target = (uint8_t)(1U - active);  /* 升级写入的是对侧槽 */

    data = cJSON_CreateObject();
    if (!data) {
        return HTTP_BAD_REQUEST;
    }

    have_flag = read_slot_state(&slot_len, &slot_crc);
    (void)have_flag;

    cJSON_AddNumberToObject(data, "active_app", active + 1);       /* 1 或 2 */
    cJSON_AddNumberToObject(data, "target_slot", target + 1);      /* 1 或 2 */
#if APP_DUAL_SLOT
    cJSON_AddNumberToObject(data, "dual", 1);
#else
    cJSON_AddNumberToObject(data, "dual", 0);
#endif
    cJSON_AddNumberToObject(data, "staging_len", (double)slot_len);
    cJSON_AddNumberToObject(data, "staging_crc32", (double)slot_crc);

    return protocol_send_json(hs, HTTP_OK, "ok", data);
}

/* 模块状态：ETH link/计数、ESP8266 状态机、USART1 收发计数。
 * 挂在 system/info 上，网页每 5 秒随 CPU/内存一起取，不新增请求。 */
static void add_modules_json(cJSON *data)
{
    cJSON *modules;
    cJSON *eth;
    cJSON *wifi;
    cJSON *uart;
    uint32_t rx = 0;
    uint32_t tx = 0;

    if (data == NULL) {
        return;
    }
    modules = cJSON_CreateObject();
    if (modules == NULL) {
        return;
    }

    eth = cJSON_CreateObject();
    if (eth != NULL) {
        net_get_stats(&rx, &tx);
        cJSON_AddNumberToObject(eth, "link", net_is_link_up());
        cJSON_AddNumberToObject(eth, "up", net_is_up());
        cJSON_AddNumberToObject(eth, "rx", (double)rx);
        cJSON_AddNumberToObject(eth, "tx", (double)tx);
        cJSON_AddItemToObject(modules, "eth", eth);
    }

    wifi = cJSON_CreateObject();
    if (wifi != NULL) {
#if defined(CONFIG_APP_ESP8266)
        cJSON_AddStringToObject(wifi, "state", ESP8266_WifiApplyStateStr());
#else
        cJSON_AddStringToObject(wifi, "state", "disabled");
#endif
        cJSON_AddItemToObject(modules, "wifi", wifi);
    }

    uart = cJSON_CreateObject();
    if (uart != NULL) {
        hal_uart_get_stats(&rx, &tx);
        cJSON_AddNumberToObject(uart, "rx", (double)rx);
        cJSON_AddNumberToObject(uart, "tx", (double)tx);
        cJSON_AddItemToObject(modules, "uart", uart);
    }

    cJSON_AddItemToObject(data, "modules", modules);
}

int systemInfo(void *conn, void *args)
{
    cJSON *data = NULL;
    char time_str[64] = {0};
    uint64_t ms_data = 0;
    struct http_state *hs = NULL;
    int8_t byCpuUsage = 0;
    int8_t byMemUsage = 0;

    (void)args;
    hs = (struct http_state *)conn;
    CUSTOM_ASSERT(NULL == hs, return HTTP_BAD_REQUEST);

    data = cJSON_CreateObject();
    if (!data) {
        return HTTP_BAD_REQUEST;
    }

    ms_data = sys_jiffies();
    format_uptime(ms_data, time_str, sizeof(time_str));
    cJSON_AddStringToObject(data, "uptime", time_str);

    byCpuUsage = (int8_t)getCpuUsage();
    if (byCpuUsage > 100) {
        byCpuUsage = 100;
    }
    cJSON_AddNumberToObject(data, "cpu_usage", byCpuUsage);

    byMemUsage = (int8_t)getMemUsage();
    if (byMemUsage > 100) {
        byMemUsage = 100;
    }
    cJSON_AddNumberToObject(data, "mem_usage", byMemUsage);
    cJSON_AddNumberToObject(data, "temperature", getTemperature());

    memset(time_str, 0, sizeof(time_str));
    getWeather(time_str, sizeof(time_str));
    cJSON_AddStringToObject(data, "weather", time_str);

    memset(time_str, 0, sizeof(time_str));
    print_timestamp(time_str);
    cJSON_AddStringToObject(data, "systime", time_str);

    {
        net_ipv4_t ip;
        net_ipv4_t mask;
        net_ipv4_t gw;
        char ipbuf[16] = "";
        if (net_get_ip(&ip, &mask, &gw) == 0) {
            net_ipv4_to_str(&ip, ipbuf, sizeof(ipbuf));
        }
        cJSON_AddStringToObject(data, "ip", ipbuf);
    }

    add_modules_json(data);
    {
        weather_src_t wsrc = WEATHER_SRC_NONE;
        const char *src = "none";
        weather_get(NULL, 0, NULL, &wsrc, NULL);
        if (wsrc == WEATHER_SRC_ETH) {
            src = "eth";
        } else if (wsrc == WEATHER_SRC_WIFI) {
            src = "wifi";
        }
        cJSON_AddStringToObject(data, "weather_src", src);
        cJSON_AddStringToObject(data, "time_src", src);
    }

    return protocol_send_json(hs, HTTP_OK, "ok", data);
}

/* GET /protocol/system/tasks —— 每个任务的 CPU 占用与栈使用率 */
#define SYSTEM_TASKS_MAX   24

int systemTasks(void *conn, void *args)
{
    struct http_state *hs = (struct http_state *)conn;
    cJSON *data = NULL;
    cJSON *tasks = NULL;
    static os_task_stat_t stats[SYSTEM_TASKS_MAX];
    int n;
    int i;

    (void)args;
    CUSTOM_ASSERT(NULL == hs, return HTTP_BAD_REQUEST);

    data = cJSON_CreateObject();
    if (!data) {
        return HTTP_BAD_REQUEST;
    }

    tasks = cJSON_CreateArray();
    if (!tasks) {
        cJSON_Delete(data);
        return HTTP_BAD_REQUEST;
    }

    n = os_task_stats(stats, SYSTEM_TASKS_MAX);
    for (i = 0; i < n; i++) {
        cJSON *item = cJSON_CreateObject();
        if (!item) {
            break;
        }
        cJSON_AddStringToObject(item, "name", stats[i].name);
        cJSON_AddNumberToObject(item, "cpu", stats[i].cpu_pct);
        cJSON_AddNumberToObject(item, "stack_used", stats[i].stack_used);
        cJSON_AddNumberToObject(item, "stack_size", stats[i].stack_size);
        cJSON_AddNumberToObject(item, "stack_pct", stats[i].stack_pct);
        cJSON_AddNumberToObject(item, "prio", stats[i].prio);
        cJSON_AddItemToArray(tasks, item);
    }
    cJSON_AddItemToObject(data, "tasks", tasks);

    return protocol_send_json(hs, HTTP_OK, "ok", data);
}


int logExport(void *conn, void *args)
{
    char *resp  = NULL;
    HTTP_CODE dwHttpCode = HTTP_OK;
    cJSON *root = NULL;
    cJSON *data = NULL;
    (void)data;
    char time_str[64] = {0};
    (void)time_str;
    struct http_state *hs = NULL;
    //char *log_str = NULL;

    hs = (struct http_state *)conn;
    CUSTOM_ASSERT(NULL == hs, return HTTP_BAD_REQUEST);

    resp = (char *)os_malloc(LOG_TEXT_MAX);
    CUSTOM_ASSERT(!resp, return HTTP_BAD_REQUEST);
    memset_s(resp, LOG_TEXT_MAX, 0, LOG_TEXT_MAX);

    // log_str = (char *)os_malloc(LOG_BUF_MAX_SIZE);
    // CUSTOM_ASSERT(!log_str, return RET_ERR);
    // memset_s(log_str, LOG_BUF_MAX_SIZE, 0, LOG_BUF_MAX_SIZE);

    /* /export 是整段文本，超过 TCP_SND_BUF(~5.8KB) 会被对端断开；
     * 网页端已改为分页查询导出，这里只保留最近的 4KB 供直接访问。 */
    readLogAll(resp, 4096);
    PROTOCOL_DEBUG("log_str:%s\n", resp);

    // snprintf(resp, LOG_BUF_MAX_SIZE + 256,
    // "HTTP/1.1 200 OK\r\n"
    // "Content-Type: text/plain\r\n"
    // "Content-Disposition: attachment; filename=\"system.log\"\r\n"
    // "Content-Length: %d\r\n"
    // "\r\n"
    // "%s",
    // strlen(log_str), log_str);

    PROTOCOL_DEBUG("dwLen:%d resp:%s\r\n", strlen(resp), resp);

    hs->send_flag = 1;
    dwHttpCode = SET_HTTP_FILE_TYPE(dwHttpCode, HTTP_FILE_TYPE_LOG);
    /* 发送自定义数据 */
    sendCallback(hs, resp, dwHttpCode);

    cJSON_Delete(root);   // 释放 cJSON 对象
    os_free(resp);
    //os_free(log_str);
    return HTTP_OK;
}


int logConfigV2(void *conn, void *args)
{
    HTTP_CODE dwHttpCode = HTTP_OK;
    struct http_state *hs = NULL;
    //char *json_str = NULL;
    cJSON *root = NULL;
    cJSON *status = NULL;

    hs = (struct http_state *)conn;
    CUSTOM_ASSERT(NULL == hs, return HTTP_BAD_REQUEST);

    PROTOCOL_DEBUG("[%s:%d] \n",__FUNCTION__,__LINE__);
    if(hs->pkt)
    {
        PROTOCOL_DEBUG("POST payload:%s \n", hs->pkt);
    }

    root = cJSON_Parse(hs->pkt);
    if (!root)
    {
        os_debug("JSON parse error\r\n");
        dwHttpCode = HTTP_BAD_REQUEST;
    }

    /* test */
    status = cJSON_GetObjectItem(root, "test");
    if (cJSON_IsNumber(status)) 
    {
        os_printf("test: %d\n", status->valueint);
    }
    else if(cJSON_IsString(status))
    {
        os_printf("test: %s\n", status->valuestring);
    }

    return dwHttpCode;
}


/*****************************************************
 * @fn       flash_partition_write
 * @brief    storage partition write
 * @note     N/A
 * @param    
 * @retval   N/A
 *****************************************************/
/*****************************************************
 * @fn       wifiConfig
 * @brief    /protocol/wifi/config  节点始终挂在树上；无 ESP8266 时回明确错误
 *****************************************************/
int wifiConfig(void *conn, void *args)
{
    struct http_state *hs = NULL;
    cJSON *payload = NULL;
    char nv_ssid[WIFI_SSID_MAX + 1];
    char nv_psk[WIFI_PSK_MAX + 1];

    (void)args;
    hs = (struct http_state *)conn;
    CUSTOM_ASSERT(NULL == hs, return HTTP_BAD_REQUEST);

    memset(nv_ssid, 0, sizeof(nv_ssid));
    memset(nv_psk, 0, sizeof(nv_psk));
    if (getWifiStaParam(nv_ssid, sizeof(nv_ssid), nv_psk, sizeof(nv_psk)) != RET_OK) {
        nv_ssid[0] = '\0';
        nv_psk[0] = '\0';
    }
#if defined(CONFIG_APP_ESP8266)
    /* 参数区还是空（升级后尚未迁完 / 未落盘）时，用 RAM 里正在用的凭据 */
    if (nv_ssid[0] == '\0' && getEsp8266Ssid() && getEsp8266Ssid()[0]) {
        strncpy(nv_ssid, getEsp8266Ssid(), WIFI_SSID_MAX);
        nv_ssid[WIFI_SSID_MAX] = '\0';
    }
    if (nv_psk[0] == '\0' && getEsp8266Psk() && getEsp8266Psk()[0]) {
        strncpy(nv_psk, getEsp8266Psk(), WIFI_PSK_MAX);
        nv_psk[WIFI_PSK_MAX] = '\0';
    }
#endif

    /* 有 JSON body 就当 POST（避免 method 位丢失时把配置请求当成查询） */
    if ((hs->http_method != METHOD_POST) &&
        !(hs->pkt && hs->pkt[0] && (hs->pkt[0] == '{' || hs->pkt[0] == '['))) {
        payload = cJSON_CreateObject();
        if (!payload) {
            return HTTP_BAD_REQUEST;
        }
#if defined(CONFIG_APP_ESP8266)
        cJSON_AddStringToObject(payload, "state", ESP8266_WifiApplyStateStr());
        cJSON_AddStringToObject(payload, "error", ESP8266_WifiApplyError());
#else
        cJSON_AddStringToObject(payload, "state", "disabled");
        cJSON_AddStringToObject(payload, "error", "");
#endif
        cJSON_AddStringToObject(payload, "ssid", nv_ssid);
        cJSON_AddBoolToObject(payload, "has_psk", nv_psk[0] != '\0');
#if defined(CONFIG_APP_ESP8266)
        {
            int rssi = 0;
            int channel = 0;
            unsigned char dhcp = 1;
            char ip[20] = {0};
            char gw[20] = {0};
            char mask[20] = {0};
            char ver[96] = {0};

            ESP8266_GetStatusRaw(&rssi, &channel,
                                 ip, sizeof(ip), gw, sizeof(gw),
                                 mask, sizeof(mask), ver, sizeof(ver), &dhcp);
            cJSON_AddNumberToObject(payload, "rssi", rssi);
            cJSON_AddNumberToObject(payload, "channel", channel);
            cJSON_AddBoolToObject(payload, "dhcp", dhcp != 0);
            cJSON_AddStringToObject(payload, "ip", ip);
            cJSON_AddStringToObject(payload, "gw", gw);
            cJSON_AddStringToObject(payload, "mask", mask);
            cJSON_AddStringToObject(payload, "at_version", ver);
        }
#endif
        return protocol_send_json(hs, HTTP_OK, "ok", payload);
    }

#if defined(CONFIG_APP_ESP8266)
    {
        cJSON *root = NULL;
        cJSON *data = NULL;
        cJSON *ssid = NULL;
        cJSON *psk = NULL;
        cJSON *item = NULL;
        const char *ssid_str = NULL;
        const char *psk_str = NULL;
        const char *ip_str = "";
        const char *gw_str = "";
        const char *mask_str = "";
        const char *dns_str = "";
        size_t ssid_len;
        size_t psk_len;
        int persist_ok;
        int use_dhcp = 1;

        if (NULL == hs->pkt || hs->pkt[0] == '\0') {
            os_debug("wifiConfig empty body method=%u recved=%lu\r\n",
                     (unsigned)hs->http_method, (unsigned long)hs->pkt_recved_len);
            return protocol_send_json(hs, HTTP_BAD_REQUEST, "empty body", NULL);
        }

        os_debug("wifiConfig POST method=%u body:%s\r\n",
                 (unsigned)hs->http_method, hs->pkt);
        root = cJSON_Parse(hs->pkt);
        if (!root) {
            return protocol_send_json(hs, HTTP_BAD_REQUEST, "JSON parse error", NULL);
        }

        data = cJSON_GetObjectItem(root, "data");
        if (!data) {
            data = root;
        }

        ssid = cJSON_GetObjectItem(data, "ssid");
        if (!ssid || !cJSON_IsString(ssid) || !ssid->valuestring) {
            cJSON_Delete(root);
            return protocol_send_json(hs, HTTP_BAD_REQUEST, "missing ssid", NULL);
        }
        ssid_str = ssid->valuestring;
        while (*ssid_str == ' ' || *ssid_str == '\t') {
            ssid_str++;
        }
        ssid_len = strlen(ssid_str);
        if (ssid_len == 0 || ssid_len > ESP8266_SSID_MAX) {
            cJSON_Delete(root);
            return protocol_send_json(hs, HTTP_BAD_REQUEST, "bad ssid", NULL);
        }

        /* 密码可选：留空表示沿用旧密码，不再要求每次回填明文 */
        psk = cJSON_GetObjectItem(data, "psk");
        if (!psk) {
            psk = cJSON_GetObjectItem(data, "password");
        }
        psk_str = NULL;
        if (psk && cJSON_IsString(psk) && psk->valuestring && psk->valuestring[0]) {
            psk_str = psk->valuestring;
            psk_len = strlen(psk_str);
            if (psk_len > ESP8266_PSK_MAX) {
                cJSON_Delete(root);
                return protocol_send_json(hs, HTTP_BAD_REQUEST, "bad psk", NULL);
            }
        } else {
            psk_len = strlen(nv_psk);
        }

        item = cJSON_GetObjectItem(data, "dhcp");
        if (item) {
            if (item->type == cJSON_True) {
                use_dhcp = 1;
            } else if (item->type == cJSON_False) {
                use_dhcp = 0;
            } else if (cJSON_IsNumber(item)) {
                use_dhcp = (item->valueint != 0) ? 1 : 0;
            } else if (cJSON_IsString(item) && item->valuestring) {
                use_dhcp = (item->valuestring[0] == '0' || item->valuestring[0] == 'f' ||
                            item->valuestring[0] == 'F') ? 0 : 1;
            }
        }
        item = cJSON_GetObjectItem(data, "ip");
        if (item && cJSON_IsString(item) && item->valuestring) {
            ip_str = item->valuestring;
        }
        item = cJSON_GetObjectItem(data, "gw");
        if (item && cJSON_IsString(item) && item->valuestring) {
            gw_str = item->valuestring;
        }
        item = cJSON_GetObjectItem(data, "mask");
        if (item && cJSON_IsString(item) && item->valuestring) {
            mask_str = item->valuestring;
        }
        item = cJSON_GetObjectItem(data, "dns");
        if (item && cJSON_IsString(item) && item->valuestring) {
            dns_str = item->valuestring;
        }
        if (!use_dhcp && (!ip_str[0] || !gw_str[0] || !mask_str[0])) {
            cJSON_Delete(root);
            return protocol_send_json(hs, HTTP_BAD_REQUEST,
                                      "static IP needs ip/gw/mask", NULL);
        }
        if (strlen(ip_str) > 19 || strlen(gw_str) > 19 ||
            strlen(mask_str) > 19 || strlen(dns_str) > 19) {
            cJSON_Delete(root);
            return protocol_send_json(hs, HTTP_BAD_REQUEST, "IP field too long", NULL);
        }

        setEsp8266Ssid((char *)ssid_str);
        if (psk_str) {
            setEsp8266Psk((char *)psk_str);
        }
        ESP8266_SetIpConfigRaw((unsigned char)use_dhcp, ip_str, gw_str, mask_str, dns_str);
        persist_ok = (ESP8266_WifiCredSave() == 0) ? 1 : 0;
        os_debug("wifiConfig: ssid_len=%u psk_len=%u dhcp=%d persist=%d\r\n",
                 (unsigned)ssid_len, (unsigned)psk_len, use_dhcp, persist_ok);
        ESP8266_RequestWifiReconfig();
        log_event(LOG_TYPE_OP, LOG_MOD_DEVCFG, "wifi config changed");

        payload = cJSON_CreateObject();
        if (payload) {
            cJSON_AddStringToObject(payload, "apply", "async");
            cJSON_AddStringToObject(payload, "ssid", getEsp8266Ssid());
            cJSON_AddBoolToObject(payload, "has_psk", getEsp8266Psk()[0] != '\0');
            cJSON_AddBoolToObject(payload, "dhcp", use_dhcp != 0);
            cJSON_AddStringToObject(payload, "state", ESP8266_WifiApplyStateStr());
            cJSON_AddNumberToObject(payload, "persist", persist_ok);
        }
        cJSON_Delete(root);
        return protocol_send_json(hs, HTTP_OK, "accepted", payload);
    }
#else
    return protocol_send_json(hs, HTTP_BAD_REQUEST, "ESP8266 disabled", NULL);
#endif
}

int logInfo(void *conn, void *args)
{
    printf("[%s:%d]\n",__FUNCTION__,__LINE__);
    return HTTP_OK;
}

int network(void *conn, void *args)
{
    printf("[%s:%d]\n",__FUNCTION__,__LINE__);
    return HTTP_OK;
}

int logInfoV2(void *conn, void *args)
{
    printf("[%s:%d]\n",__FUNCTION__,__LINE__);
    return HTTP_OK;
}



/* ==================== 日志查询（Web） ==================== */

/* POST /protocol/logManage/query
 * {"type":"event|operation|exception|all","offset":0,"limit":50} */
int logQuery(void *conn, void *args)
{
    struct http_state *hs = (struct http_state *)conn;
    cJSON *req = NULL;
    cJSON *data = NULL;
    cJSON *items = NULL;
    const char *tstr = "all";
    uint32_t offset = 0;
    uint32_t limit = 20;
    uint32_t total = 0;
    int type = -1;
    char *buf = NULL;
    const uint32_t cap = 24576u;

    (void)args;
    CUSTOM_ASSERT(NULL == hs, return HTTP_BAD_REQUEST);

    if (hs->pkt && hs->pkt[0]) {
        req = cJSON_Parse(hs->pkt);
        if (req) {
            cJSON *t = cJSON_GetObjectItem(req, "type");
            cJSON *o = cJSON_GetObjectItem(req, "offset");
            cJSON *l = cJSON_GetObjectItem(req, "limit");

            if (cJSON_IsString(t) && t->valuestring) {
                tstr = t->valuestring;
            }
            if (cJSON_IsNumber(o) && o->valuedouble >= 0) {
                offset = (uint32_t)o->valuedouble;
            }
            if (cJSON_IsNumber(l) && l->valuedouble > 0) {
                limit = (uint32_t)l->valuedouble;
            }
        }
    }
    if (strcmp(tstr, "event") == 0) {
        type = LOG_TYPE_EVENT;
    } else if (strcmp(tstr, "operation") == 0 || strcmp(tstr, "op") == 0) {
        type = LOG_TYPE_OP;
    } else if (strcmp(tstr, "exception") == 0 || strcmp(tstr, "exc") == 0) {
        type = LOG_TYPE_EXC;
    }
    if (limit == 0u) {
        limit = 20u;
    }
    /* 响应要能塞进 TCP_SND_BUF(≈5.8KB)：20 条最长日志也远小于它 */
    if (limit > 20u) {
        limit = 20u;
    }

    buf = (char *)os_malloc(cap);
    if (buf == NULL) {
        cJSON_Delete(req);
        return protocol_send_json(hs, HTTP_BAD_REQUEST, "oom", NULL);
    }
    if (log_query(type, offset, limit, buf, cap, &total) != 0) {
        os_free(buf);
        cJSON_Delete(req);
        return protocol_send_json(hs, HTTP_BAD_REQUEST, "log busy", NULL);
    }
    items = cJSON_Parse(buf);
    os_free(buf);

    data = cJSON_CreateObject();
    if (data == NULL) {
        if (items) {
            cJSON_Delete(items);
        }
        cJSON_Delete(req);
        return HTTP_BAD_REQUEST;
    }
    cJSON_AddNumberToObject(data, "total", (double)total);
    cJSON_AddNumberToObject(data, "offset", (double)offset);
    cJSON_AddNumberToObject(data, "limit", (double)limit);
    cJSON_AddItemToObject(data, "items", items ? items : cJSON_CreateArray());
    cJSON_Delete(req);
    return protocol_send_json(hs, HTTP_OK, "ok", data);
}

/* POST /protocol/logManage/stats */
int logStats(void *conn, void *args)
{
    struct http_state *hs = (struct http_state *)conn;
    uint32_t cnt[LOG_TYPE_MAX];
    cJSON *data = NULL;

    (void)args;
    CUSTOM_ASSERT(NULL == hs, return HTTP_BAD_REQUEST);
    if (log_stats(cnt) != 0) {
        return protocol_send_json(hs, HTTP_BAD_REQUEST, "log busy", NULL);
    }
    data = cJSON_CreateObject();
    if (data == NULL) {
        return HTTP_BAD_REQUEST;
    }
    cJSON_AddNumberToObject(data, "event", (double)cnt[LOG_TYPE_EVENT]);
    cJSON_AddNumberToObject(data, "operation", (double)cnt[LOG_TYPE_OP]);
    cJSON_AddNumberToObject(data, "exception", (double)cnt[LOG_TYPE_EXC]);
    cJSON_AddNumberToObject(data, "total",
                            (double)(cnt[LOG_TYPE_EVENT] + cnt[LOG_TYPE_OP] + cnt[LOG_TYPE_EXC]));
    return protocol_send_json(hs, HTTP_OK, "ok", data);
}

/* POST /protocol/logManage/reset */
int logReset(void *conn, void *args)
{
    struct http_state *hs = (struct http_state *)conn;

    (void)args;
    CUSTOM_ASSERT(NULL == hs, return HTTP_BAD_REQUEST);
    log_reset();
    log_event(LOG_TYPE_OP, LOG_MOD_SYS, "log reset");
    return protocol_send_json(hs, HTTP_OK, "ok", NULL);
}

/* 根节点数组 */
node_t root_node[] = {
    {"system", NULL, NULL, systems, METHOD_GET, "系统调用"},
    {"logManage", NULL, NULL, log, METHOD_GET, "日志"},
    {"network", network, NULL, NULL, METHOD_GET | METHOD_POST, "网络参数"},
    {"wifi", wifiConfig, NULL, wifi, METHOD_GET | METHOD_POST, "无线参数"},
    {"telnet", NULL, NULL, telnet_nodes, METHOD_GET | METHOD_POST, "终端"},
    {"/root_node", NULL, NULL, NULL, METHOD_GET, "hello"},
};

static node_t log[] = {
    {"export", logExport, root_node, NULL, METHOD_GET, NULL},
    {"config", NULL, root_node, logConfig, METHOD_GET, NULL},
    {"info", logInfo, root_node, NULL, METHOD_GET, NULL},
    {"query", logQuery, root_node, NULL, METHOD_GET | METHOD_POST, NULL},
    {"stats", logStats, root_node, NULL, METHOD_GET | METHOD_POST, NULL},
    {"reset", logReset, root_node, NULL, METHOD_POST, NULL},
    {"/logInfo",NULL, NULL, NULL, METHOD_GET, NULL},
};

static node_t systems[] = {
    {"config", systemConfig, root_node, NULL, METHOD_GET, NULL},
    {"info", systemInfo, root_node, NULL, METHOD_GET, NULL},
    {"tasks", systemTasks, root_node, NULL, METHOD_GET, NULL},
    {"weather", systemWeather, root_node, NULL, METHOD_GET | METHOD_POST, NULL},
    {"ota", systemOtaStatus, root_node, NULL, METHOD_GET, NULL},
    {"/system", NULL, NULL, NULL, METHOD_GET, NULL},
};

static const char *wifi_auth_name(unsigned ecn)
{
    switch (ecn) {
    case 0: return "开放";
    case 1: return "WEP";
    case 2: return "WPA";
    case 3: return "WPA2";
    case 4: return "WPA/WPA2";
    default: return "?";
    }
}

/* GET /protocol/wifi/scan  读上次结果；POST 让 esp8266 任务去扫，不在网页线程里等 AT */
static int wifiScan(void *conn, void *args)
{
    struct http_state *hs = (struct http_state *)conn;
    cJSON *payload = NULL;
    cJSON *arr = NULL;
    unsigned i;

    (void)args;
    if (hs == NULL) {
        return HTTP_BAD_REQUEST;
    }

#if !defined(CONFIG_APP_ESP8266)
    if (hs->http_method == METHOD_POST) {
        return protocol_send_json(hs, HTTP_OK, "esp8266 disabled", NULL);
    }
    payload = cJSON_CreateObject();
    if (!payload) {
        return HTTP_BAD_REQUEST;
    }
    cJSON_AddStringToObject(payload, "state", "disabled");
    cJSON_AddStringToObject(payload, "error", "");
    cJSON_AddItemToObject(payload, "aps", cJSON_CreateArray());
    return protocol_send_json(hs, HTTP_OK, "ok", payload);
#else
    {
        esp8266_ap_t aps[8];
        char err[40];
        const char *st;
        unsigned n;

        if (hs->http_method == METHOD_POST) {
            ESP8266_RequestWifiScan();
        }
        memset(err, 0, sizeof(err));
        st = ESP8266_WifiScanStateStr();
        n = ESP8266_WifiScanCopy(aps, 8, err, sizeof(err));
        payload = cJSON_CreateObject();
        if (!payload) {
            return HTTP_BAD_REQUEST;
        }
        cJSON_AddStringToObject(payload, "state", st ? st : "idle");
        cJSON_AddStringToObject(payload, "error", err);
        arr = cJSON_CreateArray();
        if (!arr) {
            cJSON_Delete(payload);
            return HTTP_BAD_REQUEST;
        }
        for (i = 0; i < n; i++) {
            cJSON *it = cJSON_CreateObject();
            if (!it) {
                continue;
            }
            cJSON_AddStringToObject(it, "ssid", aps[i].ssid);
            cJSON_AddNumberToObject(it, "rssi", aps[i].rssi);
            cJSON_AddStringToObject(it, "auth", wifi_auth_name(aps[i].ecn));
            cJSON_AddNumberToObject(it, "ch", aps[i].channel);
            cJSON_AddItemToArray(arr, it);
        }
        cJSON_AddItemToObject(payload, "aps", arr);
        return protocol_send_json(hs, HTTP_OK, "ok", payload);
    }
#endif
}

static node_t wifi[] = {
    {"config", wifiConfig, root_node, NULL, METHOD_GET | METHOD_POST, NULL},
    {"scan", wifiScan, root_node, NULL, METHOD_GET | METHOD_POST, NULL},
    {"/wifi", NULL, NULL, NULL, METHOD_GET, NULL},
};

/* 输出里可能有 0 和终端控制字节，JSON 字符串会截断，所以用十六进制。 */
static void bytes_to_hex(const unsigned char *src, unsigned n, char *dst)
{
    static const char hexd[] = "0123456789abcdef";
    unsigned i;

    for (i = 0; i < n; i++) {
        dst[i * 2U] = hexd[src[i] >> 4];
        dst[i * 2U + 1U] = hexd[src[i] & 0x0f];
    }
    dst[n * 2U] = '\0';
}

/* 十六进制 400 字节约 800 字符，加上信封仍低于 PROTOCOL_SEND_BUF_SIZE（1024）。 */
#define TELNET_OUT_RAW 400

/* POST /protocol/telnet/out  {"seq":N,"text":"..."}
 * text 是这次按键，和取输出放在同一次请求里。shell 在别的任务里跑，
 * 这次回复里通常还没有这些键的回显，页面会马上再取。 */
static int telnetOut(void *conn, void *args)
{
    struct http_state *hs = (struct http_state *)conn;
    cJSON *root = NULL;
    cJSON *data = NULL;
    cJSON *seqj = NULL;
    cJSON *textj = NULL;
    unsigned char raw[TELNET_OUT_RAW];
    char hex[TELNET_OUT_RAW * 2 + 1];
    uint32_t seq = 0;
    unsigned n;
    int skipped = 0;
    int busy = 0;

    (void)args;
    if (hs == NULL) {
        return HTTP_BAD_REQUEST;
    }
    if (hs->pkt && hs->pkt[0] == '{') {
        root = cJSON_Parse(hs->pkt);
        if (root) {
            seqj = cJSON_GetObjectItem(root, "seq");
            if (seqj && cJSON_IsNumber(seqj) && seqj->valuedouble >= 0) {
                seq = (uint32_t)seqj->valuedouble;
            }
            textj = cJSON_GetObjectItem(root, "text");
            if (textj && cJSON_IsString(textj) && textj->valuestring &&
                textj->valuestring[0]) {
                if (webterm_type(textj->valuestring,
                                 (unsigned)strlen(textj->valuestring)) != 0) {
                    busy = 1;
                }
            }
            cJSON_Delete(root);
        }
    }

    n = webterm_copy(&seq, raw, sizeof(raw), &skipped);
    bytes_to_hex(raw, n, hex);
    data = cJSON_CreateObject();
    if (!data) {
        return HTTP_BAD_REQUEST;
    }
    cJSON_AddNumberToObject(data, "seq", (double)seq);
    cJSON_AddStringToObject(data, "hex", hex);
    cJSON_AddNumberToObject(data, "skipped", skipped);
    cJSON_AddNumberToObject(data, "more", (n == sizeof(raw)) ? 1 : 0);
    if (busy) {
        cJSON_AddNumberToObject(data, "busy", 1);
    }
    return protocol_send_json(hs, HTTP_OK, "ok", data);
}

/* POST /protocol/telnet/in  {"text":"..."}  按键交给 shell 任务，不在本线程执行命令 */
static int telnetIn(void *conn, void *args)
{
    struct http_state *hs = (struct http_state *)conn;
    cJSON *root = NULL;
    cJSON *text = NULL;
    const char *s;
    unsigned left;

    (void)args;
    if (hs == NULL || hs->pkt == NULL || hs->pkt[0] == '\0') {
        return protocol_send_json(hs, HTTP_BAD_REQUEST, "empty body", NULL);
    }
    root = cJSON_Parse(hs->pkt);
    if (!root) {
        return protocol_send_json(hs, HTTP_BAD_REQUEST, "JSON parse error", NULL);
    }
    text = cJSON_GetObjectItem(root, "text");
    if (!text || !cJSON_IsString(text) || text->valuestring == NULL) {
        cJSON_Delete(root);
        return protocol_send_json(hs, HTTP_BAD_REQUEST, "missing text", NULL);
    }

    s = text->valuestring;
    left = (unsigned)strlen(s);
    if (left > 192U) {
        left = 192U;
    }
    while (left) {
        unsigned chunk = (left > 64U) ? 64U : left;

        if (webterm_type(s, chunk) != 0) {
            cJSON_Delete(root);
            return protocol_send_json(hs, HTTP_BAD_REQUEST, "busy", NULL);
        }
        s += chunk;
        left -= chunk;
    }
    cJSON_Delete(root);
    return protocol_send_json(hs, HTTP_OK, "ok", NULL);
}

static node_t telnet_nodes[] = {
    {"out", telnetOut, root_node, NULL, METHOD_GET | METHOD_POST, NULL},
    {"in", telnetIn, root_node, NULL, METHOD_POST, NULL},
    {"/telnet", NULL, NULL, NULL, METHOD_GET, NULL},
};

static node_t logConfig[] = {
    {"info", logInfoV2, log, NULL, METHOD_GET, NULL},
    {"test", logConfigV2, log, NULL, METHOD_GET, NULL},
    {"/system", NULL, NULL, NULL, METHOD_GET, NULL},
};


int protocol_callback(struct http_state *hs, uint32_t status)
{
    char *resp  = NULL;
    //char *json_str  = NULL;
    //uint32 dwLen = 0;
    cJSON *root = NULL;

    CUSTOM_ASSERT(NULL == hs, return RET_ERR);
    /* has send */
    if(hs->send_flag)
    {
        hs->send_flag = 0;
        return RET_OK;
    }
    resp = (char *)os_malloc(PROTOCOL_SEND_BUF_SIZE);
    CUSTOM_ASSERT(!resp, return RET_ERR);
    memset_s(resp, PROTOCOL_SEND_BUF_SIZE, 0, PROTOCOL_SEND_BUF_SIZE);

    // json_str = (char *)os_malloc(PROTOCOL_SEND_BUF_SIZE);
    // CUSTOM_ASSERT(!json_str, return RET_ERR);
    // memset_s(json_str, PROTOCOL_SEND_BUF_SIZE, 0, PROTOCOL_SEND_BUF_SIZE);
    status = GET_HTTP_STATUS(status);
    root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "status", status);
    cJSON_AddStringToObject(root, "code", (200 == status) ? "0" : "1");
    cJSON_AddStringToObject(root, "errorMsg", (200 == status)?"ok":"fail");
    /* json data to string(json_str) */
    cJSON_PrintPreallocated(root, resp, PROTOCOL_SEND_BUF_SIZE, 0);

    // snprintf(resp, PROTOCOL_SEND_BUF_SIZE, 
    //          "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: %d\r\n\r\n%s", 
    //          strlen(json_str), json_str);

    //dwLen = strlen(resp);
    //PROTOCOL_DEBUG("resp:%s dwLen:%d\r\n", resp, strlen(resp));
    PROTOCOL_DEBUG("resp:%s dwLen:%d\r\n", resp, strlen(resp));
    status = SET_HTTP_FILE_TYPE(status, HTTP_FILE_TYPE_JSON);
    sendCallback(hs, resp, status);

    cJSON_Delete(root); // 释放 cJSON 对象
    os_free(resp);
    //os_free(json_str);
    return RET_OK;
}


int processProtocol(void *conn, char *url)
{
    struct http_state *hs = NULL;
    CUSTOM_ASSERT(NULL == url, return RET_ERR);
    node_t *node = NULL;
    process system_process = NULL;
    HTTP_CODE dwHttpCode = 0;

    hs = (struct http_state*)conn;
    PROTOCOL_DEBUG("[%s:%d] url:%s \r\n",__FUNCTION__,__LINE__, url);

    url += strlen(XXX_PROTOCOL);
    system_process = getProcess(root_node, url, &node);
    if(NULL == system_process)
    {
        os_debug("no protocol handler for '%s' (after %s)\r\n", url, XXX_PROTOCOL);
        protocol_callback(hs, HTTP_NOT_FOUND);
        hs->http_method = 0;
        if (hs->pkt) {
            os_free(hs->pkt);
            hs->pkt = NULL;
        }
        return RET_ERR;
    }
    PROTOCOL_DEBUG("servicename:%s\r\n",node->servicename);
    if (node->method && hs->http_method &&
        ((node->method & hs->http_method) == 0)) {
        protocol_send_json(hs, HTTP_BAD_REQUEST, "method not allowed", NULL);
        hs->http_method = 0;
        if (hs->pkt) {
            os_free(hs->pkt);
            hs->pkt = NULL;
        }
        return RET_ERR;
    }
    dwHttpCode = (*system_process)(hs, NULL);
    protocol_callback(hs, dwHttpCode);

    hs->http_method = 0;
    if (hs->pkt) {
        os_free(hs->pkt);
        hs->pkt = NULL;
    }

    return RET_OK;
}


/* 根据url获取node和回调函数、基于一个前提：node有next节点就不能有回调函数
   获取节点需要传二级指针、传一级指针不行
*/
process getProcess(node_t *node, char *path, node_t **targetNode)
{
    char pathCopy[128] = {0};
    char *token = NULL;
    node_t *currentLevel = node;
    node_t *foundNode = NULL;

    if (!node || !path)
        return NULL;

    strncpy(pathCopy, path, sizeof(pathCopy) - 1);
    pathCopy[sizeof(pathCopy) - 1] = '\0';
    {
        char *q = strchr(pathCopy, '?');
        if (q) {
            *q = '\0';
        }
    }

    // 以 “/” 分割路径，如 logInfo/config/config
    token = strtok(pathCopy, "/");
    while (token && currentLevel)
    {
        foundNode = NULL;

        // 遍历当前层节点数组，匹配名字（以 '/' 开头的 servicename 为结束哨兵）
        while (currentLevel->servicename[0] && currentLevel->servicename[0] != '/')
        {
            if (strcmp(currentLevel->servicename, token) == 0)
            {
                foundNode = currentLevel;
                break;
            }
            currentLevel++;
        }

        if (!foundNode)
        {
            os_debug("no match node: %s\n", token);
            return NULL;
        }

        // 匹配到节点后，看是否是最后一级
        token = strtok(NULL, "/");
        if (!token)
        {
            // 最后一级 → 返回其 process
            if (foundNode->process)
            {
                *targetNode = foundNode;
                return foundNode->process;
            }
            else
            {
                os_debug("node has no service: %s\n", foundNode->servicename);
                return NULL;
            }
        }
        else
        {
            // 继续往下一级
            currentLevel = foundNode->nextnode;
        }
    }
    os_debug("no match node: %s\n", path);
    return NULL;
}

