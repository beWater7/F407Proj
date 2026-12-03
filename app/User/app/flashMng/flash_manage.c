/***************************************************************
 * @file    :  storage_manage.c
 * @author  :  LDY
 * @version :  1.0
 * @date    :  2025-06-28
 * @brief   :  存储分区初始化模块
 *
 * @note    :
 *
 * @copyright Copyright (c) [2025] [LDY/STM32F407]
 ***************************************************************/
#include <stdio.h>
#include <string.h>
#include "hal_flash.h"
#include "flash_manage.h"
#include "crc.h"
#include "dts.h"
#include "os_task.h"


/*****************************************************
 * @fn       flash_partition_write
 * @brief    storage partition write
 * @note     N/A
 * @param    
 * @retval   N/A
 *****************************************************/
static int flash_partition_erase(STORAGE_CTRL_T *self,  uint8_t index, uint32_t start_addr, uint32_t end_addr)
{
    uint32_t sector_start = 0; // 向下对齐
    uint32_t sector_end = 0;
    uint32_t addr = 0;
    uint32_t dwUnitLen = 0;

    /* 入参校验 */
    CUSTOM_ASSERT(NULL == self, return -1);
    CUSTOM_ASSERT(start_addr > end_addr, return -1);
    CUSTOM_ASSERT(start_addr < self->pPartInfo[index].start_addr, return -1);
    CUSTOM_ASSERT(end_addr > self->pPartInfo[index].start_addr + self->pPartInfo[index].size, return -1);

    /* 必须按介质类型选擦除方式：以前用 byManage 会误把 SPI 当成内部 Flash
     * 走 hal_int_flash_get_sector()，配置区永远擦不干净 → DEV_MNG_MAGIC 写不进去 */
    if (SPI_FLASH_DEV_ID == self->dev.dev_id)
    {
        if (self->byManage) {
            start_addr += PARTITION_HEADER_SIZE;
        }
        sector_start = start_addr & ~(SECTOR_SIZE - 1);
        sector_end = (end_addr - 1) & ~(SECTOR_SIZE - 1);
        dwUnitLen = SECTOR_SIZE;
    }
    else
    {
        /* 内部flash：hal_int_flash_get_sector 返回扇区编号，步进 8 */
        sector_start = hal_int_flash_get_sector(start_addr);
        sector_end  = hal_int_flash_get_sector(end_addr - 1);
        dwUnitLen = 8;
    }

    os_mutex_lock(self->lock);

    STOR_INFO("erase sector start:0x%x end:0x%x dwUnitLen:%d\n", sector_start,sector_end,dwUnitLen);
    /* 擦除指定区域的数据 */
    for(addr = sector_start; addr <= sector_end; addr += dwUnitLen)
    {
        HW_ERASE(addr); // 擦除扇区
    }

    os_mutex_unlock(self->lock);

    return 0;
}


/* 旧头是 12 字节：magic、used_size、crc。crc 落在新结构的 seq 位置。 */
#define HDR_LEGACY_CRC_OFF  8u

static int hdr_rec_blank(const uint8_t *raw)
{
    uint32_t i;

    for (i = 0; i < sizeof(PartitionHeader); i++) {
        if (raw[i] != 0xFFu) {
            return 0;
        }
    }
    return 1;
}

/* 1 = 新格式或旧 12 字节头。旧头的 seq 记成 0。 */
static int hdr_rec_parse(const uint8_t *raw, PartitionHeader *out)
{
    PartitionHeader rec;
    uint32_t old_crc;

    memcpy(&rec, raw, sizeof(rec));
    if (rec.magic == PARTITION_MAGIC && rec.seq != 0xFFFFFFFFu &&
        crc32_checksum(raw, sizeof(rec) - sizeof(rec.crc)) == rec.crc) {
        *out = rec;
        return 1;
    }
    memcpy(&old_crc, raw + HDR_LEGACY_CRC_OFF, sizeof(old_crc));
    if (rec.magic == PARTITION_MAGIC &&
        crc32_checksum(raw, HDR_LEGACY_CRC_OFF) == old_crc) {
        out->magic = rec.magic;
        out->used_size = rec.used_size;
        out->seq = 0;
        out->crc = old_crc;
        return 1;
    }
    return 0;
}

