/* 演示固件固定用双槽的第一份：0x08008000 / 352KB（= APP1_FLASH_SIZE，
 * 正好停在 APP2 起点 0x08060000）。产品应用用菜单生成的 link_app_gen.ld。
 *
 * 注意：演示固件不用 APP2，但链接上限给到 352KB 就是为了留余量——
 * 双槽模式下 boot / loader 的 app_image_valid() 也是按 352KB 校验 APP1 的，
 * 两边口径必须一致，否则镜像一超过 256KB 就会被判"非法"跳不进去。 */
ENTRY(Reset_Handler)

MEMORY
{
  FLASH (rx)      : ORIGIN = 0x08008000, LENGTH = 352K
  RAM   (xrw)     : ORIGIN = 0x20000000, LENGTH = 128K
  PSRAM (xrw)     : ORIGIN = 0x6C000000, LENGTH = 1020K
}

INCLUDE link_app_sections.ld
