/**
 * flash_part_table.c — SPI / 内部 Flash 分区表与初始化
 *
 * 这些定义原先散落在 app/User/app/main.c 里。LCD 演示固件（demos/lcd）
 * 也要用同一份分区表读写媒体区，如果各自复制一份，改布局时必然漏改。
 * 所以搬到这里，由产品固件和演示固件共同链接。
 *
 * 布局的单一来源仍然是 platform/boards/<board>/<board>.dts：
 * 运行期 dts_apply_partitions() 会按节点名覆盖 addr/size/flags，
 * 这里只是"dts 缺失时的编译期兜底"。
 */

#include "flash_manage.h"
#include "flash_map.h"
#include "dev_manage.h"
#include "hal_flash.h"
#include "dts.h"

#include <stddef.h>

/* SPI flash（W25Q128 16MB）
 * 0x000000~0x020000 归 loader（主区+备份），0x020000 起为 OTA staging */
STORAGE_PART_INFO_T spi_flash_table[] = {
    [PART_LOADER]   = { "loader",    0x000000,  64 * 1024,  PART_CRCCHECK_EN},
    [PART_LOADER_BK]= { "loader_bk", 0x010000,  64 * 1024,  PART_CRCCHECK_EN},
    [PART_APP]      = { "app",       0x020000,  1024 * 1024, PART_CRCCHECK_EN},
    [PART_OTA]      = { "ota_info",  0x120000,  64 * 1024,  PART_CRCCHECK_EN},
    [PART_LOG]      = { "log",       0x130000,  256 * 1024},
    [PART_MEDIA]    = { "media",     0x170000,  0xB90000,   0},
    [PART_WEB]      = { "web",       0xd00000,  1 * 1024 * 1024, PART_CRCCHECK_EN},
    [PART_CONFIG]   = { "config",    0xe00000,  1 * 1024 * 1024, PART_CRCCHECK_EN},
    /* dtb 保留区 0xF00000~0xF03FFF (主槽/备份槽 各 4KB) 归 dts 模块，
     * 不占分区索引；custom 从 0xF04000 起，大小 1MB - 16KB */
    [PART_CUSTOM]   = { "custom",    0xf04000,  (1 * 1024 * 1024) - (16 * 1024), 0}
};

STORAGE_HW_OPS_T spi_flash_ops = {
    .hw_read  = hal_spi_flash_read,
    .hw_write = hal_spi_flash_write,
    .hw_erase = hal_spi_flash_erase_sector,
};

#define SPIFLASH_PART_NUM (sizeof(spi_flash_table) / sizeof(spi_flash_table[0]))

STORAGE_CTRL_T g_stSpiFlashPart;

/* 内部 Flash：boot 占扇区 0。直烧标记在扇区 1。槽长由 menuconfig 决定。 */
STORAGE_PART_INFO_T internal_flash_table[] = {
    [PART_FW1] = { "FW1",      APP1_FLASH_BASE,  APP1_FLASH_SIZE },
#if APP_DUAL_SLOT
    [PART_FW2] = { "FW2",      APP2_FLASH_BASE,  APP2_FLASH_SIZE },
#else
    [PART_FW2] = { "FW2",      APP2_FLASH_BASE,  0 },
#endif
    [PART_RES] = { "ota_info", PART_RES_BASE,    PART_RES_SIZE }
};

STORAGE_HW_OPS_T internal_flash_ops = {
    .hw_read  = hal_int_flash_read,
    .hw_write = hal_int_flash_write,
    .hw_erase = hal_int_flash_erase,
};

#define INTERNALFLASH_PART_NUM (sizeof(internal_flash_table) / sizeof(internal_flash_table[0]))

STORAGE_CTRL_T g_stInternalFlashPart;

STORAGE_MANAGE_T gstFlashManage[] = {
    { "spi nor",  0xA00000, 1, SPIFLASH_PART_NUM,      &g_stSpiFlashPart },
    { "internal", 0x100000, 1, INTERNALFLASH_PART_NUM, &g_stInternalFlashPart },
};

void spi_flash_region_init(void)
{
    dev_register(SPI_FLASH_DEV_ID, &g_stSpiFlashPart.dev);

    /* SPI 与 bootloader 约定：每分区前 4K 管理头，size_used 写回 Flash。
     * byManage 为 0 时写入不偏移、不更新头 → boot 读 APP1 偏移错位且
     * used_size=0，OTA 不生效。 */
    g_stSpiFlashPart.byManage = 1;

    /* DTS: 分区表优先读 SPI flash 里的动态 dtb，失败回落固件内置静态表。
     * dts 布局版本不符时会拒绝旧 dtb，保持这里的默认值。 */
    dts_load_default();
    dts_apply_partitions();

    FlashPartition_Init(&g_stSpiFlashPart, spi_flash_table,
                        SPIFLASH_PART_NUM, &spi_flash_ops);
}

void internal_flash_region_init(void)
{
    dev_register(INTERNAL_FLASH_DEV_ID, &g_stInternalFlashPart.dev);

    FlashPartition_Init(&g_stInternalFlashPart, internal_flash_table,
                        INTERNALFLASH_PART_NUM, &internal_flash_ops);
}