/* 只在已持有 self->lock 时使用，避免两路扫描互相覆盖。 */
static uint8_t s_hdr_sec[PARTITION_HEADER_SIZE];

/* 调用方已持有锁。blank_slot < 0 表示扇区里没有空白槽。 */
static int header_scan_locked(STORAGE_CTRL_T *self, uint8_t index,
                              PartitionHeader *best, int *blank_slot)
{
    PartitionHeader cur;
    uint32_t base;
    uint32_t i;
    int found = 0;

    *blank_slot = -1;
    memset(best, 0, sizeof(*best));
    if (index >= self->byPartNum) {
        return 0;
    }
    base = self->pPartInfo[index].start_addr;
    HW_READ(base, s_hdr_sec, PARTITION_HEADER_SIZE);
    for (i = 0; i < PARTITION_HDR_SLOTS; i++) {
        const uint8_t *raw = s_hdr_sec + i * sizeof(PartitionHeader);

        if (hdr_rec_blank(raw)) {
            *blank_slot = (int)i;
            break;
        }
        if (!hdr_rec_parse(raw, &cur)) {
            continue;
        }
        if (!found || cur.seq >= best->seq) {
            *best = cur;
            found = 1;
        }
    }
    return found;
}

static uint32_t header_data_cap(STORAGE_CTRL_T *self, uint8_t index)
{
    uint32_t cap = self->pPartInfo[index].size;

    if (self->byManage && cap >= PARTITION_HEADER_SIZE) {
        cap -= PARTITION_HEADER_SIZE;
    } else if (self->byManage) {
        cap = 0;
    }
    return cap;
}

/* 调用方已持有锁。长度没变就不写。有空白槽就追加；没有才擦扇区，重写第一条。 */
static int commit_header_locked(STORAGE_CTRL_T *self, uint8_t index)
{
    PartitionHeader now;
    PartitionHeader best;
    PartitionHeader back;
    uint8_t raw[sizeof(PartitionHeader)];
    uint32_t start;
    uint32_t slot;
    int blank = -1;
    int found;

    if (!self->byManage) {
        return 0;
    }
    if (index >= self->byPartNum) {
        return -1;
    }
    if (self->pPartInfo[index].size_used > header_data_cap(self, index)) {
        self->pPartInfo[index].size_used = header_data_cap(self, index);
    }

    found = header_scan_locked(self, index, &best, &blank);
    if (found && best.used_size == self->pPartInfo[index].size_used) {
        return 0;
    }

    now.magic = PARTITION_MAGIC;
    now.used_size = self->pPartInfo[index].size_used;
    now.seq = found ? (best.seq + 1u) : 1u;
    if (now.seq == 0u || now.seq == 0xFFFFFFFFu) {
        now.seq = 1u;
    }
    now.crc = crc32_checksum((uint8_t *)&now, sizeof(now) - sizeof(now.crc));

    start = self->pPartInfo[index].start_addr;
    if (blank < 0) {
        /* 上一份已经在 best 里。擦完到写完之间断电，这扇区会暂时没有合法头。 */
        HW_ERASE(start);
        slot = 0;
    } else {
        slot = (uint32_t)blank;
    }
    HW_WRITE(start + slot * sizeof(now), (uint8_t *)&now, sizeof(now));
    HW_READ(start + slot * sizeof(now), raw, sizeof(raw));
    if (!hdr_rec_parse(raw, &back) || back.used_size != now.used_size || back.seq != now.seq) {
        return -1;
    }
    return 0;
}

/* 调用方已持有锁。Flash 上的头仍是上一版，用它把 RAM 长度拉回去。 */
static void reload_used_locked(STORAGE_CTRL_T *self, uint8_t index)
{
    PartitionHeader hdr;
    int blank = -1;
    uint32_t cap;

    if (index >= self->byPartNum || !self->byManage) {
        return;
    }
    cap = header_data_cap(self, index);
    if (header_scan_locked(self, index, &hdr, &blank) && hdr.used_size <= cap) {
        self->pPartInfo[index].size_used = hdr.used_size;
    } else {
        self->pPartInfo[index].size_used = 0;
    }
}

static int in_own_batch(STORAGE_CTRL_T *self)
{
    return self->hdr_defer > 0 && self->hdr_owner == os_task_self();
}

