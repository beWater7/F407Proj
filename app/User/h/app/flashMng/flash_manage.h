/***************************************************************
 * @file    :  storage_manage.h
 * @author  :  LDY
 * @version :  1.0
 * @date    :  2025-06-28
 * @brief   :  存储分区初始化模块
 *
 * @note    :
 *
 * @copyright Copyright (c) [2025] [LDY/STM32F407]
 ***************************************************************/

#ifndef __FLASH_MANAGE_H__
#define __FLASH_MANAGE_H__

#include <stdint.h>
#include "typedef.h"
#include "os_mutex.h"
#include "dev_manage.h"
#include "os_debug.h"

/* === 分区对象 === */
typedef struct storageCtrl STORAGE_CTRL_T, *STORAGE_CTRL_PTR;

#define PARTITION_MAGIC       0x55AA55AA    //魔幻数
#define SECTOR_SIZE           4096          /* 按你实际的 Flash 扇区大小定义 */
#define PARTITION_HEADER_SIZE SECTOR_SIZE   /* flash管理头必须单独占一个扇区, 不能存其他数据, 因为会擦除 */

/* 定义flash底层函数返回值 */
#define RETVAL void

/* SPI分区 */
typedef enum {
    PART_LOADER,    /* loader 主区（0x000000，64K） */
    PART_LOADER_BK, /* 备份（0x010000，64K）。主份校验失败时 boot 读这里 */
    PART_APP,       /* 网页升级暂存。一次只放一份镜像，0x020000 起 1MB */
    PART_OTA,      
    PART_LOG,       
    PART_WEB,       
    PART_CONFIG,    
    PART_CUSTOM,
    PART_MEDIA,     /* 大块媒体区：相册/视频/音频（放在原 0x020000-0x600000 空洞） */
    SPI_FLASH_PART_MAX
}SPI_PART_ID_EN;

/* 分区布局版本。必须与 f407zg.dts 里 partitions 节点的 layout 属性一致。
 * dts_apply_partitions() 发现版本不符时拒绝旧 dtb，改用固件内置表，
 * 防止"新固件 + 旧分区表"把 OTA 镜像写到 media 区里。 */
#define SPI_LAYOUT_VERSION  3u


/* 内部flash分区 */
typedef enum {
    PART_FW1,
    PART_FW2,
    PART_RES,
    INTERNAL_FLASH_PART_MAX
}INTERNAL_PART_ID_EN;


typedef struct {
    const char *name;
    uint32_t start_addr;
    uint32_t size;
    uint32_t flags;      /* PART_CRCCHECK_EN 等 */
    uint32_t size_used;
} STORAGE_PART_INFO_T, *STORAGE_PART_INFO_PTR;

#define PART_CRCCHECK_EN   (1u << 0)


/* 各种flash全局管理 */
typedef struct storage_manage {

    /* 存储介质名字 */
    const char *name;
    /* 存储介质大小 */
    uint32 dwSize;
    /* 是否启用 */
    uint8 byUsed;
    /* 分区数量 */ 
    uint8 byPartNum;

    /* 储存分区信息 */
    STORAGE_CTRL_PTR pStorageCtrl;

    /* 预留对齐 */
    uint8 byRes[2]; 

} STORAGE_MANAGE_T, *STORAGE_MANAGE_PTR;


typedef struct {
    /* === 抽象底层接口 === */
    RETVAL (*hw_read)(uint32_t addr, uint8_t *buf, uint32_t len);
    RETVAL (*hw_write)(uint32_t addr, uint8_t *buf, uint32_t len);
    RETVAL (*hw_erase)(uint32_t addr);
} STORAGE_HW_OPS_T, *STORAGE_HW_OPS_PTR;


typedef struct {    
    STORAGE_HW_OPS_PTR hw_ops;

    /* 方法指针, 内部实现 */
    int (*partition_write)(STORAGE_CTRL_T *self, uint8_t index, uint32_t offset, uint8_t *data, uint32_t len);
    int (*partition_read)(STORAGE_CTRL_T *self, uint8_t index, uint32_t offset, uint8_t *data, uint32_t len);
    int (*write_verify)(STORAGE_CTRL_T *self,  uint8_t index, uint32_t offset, uint8_t *data, uint32_t len);
    int (*partition_erase)(STORAGE_CTRL_T *self,  uint8_t index, uint32_t start_addr, uint32_t end_addr);
} STORAGE_PART_OPS_T, *STORAGE_PART_OPS_PTR;


