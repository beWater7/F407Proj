/***************************************************************
 * @file    :  weather.c
 * @brief   :  天气/时间服务：ETH HTTP 优先，ESP8266 天气兜底
 ***************************************************************/
#include <stdio.h>
#include <string.h>
#include "weather.h"
#include "cJSON.h"
#include "os_mutex.h"
#include "os_task.h"
#include "os_debug.h"
#include "devConfig.h"
#include "net_api.h"
#include "hal_rtc.h"
#include "lwip/api.h"
#include "lwip/netbuf.h"
#include "lwip/dns.h"
#include "lwip/ip_addr.h"
#include "bsp_esp8266_test.h"
#if defined(CONFIG_APP_ESP8266)
/* 定义在 bsp_esp8266_test.c；不引 drv_esp8266.h，避免和 bsp 头里的 esp8266_ap_t 重复 */
void ESP8266_WeatherKick(void);
#endif

#define WEATHER_ETH_PERIOD_MS   (10UL * 60UL * 1000UL)
#define WEATHER_ETH_RETRY_MS    (60UL * 1000UL)
#define WEATHER_ETH_STALE_MS    (15UL * 60UL * 1000UL)

static os_mutex_t s_lock;
static char s_text[20];
static int s_temp;
static weather_src_t s_src;
static uint32_t s_last_ok;
static uint8_t s_eth_ok;
static uint32_t s_eth_ok_ms;
static uint8_t s_started;
static uint8_t s_refresh;
static uint8_t s_auto_valid;
static weather_loc_t s_auto_loc;
static uint32_t s_geo_next;

static void weather_lock_ensure(void)
{
    if (!s_lock) {
        os_mutex_init(s_lock);
    }
}

static const char *weather_code_cn(int code)
{
    switch (code) {
    case 0:  return "晴";
    case 1:  return "晴间多云";
    case 2:  return "多云";
    case 3:  return "阴";
    case 45:
    case 48: return "雾";
    case 51:
    case 53:
    case 55:
    case 56:
    case 57: return "毛毛雨";
    case 61:
    case 63:
    case 65:
    case 66:
    case 67: return "雨";
    case 71:
    case 73:
    case 75:
    case 77: return "雪";
    case 80:
    case 81:
    case 82: return "阵雨";
    case 85:
    case 86: return "阵雪";
    case 95: return "雷阵雨";
    case 96:
    case 99: return "雷暴冰雹";
    default: return "未知";
    }
}