/* 从偏移 0 重写：新长度就是这次的末尾，可以比旧文件短。
 * 批量里只有该分区的第一段这样收短，后面的段只往后延，
 * 这样 web 回写首扇区不会把已经统计好的正文长度砍成 4KB。 */
static void note_used_locked(STORAGE_CTRL_T *self, uint8_t index,
                             uint32_t offset, uint32_t len, int in_batch)
{
    uint32_t bit = 1u << index;
    uint32_t *used = &self->pPartInfo[index].size_used;
    int replace = 0;

    if (index < 32) {
        if (!in_batch && offset == 0) {
            replace = 1;
        } else if (in_batch && offset == 0 && (self->hdr_dirty & bit) == 0) {
            replace = 1;
        }
    }

    if (replace) {
        *used = len;
    } else if (offset + len > *used) {
        *used = offset + len;
    }
    if (in_batch && index < 32) {
        self->hdr_dirty |= bit;
    }
}

int storage_batch_begin(STORAGE_CTRL_T *self)
{
    os_task_handle me;

    if (self == NULL) {
        return -1;
    }
    me = os_task_self();
    os_mutex_lock(self->lock);
    if (self->hdr_defer > 0 && self->hdr_owner != me) {
        os_mutex_unlock(self->lock);
        return -1;
    }
    if (self->hdr_defer == 0) {
        self->hdr_owner = me;
        self->hdr_dirty = 0;
    }
    self->hdr_defer++;
    os_mutex_unlock(self->lock);
    return 0;
}

int storage_batch_end(STORAGE_CTRL_T *self)
{
    os_task_handle me;
    uint8_t i;

    if (self == NULL) {
        return -1;
    }
    me = os_task_self();
    os_mutex_lock(self->lock);
    if (self->hdr_defer == 0 || self->hdr_owner != me) {
        os_mutex_unlock(self->lock);
        return -1;
    }
    self->hdr_defer--;
    if (self->hdr_defer == 0) {
        uint32_t bits = self->hdr_dirty;

        for (i = 0; i < self->byPartNum && i < 32; i++) {
            if ((bits & (1u << i)) == 0) {
                continue;
            }
            if (commit_header_locked(self, i) != 0) {
                self->hdr_defer = 1;
                self->hdr_owner = me;
                os_mutex_unlock(self->lock);
                return -1;
            }
            self->hdr_dirty &= ~(1u << i);
        }
        self->hdr_owner = NULL;
        self->hdr_dirty = 0;
    }
    os_mutex_unlock(self->lock);
    return 0;
}

static int part_data_phys(uint8_t index, uint32_t offset, uint32_t len, uint32_t *phys)
{
    STORAGE_CTRL_T *self = &g_stSpiFlashPart;
    uint32_t base;
    uint32_t cap;

    if (self->pPartInfo == NULL || index >= self->byPartNum || len == 0) {
        return -1;
    }
    base = self->pPartInfo[index].start_addr;
    cap = self->pPartInfo[index].size;
    if (self->byManage) {
        if (cap < PARTITION_HEADER_SIZE) {
            return -1;
        }
        base += PARTITION_HEADER_SIZE;
        cap -= PARTITION_HEADER_SIZE;
    }
    if (offset > cap || len > cap - offset) {
        return -1;
    }
    *phys = base + offset;
    return 0;
}

int spi_part_read(uint8_t part, uint32_t offset, uint8_t *buf, uint32_t len)
{
    STORAGE_CTRL_T *self = &g_stSpiFlashPart;
    uint32_t phys;

    if (buf == NULL || part_data_phys(part, offset, len, &phys) != 0) {
        return -1;
    }
    os_mutex_lock(self->lock);
    hal_spi_flash_read(phys, buf, len);
    os_mutex_unlock(self->lock);
    return (int)len;
}

int spi_part_program(uint8_t part, uint32_t offset, const uint8_t *buf, uint32_t len)
{
    STORAGE_CTRL_T *self = &g_stSpiFlashPart;
    uint32_t phys;

    if (buf == NULL || part_data_phys(part, offset, len, &phys) != 0) {
        return -1;
    }
    os_mutex_lock(self->lock);
    hal_spi_flash_write(phys, (uint8_t *)buf, len);
    os_mutex_unlock(self->lock);
    return 0;
}

