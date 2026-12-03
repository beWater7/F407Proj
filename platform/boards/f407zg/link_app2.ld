/* 双槽第二份。扇区 7–11，0x08060000 起 640KB，用到片尾。 */
ENTRY(Reset_Handler)

MEMORY
{
  FLASH (rx)      : ORIGIN = 0x08060000, LENGTH = 640K
  RAM   (xrw)     : ORIGIN = 0x20000000, LENGTH = 128K
  PSRAM (xrw)     : ORIGIN = 0x6C000000, LENGTH = 1020K
}

INCLUDE link_app_sections.ld
