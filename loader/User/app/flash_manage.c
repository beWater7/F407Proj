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
#include <string.h>
#include <stdlib.h>
#include "flash_manage.h"
#include "bsp_internalFlash.h"
#include "iap.h"
#include "crc.h"
#include "bsp_led.h"

extern STORAGE_HW_OPS_T spi_flash_ops;

/* 旧头 12 字节，crc 在偏移 8。新头在同一扇区按 16 字节追加。 */
static int ldr_hdr_blank(const uint8_t *raw)
{
    uint32_t i;

    for (i = 0; i < sizeof(PartitionHeader); i++) {
        if (raw[i] != 0xFFu) {
            return 0;
        }
    }
    return 1;
}

static int ldr_hdr_parse(const uint8_t *raw, PartitionHeader *out)
{
    PartitionHeader rec;
    uint32_t old_crc;

    memcpy(&rec, raw, sizeof(rec));
    if (rec.magic == PARTITION_MAGIC && rec.seq != 0xFFFFFFFFu &&
        crc32_checksum(raw, sizeof(rec) - sizeof(rec.crc)) == rec.crc) {
        *out = rec;
        return 1;
    }
    memcpy(&old_crc, raw + 8, sizeof(old_crc));
    if (rec.magic == PARTITION_MAGIC && crc32_checksum(raw, 8) == old_crc) {
        out->magic = rec.magic;
        out->used_size = rec.used_size;
        out->seq = 0;
        out->crc = old_crc;
        return 1;
    }
    return 0;
}

static int ldr_hdr_scan(STORAGE_CTRL_T *self, uint8_t index,
                        PartitionHeader *best, int *blank_slot)
{
    uint8_t raw[sizeof(PartitionHeader)];
    PartitionHeader cur;
    uint32_t base;
    uint32_t i;
    int found = 0;

    *blank_slot = -1;
    memset(best, 0, sizeof(*best));
    base = self->pPartInfo[index].start_addr;
    for (i = 0; i < PARTITION_HDR_SLOTS; i++) {
        HW_READ(base + i * sizeof(PartitionHeader), raw, sizeof(raw));
        if (ldr_hdr_blank(raw)) {
            *blank_slot = (int)i;
            break;
        }
        if (!ldr_hdr_parse(raw, &cur)) {
            continue;
        }
        if (!found || cur.seq >= best->seq) {
            *best = cur;
            found = 1;
        }
    }
    return found;
}

static int ldr_hdr_append(STORAGE_CTRL_T *self, uint8_t index, uint32_t used_size)
{
    PartitionHeader now;
    PartitionHeader best;
    PartitionHeader back;
    uint8_t raw[sizeof(PartitionHeader)];
    uint32_t start;
    uint32_t slot;
    int blank = -1;
    int found;

    found = ldr_hdr_scan(self, index, &best, &blank);
    if (found && best.used_size == used_size) {
        return 0;
    }
    now.magic = PARTITION_MAGIC;
    now.used_size = used_size;
    now.seq = found ? (best.seq + 1u) : 1u;
    if (now.seq == 0u || now.seq == 0xFFFFFFFFu) {
        now.seq = 1u;
    }
    now.crc = crc32_checksum((uint8_t *)&now, sizeof(now) - sizeof(now.crc));
    start = self->pPartInfo[index].start_addr;
    if (blank < 0) {
        HW_ERASE(start);
        slot = 0;
    } else {
        slot = (uint32_t)blank;
    }
    HW_WRITE(start + slot * sizeof(now), (uint8_t *)&now, sizeof(now));
    HW_READ(start + slot * sizeof(now), raw, sizeof(raw));
    if (!ldr_hdr_parse(raw, &back) || back.used_size != now.used_size || back.seq != now.seq) {
        return -1;
    }
    return 0;
} 
extern STORAGE_HW_OPS_T internal_flash_ops;

extern STORAGE_CTRL_T g_stSpiFlashPart;
extern STORAGE_CTRL_T g_stInternalFlashPart; 

/* 供 upgrade 流程在覆盖写分区头扇区后，把真实 used_size 重新落盘。
 * upg_finalize_web_prefix() 会整扇区回写 4KB，loader 的 offset==0 写入会把
 * 头部 used_size 置成 4096；这里再追加一条正确长度的头。 */