int spi_part_erase(uint8_t part, uint32_t offset, uint32_t len)
{
    STORAGE_CTRL_T *self = &g_stSpiFlashPart;
    uint32_t phys;
    uint32_t addr;

    if ((offset & (SECTOR_SIZE - 1u)) != 0 || (len & (SECTOR_SIZE - 1u)) != 0) {
        return -1;
    }
    if (part_data_phys(part, offset, len, &phys) != 0) {
        return -1;
    }
    os_mutex_lock(self->lock);
    for (addr = phys; addr < phys + len; addr += SECTOR_SIZE) {
        hal_spi_flash_erase_sector(addr);
    }
    os_mutex_unlock(self->lock);
    return 0;
}

int spi_part_hdr_load(uint8_t part, PartitionHeader *out)
{
    STORAGE_CTRL_T *self = &g_stSpiFlashPart;
    int blank = -1;
    int found;

    if (out == NULL || self->pPartInfo == NULL || part >= self->byPartNum) {
        return -1;
    }
    os_mutex_lock(self->lock);
    found = header_scan_locked(self, part, out, &blank);
    os_mutex_unlock(self->lock);
    return found ? 0 : -1;
}

int spi_part_hdr_store(uint8_t part, uint32_t used_size)
{
    STORAGE_CTRL_T *self = &g_stSpiFlashPart;
    int rc;

    if (self->pPartInfo == NULL || part >= self->byPartNum) {
        return -1;
    }
    os_mutex_lock(self->lock);
    self->pPartInfo[part].size_used = used_size;
    rc = commit_header_locked(self, part);
    os_mutex_unlock(self->lock);
    return rc;
}

void storage_batch_abort(STORAGE_CTRL_T *self)
{
    uint8_t i;

    if (self == NULL) {
        return;
    }
    os_mutex_lock(self->lock);
    if (self->hdr_defer == 0) {
        os_mutex_unlock(self->lock);
        return;
    }
    for (i = 0; i < self->byPartNum && i < 32; i++) {
        if (self->hdr_dirty & (1u << i)) {
            reload_used_locked(self, i);
        }
    }
    self->hdr_defer = 0;
    self->hdr_dirty = 0;
    self->hdr_owner = NULL;
    os_mutex_unlock(self->lock);
}


/*****************************************************
 * @fn       flash_partition_write
 * @brief    storage partition write
 * @note     N/A
 * @param    
 * @retval   N/A
 *****************************************************/