typedef struct storageCtrl {
    /* 设备管理 */
    dev_obj dev;

    /* 指向part info table address */
    STORAGE_PART_INFO_PTR pPartInfo;

    /* 划分的分区数 */
    uint8_t byPartNum;

    /* 使用管理头管理 */
    uint8_t byManage;

    /* >0：当前任务的写入先改 RAM 里的 size_used，管理头等到批量结束再写一次。
     * 流式升级若每收到一块就擦管理头，既慢，掉电也会把分区长度清掉。 */
    uint8_t hdr_defer;

    /* 实现线程安全需要锁。读、写、擦都必须拿这把锁，SPI 命令不能交错。 */
    os_mutex_t lock;

    /* 批量写的所有者。别的任务写同一介质时仍立刻落头，避免被升级的批量拖住。 */
    os_task_handle hdr_owner;
    uint32_t hdr_dirty;

    STORAGE_PART_OPS_T stPartOps;
} STORAGE_CTRL_T, *STORAGE_CTRL_PTR;


/* 管理头扇区里的一条记录。提交时追加到下一个空白槽，不擦掉上一份。
 * 读的时候取 CRC 通过且 seq 最大的那条。旧的 12 字节头（无 seq）视为 seq=0。
 * 槽满才擦整扇区重写第一条，掉电窗口从「每次提交」变成「每 256 次才有一次」。 */
typedef struct
{
    uint32_t magic;      /* 魔数 */
    uint32_t used_size;  /* 已用容量 */
    uint32_t seq;        /* 递增序号，0 和 0xFFFFFFFF 留给旧头和空白槽 */
    uint32_t crc;        /* CRC32，覆盖 magic、used_size、seq */
} PartitionHeader;

#define PARTITION_HDR_SLOTS (PARTITION_HEADER_SIZE / sizeof(PartitionHeader))


#define HW_READ(a, b, c)    (self->stPartOps.hw_ops->hw_read(a, b, c))
#define HW_WRITE(a, b, c)   (self->stPartOps.hw_ops->hw_write(a, b, c))
#define HW_ERASE(a)         (self->stPartOps.hw_ops->hw_erase(a))
//#define HW_ERASE(a)         (self->stPartOps.hw_ops->hw_erase?self->stPartOps.hw_ops->hw_erase(a):(void)a)


void flash_data_print(uint8_t *addr, uint16_t len);
void hex_dump(uint8_t part, uint32_t offset, uint32_t len, uint8_t dev_id);

/* === 实例化函数 === */
void FlashPartition_Init(STORAGE_CTRL_PTR self, STORAGE_PART_INFO_PTR pStPartInfo, uint8_t byPartNum, STORAGE_HW_OPS_PTR pPartHwOps);

/* 把多次 partition_write 收成一次操作：中间只改 RAM 的 size_used，
 * end 时每个被写过的分区擦/写一次管理头。abort 丢弃 RAM 里的新长度，不落头。 */
int storage_batch_begin(STORAGE_CTRL_T *self);
int storage_batch_end(STORAGE_CTRL_T *self);
void storage_batch_abort(STORAGE_CTRL_T *self);

/* 只动分区数据区，不改管理头、不改 size_used。
 * 日志自己在数据区里维护环形头，不能每写一条就擦一次管理头。 */
int spi_part_read(uint8_t part, uint32_t offset, uint8_t *buf, uint32_t len);
int spi_part_program(uint8_t part, uint32_t offset, const uint8_t *buf, uint32_t len);
int spi_part_erase(uint8_t part, uint32_t offset, uint32_t len);

/* 读出序号最大的那份管理头。没有合法记录时返回 -1。 */
int spi_part_hdr_load(uint8_t part, PartitionHeader *out);
/* 追加一份新头。长度没变则不写。 */
int spi_part_hdr_store(uint8_t part, uint32_t used_size);

/* 用设备树(dts)分区表覆盖 spi_flash_table 的 addr/size/flags, 返回应用到的分区数 */
int dts_apply_partitions(void);

/* 自定义区 */
#define SPI_FLASH_WRITE_VERIFY(part, offset, buf, size) \
    (g_stSpiFlashPart.stPartOps.write_verify(&g_stSpiFlashPart, part, offset, buf, size))

#define SPI_FLASH_WRITE(part, offset, buf, size) \
    (g_stSpiFlashPart.stPartOps.partition_write(&g_stSpiFlashPart, part, offset, buf, size))