/* Sakamoto: 0=周日 */
static int weather_wday(int y, int m, int d)
{
    static const int t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (m < 3) {
        y--;
    }
    return (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
}

/* Open-Meteo 的 time 是 Asia/Shanghai 本地时间，直接写 RTC。 */
static void weather_set_rtc_iso(const char *iso)
{
    int y, mo, d, h, mi, se = 0;
    hal_rtc_time_t r;

    if (!iso || sscanf(iso, "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &se) < 5) {
        return;
    }
    if (y < 2000 || mo < 1 || mo > 12 || d < 1 || d > 31 ||
        h < 0 || h > 23 || mi < 0 || mi > 59 || se < 0 || se > 59) {
        return;
    }
    memset(&r, 0, sizeof(r));
    r.year = (uint16_t)y;
    r.month = (uint8_t)mo;
    r.day = (uint8_t)d;
    r.wday = (uint8_t)weather_wday(y, mo, d);
    r.hour = (uint8_t)h;
    r.minute = (uint8_t)mi;
    r.second = (uint8_t)se;
    (void)hal_rtc_set_time(&r);
}

int weather_parse_json(const char *json, weather_src_t src)
{
    cJSON *root;
    cJSON *now;
    cJSON *temp;
    cJSON *code;
    cJSON *time;
    const char *text = NULL;
    int got = 0;

    if (!json) {
        return -1;
    }
    root = cJSON_Parse(json);
    if (!root) {
        return -1;
    }
    now = cJSON_GetObjectItem(root, "current_weather");
    if (!now) {
        cJSON_Delete(root);
        return -1;
    }

    temp = cJSON_GetObjectItem(now, "temperature");
    code = cJSON_GetObjectItem(now, "weathercode");
    time = cJSON_GetObjectItem(now, "time");

    weather_lock_ensure();
    os_mutex_lock(s_lock, OS_WAIT_FOREVER);
    if (temp && cJSON_IsNumber(temp)) {
        s_temp = (int)temp->valuedouble;
        got = 1;
    }
    if (code) {
        text = weather_code_cn(code->valueint);
        snprintf(s_text, sizeof(s_text), "%s", text);
        got = 1;
    }
    if (got) {
        s_src = src;
        s_last_ok = os_time();
        if (src == WEATHER_SRC_ETH) {
            s_eth_ok = 1;
            s_eth_ok_ms = s_last_ok;
        }
    }
    os_mutex_unlock(s_lock);

    if (time && time->valuestring) {
        weather_set_rtc_iso(time->valuestring);
    }
    cJSON_Delete(root);
    return got ? 0 : -1;
}

void weather_get(char *text, unsigned text_len, int *temp,
                 weather_src_t *src, uint32_t *last_ok_ms)
{
    weather_lock_ensure();
    os_mutex_lock(s_lock, OS_WAIT_FOREVER);
    if (text && text_len) {
        snprintf(text, text_len, "%s", s_text);
    }
    if (temp) {
        *temp = s_temp;
    }
    if (src) {
        *src = s_src;
    }
    if (last_ok_ms) {
        *last_ok_ms = s_last_ok;
    }
    os_mutex_unlock(s_lock);
}

int weather_eth_healthy(void)
{
    int ok;

    if (!net_is_link_up() || !net_is_up()) {
        return 0;
    }
    weather_lock_ensure();
    os_mutex_lock(s_lock, OS_WAIT_FOREVER);
    ok = s_eth_ok && (uint32_t)(os_time() - s_eth_ok_ms) < WEATHER_ETH_STALE_MS;
    os_mutex_unlock(s_lock);
    return ok;
}

void weather_notify_eth_fail(void)
{
    weather_lock_ensure();
    os_mutex_lock(s_lock, OS_WAIT_FOREVER);
    s_eth_ok = 0;
    os_mutex_unlock(s_lock);
#if defined(CONFIG_APP_ESP8266)
    ESP8266_WeatherKick();
#endif
}

void weather_get_location(weather_loc_t *loc)
{
    if (!loc) {
        return;
    }
    memset(loc, 0, sizeof(*loc));
    if (getWeatherLocation(loc->city, sizeof(loc->city),
                           loc->lat, sizeof(loc->lat),
                           loc->lon, sizeof(loc->lon)) != RET_OK ||
        loc->city[0] == '\0') {
        snprintf(loc->city, sizeof(loc->city), "自动");
    }
    if (strcmp(loc->city, "自动") == 0 || strcmp(loc->city, "auto") == 0) {
        if (s_auto_valid) {
            *loc = s_auto_loc;
        } else {
            snprintf(loc->city, sizeof(loc->city), "杭州");
            snprintf(loc->lat, sizeof(loc->lat), "30.25");
            snprintf(loc->lon, sizeof(loc->lon), "120.16");
        }
    }
}

int weather_get_auto_location(weather_loc_t *loc)
{
    if (!s_auto_valid || !loc) {
        return -1;
    }
    *loc = s_auto_loc;
    return 0;
}

void weather_request_refresh(void)
{
    s_refresh = 1;
}

int weather_set_location(const char *city, const char *lat, const char *lon)
{
    int r = setWeatherLocation(city, lat, lon);
    if (r == RET_OK) {
        if (strcmp(city, "自动") == 0 || strcmp(city, "auto") == 0) {
            s_auto_valid = 0;
        }
        weather_request_refresh();
#if defined(CONFIG_APP_ESP8266)
        ESP8266_WeatherKick();
#endif
    }
    return r;
}

/* 公网出口 IP 定位：ip-api.com，HTTP，固定 IP 避免依赖 DNS。 */
static int weather_ip_geo(void)
{
    ip_addr_t addr;
    struct netconn *conn;
    struct netbuf *nb;
    char req[160];
    char *resp;
    const int cap = 1024;
    int total = 0;
    char *body;
    char *js;
    char *je;
    cJSON *root;
    cJSON *status;
    cJSON *city;
    cJSON *lat;
    cJSON *lon;
    int ok = -1;

    if (!net_is_link_up() || !net_is_up()) {
        return -1;
    }
    if (!ipaddr_aton("208.95.112.1", &addr)) {
        return -1;
    }
    conn = netconn_new(NETCONN_TCP);
    if (!conn) {
        return -1;
    }
    netconn_set_recvtimeout(conn, 6000);
    netconn_set_sendtimeout(conn, 5000);
    if (netconn_connect(conn, &addr, 80) != ERR_OK) {
        netconn_delete(conn);
        return -1;
    }
    snprintf(req, sizeof(req),
             "GET /json/?fields=status,city,lat,lon HTTP/1.1\r\n"
             "Host: ip-api.com\r\n"
             "User-Agent: STM32F407\r\n"
             "Connection: close\r\n\r\n");
    if (netconn_write(conn, req, strlen(req), NETCONN_COPY) != ERR_OK) {
        netconn_close(conn);
        netconn_delete(conn);
        return -1;
    }
    resp = (char *)os_malloc((size_t)cap);
    if (!resp) {
        netconn_close(conn);
        netconn_delete(conn);
        return -1;
    }
    resp[0] = '\0';
    while (netconn_recv(conn, &nb) == ERR_OK) {
        u16_t n;
        if (total >= cap - 1) {
            netbuf_delete(nb);
            break;
        }
        n = netbuf_copy(nb, resp + total, (u16_t)(cap - 1 - total));
        total += n;
        resp[total] = '\0';
        netbuf_delete(nb);
    }
    netconn_close(conn);
    netconn_delete(conn);

    if (total > 0 && strstr(resp, " 200 ") != NULL) {
        body = strstr(resp, "\r\n\r\n");
        if (body) {
            body += 4;
            js = strchr(body, '{');
            je = strrchr(body, '}');
            if (js && je && je > js) {
                je[1] = '\0';
                root = cJSON_Parse(js);
                if (root) {
                    status = cJSON_GetObjectItem(root, "status");
                    city = cJSON_GetObjectItem(root, "city");
                    lat = cJSON_GetObjectItem(root, "lat");
                    lon = cJSON_GetObjectItem(root, "lon");
                    if (status && cJSON_IsString(status) &&
                        strcmp(status->valuestring, "success") == 0 &&
                        city && cJSON_IsString(city) && city->valuestring &&
                        lat && lon) {
                        memset(&s_auto_loc, 0, sizeof(s_auto_loc));
                        snprintf(s_auto_loc.city, sizeof(s_auto_loc.city), "%s",
                                 city->valuestring);
                        snprintf(s_auto_loc.lat, sizeof(s_auto_loc.lat), "%.4f",
                                 lat->valuedouble);
                        snprintf(s_auto_loc.lon, sizeof(s_auto_loc.lon), "%.4f",
                                 lon->valuedouble);
                        s_auto_valid = 1;
                        ok = 0;
                    }
                    cJSON_Delete(root);
                }
            }
        }
    }
    os_free(resp);
    return ok;
}

static void weather_ensure_dns(void)
{
    net_ipv4_t ip, mask, gw;
    ip_addr_t d;

    /* 首选网关（Windows ICS 的 DNS 代理），再备用公共 DNS。
     * DNS 解析只认 server[0]，必须保证 0 号不是 0.0.0.0。 */
    if (net_get_ip(&ip, &mask, &gw) == 0 &&
        (gw.addr[0] || gw.addr[1] || gw.addr[2] || gw.addr[3])) {
        IP4_ADDR(&d, gw.addr[0], gw.addr[1], gw.addr[2], gw.addr[3]);
        dns_setserver(0, &d);
    } else {
        IP4_ADDR(&d, 223, 5, 5, 5);
        dns_setserver(0, &d);
    }
    IP4_ADDR(&d, 223, 5, 5, 5);
    dns_setserver(1, &d);
    IP4_ADDR(&d, 114, 114, 114, 114);
    dns_setserver(2, &d);
}

/* 轻量 HTTP GET：只用于小 JSON，响应上限 4KB。 */
static int eth_http_get_weather(void)
{
    ip_addr_t addr;
    struct netconn *conn;
    struct netbuf *nb;
    char req[256];
    char *resp;
    const int cap = 4096;
    int total = 0;
    int ok = -1;
    char *body;
    char *js;
    char *je;
    err_t err;

    if (!net_is_link_up() || !net_is_up()) {
        return -1;
    }
    weather_ensure_dns();
    err = netconn_gethostbyname(WEATHER_SERVER, &addr);
    if (err != ERR_OK) {
        os_printf("weather: dns fail %d\r\n", (int)err);
        return -1;
    }

    conn = netconn_new(NETCONN_TCP);
    if (!conn) {
        return -1;
    }
    netconn_set_recvtimeout(conn, 8000);
    netconn_set_sendtimeout(conn, 5000);
    err = netconn_connect(conn, &addr, 80);
    if (err != ERR_OK) {
        netconn_delete(conn);
        return -1;
    }

    {
        weather_loc_t loc;
        weather_get_location(&loc);
        snprintf(req, sizeof(req),
                 "GET /v1/forecast?latitude=%s&longitude=%s&current_weather=true"
                 "&timezone=Asia%%2FShanghai HTTP/1.1\r\n"
                 "Host: %s\r\n"
                 "User-Agent: STM32F407\r\n"
                 "Connection: close\r\n"
                 "\r\n",
                 loc.lat, loc.lon, WEATHER_SERVER);
    }
    if (netconn_write(conn, req, strlen(req), NETCONN_COPY) != ERR_OK) {
        netconn_close(conn);
        netconn_delete(conn);
        return -1;
    }

    resp = (char *)os_malloc((size_t)cap);
    if (!resp) {
        netconn_close(conn);
        netconn_delete(conn);
        return -1;
    }
    resp[0] = '\0';

    while (netconn_recv(conn, &nb) == ERR_OK) {
        u16_t n;
        if (total >= cap - 1) {
            netbuf_delete(nb);
            break;
        }
        n = netbuf_copy(nb, resp + total, (u16_t)(cap - 1 - total));
        total += n;
        resp[total] = '\0';
        netbuf_delete(nb);
    }
    netconn_close(conn);
    netconn_delete(conn);

    if (total > 0 && strstr(resp, " 200 ") != NULL) {
        body = strstr(resp, "\r\n\r\n");
        if (body) {
            body += 4;
            js = strchr(body, '{');
            je = strrchr(body, '}');
            if (js && je && je > js) {
                je[1] = '\0';
                if (weather_parse_json(js, WEATHER_SRC_ETH) == 0) {
                    ok = 0;
                }
            }
        }
    }
    os_free(resp);
    return ok;
}

static void weather_task(void *arg)
{
    uint32_t next = 0;
    uint8_t was_ok = 0;

    (void)arg;
    for (;;) {
        uint32_t now = os_time();

        if (s_refresh) {
            s_refresh = 0;
            next = 0;
        }
        if (net_is_link_up() && net_is_up()) {
            weather_loc_t wl;
            weather_get_location(&wl);
            if ((strcmp(wl.city, "自动") == 0 || strcmp(wl.city, "auto") == 0) &&
                !s_auto_valid && now >= s_geo_next) {
                if (weather_ip_geo() != 0) {
                    s_geo_next = now + 60000UL;
                }
            }
            if (now >= next) {
                if (eth_http_get_weather() == 0) {
                    next = now + WEATHER_ETH_PERIOD_MS;
                    was_ok = 1;
                } else {
                    weather_notify_eth_fail();
                    next = now + WEATHER_ETH_RETRY_MS;
                    was_ok = 0;
                }
            }
        } else {
            if (was_ok) {
                weather_notify_eth_fail();
                was_ok = 0;
            }
            next = now + 5000UL;
        }
        os_sleep_ms(1000);
    }
}

void weather_start(void)
{
    if (s_started) {
        return;
    }
    s_started = 1;
    weather_lock_ensure();
    if (os_task_spawn("weather", weather_task, NULL, 1024,
                      TASK_PRIORITY_BELOW_NORMAL) == NULL) {
        s_started = 0;
        os_debug("weather task create fail\r\n");
    }
}
