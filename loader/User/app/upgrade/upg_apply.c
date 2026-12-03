/***************************************************************
 * @file    : upg_apply.c
 * @brief   : 流式解析 upg.bin（UPG_HDR_MAGIC_LDR）并写入各介质
 *
 *   loader blob -> SPI PART_LOADER + 内Flash 备份（内容不变则跳过写入）
 *   APP1/APP2   -> 内部 Flash
 *   web         -> SPI PART_WEB（可选，CRC 前缀与 APP 侧一致）
 ***************************************************************/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "upg_apply.h"
#include "upgrade.h"
#include "loader_meta.h"
#include "flash_manage.h"
#include "bsp_internalFlash.h"
#include "iap.h"
#include "crc.h"
#include "os_debug.h"
#include "stm32f4xx.h"

/* loader 的 flash_manage.c 提供：覆盖写分区头扇区后恢复 used_size */
extern int spi_part_hdr_store(uint8_t part, uint32_t used_size);

#define UPG_WEB_CRC_LEN  9u
#define UPG_MAX_FILE     (2u * 1024u * 1024u)

/* loader 段缓冲放 CCM RAM（0x10000000，独立 64K）。
 * 原先 malloc 到外部 PSRAM；本板 PSRAM 数据通路异常，整包会在 loader 段
 * 校验失败。CCM 不经过 FSMC，可靠，也不占 loader 的主 SRAM。 */
#define UPG_LOADER_BUF_SIZE (40u * 1024u)
static uint8_t s_loader_buf[UPG_LOADER_BUF_SIZE] __attribute__((section(".ccmram")));

typedef enum {
    UPG_ST_HDR = 0,
    UPG_ST_LOADER,
    UPG_ST_FW1,
    UPG_ST_FW2,
    UPG_ST_WEB,
    UPG_ST_DONE,
    UPG_ST_ERR
} upg_st_t;

typedef struct {
    uint8_t active;
    upg_st_t phase;
    uint8_t hdr_buf[sizeof(struct upg_header_ldr)];
    uint8_t hdr_got;
    struct upg_header_ldr hdr;
    uint8_t *loader_buf;
    uint32_t loader_got;
    uint32_t fw1_got;
    uint32_t fw2_got;
    uint32_t web_got;
    uint8_t web_started;
    uint32_t crc_run;
    uint32_t total_len;
    uint8_t want_reboot;
} upg_ctx_t;

static upg_ctx_t s_upg;

static void upg_erase_range(uint32_t start_addr, uint32_t size)
{
    uint32_t addr;
    uint32_t end_addr;

    if (size == 0u) {
        return;
    }
    end_addr = start_addr + size;
    addr = start_addr;
    while (addr < end_addr) {
        internal_flash_erase(addr);
        addr = GetNextSectorAddr(addr);
        if (addr <= start_addr) {
            break;
        }
    }
}

static int upg_commit_ota_idle(void)
{
    ota_flag_t done;

    memset(&done, 0, sizeof(done));
    done.magic = OTA_FLAG_MAGIC;
    done.active_app = 0;
    done.upgrade_flag = 0;
    done.state = 0xAAu;
    if (SPI_FLASH_WRITE_VERIFY(PART_OTA, 0, (uint8_t *)&done, sizeof(done))) {
        BOOTL_PRINT(BOOT_ERROR"upg: commit OTA idle flag failed\n");
        return -1;
    }
    return 0;
}

static int upg_write_loader_part(uint8_t part, const uint8_t *blob, uint32_t len)
{
    /* 不再做 malloc(len) 的整段读回比对：loader 的堆在外部 PSRAM，本板 PSRAM
     * 数据通路异常，malloc/free 可能卡死或把堆搞坏。
     * 直接写；SPI 驱动内部用栈缓冲逐 256B 读回校验。内容相同也会重写一次，
     * 代价只是多擦 64KB，换来不依赖 PSRAM。 */
    if (SPI_FLASH_WRITE_VERIFY(part, 0, (uint8_t *)blob, len) != 0) {
        return -1;
    }
    return 0;
}

