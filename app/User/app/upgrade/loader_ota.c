/***************************************************************
 * @file    : loader_ota.c
 * @author  : LDY
 * @version : 2.0
 * @date    : 2026-08-29
 * @brief   : app 侧 loader 升级上传接口
 *
 * 调用方（web 上传 / 协议层）拿到 [loader_header_t][loader.bin] 的 blob 后，
 * 交给 upgrade_write_loader() 写入 SPI 的两份 loader。
 *
 * 断电安全：先写 PART_LOADER_BK，再覆盖 PART_LOADER。主份写到一半断电时，
 * boot 下一轮会改读备份。内部 Flash 不再保存 loader。
 * @copyright Copyright (c) [2026] [LDY/STM32F407]
 ***************************************************************/
#include <string.h>
#include <stdlib.h>
#include "upgrade.h"
#include "flash_manage.h"
#include "loader_meta.h"
#include "os_debug.h"
#include "os_mutex.h"
#include "crc.h"

/*****************************************************
 * @fn       upgrade_write_loader
 * @brief    把 loader blob 写入 SPI 备份，再写入主份
 * @param    blob : [loader_header_t][loader.bin]
 *           len  : blob 总长（= sizeof(loader_header_t) + size）
 * @retval   0 成功  -1 参数/校验/写入失败
 *****************************************************/
static int loader_part_matches(uint8_t part, const uint8_t *blob, uint32_t len)
{
    uint8_t *rb;
    int same;

    rb = (uint8_t *)os_malloc(len);
    if (rb == NULL) {
        return -1;
    }
    if (SPI_FLASH_READ(part, 0, rb, len) < 0) {
        os_free(rb);
        return -1;
    }
    same = (memcmp(rb, blob, len) == 0) ? 1 : 0;
    os_free(rb);
    return same;
}

static int loader_part_store(uint8_t part, const uint8_t *blob, uint32_t len)
{
    if (loader_part_matches(part, blob, len) == 1) {
        return 0;
    }
    if (SPI_FLASH_WRITE_VERIFY(part, 0, (uint8_t *)blob, len) != 0) {
        return -1;
    }
    return 0;
}

int upgrade_write_loader(const uint8_t *blob, uint32_t len)
{
    loader_header_t hdr;

    if (blob == NULL || len < sizeof(loader_header_t)) {
        os_debug("upgrade_write_loader: bad param len=%lu\r\n", (unsigned long)len);
        return -1;
    }

    memcpy(&hdr, blob, sizeof(hdr));
    if (hdr.magic != LOADER_HDR_MAGIC) {
        os_debug("upgrade_write_loader: bad magic 0x%08lx\r\n", (unsigned long)hdr.magic);
        return -1;
    }
    if (hdr.size == 0u || hdr.size > LOADER_MAX_SIZE ||
        len != sizeof(hdr) + hdr.size) {
        os_debug("upgrade_write_loader: bad size %lu len %lu\r\n",
                 (unsigned long)hdr.size, (unsigned long)len);
        return -1;
    }
    if (crc32_checksum(blob + sizeof(hdr), hdr.size) != hdr.crc32) {
        os_debug("upgrade_write_loader: crc fail\r\n");
        return -1;
    }

    /* 先备份，再主份。内容相同则跳过擦写。 */
    if (loader_part_store(PART_LOADER_BK, blob, len) != 0) {
        os_debug("upgrade_write_loader: write PART_LOADER_BK failed\r\n");
        return -1;
    }
    if (loader_part_store(PART_LOADER, blob, len) != 0) {
        os_debug("upgrade_write_loader: write PART_LOADER failed\r\n");
        return -1;
    }

    os_printf("loader OTA done: ver=0x%08lx size=%lu -> SPI primary+bk\r\n",
              (unsigned long)hdr.version, (unsigned long)hdr.size);
    return 0;
}