int spi_part_hdr_store(uint8_t part, uint32_t used_size)
{
    STORAGE_CTRL_T *self = &g_stSpiFlashPart;

    if (self->pPartInfo == NULL || part >= self->byPartNum) {
        return -1;
    }
    if (ldr_hdr_append(self, part, used_size) != 0) {
        return -1;
    }
    self->pPartInfo[part].size_used = used_size;
    return 0;
}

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

    // HW_READ(self->pPartInfo[index].start_addr, (uint8_t *)&hdr, sizeof(PartitionHeader));
    // STOR_PRINT(" start_addr :%08x, hdr.used_size :%d \r\n", start_addr, hdr.used_size);
    if(SPI_FLASH_DEV_ID == self->dev.dev_id)
    {
        /* SPI flash */
        start_addr += PARTITION_HEADER_SIZE;
        /* end_addr 不能加管理头偏移, 因为会造成误擦除。
         * end_addr 是开区间 [start,end)；先减 1 再对齐，避免 end 恰好
         * 落在扇区边界时多擦下一个扇区（upg_finalize_web_prefix() 的
         * 4KB 回写会把第二个数据扇区擦成 0xFF，网页只加载 4KB）。 */
        if (end_addr > start_addr) {
            end_addr -= 1U;
        }
        sector_start = start_addr & ~(SECTOR_SIZE - 1); // 向下对齐
        sector_end = end_addr & ~(SECTOR_SIZE - 1);
        dwUnitLen = SECTOR_SIZE;
    }
    else
    {
        /*
         * 内部 Flash：hw_erase(internal_flash_erase) 要的是【字节地址】，
         * 内部再 GetSector()。以前把 GetSector() 扇区号当地址传入，
         * GetSector(0x10) 会落到 Sector11，APP1 区根本没擦 → 写后 CRC 必挂。
         */
        uint32_t last = (end_addr > start_addr) ? (end_addr - 1U) : start_addr;

        STOR_PRINT("erase internal [0x%08x ~ 0x%08x]\n", start_addr, end_addr);
        for (addr = start_addr; addr <= last; ) {
            uint32_t next;

            HW_ERASE(addr);
            if (PART_FW1 == index || PART_FW2 == index) {
                LED1_TOGGLE; /* 擦固件区时闪红，提示仍在升级 */
            }
            next = GetNextSectorAddr(addr);
            if (next <= addr) {
                break;
            }
            addr = next;
        }
        return 0;
    }

    STOR_PRINT("erase sector start:0x%x end:0x%x dwUnitLen:%d\n", sector_start,sector_end,dwUnitLen);

    /* 擦除指定区域的数据 */
    for(addr = sector_start; addr <= sector_end; addr += dwUnitLen)
    {
        HW_ERASE(addr); // 擦除扇区
        if (PART_FW1 == index || PART_FW2 == index) {
            LED1_TOGGLE;
        }
    }

    return 0;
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
    // 计算需要擦除的范围
    uint32_t start_addr = self->pPartInfo[index].start_addr;
    uint32_t write_addr = start_addr + offset;  /* 数据区起始 + offset */
    uint32_t end_addr = 0;
    (void)end_addr;
    uint32_t new_end = 0;
    uint32_t dwWriteLen = 0;
    uint32_t dwLen = 0;

    /* 入参校验 */
    CUSTOM_ASSERT(NULL == self, return -1);
    CUSTOM_ASSERT(NULL == data, return -1);
    CUSTOM_ASSERT(0 == len, return -1);

    /* SPI FLASH 等介质需要偏移管理头 */
    if(SPI_FLASH_DEV_ID == self->dev.dev_id)
    {
        write_addr += PARTITION_HEADER_SIZE;
    }
    else
    {
        /* 校验写入范围：只允许写到数据区 */
        CUSTOM_ASSERT(offset + len > self->pPartInfo[index].size - PARTITION_HEADER_SIZE , return -1);  
    }

    end_addr = write_addr + len;
    (void)end_addr;

    /* offset为0表示覆盖写入,写入前擦除范围内数据 , offset不为0追加写入不进行擦除 */
    if(0 == offset)
    {
        STOR_PRINT("Partition erase addr: [0x%08x ~ 0x%08x]\n", start_addr, end_addr);
        if(flash_partition_erase(self, index, start_addr, end_addr))
        {
            os_debug("partition_erase err!\n");
            return -1;
        }
    }

    STOR_PRINT("Write: write_addr=0x%08x, offset=0x%08x, len=%d\n", write_addr, offset, len);

    /* 分块写入, 否则固件数据大可能写入失败 */
    while(dwWriteLen < len)
    {
        dwLen = (len - dwWriteLen) > 256 ? 256:(len-dwWriteLen);
        HW_WRITE(write_addr + dwWriteLen, data + dwWriteLen, dwLen);
        dwWriteLen += dwLen;
        #if USE_PROCESS_BAR
        /* 写入固件时展示进度 */
        if((PART_FW1 == index || PART_FW2 == index) && INTERNAL_FLASH_DEV_ID == self->dev.dev_id)
        {
            PrintProgressBar(dwWriteLen, len);            
        }
        #endif
    }

    /* 追加一份管理头。长度没变时 ldr_hdr_append 自己跳过。 */
    new_end = offset + len;
    if (self->pPartInfo[index].byManage)
    {
        if (ldr_hdr_append(self, index, new_end) != 0)
        {
            return -1;
        }
    }
    self->pPartInfo[index].size_used = new_end;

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
    int32 dwTmpLen = 0;
    PartitionHeader hdr = {0};
    uint32_t start_addr = self->pPartInfo[index].start_addr;
    uint32_t read_addr = start_addr + offset; /* 数据区起始 + offset */

    /* 入参校验 */
    CUSTOM_ASSERT(NULL == self, return -1);
    CUSTOM_ASSERT(NULL == data, return -1);

    /* SPI FLASH 等介质需要偏移管理头 */
    if(SPI_FLASH_DEV_ID == self->dev.dev_id)
    {
        read_addr += PARTITION_HEADER_SIZE;
    }

    STOR_PRINT("%d-%s read_addr:0x%08x offset:%d len:%d\n",index,self->pPartInfo[index].name, read_addr, offset, len);

    /* 读取范围校验,   目前仅对spi flash 生效    */
    if(self->pPartInfo[index].byManage)
    {
        /* 读取头，获取合法已用长度。扇区里可能有多份，取序号最大的那份。 */
        {
            int blank = -1;

            if (!ldr_hdr_scan(self, index, &hdr, &blank)) {
                hdr.used_size = 0;
            }
        }
        #if 1
        /* 读起始地址超出已用范围 */
        if(offset >= hdr.used_size)
        {
            os_debug("offset:%d > hdr.used_size:%d\r\n", offset, hdr.used_size);
            //return -1;
        }

        if (offset + len > hdr.used_size)
        {
            /* 自动截断 */
            dwTmpLen = hdr.used_size - offset;
            //STOR_PRINT("hdr.used_size:%d offset:%d, len:%d\n", hdr.used_size, offset, len);
            os_printf(KERN_WARN"hdr.used_size:%d offset:%d, len:%d\n", hdr.used_size, offset, dwTmpLen);
            if(dwTmpLen <= 0)
            {
                os_debug("hdr.used_size:%d offset:%d, dwTmpLen:%d\r\n", hdr.used_size, offset, dwTmpLen);
                return -1;
            }
            len = dwTmpLen;
        }
        #endif
    }

    //printf("read_addr:%08x len:%d\n", read_addr, len);
    /* 读取正文 */
    HW_READ(read_addr, data, len);

    return len;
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
 * @fn       PartitionErase
 * @brief    storage partition data erase
 * @note     N/A
 * @param    
 * @retval   N/A
 *****************************************************/