static int upg_write_loader_media(const uint8_t *blob, uint32_t len)
{
    loader_header_t hdr;

    if (len < sizeof(hdr)) {
        return -1;
    }
    memcpy(&hdr, blob, sizeof(hdr));
    if (hdr.magic != LOADER_HDR_MAGIC ||
        hdr.size == 0u || hdr.size > LOADER_MAX_SIZE ||
        len != sizeof(hdr) + hdr.size) {
        BOOTL_PRINT(BOOT_ERROR"upg: loader blob header invalid\n");
        return -1;
    }
    if (crc32_checksum(blob + sizeof(hdr), hdr.size) != hdr.crc32) {
        BOOTL_PRINT(BOOT_ERROR"upg: loader blob crc fail\n");
        return -1;
    }

    /* 先写备份，再写主份。主份写到一半断电时，备份仍是完整的一份。
     * 内容相同则跳过，避免每次升级都擦 64KB。 */
    if (upg_write_loader_part(PART_LOADER_BK, blob, len) != 0) {
        BOOTL_PRINT(BOOT_ERROR"upg: write PART_LOADER_BK fail\n");
        return -1;
    }
    if (upg_write_loader_part(PART_LOADER, blob, len) != 0) {
        BOOTL_PRINT(BOOT_ERROR"upg: write PART_LOADER fail\n");
        return -1;
    }
    BOOTL_PRINT(BOOT_INFO"upg: loader ver=0x%08lx size=%lu on SPI primary+bk\n",
                (unsigned long)hdr.version, (unsigned long)hdr.size);
    return 0;
}

static int upg_start_web(void)
{
    uint8_t ph[UPG_WEB_CRC_LEN];
    uint32_t base = spi_flash_table[PART_WEB].start_addr;
    uint32_t end = base + PARTITION_HEADER_SIZE + UPG_WEB_CRC_LEN + s_upg.hdr.web_len;

    if (SPI_FLASH_ERASE(PART_WEB, base, end)) {
        BOOTL_PRINT(BOOT_ERROR"upg: web erase fail\n");
        return -1;
    }
    memset(ph, '0', UPG_WEB_CRC_LEN - 1u);
    ph[UPG_WEB_CRC_LEN - 1u] = '\n';
    if (SPI_FLASH_WRITE(PART_WEB, 0, ph, UPG_WEB_CRC_LEN)) {
        BOOTL_PRINT(BOOT_ERROR"upg: web placeholder fail\n");
        return -1;
    }
    s_upg.web_started = 1;
    return 0;
}

/* web 段独立 CRC，供 PART_WEB 前缀 */
static uint32_t s_web_crc_run;

