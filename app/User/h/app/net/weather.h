/***************************************************************
 * @file    :  weather.h
 * @brief   :  天气/时间服务：ETH 优先，ESP8266 兜底
 ***************************************************************/
#ifndef __WEATHER_H__
#define __WEATHER_H__

#include <stdint.h>

typedef enum {
    WEATHER_SRC_NONE = 0,
    WEATHER_SRC_ETH,
    WEATHER_SRC_WIFI,
} weather_src_t;

typedef struct {
    char city[16];
    char lat[12];
    char lon[12];
} weather_loc_t;

/* 解析 Open-Meteo current_weather JSON，更新天气/温度/RTC。
 * 返回 0 成功，-1 失败。 */
int weather_parse_json(const char *json, weather_src_t src);

/* 读取最近一次有效天气。参数可为 NULL。 */
void weather_get(char *text, unsigned text_len, int *temp,
                 weather_src_t *src, uint32_t *last_ok_ms);

/* 有线链路是否健康（link up + 最近 15 分钟内 ETH 拉取成功）。 */
int weather_eth_healthy(void);

/* ETH 拉取失败/链路断开时调用：允许 ESP8266 立即兜底。 */
void weather_notify_eth_fail(void);

/* 启动天气任务（每 10 分钟 ETH 拉取一次，失败回退 WiFi）。 */
void weather_start(void);

/* 天气地区（存 config，默认杭州） */
void weather_get_location(weather_loc_t *loc);
int weather_get_auto_location(weather_loc_t *loc);
int weather_set_location(const char *city, const char *lat, const char *lon);
void weather_request_refresh(void);

#endif /* __WEATHER_H__ */