uint32 PartitionErase(uint8_t index, uint32_t offset, uint8_t SectorNum, uint8_t id)
{
    uint8_t  i = 0;
    uint32_t dwAddr = 0;
    switch (id)
    {
        case SPI_FLASH_DEV_ID:
            CUSTOM_ASSERT(index >= SPI_FLASH_PART_MAX, break);
            dwAddr = spi_flash_table[index].start_addr + offset;
            os_mutex_lock(g_stSpiFlashPart.storage_mutex);
            for(i = 0; i < SectorNum; i ++)
            {
                STOR_PRINT("erase addr:%08x\n", dwAddr);
                spi_flash_ops.hw_erase(dwAddr);
                dwAddr += SECTOR_SIZE;
            }
            os_mutex_unlock(g_stSpiFlashPart.storage_mutex);
            break;
        case INTERNAL_FLASH_DEV_ID:
            CUSTOM_ASSERT(index >= INTERNAL_FLASH_PART_MAX, break);
            /* hw_erase 要字节地址，不要 GetSector() 扇区号 */
            dwAddr = internal_flash_table[index].start_addr + offset;
            os_mutex_lock(g_stInternalFlashPart.storage_mutex);
            for(i = 0; i < SectorNum; i++)
            {
                internal_flash_ops.hw_erase(dwAddr);
                dwAddr = GetNextSectorAddr(dwAddr);
            }
            os_mutex_unlock(g_stInternalFlashPart.storage_mutex);
            break;
        default:
            break;
    }
    return dwAddr;
}


