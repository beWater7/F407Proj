/**
 * lv_port_mem.c — LVGL 内存后端
 *
 * FreeRTOS 的 heap_4 在外部 PSRAM（ucHeap，960KB），比内部 SRAM 富裕得多。
 * heap_4 没有 realloc，也没有 "usable size"，所以这里在每个块前面加 8 字节
 * 长度头，自己实现 malloc/free/realloc。
 */

#include "lvgl.h"
#include "os_task.h"

#include <string.h>

#define LV_MEM_HDR 8U

void *lv_malloc_core(size_t size)
{
    uint8_t *p;

    if (size == 0U) {
        return NULL;
    }
    p = (uint8_t *)os_mem_alloc(size + LV_MEM_HDR);
    if (p == NULL) {
        return NULL;
    }
    *(uint32_t *)p = (uint32_t)size;
    return p + LV_MEM_HDR;
}

void lv_free_core(void *p)
{
    if (p != NULL) {
        os_mem_free((uint8_t *)p - LV_MEM_HDR);
    }
}

void *lv_realloc_core(void *p, size_t new_size)
{
    uint8_t *base;
    uint32_t old_size;
    void    *np;

    if (p == NULL) {
        return lv_malloc_core(new_size);
    }
    if (new_size == 0U) {
        lv_free_core(p);
        return NULL;
    }

    base     = (uint8_t *)p - LV_MEM_HDR;
    old_size = *(uint32_t *)base;

    np = lv_malloc_core(new_size);
    if (np == NULL) {
        return NULL;
    }
    memcpy(np, p, (old_size < new_size) ? old_size : new_size);
    lv_free_core(p);
    return np;
}

/* 自定义分配器不需要额外的初始化；留个空实现满足 LVGL 的调用 */
void lv_mem_init(void)
{
}
