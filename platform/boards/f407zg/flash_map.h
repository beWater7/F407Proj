#ifndef _FLASH_MAP_F407ZG_H
#define _FLASH_MAP_F407ZG_H

#ifndef ADDR_FLASH_SECTOR_0
#define ADDR_FLASH_SECTOR_0     0x08000000u
#define ADDR_FLASH_SECTOR_1     0x08004000u
#define ADDR_FLASH_SECTOR_2     0x08008000u
#define ADDR_FLASH_SECTOR_3     0x0800C000u
#define ADDR_FLASH_SECTOR_4     0x08010000u
#define ADDR_FLASH_SECTOR_5     0x08020000u
#define ADDR_FLASH_SECTOR_6     0x08040000u
#define ADDR_FLASH_SECTOR_7     0x08060000u
#define ADDR_FLASH_SECTOR_8     0x08080000u
#define ADDR_FLASH_SECTOR_9     0x080A0000u
#define ADDR_FLASH_SECTOR_10    0x080C0000u
#define ADDR_FLASH_SECTOR_11    0x080E0000u
#define ADDR_FLASH_SECTOR_12    0x08100000u
#endif

/* menuconfig 生成。缺文件时按双槽，和改菜单之前的布局一致。 */
#if defined(__has_include)
#  if __has_include("app_slot_cfg.h")
#    include "app_slot_cfg.h"
#  endif
#endif
#ifndef APP_DUAL_SLOT
#define APP_DUAL_SLOT 1
#endif

#define APP1_FLASH_BASE         0x08008000u
/* 第二槽起点。单槽时运行镜像可以盖住这里，不能再把它当成一份独立程序。 */
#define APP2_FLASH_BASE         0x08060000u
/* 内部 Flash 顶。loader 两份都在 SPI，这里整段给 APP。 */
#define APP_FLASH_LIMIT         0x08100000u
/*
 * 直烧标记放在扇区 1（0x08004000，16KB）。boot 只用扇区 0。
 * 擦扇区 1 不会擦掉 boot。记录本身 8 字节，分区长度按记录留。
 */
#define PART_RES_BASE           0x08004000u
#define PART_RES_SIZE           256u

/* 0x08060000 到片尾，扇区 7–11，640KB。单槽不用它当独立程序。 */
#define APP2_REGION_SIZE        (APP_FLASH_LIMIT - APP2_FLASH_BASE)
#if APP_DUAL_SLOT
/* 扇区 2–6：352KB。前面扇区短，没法再长，再长就会切进 APP2。 */
#define APP1_FLASH_SIZE         (APP2_FLASH_BASE - APP1_FLASH_BASE)
#define APP2_FLASH_SIZE         APP2_REGION_SIZE
#else
/* 扇区 2–11：992KB，用到片尾。 */
#define APP1_FLASH_SIZE         (APP_FLASH_LIMIT - APP1_FLASH_BASE)
#define APP2_FLASH_SIZE         0u
#endif
/* 旧代码把两槽当成一样长。双槽时这是较短的第一槽。 */
#define APP_FLASH_SIZE          APP1_FLASH_SIZE
#define APP_SLOT_SIZE(addr) \
    (((addr) == APP2_FLASH_BASE) ? APP2_FLASH_SIZE : APP1_FLASH_SIZE)

#endif