static int flash_partition_write(STORAGE_CTRL_T *self, uint8_t index, uint32_t offset, uint8_t *data, uint32_t len)
{
    uint32_t start_addr;
    uint32_t write_addr;
    uint32_t part_size;
    uint32_t done = 0;
    uint32_t last_erased = 0xFFFFFFFFu;
    uint32_t old_used;
    uint32_t fail_addr = 0;
    uint8_t verify_buf[256];
    int in_batch;
    int verify_fail = 0;

    CUSTOM_ASSERT(NULL == self, return -1);
    CUSTOM_ASSERT(NULL == data, return -1);
    CUSTOM_ASSERT(0 == len, return -1);
    if (index >= self->byPartNum) {
        return -1;
    }

    start_addr = self->pPartInfo[index].start_addr;
    write_addr = start_addr + offset;
    part_size = self->pPartInfo[index].size;

    if (self->byManage) {
        write_addr += PARTITION_HEADER_SIZE;
        if (offset + len > part_size - PARTITION_HEADER_SIZE) {
            os_debug("write out of range\n");
            return -1;
        }
    } else {
        if (offset + len > part_size) {
            os_debug("write out of range offset=%lu len=%lu size=%lu\n",
                     (unsigned long)offset, (unsigned long)len, (unsigned long)part_size);
            return -1;
        }
    }

    os_mutex_lock(self->lock);
    in_batch = in_own_batch(self);

    /*
     * SPI：按扇区边擦边写。原先 offset==0 时一次性擦几十个扇区（320KB≈80 扇区），
     * 耗时可到数十秒，httpd/任务易被拖死，表现为“升级成功但 hex_dump 全 FF”。
     * 管理头不在这个循环里擦。一次 write 结束，或不在批量里时，才写一次头。
     */
    if (SPI_FLASH_DEV_ID == self->dev.dev_id) {
        while (done < len && !verify_fail) {
            uint32_t phys = write_addr + done;
            uint32_t sector = phys & ~(SECTOR_SIZE - 1);
            uint32_t in_sector = phys - sector;
            uint32_t chunk = SECTOR_SIZE - in_sector;
            uint32_t wlen;
            uint32_t off = 0;

            if (chunk > len - done) {
                chunk = len - done;
            }

            /* 覆盖写(offset==0)或写入扇区起始处：先擦该扇区 */
            if (sector != last_erased && (0 == offset || 0 == in_sector)) {
                HW_ERASE(sector);
                last_erased = sector;
            }

            /* 分 256B page 写 */
            while (off < chunk) {
                wlen = chunk - off;
                if (wlen > 256) {
                    wlen = 256;
                }
                HW_WRITE(phys + off, data + done + off, wlen);

                /* 写后校验，避免“返回成功但颗粒仍是 0xFF” */
                HW_READ(phys + off, verify_buf, wlen);
                if (memcmp(data + done + off, verify_buf, wlen) != 0) {
                    fail_addr = phys + off;
                    verify_fail = 1;
                    break;
                }
                off += wlen;
            }
            done += chunk;
        }
    } else {
        /* 内部 Flash：保持原逻辑，offset==0 先擦再写 */
        uint32_t end_addr = write_addr + len;
        uint32_t dwWriteLen = 0;
        uint32_t dwLen = 0;

        os_mutex_unlock(self->lock); /* erase 自己会加锁 */
        if (0 == offset) {
            if (flash_partition_erase(self, index, start_addr, end_addr)) {
                os_debug("partition_erase err!\n");
                return -1;
            }
        }
        os_mutex_lock(self->lock);
        in_batch = in_own_batch(self);

        while (dwWriteLen < len) {
            dwLen = (len - dwWriteLen) > 256 ? 256 : (len - dwWriteLen);
            HW_WRITE(write_addr + dwWriteLen, data + dwWriteLen, dwLen);
            dwWriteLen += dwLen;
        }
    }

    if (verify_fail) {
        os_mutex_unlock(self->lock);
        os_debug("SPI verify fail @0x%08lx (part %u)\n",
                 (unsigned long)fail_addr, index);
        return -1;
    }

    old_used = self->pPartInfo[index].size_used;
    note_used_locked(self, index, offset, len, in_batch);
    if (!in_batch && commit_header_locked(self, index) != 0) {
        self->pPartInfo[index].size_used = old_used;
        os_mutex_unlock(self->lock);
        os_debug("partition header commit fail (part %u)\n", index);
        return -1;
    }

    os_mutex_unlock(self->lock);
    if (len >= 65536u) {
        os_printf(KERN_INFO"spi write done %lu/%lu\n",
                  (unsigned long)len, (unsigned long)len);
    }
    return 0;
}


/*****************************************************
 * @fn       flash_partition_read
 * @brief    storage partition read
 * @note     N/A
 * @param    
 * @retval   N/A
 *****************************************************/