/*****************************************************
 * @fn       getPartitionAddr
 * @brief    storage partition data write
 * @note     N/A
 * @param    
 * @retval   N/A
 *****************************************************/
uint32 PartitionWrite(uint8_t index, uint32_t offset, uint8_t* data, uint32_t len, uint8_t id)
{
    uint8_t  i = 0;
    (void)i;
    uint8_t  bySectorNum = 0;
    (void)bySectorNum;
    uint32_t dwEraseAddr = 0;
    uint32_t dwAddr = 0;

    CUSTOM_ASSERT(NULL == data, return 1);

    switch (id)
    {
        case SPI_FLASH_DEV_ID:
            CUSTOM_ASSERT(index >= SPI_FLASH_PART_MAX, return 1);
            dwAddr = spi_flash_table[index].start_addr + offset;
            dwEraseAddr = dwAddr & ~(SECTOR_SIZE - 1);  // 向下对齐
            // bySectorNum = len/SECTOR_SIZE;
            // if(len % SECTOR_SIZE)
            // {
            //     bySectorNum++;
            // }
            bySectorNum = ((dwAddr + len - dwEraseAddr) + SECTOR_SIZE - 1) >> SECTOR_SHIFT;
            (void)bySectorNum;
            STOR_PRINT("bySectorNum:%d\r\n", bySectorNum);
            os_mutex_lock(g_stSpiFlashPart.storage_mutex);
            #if 0
            for(i = 0; i < bySectorNum; i++)
            {
                STOR_PRINT("dwEraseAddr:%08x\r\n", dwEraseAddr);
                spi_flash_ops.hw_erase(dwEraseAddr);
                dwEraseAddr += SECTOR_SIZE;
            }
            #endif
            spi_flash_ops.hw_write(dwAddr, data, len);
            os_mutex_unlock(g_stSpiFlashPart.storage_mutex);
            break;
        case INTERNAL_FLASH_DEV_ID:
            CUSTOM_ASSERT(index >= INTERNAL_FLASH_PART_MAX,  return 1);
            dwAddr = internal_flash_table[index].start_addr + offset;
            os_mutex_lock(g_stInternalFlashPart.storage_mutex);
            internal_flash_ops.hw_write(dwAddr, data, len);
            os_mutex_unlock(g_stInternalFlashPart.storage_mutex);
            break;
        default:
            break;
    }

    return 0;
}


/*****************************************************
 * @fn       PartitionRead
 * @brief    storage partition data read
 * @note     N/A
 * @param    
 * @retval   N/A
 *****************************************************/
uint32 PartitionRead(uint8_t index, uint32_t offset, uint8_t* data, uint32_t len, uint8_t id)
{
    uint32_t dwAddr = 0;

    CUSTOM_ASSERT(NULL == data, return 1);

    switch (id)
    {
        case SPI_FLASH_DEV_ID:
            CUSTOM_ASSERT(index >= SPI_FLASH_PART_MAX, break);
            dwAddr = spi_flash_table[index].start_addr + offset;
            os_mutex_lock(g_stSpiFlashPart.storage_mutex);
            STOR_PRINT("read addr:%08x, read len:%d\n", dwAddr, len);
            spi_flash_ops.hw_read(dwAddr, data, len);
            os_mutex_unlock(g_stSpiFlashPart.storage_mutex);
            break;
        case INTERNAL_FLASH_DEV_ID:
            CUSTOM_ASSERT(index >= INTERNAL_FLASH_PART_MAX, break);
            dwAddr = internal_flash_table[index].start_addr + offset;
            os_mutex_lock(g_stInternalFlashPart.storage_mutex);
            internal_flash_ops.hw_read(dwAddr, data, len);
            os_mutex_unlock(g_stInternalFlashPart.storage_mutex);
            break;
        default:
            break;
    }

    return 0;
}