/* 一次逻辑操作里的多段写入（配置重建、web 的 CRC+正文、流式升级）。
 * BEGIN 之后的 SPI_FLASH_WRITE 不擦管理头，END 时按最终 size_used 写一次。
 * 失败路径必须 ABORT，否则本任务后续写入都不会再落头。 */
#define SPI_FLASH_BATCH_BEGIN()  storage_batch_begin(&g_stSpiFlashPart)
#define SPI_FLASH_BATCH_END()    storage_batch_end(&g_stSpiFlashPart)
#define SPI_FLASH_BATCH_ABORT()  storage_batch_abort(&g_stSpiFlashPart)

#define SPI_FLASH_READ(part, offset, buf, size) \
    (g_stSpiFlashPart.stPartOps.partition_read(&g_stSpiFlashPart, part, offset, buf, size))

/* 兼容旧接口名（id 参数忽略，当前仅 SPI） */
#define PartitionRead(part, offset, buf, size, id) \
    SPI_FLASH_READ((part), (offset), (buf), (size))

#define SPI_FLASH_ERASE(part, start, end) \
    (g_stSpiFlashPart.stPartOps.partition_erase(&g_stSpiFlashPart, part, start, end))

#define SPI_FLASH_ERASE_ALL(part) \
    (g_stSpiFlashPart.stPartOps.partition_erase(&g_stSpiFlashPart, part, spi_flash_table[part].start_addr, \
                                               spi_flash_table[part].start_addr+spi_flash_table[part].size))

extern STORAGE_PART_INFO_T spi_flash_table[];

extern STORAGE_CTRL_T g_stSpiFlashPart;

/* 分区表与初始化条目：实现在 flashMng/flash_part_table.c。
 * 产品固件和 demos/lcd 都链接同一份，改布局只需要改一处。
 * gstFlashManage 目前固定两项（spi nor / internal），这里带长度声明，
 * 方便 partition_info_show() 用 sizeof 遍历。 */
#define GST_FLASH_MEDIA_NUM  2
extern STORAGE_MANAGE_T gstFlashManage[GST_FLASH_MEDIA_NUM];
void spi_flash_region_init(void);
void internal_flash_region_init(void);


/* 自定义区 */
#define INTERNAL_FLASH_WRITE_VERIFY(part, buf, size) \
    (g_stInternalFlashPart.stPartOps.write_verify(&g_stInternalFlashPart, part, 0, buf, size))

#define INTERNAL_FLASH_WRITE(part, buf, size) \
    (g_stInternalFlashPart.stPartOps.partition_write(&g_stInternalFlashPart, part, 0, buf, size))

#define INTERNAL_FLASH_READ(part, offset, buf, size) \
    (g_stInternalFlashPart.stPartOps.partition_read(&g_stInternalFlashPart, part, offset, buf, size))

#define INTERNAL_FLASH_ERASE(part, start, end) \
    (g_stSpiFlashPart.stPartOps.partition_erase(&g_stInternalFlashPart, part, start, end))

#define INTERNAL_FLASH_ERASE_ALL(part) \
    (g_stSpiFlashPart.stPartOps.partition_erase(&g_stInternalFlashPart, part, internal_flash_table[part].start_addr, \
                                               internal_flash_table[part].start_addr+internal_flash_table[part].size))

extern STORAGE_PART_INFO_T internal_flash_table[];

extern STORAGE_CTRL_T g_stInternalFlashPart;

#define STOR_PREFIX  "[STOR] "
#define STOR_ALERT   KERN_ALERT STOR_PREFIX
#define STOR_ERROR   KERN_ERROR STOR_PREFIX
#define STOR_WARN    KERN_WARN STOR_PREFIX
#define STOR_REPORT  KERN_REPORT STOR_PREFIX
#define STOR_TRACE   KERN_TRACE STOR_PREFIX

#define STORAGE_MNG_DEBUG  0

#if STORAGE_MNG_DEBUG
#define STOR_DEBUG(format, ...) os_printf_api(format, __func__,__LINE__,##__VA_ARGS__)
#define STOR_INFO(format, ...) os_printf_api(STOR_PREFIX format, __FUNCTION__, __LINE__, ##__VA_ARGS__)
#else
#define STOR_DEBUG(format, ...) do { } while (0)
#define STOR_INFO(format, ...)  do { } while (0)
#endif


/* FLASH 数据打印---小端 */
#define FLASH_DATA_LITTLE_END 1

#endif /* __FLASH_MANAGE_H__ */