static int upg_finalize_web_prefix(void)
{
    char tmp[16];
    uint8_t prefix[UPG_WEB_CRC_LEN];
    uint8_t *sector;
    uint32_t web_crc;

    if (s_upg.hdr.web_len == 0u) {
        return 0;
    }
    if (!s_upg.web_started || s_upg.web_got != s_upg.hdr.web_len) {
        BOOTL_PRINT(BOOT_ERROR"upg: web incomplete %lu/%lu\n",
                    (unsigned long)s_upg.web_got,
                    (unsigned long)s_upg.hdr.web_len);
        return -1;
    }

    web_crc = crc32_finish(s_web_crc_run);
    snprintf(tmp, sizeof(tmp), "%08lx", (unsigned long)web_crc);
    memset(prefix, 0, sizeof(prefix));
    memcpy(prefix, tmp, UPG_WEB_CRC_LEN - 1u);
    prefix[UPG_WEB_CRC_LEN - 1u] = '\n';

    sector = (uint8_t *)malloc(SECTOR_SIZE);
    if (sector == NULL) {
        BOOTL_PRINT(BOOT_ERROR"upg: web sector malloc fail\n");
        return -1;
    }
    if (SPI_FLASH_READ(PART_WEB, 0, sector, SECTOR_SIZE) < 0) {
        free(sector);
        return -1;
    }
    memcpy(sector, prefix, UPG_WEB_CRC_LEN);
    if (SPI_FLASH_WRITE(PART_WEB, 0, sector, SECTOR_SIZE)) {
        free(sector);
        return -1;
    }
    free(sector);
    /* 4KB 覆盖写会把分区头 used_size 置成 4096，恢复成真实 web 长度，
     * 否则 fs.c 读到 4KB 就 EOF（网页只加载一半）。 */
    if (spi_part_hdr_store(PART_WEB, s_upg.hdr.web_len + UPG_WEB_CRC_LEN) != 0) {
        BOOTL_PRINT(BOOT_ERROR"upg: web hdr restore fail\n");
        return -1;
    }
    spi_flash_table[PART_WEB].size_used = s_upg.hdr.web_len + UPG_WEB_CRC_LEN;
    BOOTL_PRINT(BOOT_INFO"upg: web ok len=%lu crc=0x%08lx\n",
                (unsigned long)s_upg.hdr.web_len, (unsigned long)web_crc);
    return 0;
}

static int upg_parse_header(void)
{
    struct upg_header_ldr *h = &s_upg.hdr;

    memcpy(h, s_upg.hdr_buf, sizeof(*h));
    if (h->magic != UPG_HDR_MAGIC_LDR) {
        BOOTL_PRINT(BOOT_ERROR"upg: bad magic 0x%08lx\n", (unsigned long)h->magic);
        return -1;
    }
    if (h->loader_len > (sizeof(loader_header_t) + LOADER_MAX_SIZE) ||
        h->fw1_len > APP1_FLASH_SIZE ||
        h->fw2_len > APP2_FLASH_SIZE ||
        h->web_len > (1024u * 1024u)) {
        BOOTL_PRINT(BOOT_ERROR"upg: section too large\n");
        return -1;
    }
#if !APP_DUAL_SLOT
    if (h->fw2_len != 0u) {
        BOOTL_PRINT(BOOT_ERROR"upg: single-slot build rejects fw2\n");
        return -1;
    }
#endif
    if ((sizeof(*h) + h->loader_len + h->fw1_len + h->fw2_len + h->web_len) > s_upg.total_len) {
        BOOTL_PRINT(BOOT_ERROR"upg: sizes exceed file\n");
        return -1;
    }

    if (h->loader_len > 0u) {
        if (h->loader_len > sizeof(s_loader_buf)) {
            BOOTL_PRINT(BOOT_ERROR"upg: loader too large %lu\n",
                        (unsigned long)h->loader_len);
            return -1;
        }
        /* 打开 CCM 数据 RAM（F407 需显式置位 AHB1ENR.CCMDATARAMEN） */
        RCC->AHB1ENR |= RCC_AHB1ENR_CCMDATARAMEN;
        s_upg.loader_buf = s_loader_buf;
    }
    if (h->fw1_len > 0u) {
        upg_erase_range(APP1_ADDRESS, h->fw1_len);
    }
#if APP_DUAL_SLOT
    if (h->fw2_len > 0u) {
        upg_erase_range(APP2_ADDRESS, h->fw2_len);
    }
#else
    /* 镜像还没盖到旧 APP2 时，擦掉那一段，避免旧 boot 的失败兜底跳进去。 */
    if (h->fw1_len > 0u && (APP1_ADDRESS + h->fw1_len) <= APP2_ADDRESS) {
        upg_erase_range(APP2_ADDRESS, APP2_REGION_SIZE);
    }
#endif
    if (h->web_len > 0u) {
        if (upg_start_web() != 0) {
            return -1;
        }
        s_web_crc_run = crc32_begin();
    }

    s_upg.crc_run = crc32_begin();
    BOOTL_PRINT(BOOT_INFO"upg: ldr=%lu fw1=%lu fw2=%lu web=%lu\n",
                (unsigned long)h->loader_len,
                (unsigned long)h->fw1_len,
                (unsigned long)h->fw2_len,
                (unsigned long)h->web_len);

    if (h->loader_len > 0u) {
        s_upg.phase = UPG_ST_LOADER;
    } else if (h->fw1_len > 0u) {
        s_upg.phase = UPG_ST_FW1;
    } else if (h->fw2_len > 0u) {
        s_upg.phase = UPG_ST_FW2;
    } else if (h->web_len > 0u) {
        s_upg.phase = UPG_ST_WEB;
    } else {
        s_upg.phase = UPG_ST_DONE;
    }
    return 0;
}