/*****************************************************
 * @fn       getPartitionAddr
 * @brief    storage partition init
 * @note     N/A
 * @param    
 * @retval   N/A
 *****************************************************/
uint32 getPartitionAddr(uint8_t index, uint8_t id)
{
    uint32_t dwAddr = 0;
    switch (id)
    {
        case SPI_FLASH_DEV_ID:
            CUSTOM_ASSERT(index >= SPI_FLASH_PART_MAX, break);
            dwAddr = spi_flash_table[index].start_addr;
            break;
        case INTERNAL_FLASH_DEV_ID:
            CUSTOM_ASSERT(index >= INTERNAL_FLASH_PART_MAX, break);
            dwAddr = internal_flash_table[index].start_addr;
            break;
        default:
            break;
    }
    return dwAddr;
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

    /* 入参校验 */
    CUSTOM_ASSERT(NULL == self, return);
    CUSTOM_ASSERT(NULL == pStPartInfo, return);
    CUSTOM_ASSERT(NULL == pPartHwOps, return);

    os_mutex_init(self->storage_mutex);
    self->byPartNum = byPartNum;
    self->pPartInfo = pStPartInfo;
    self->stPartOps.hw_ops = pPartHwOps;
    self->stPartOps.partition_read   = flash_partition_read;
    self->stPartOps.partition_write  = flash_partition_write;
    self->stPartOps.write_verify     = flash_partition_write_and_verify;
    self->stPartOps.partition_erase  = flash_partition_erase;

    /* 目前仅SPI_FLASH支持管理头, 其他存储介质直接return */
    if(!(SPI_FLASH_DEV_ID == self->dev.dev_id))
    {
        return;
    }

    for(i = 0; i < byPartNum; i++)
    {
        memset(&hdr, 0, sizeof(PartitionHeader));

        /* 不支持crc校验的part直接下一次循环 */
        if(!self->pPartInfo[i].byManage)
        {
            continue;
        }
        /* 头只保证长度没被写花。取序号最大的那份；没有合法记录就当成空。 */
        {
            int blank = -1;

            if (ldr_hdr_scan(self, i, &hdr, &blank))
            {
                self->pPartInfo[i].size_used = hdr.used_size;
            }
            else
            {
                self->pPartInfo[i].size_used = 0;
            }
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
 * @fn       flash_data_print
 * @brief    storage partition write
 * @note     N/A
 * @param    
 * @retval   N/A
 *****************************************************/
void flash_data_print(uint8_t *addr, uint32_t len)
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


/*****************************************************
 * @fn       data_dump
 * @brief    spi_flash data dump
 * @note     N/A
 * @param    
 * @retval   N/A
 *****************************************************/
void hex_dump(uint8_t index, uint32_t offset, uint32_t len, uint8_t id)
{
    uint8_t *data = NULL;
    uint32_t dwAddr = 0;

    CUSTOM_ASSERT(0 == len, return);
    data = (uint8_t*)malloc(len);
    CUSTOM_ASSERT(!data, return);

    switch (id)
    {
        case SPI_FLASH_DEV_ID:
            dwAddr = spi_flash_table[index].start_addr + offset;
            printf("partName: %s\r\n", g_stSpiFlashPart.pPartInfo[index].name);
            os_mutex_lock(g_stSpiFlashPart.storage_mutex);
            spi_flash_ops.hw_read(dwAddr, data, len);
            os_mutex_unlock(g_stSpiFlashPart.storage_mutex);
            break;
        case INTERNAL_FLASH_DEV_ID:
            dwAddr = internal_flash_table[index].start_addr + offset;
            printf("partName: %s\r\n", g_stSpiFlashPart.pPartInfo[index].name);
            os_mutex_lock(g_stInternalFlashPart.storage_mutex);
            internal_flash_ops.hw_read(dwAddr, data, len);
            os_mutex_unlock(g_stInternalFlashPart.storage_mutex);
            break;
        default:
            break;
    }

    flash_data_print(data, len);
    free(data);
}
/* end */

