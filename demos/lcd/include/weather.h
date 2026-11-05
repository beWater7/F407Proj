#ifndef WEATHER_H
#define WEATHER_H

#include <stdint.h>

/* 编译期凭据：优先用本地未提交的 weather_secrets.h */
#if defined(__has_include)
#  if __has_include("weather_secrets.h")
#    include "weather_secrets.h"
#  endif
#endif
#ifndef WEATHER_DEFAULT_SSID
#define WEATHER_DEFAULT_SSID  ""
#endif
#ifndef WEATHER_DEFAULT_PSK
#define WEATHER_DEFAULT_PSK   ""
#endif
#ifndef WEATHER_DEFAULT_CITY
#define WEATHER_DEFAULT_CITY  "Hangzhou"
#endif

/* 天气状态 */
typedef enum {
    WEATHER_IDLE = 0,
    WEATHER_FETCHING,
    WEATHER_OK,
    WEATHER_FAIL,
} weather_state_t;

typedef struct {
    char     city[16];
    char     cond[20];
    int16_t  temp;        /* 摄氏度 */
    int16_t  feels;
    int16_t  humidity;    /* % */
    int16_t  pressure;    /* hPa */
    int16_t  uv;
    int16_t  wind_x10;    /* km/h * 10 */
    uint8_t  valid;
} weather_info_t;

/* 初始化 USART3 + 收包中断 + 工作线程。返回 0 成功。 */
int  weather_init(void);

/* 设置 WiFi / 城市。凭据只在 RAM 里，掉电回到编译期默认值。 */
void weather_set_credentials(const char *ssid, const char *psk);
void weather_set_city(const char *city);
const char *weather_get_city(void);

/* 触发一次抓取（非阻塞）。状态通过 weather_state() 查询。 */
void weather_fetch_async(const char *city);

weather_state_t      weather_state(void);
/* 每成功发布一次结果（成功或失败）加 1。界面用它发现“又抓完了”。 */
uint32_t             weather_epoch(void);
const weather_info_t *weather_info(void);
const char          *weather_error(void);

/* 内置城市表，界面用来做选择 */
int                 weather_city_count(void);
const char         *weather_city_at(int idx);

/* 凭据持久化（SPI flash 的 PART_CUSTOM 数据区）。
 * load 成功返回 0，并把 ssid/psk/city 覆盖到当前配置。 */
int  weather_cred_load(void);
int  weather_cred_save(void);
int  weather_has_credentials(void);

/* 当前抓取阶段（"wifi" / "tcp" / "http" ...），界面用来显示进度 */
const char *weather_stage(void);

#endif