static void upg_advance_after(upg_st_t done)
{
    if (done == UPG_ST_LOADER) {
        s_upg.phase = (s_upg.hdr.fw1_len > 0u) ? UPG_ST_FW1 :
                      (s_upg.hdr.fw2_len > 0u) ? UPG_ST_FW2 :
                      (s_upg.hdr.web_len > 0u) ? UPG_ST_WEB : UPG_ST_DONE;
    } else if (done == UPG_ST_FW1) {
        s_upg.phase = (s_upg.hdr.fw2_len > 0u) ? UPG_ST_FW2 :
                      (s_upg.hdr.web_len > 0u) ? UPG_ST_WEB : UPG_ST_DONE;
    } else if (done == UPG_ST_FW2) {
        s_upg.phase = (s_upg.hdr.web_len > 0u) ? UPG_ST_WEB : UPG_ST_DONE;
    } else {
        s_upg.phase = UPG_ST_DONE;
    }
}

int upg_apply_begin(uint32_t total_len)
{
    upg_apply_abort();
    if (total_len < sizeof(struct upg_header_ldr) || total_len > UPG_MAX_FILE) {
        return -1;
    }
    memset(&s_upg, 0, sizeof(s_upg));
    s_upg.active = 1;
    s_upg.phase = UPG_ST_HDR;
    s_upg.total_len = total_len;
    return 0;
}

