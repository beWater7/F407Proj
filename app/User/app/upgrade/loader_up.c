/*
 * loader_up.c — 用 APP 内置的 loader blob 修复 SPI 上的 loader。
 *
 * 背景：板子没有 SWD，而旧 loader 通过 YMODEM 写 loader 时要把 blob 先放进
 * PSRAM，再校验头；本板 PSRAM 数据通路有问题，旧 loader 会判 header invalid。
 * 这里直接走底层 SPI Flash 驱动：手工写分区管理头 + blob，全程只用内部
 * SRAM 的栈缓冲，不经过 PSRAM/FreeRTOS/分区管理器。
 */
#include <stdint.h>
#include <string.h>

#include "shell_src.h"
#include "shell_control.h"
#include "loader_meta.h"
#include "bsp_spi_flash.h"
#include "crc.h"
#include "os_debug.h"
#include "stm32f4xx.h"

extern const uint8_t g_loader_blob[];
extern const uint32_t g_loader_blob_len;

#define PARTITION_MAGIC     0x55AA55AAu
#define LOADER_PART_SIZE    0x10000u    /* loader / loader_bk 各 64K */
#define LOADER_HDR_SECTOR   0x1000u     /* 分区管理头独占 4K */

/* 写一份 loader 分区：管理头(16B) 放在 base，blob 放在 base+0x1000。 */
static int loader_write_one(uint32_t base)
{
    uint8_t rec[16];
    uint8_t rb[256];
    uint32_t magic = PARTITION_MAGIC;
    uint32_t used = g_loader_blob_len;
    uint32_t seq = 1;
    uint32_t crc;
    uint32_t off;
    uint32_t step;
    uint32_t msp, reset;
    loader_header_t lh;

    /* 基本校验，避免把坏 blob 写进去。blob = [16B loader_header_t][loader.bin] */
    if (g_loader_blob_len < sizeof(loader_header_t) ||
        g_loader_blob_len > LOADER_MAX_SIZE + sizeof(loader_header_t)) {
        return -1;
    }
    memcpy(&lh, g_loader_blob, sizeof(lh));
    if (lh.magic != LOADER_HDR_MAGIC ||
        lh.size != g_loader_blob_len - sizeof(lh) ||
        crc32_checksum(g_loader_blob + sizeof(lh), lh.size) != lh.crc32) {
        return -1;
    }
    msp = *(const uint32_t *)(g_loader_blob + sizeof(lh));
    reset = *(const uint32_t *)(g_loader_blob + sizeof(lh) + 4);
    if (msp < LOADER_RAM_BASE || msp > 0x20020000u || (reset & 1u) == 0) {
        return -1;
    }

    /* 擦除整份 64K（16 个 4K 扇区） */
    for (step = 0; step < LOADER_PART_SIZE; step += 0x1000u) {
        SPI_FLASH_SectorErase(base + step);
        IWDG->KR = 0xAAAAu;
    }

    /* 分区管理头：magic/used_size/seq/crc32(前 12B) */
    memcpy(rec + 0, &magic, 4);
    memcpy(rec + 4, &used, 4);
    memcpy(rec + 8, &seq, 4);
    crc = crc32_checksum(rec, 12);
    memcpy(rec + 12, &crc, 4);
    SPI_FLASH_BufferWrite(base, rec, sizeof(rec));

    /* blob 本体（源在内部 Flash，直接按页写） */
    SPI_FLASH_BufferWrite(base + LOADER_HDR_SECTOR,
                          (uint8_t *)g_loader_blob, g_loader_blob_len);
    IWDG->KR = 0xAAAAu;

    /* 读回校验：管理头 + blob 全字节比对 */
    SPI_FLASH_BufferRead(base, rb, sizeof(rec));
    if (memcmp(rb, rec, sizeof(rec)) != 0) {
        return -2;
    }
    for (off = 0; off < g_loader_blob_len; off += step) {
        step = g_loader_blob_len - off;
        if (step > sizeof(rb)) {
            step = sizeof(rb);
        }
        SPI_FLASH_BufferRead(base + LOADER_HDR_SECTOR + off, rb, step);
        if (memcmp(rb, g_loader_blob + off, step) != 0) {
            return -3;
        }
        IWDG->KR = 0xAAAAu;
    }
    return 0;
}

/* 裸机写 loader（board_init 里调用，不依赖调度器/PSRAM）。
 * 先写备份，再写主份：主份写到一半掉电时 boot 还能用备份。 */
int loader_write_spi_bare(void)
{
    int r;

    os_debug("loaderup: writing %lu-byte blob to SPI (bare)...\r\n",
         (unsigned long)g_loader_blob_len);

    r = loader_write_one(LOADER_SPI_BACKUP_BASE);
    if (r != 0) {
        os_debug("loaderup: LOADER_BK write failed r=%d\r\n", r);
        return r;
    }
    os_debug("loaderup: LOADER_BK ok\r\n");

    r = loader_write_one(LOADER_SPI_ACTIVE_BASE);
    if (r != 0) {
        os_debug("loaderup: LOADER write failed r=%d\r\n", r);
        return r;
    }
    os_debug("loaderup: LOADER ok. Reset to run new loader.\r\n");
    return 0;
}

/* 串口命令（保留，正常运行时也可用；走分区管理器写） */
void loaderup_cmd(void *arg)
{
    int ret;

    (void)arg;
    printk("\r\nloaderup: writing %lu-byte loader blob to SPI...\r\n",
           (unsigned long)g_loader_blob_len);
    ret = loader_write_spi_bare();
    if (ret == 0) {
        printk("\r\nloaderup: OK. Reboot to run the new loader.\r\n");
    } else {
        printk("\r\nloaderup: FAIL ret=%d.\r\n", ret);
    }
    printk("%s", SHELL_PROMPT);
}
