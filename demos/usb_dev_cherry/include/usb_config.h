/*
 * usb_config.h — CherryUSB 的工程配置（仅本 demo 使用）
 *
 * 对照上游根目录的 cherryusb_config_template.h 裁剪而来。
 * 升级 CherryUSB 时先 diff 一遍模板，确认没有新增未定义的 CONFIG_*。
 */
#ifndef CHERRYUSB_CONFIG_H
#define CHERRYUSB_CONFIG_H

/* USB 日志走独立的中断安全输出（platform/.../usb_cherry_log.c）。
 * 不能用 os_printf：它在 ISR 里会去 take 互斥量，FreeRTOS 不允许。 */
void usb_cherry_log(const char *fmt, ...);
#define CONFIG_USB_PRINTF(...)  usb_cherry_log(__VA_ARGS__)

/* 0=error 1=warn 2=info 3=log。首次上板建议 info，确认枚举正常后再降到 1 */
#ifndef CONFIG_USB_DBG_LEVEL
#define CONFIG_USB_DBG_LEVEL    2
#endif

/* F407 没有 D-Cache，不需要把缓冲放到 .noncacheable 段。
 * 上游模板默认会放到自定义段，而本工程的链接脚本里没有这个段。 */
#define USB_NOCACHE_RAM_SECTION
#define CONFIG_USB_ALIGN_SIZE   4

/* ---------------- device ---------------- */
#ifndef CONFIG_USBDEV_MAX_BUS
#define CONFIG_USBDEV_MAX_BUS   1
#endif

/* 控制传输的 EP0 处理缓冲区 */
#ifndef CONFIG_USBDEV_REQUEST_BUFFER_LEN
#define CONFIG_USBDEV_REQUEST_BUFFER_LEN 512
#endif

/* EP0 默认在中断里处理（上游模板就没开 CONFIG_USBDEV_EP0_THREAD）。
 * 如果以后打开这个线程，优先级映射见 osal/usb_osal_freertos.c：
 * 实际 FreeRTOS 优先级 = configMAX_PRIORITIES - 1 - prio，本工程上限 8，
 * 所以 prio 必须 <= 7，否则 configASSERT。 */
// #define CONFIG_USBDEV_EP0_THREAD
#ifndef CONFIG_USBDEV_EP0_PRIO
#define CONFIG_USBDEV_EP0_PRIO      4
#endif
#ifndef CONFIG_USBDEV_EP0_STACKSIZE
#define CONFIG_USBDEV_EP0_STACKSIZE 4096
#endif

/* MSC 默认在端点回调（中断上下文）里处理，不开线程。
 * 开这个宏会额外起一个 usbd_msc 线程，优先级同样受上面的映射约束。 */
// #define CONFIG_USBDEV_MSC_THREAD
#ifndef CONFIG_USBDEV_MSC_PRIO
#define CONFIG_USBDEV_MSC_PRIO      4
#endif
#ifndef CONFIG_USBDEV_MSC_STACKSIZE
#define CONFIG_USBDEV_MSC_STACKSIZE 4096
#endif

#ifndef CONFIG_USBDEV_MSC_MAX_LUN
#define CONFIG_USBDEV_MSC_MAX_LUN   1
#endif
#ifndef CONFIG_USBDEV_MSC_MAX_BUFSIZE
#define CONFIG_USBDEV_MSC_MAX_BUFSIZE 512
#endif
#ifndef CONFIG_USBDEV_MSC_MANUFACTURER_STRING
#define CONFIG_USBDEV_MSC_MANUFACTURER_STRING "EmbedFire"
#endif
#ifndef CONFIG_USBDEV_MSC_PRODUCT_STRING
#define CONFIG_USBDEV_MSC_PRODUCT_STRING      "F407 RAM Disk"
#endif
#ifndef CONFIG_USBDEV_MSC_VERSION_STRING
#define CONFIG_USBDEV_MSC_VERSION_STRING      "1.00"
#endif

/* osal/usb_osal_freertos.c 用这个宏做线程优先级的断言上界。
 * device-only 构建里它不控制任何 host 行为，但不能不定义。 */
#ifndef CONFIG_USBHOST_PSC_PRIO
#define CONFIG_USBHOST_PSC_PRIO     7
#endif

#endif /* CHERRYUSB_CONFIG_H */