int upg_apply_feed(const uint8_t *data, uint32_t len)
{
    if (!s_upg.active || s_upg.phase == UPG_ST_ERR) {
        return -1;
    }

    while (len > 0u) {
        uint32_t n;
        uint32_t remain;

        if (s_upg.phase == UPG_ST_HDR) {
            n = (uint32_t)(sizeof(s_upg.hdr_buf) - s_upg.hdr_got);
            if (n > len) {
                n = len;
            }
            memcpy(s_upg.hdr_buf + s_upg.hdr_got, data, n);
            s_upg.hdr_got = (uint8_t)(s_upg.hdr_got + n);
            data += n;
            len -= n;
            if (s_upg.hdr_got >= sizeof(s_upg.hdr_buf)) {
                if (upg_parse_header() != 0) {
                    s_upg.phase = UPG_ST_ERR;
                    return -1;
                }
            }
            continue;
        }

        if (s_upg.phase == UPG_ST_LOADER) {
            remain = s_upg.hdr.loader_len - s_upg.loader_got;
            n = (remain > len) ? len : remain;
            memcpy(s_upg.loader_buf + s_upg.loader_got, data, n);
            s_upg.crc_run = crc32_update(s_upg.crc_run, data, n);
            s_upg.loader_got += n;
            data += n;
            len -= n;
            if (s_upg.loader_got == s_upg.hdr.loader_len) {
                if (upg_write_loader_media(s_upg.loader_buf, s_upg.hdr.loader_len) != 0) {
                    s_upg.phase = UPG_ST_ERR;
                    return -1;
                }
                s_upg.loader_buf = NULL;   /* 静态 CCM 缓冲，不 free */
                upg_advance_after(UPG_ST_LOADER);
            }
            continue;
        }

        if (s_upg.phase == UPG_ST_FW1) {
            remain = s_upg.hdr.fw1_len - s_upg.fw1_got;
            n = (remain > len) ? len : remain;
            internal_flash_write(APP1_ADDRESS + s_upg.fw1_got, (uint8_t *)data, n);
            s_upg.crc_run = crc32_update(s_upg.crc_run, data, n);
            s_upg.fw1_got += n;
            data += n;
            len -= n;
            if (s_upg.fw1_got == s_upg.hdr.fw1_len) {
                upg_advance_after(UPG_ST_FW1);
            }
            continue;
        }

        if (s_upg.phase == UPG_ST_FW2) {
            remain = s_upg.hdr.fw2_len - s_upg.fw2_got;
            n = (remain > len) ? len : remain;
            internal_flash_write(APP2_ADDRESS + s_upg.fw2_got, (uint8_t *)data, n);
            s_upg.crc_run = crc32_update(s_upg.crc_run, data, n);
            s_upg.fw2_got += n;
            data += n;
            len -= n;
            if (s_upg.fw2_got == s_upg.hdr.fw2_len) {
                upg_advance_after(UPG_ST_FW2);
            }
            continue;
        }

        if (s_upg.phase == UPG_ST_WEB) {
            remain = s_upg.hdr.web_len - s_upg.web_got;
            n = (remain > len) ? len : remain;
            if (SPI_FLASH_WRITE(PART_WEB, UPG_WEB_CRC_LEN + s_upg.web_got,
                                (uint8_t *)data, n)) {
                s_upg.phase = UPG_ST_ERR;
                return -1;
            }
            s_upg.crc_run = crc32_update(s_upg.crc_run, data, n);
            s_web_crc_run = crc32_update(s_web_crc_run, data, n);
            s_upg.web_got += n;
            data += n;
            len -= n;
            if (s_upg.web_got == s_upg.hdr.web_len) {
                upg_advance_after(UPG_ST_WEB);
            }
            continue;
        }

        /* 头之后的填充（YMODEM 1A）忽略 */
        break;
    }
    return 0;
}

int upg_apply_finish(void)
{
    uint32_t crc;

    if (!s_upg.active || s_upg.phase == UPG_ST_ERR) {
        return -1;
    }
    if (s_upg.phase != UPG_ST_DONE &&
        !(s_upg.phase == UPG_ST_WEB && s_upg.web_got == s_upg.hdr.web_len)) {
        if (!(s_upg.loader_got == s_upg.hdr.loader_len &&
              s_upg.fw1_got == s_upg.hdr.fw1_len &&
              s_upg.fw2_got == s_upg.hdr.fw2_len &&
              s_upg.web_got == s_upg.hdr.web_len)) {
            BOOTL_PRINT(BOOT_ERROR"upg: incomplete sections\n");
            return -1;
        }
    }

    crc = crc32_finish(s_upg.crc_run);
    if (crc != s_upg.hdr.crc) {
        BOOTL_PRINT(BOOT_ERROR"upg: crc mismatch got=0x%08lx expect=0x%08lx\n",
                    (unsigned long)crc, (unsigned long)s_upg.hdr.crc);
        return -1;
    }
    if (upg_finalize_web_prefix() != 0) {
        return -1;
    }
    if (upg_commit_ota_idle() != 0) {
        return -1;
    }
    s_upg.want_reboot = 1;
    s_upg.phase = UPG_ST_DONE;
    BOOTL_PRINT(BOOT_REPORT"upg: apply ok, reboot to load new loader\n");
    return 0;
}

void upg_apply_abort(void)
{
    /* loader_buf 指向静态 CCM 缓冲，不能 free */
    s_upg.loader_buf = NULL;
    memset(&s_upg, 0, sizeof(s_upg));
}

int upg_apply_want_reboot(void)
{
    return s_upg.want_reboot ? 1 : 0;
}