static int flash_partition_read(STORAGE_CTRL_T *self, uint8_t index, uint32_t offset, uint8_t *data, uint32_t len)
{
    PartitionHeader hdr = {0};
    uint32_t start_addr;
    uint32_t read_addr;
    uint32_t used;
    uint32_t cap;

    /* 入参校验 */
    CUSTOM_ASSERT(NULL == self, return -1);
    CUSTOM_ASSERT(NULL == data, return -1);
    if (index >= self->byPartNum) {
        return -1;
    }

    start_addr = self->pPartInfo[index].start_addr;
    read_addr = start_addr + offset; /* 数据区起始 + offset */
    cap = self->pPartInfo[index].size;

    /* SPI FLASH 等介质需要偏移管理头 */
    if(self->byManage)
    {
        read_addr += PARTITION_HEADER_SIZE;
        if (cap >= PARTITION_HEADER_SIZE) {
            cap -= PARTITION_HEADER_SIZE;
        } else {
            cap = 0;
        }
    }

    STOR_INFO("%d-%s read_addr:0x%08x offset:%d len:%d\n",index,self->pPartInfo[index].name, read_addr, offset, len);

    os_mutex_lock(self->lock);

    /* 读取范围校验,       目前仅对spi flash 生效       */
    if(self->byManage)
    {
        /* 本任务还在批量写时，长度只存在 RAM 里，头要等操作结束才落盘。
         * 别的任务仍读 Flash 上的上一版头，避免读到写了一半的新长度。 */
        if (in_own_batch(self) && index < 32 &&
            (self->hdr_dirty & (1u << index))) {
            used = self->pPartInfo[index].size_used;
        } else {
            int blank = -1;

            if (header_scan_locked(self, index, &hdr, &blank)) {
                used = hdr.used_size;
            } else {
                used = 0;
            }
        }
        if (used > cap) {
            used = cap;
        }

        if (offset > used) {
            os_mutex_unlock(self->lock);
            return -1;
        }

        if (offset + len > used)
        {
            /* 自动截断 */
            len = used - offset;
            STOR_INFO("used:%d offset:%d, len:%d\n", used, offset, len);
        }
    }

    /* 读取正文 */
    if (len > 0) {
        HW_READ(read_addr, data, len);
    }
    os_mutex_unlock(self->lock);

    return (int)len;
}


/*****************************************************
 * @fn       flash_partition_write_and_verify
 * @brief    storage partition write
 * @note     N/A
 * @param    
 * @retval   N/A
 *****************************************************/
static int flash_partition_write_and_verify(STORAGE_CTRL_T *self, uint8_t index, uint32_t offset, uint8_t *data, uint32_t len)
{
    uint8_t verify_buf[256] = {0};
    uint32_t remaining = len;
    uint32_t addr = offset;
    uint32_t chunk = 0;

    /* 写入数据 */
    if(flash_partition_write(self, index, offset, data, len))
    {
        os_debug("flash_partition_write err\n");
        return -1;
    }

    /* 循环读取并校验 */
    while (remaining > 0)
    {
        chunk = remaining > sizeof(verify_buf) ? sizeof(verify_buf) : remaining;
        if (-1 == flash_partition_read(self, index, addr, verify_buf, chunk))
        {
            os_debug("flash_partition_read err\n");
            return -1;
        }
        /* 内存比较 */
        if (memcmp(data + (addr - offset), verify_buf, chunk) != 0)
        {
            os_debug("Mismatch at addr: 0x%08x\n", addr);
            os_debug("expect:\n");
            flash_data_print(data + (addr - offset), chunk);
            os_debug("actual:\n");
            flash_data_print(verify_buf, chunk);
            os_debug("remaining:%d\n", remaining);
            return -1;
        }
        addr += chunk;
        remaining -= chunk;
    }
    return 0;
}


/*****************************************************
 * @fn       FlashPartition_Init
 * @brief    storage partition init
 * @note     N/A
 * @param    
 * @retval   N/A
 *****************************************************/
void FlashPartition_Init(STORAGE_CTRL_PTR self, STORAGE_PART_INFO_PTR pStPartInfo, uint8_t byPartNum, STORAGE_HW_OPS_PTR pPartHwOps)
{
    PartitionHeader hdr = {0};
    uint8_t i = 0;
    int blank = -1;

    /* 入参校验 */
    CUSTOM_ASSERT(NULL == self, return);
    CUSTOM_ASSERT(NULL == pStPartInfo, return);
    CUSTOM_ASSERT(NULL == pPartHwOps, return);

    os_mutex_init(self->lock);
    self->byPartNum = byPartNum;
    self->pPartInfo = pStPartInfo;
    self->stPartOps.hw_ops = pPartHwOps;
    self->stPartOps.partition_read   = flash_partition_read;
    self->stPartOps.partition_write  = flash_partition_write;
    self->stPartOps.write_verify     = flash_partition_write_and_verify;
    self->stPartOps.partition_erase  = flash_partition_erase;

    /* 目前仅SPI_FLASH支持管理头, 其他存储介质直接return */
    if(!self->byManage)
    {
        return;
    }

    for(i = 0; i < byPartNum; i++)
    {
        /* 头只保证「长度」没被写花。数据对不对由应用自己校验。 */
        os_mutex_lock(self->lock);
        if (header_scan_locked(self, i, &hdr, &blank))
        {
            self->pPartInfo[i].size_used = hdr.used_size;
            if (self->pPartInfo[i].size_used > header_data_cap(self, i)) {
                self->pPartInfo[i].size_used = header_data_cap(self, i);
            }
            os_mutex_unlock(self->lock);
        }
        else
        {
            /* 两份都不合法：只补一条空头，不擦数据区。 */
            self->pPartInfo[i].size_used = 0;
            (void)commit_header_locked(self, i);
            os_mutex_unlock(self->lock);
            os_debug("name:%s hdr invalid, reset header only\n", self->pPartInfo[i].name);
        }
#if STORAGE_MNG_DEBUG
        os_printf(
            KERN_INFO"%-10s   addr:0x%08x  size:0x%-8x  size_used:%-6d\n", 
            self->pPartInfo[i].name,
            self->pPartInfo[i].start_addr,
            self->pPartInfo[i].size,
            self->pPartInfo[i].size_used
        );
#endif
    }
    return;
}


/*****************************************************
 * @fn       dts_apply_partitions
 * @brief    用设备树(dts)分区表覆盖 spi_flash_table 的 addr/size/flags
 * @note     dts 未描述的分区保持代码默认值(前向兼容); 返回应用到分区数
 *****************************************************/
static int dts_layout_matches(void)
{
    const dts_node_t *pn = dts_find_by_name("partitions");
    uint32_t layout = 0;

    if (pn == NULL || dts_prop_u32(pn, "layout", &layout) != 0) {
        return 0;
    }
    return layout == SPI_LAYOUT_VERSION;
}

/* 固件表里每个有名字的分区，设备树里都要有。缺一个就说明这棵树和这份固件不是一套。 */
static int dts_has_firmware_parts(void)
{
    int i;

    for (i = 0; i < SPI_FLASH_PART_MAX; i++) {
        const char *name = spi_flash_table[i].name;
        const dts_node_t *n;

        if (name == NULL || name[0] == '\0') {
            continue;
        }
        n = dts_find_by_name(name);
        if (n == NULL || n->reg_size == 0) {
            return 0;
        }
    }
    return 1;
}

int dts_apply_partitions(void)
{
    int i;
    int applied = 0;
    const dts_ctx_t *ctx = dts_ctx();

    if (ctx == NULL || ctx->hdr == NULL || ctx->nodes == NULL) {
        os_debug("dts_apply: dts 未加载\n");
        return -1;
    }

    /* SPI 上的旧 dtb CRC 仍有效，dts_load_default 会优先用它。
     * 布局版本或分区名和固件对不上时，改绑内置表并写回主槽，
     * 否则每次上电都对着旧树告警，分区地址也不会跟着新表走。 */
    if (dts_source() == DTS_SRC_FLASH &&
        (!dts_layout_matches() || !dts_has_firmware_parts())) {
        os_printf(KERN_WARN "dts_apply: SPI dtb stale, install builtin layout %lu\r\n",
                  (unsigned long)SPI_LAYOUT_VERSION);
        if (dts_install_builtin() != 0) {
            os_printf(KERN_WARN "dts_apply: builtin dtb load failed\r\n");
            return -1;
        }
    }

    if (!dts_layout_matches()) {
        os_printf(KERN_WARN "dts_apply: builtin layout != firmware %lu, keep code defaults\r\n",
                  (unsigned long)SPI_LAYOUT_VERSION);
        return -1;
    }

    for (i = 0; i < SPI_FLASH_PART_MAX; i++) {
        const char *name = spi_flash_table[i].name;
        const dts_node_t *n;
        uint32_t crc = 0;

        if (name == NULL || name[0] == '\0') {
            continue;
        }
        n = dts_find_by_name(name);
        if (n == NULL || n->reg_size == 0) {
            os_debug("dts_apply: part '%s' not in dts, keep code default\n", name);
            continue;
        }
        spi_flash_table[i].start_addr = n->reg_addr;
        spi_flash_table[i].size       = n->reg_size;
        spi_flash_table[i].flags      = 0;
        if (dts_prop_u32(n, "crc", &crc) == 0 && crc) {
            spi_flash_table[i].flags |= PART_CRCCHECK_EN;
        }
        applied++;
    }
    return applied;
}


/*****************************************************
 * @fn       flash_data_print
 * @brief    storage partition write
 * @note     N/A
 * @param    
 * @retval   N/A
 *****************************************************/
void flash_data_print(uint8_t *addr, uint16_t len)
{
    uint32_t i = 0;
    uint8_t  j = 0;
    uint8_t byLineCnt = 16;

    printf("\n");
#if FLASH_DATA_LITTLE_END
    printf("---------------------------- little end + ASCII -----------------------------\n");
    printf(" ADDR    | RAW HEX BYTES                                    | ASCII          |\n");
    printf("-----------------------------------------------------------------------------\n");
    // 先打印小端原始字节 + ASCII（小段多行）
    for (i = 0; i < len; i += byLineCnt)
    {
        printf("%08X", (unsigned int)(uint32_t)(addr + i));
        printf(" | ");

        for (j = 0; j < byLineCnt; j++)
        {
            printf("%02X ", (i + j < len) ? addr[i + j] : 0x00);
            if(7 == j)
            {
                printf(" ");
            }
        }
        printf("|");

        for (j = 0; j < byLineCnt; j++)
        {
            if (i + j < len)
            {
               char c = addr[i + j];
               printf("%c", (c >= 32 && c <= 126) ? c : '.');
            }
            else
               printf(" ");
        }

        printf("|\n");
    }
#else
    // 空一行分隔
    printf("\n");

    // 再单独打印大端翻转视图（32-bit 一组，多行）
    printf("---------------------------- big end + ASCII    -----------------------------\n");
    printf(" ADDR    | RAW HEX BYTES                                    | ASCII          |\n");
    printf("-----------------------------------------------------------------------------\n");
    for (i = 0; i < len; i += byLineCnt)
    {
        printf("%08X", (unsigned int)(uint32_t)(addr + i));
        printf(" | ");

        for (j = 0; j < byLineCnt; j += 4)
        {
            uint8_t b0 = (i + j + 0 < len) ? addr[i + j + 0] : 0x00;
            uint8_t b1 = (i + j + 1 < len) ? addr[i + j + 1] : 0x00;
            uint8_t b2 = (i + j + 2 < len) ? addr[i + j + 2] : 0x00;
            uint8_t b3 = (i + j + 3 < len) ? addr[i + j + 3] : 0x00;

            printf("%02X %02X %02X %02X ", b3, b2, b1, b0);
            if(0 == j)
            {
                printf(" ");
            }
        }

        printf(" |");

        for (j = 0; j < byLineCnt; j++)
        {
           if (i + j < len)
           {
               char c = addr[i + j];
               printf("%c", (c >= 32 && c <= 126) ? c : '.');
           }
           else
               printf(" ");
        }

        printf("|\n");

    }

#endif
    printf("-----------------------------------------------------------------------------\n");
    return;
}


void hex_dump(uint8_t part, uint32_t offset, uint32_t len, uint8_t dev_id)
{
    uint8_t chunk[256];
    uint32_t remain;
    uint32_t cur;
    uint32_t n;
    uint32_t phys;
    STORAGE_CTRL_T *self = &g_stSpiFlashPart;
    (void)dev_id;

    if (part >= SPI_FLASH_PART_MAX || len == 0) {
        return;
    }
    if (offset >= spi_flash_table[part].size) {
        return;
    }
    if (offset + len > spi_flash_table[part].size) {
        len = spi_flash_table[part].size - offset;
    }

    /* 调试转储绕过 used_size：管理头只记录上次写入长度，截断后会把栈上残留 JSON 打出来 */
    remain = len;
    cur = offset;
    while (remain > 0) {
        n = (remain > sizeof(chunk)) ? sizeof(chunk) : remain;
        phys = spi_flash_table[part].start_addr + cur;
        if (self->byManage) {
            phys += PARTITION_HEADER_SIZE;
        }
        memset(chunk, 0, sizeof(chunk));
        os_mutex_lock(self->lock);
        HW_READ(phys, chunk, n);
        os_mutex_unlock(self->lock);
        flash_data_print(chunk, (uint16_t)n);
        cur += n;
        remain -= n;
    }
}


/* end */

