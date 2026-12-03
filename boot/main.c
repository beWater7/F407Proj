/***************************************************************
 * @file    : main.c (boot)
 * @author  : LDY
 * @version : 1.0
 * @date    : 2026-08-25
 * @brief   : 固化 boot——多介质加载 loader 到 SRAM 并跳转
 *
 * 加载顺序（每个源都做 CRC32 + 尺寸校验）：
 *   1. SPI NOR  PART_LOADER      （固定主源，SPI 正常时永远用它）
 *   2. SPI NOR  PART_LOADER_BK   （主份头或 CRC 坏了再读这份）
 *   3. UART XMODEM-CRC           （兜底：接收 [loader_header_t][loader.bin]）
 *   4. fail-safe：直接跳内部 Flash 合法 APP1/APP2
 *   5. 全部失败：死循环等待 XMODEM
 *
 * boot 自身在内部 Flash XIP，不做任何 OTA，固化后只烧一次。
 *
 * @note   与 app/loader 侧的 flash_manage.h / loader_meta.h 保持一致。
 * @copyright Copyright (c) [2026] [LDY/STM32F407]
 ***************************************************************/
#include "stm32f4xx.h"
#include <string.h>
#include <stdio.h>
#include "bsp_debug_usart.h"
#include "bsp_spi_flash.h"
#include "bsp_led.h"
#include "crc.h"
#include "loader_meta.h"
#include "flash_map.h"
#include "reset_reason.h"

#define APP1_ADDRESS        APP1_FLASH_BASE
#define APP2_ADDRESS        APP2_FLASH_BASE

/* 与 flash_manage.h 的 PartitionHeader 一致。
 * 管理头扇区里按 16 字节追加，读 seq 最大且 CRC 通过的那条。
 * 旧固件的头是 12 字节（magic、used_size、crc），当作 seq=0。 */
#define PARTITION_MAGIC     0x55AA55AAu
#define PART_HEADER_SIZE    0x1000u
#define PART_HDR_REC        16u
#define PART_HDR_LEGACY_CRC 8u

typedef void (*jump_cb)(void);

static volatile uint32_t g_tick = 0;

void SysTick_Handler(void)
{
    g_tick++;
}

/* reset_handler.s 无条件调用 FSMC_SRAM_Init；stage0 不使用外部 PSRAM，空实现 */
void FSMC_SRAM_Init(void) {}

/* app 打开过 IWDG 之后，复位不会关掉它。这里只重装计数，不会把狗启动。 */
static void iwdg_kick(void)
{
    IWDG->KR = 0xAAAAU;
}

static void DelayMs(uint32_t ms)
{
    uint32_t start = g_tick;
    while ((uint32_t)(g_tick - start) < ms) {
        iwdg_kick();
    }
}

/* ==================== 串口 ==================== */
static void uart_putc(uint8_t c)
{
    USART_SendData(DEBUG_USART, c);
    while (USART_GetFlagStatus(DEBUG_USART, USART_FLAG_TXE) == RESET);
}

/* 返回 0 收到，1 超时。必须空转轮询 RXNE：DelayMs(1) 会在 115200 下丢包。 */
static uint8_t uart_getc(uint8_t *p, uint32_t timeout_ms)
{
    uint32_t start = g_tick;

    if (timeout_ms == 0u) {
        timeout_ms = 1u;
    }
    while ((uint32_t)(g_tick - start) < timeout_ms) {
        iwdg_kick();
        uint32_t sr = DEBUG_USART->SR;
        if (sr & USART_FLAG_ORE) {
            (void)DEBUG_USART->DR;
        }
        if (sr & USART_FLAG_RXNE) {
            *p = (uint8_t)USART_ReceiveData(DEBUG_USART);
            return 0;
        }
    }
    if (DEBUG_USART->SR & USART_FLAG_RXNE) {
        *p = (uint8_t)USART_ReceiveData(DEBUG_USART);
        return 0;
    }
    return 1;
}

/* ==================== 跳转 ==================== */
static int app_image_valid(uint32_t app_addr)
{
    uint32_t msp;
    uint32_t reset;

#if APP_DUAL_SLOT
    if ((app_addr != APP1_ADDRESS) && (app_addr != APP2_ADDRESS)) {
        return 0;
    }
#else
    if (app_addr != APP1_ADDRESS) {
        return 0;
    }
#endif
    msp = *(volatile uint32_t *)app_addr;
    reset = *(volatile uint32_t *)(app_addr + 4u);

    if (msp < 0x20000000u || msp > 0x20020000u) {
        return 0;
    }
    if ((reset & 1u) == 0u) {
        return 0;
    }
    reset &= ~1u;
    if (reset < app_addr || reset >= (app_addr + APP_SLOT_SIZE(app_addr))) {
        return 0;
    }
    return 1;
}

static void jump_to_loader(void)
{
    uint32_t msp = *(volatile uint32_t *)LOADER_RAM_BASE;
    uint32_t pc  = *(volatile uint32_t *)(LOADER_RAM_BASE + 4u);

    printf("[boot] jump loader: MSP=0x%08lx PC=0x%08lx VTOR=0x%08lx\n",
           (unsigned long)msp, (unsigned long)pc, (unsigned long)LOADER_RAM_BASE);

    if (msp < 0x20000000u || msp > 0x20020000u) {
        printf("[boot] loader MSP invalid\n");
        return;
    }
    if ((pc & 1u) == 0u) {
        printf("[boot] loader PC not Thumb\n");
        return;
    }

    __disable_irq();
    SCB->VTOR = LOADER_RAM_BASE;
    __DSB();
    __ISB();
    __set_MSP(msp);
    __ISB();
    ((jump_cb)pc)();
    while (1) {}
}

static void jump_app(uint32_t app_addr)
{
    uint32_t msp = *(volatile uint32_t *)app_addr;
    uint32_t pc  = *(volatile uint32_t *)(app_addr + 4u);

    printf("[boot] fail-safe jump APP @0x%08lx\n", (unsigned long)app_addr);
    __disable_irq();
    SCB->VTOR = app_addr;
    __DSB();
    __ISB();
    __set_MSP(msp);
    __ISB();
    ((jump_cb)pc)();
    while (1) {}
}

/* 从管理头扇区里挑 seq 最大的合法记录。空白槽后面不会再有记录。 */
static int part_hdr_pick(uint32_t spi_base, uint32_t *used)
{
    static uint8_t sec[PART_HEADER_SIZE];
    uint32_t magic;
    uint32_t used_sz;
    uint32_t seq_v;
    uint32_t crc_v;
    uint32_t old_crc;
    uint32_t best_seq = 0;
    uint32_t best_used = 0;
    uint32_t i;
    int found = 0;

    SPI_FLASH_BufferRead(spi_base, sec, PART_HEADER_SIZE);
    for (i = 0; i < (PART_HEADER_SIZE / PART_HDR_REC); i++) {
        const uint8_t *raw = sec + i * PART_HDR_REC;
        int b;
        int blank = 1;

        for (b = 0; b < (int)PART_HDR_REC; b++) {
            if (raw[b] != 0xFFu) {
                blank = 0;
                break;
            }
        }
        if (blank) {
            break;
        }

        memcpy(&magic, raw + 0, 4);
        memcpy(&used_sz, raw + 4, 4);
        memcpy(&seq_v, raw + 8, 4);
        memcpy(&crc_v, raw + 12, 4);
        if (magic == PARTITION_MAGIC && seq_v != 0xFFFFFFFFu &&
            crc32_checksum(raw, 12) == crc_v) {
            if (!found || seq_v >= best_seq) {
                best_seq = seq_v;
                best_used = used_sz;
                found = 1;
            }
            continue;
        }
        memcpy(&old_crc, raw + PART_HDR_LEGACY_CRC, 4);
        if (magic == PARTITION_MAGIC &&
            crc32_checksum(raw, PART_HDR_LEGACY_CRC) == old_crc) {
            if (!found) {
                best_seq = 0;
                best_used = used_sz;
                found = 1;
            }
        }
    }
    if (!found) {
        return -1;
    }
    *used = best_used;
    return 0;
}

/* ==================== loader 加载 ==================== */
/* 从 SPI 分区读 loader：base 为分区基址，分区头占 0x1000 */
static int loader_load_from_spi(uint32_t spi_base)
{
    loader_header_t lh;
    uint32_t crc;
    uint32_t used_sz;

    if (part_hdr_pick(spi_base, &used_sz) != 0) {
        printf("[boot] SPI 0x%06lx: part hdr bad\n", (unsigned long)spi_base);
        return -1;
    }
    if (used_sz < sizeof(lh) ||
        used_sz > PART_HEADER_SIZE + LOADER_MAX_SIZE) {
        printf("[boot] SPI 0x%06lx: used_size %lu bad (need %lu~%lu)\n",
               (unsigned long)spi_base, (unsigned long)used_sz,
               (unsigned long)sizeof(lh),
               (unsigned long)(PART_HEADER_SIZE + LOADER_MAX_SIZE));
        return -1;
    }

    SPI_FLASH_BufferRead(spi_base + PART_HEADER_SIZE, (uint8_t *)&lh, sizeof(lh));
    if (lh.magic != LOADER_HDR_MAGIC || lh.size == 0u || lh.size > LOADER_MAX_SIZE) {
        printf("[boot] SPI 0x%06lx: loader hdr bad magic=0x%08lx exp=0x%08lx "
               "size=%lu\n",
               (unsigned long)spi_base,
               (unsigned long)lh.magic, (unsigned long)LOADER_HDR_MAGIC,
               (unsigned long)lh.size);
        return -1;
    }

    /* 直接读到 SRAM 运行基址 */
    SPI_FLASH_BufferRead(spi_base + PART_HEADER_SIZE + sizeof(lh),
                         (uint8_t *)LOADER_RAM_BASE, lh.size);
    crc = crc32_checksum((const uint8_t *)LOADER_RAM_BASE, lh.size);
    if (crc != lh.crc32) {
        printf("[boot] SPI 0x%06lx: crc fail got=0x%08lx exp=0x%08lx\n",
               (unsigned long)spi_base, (unsigned long)crc, (unsigned long)lh.crc32);
        return -1;
    }
    printf("[boot] SPI 0x%06lx: loader ver=0x%08lx size=%lu used=%lu crc ok\n",
           (unsigned long)spi_base, (unsigned long)lh.version,
           (unsigned long)lh.size, (unsigned long)used_sz);
    return 0;
}

/* ==================== XMODEM-CRC 兜底 ==================== */
#define X_SOH 0x01u
#define X_EOT 0x04u
#define X_ACK 0x06u
#define X_NAK 0x15u
#define X_CAN 0x18u

/* XMODEM-CRC16：poly 0x1021, init 0x0000, MSB-first */
static uint16_t xmodem_crc16(const uint8_t *data, uint32_t len)
{
    uint16_t crc = 0;
    while (len--) {
        crc ^= (uint16_t)((*data++) << 8);
        for (int b = 0; b < 8; b++) {
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u)
                                  : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

/*
 * 接收 [loader_header_t][loader.bin] 到 dst（=LOADER_RAM_BASE）。
 * 首个 128B 块含 loader 头 + body 前 112B，其余块依次追加。
 * 成功返回 0，*out_size = loader.bin 字节数。
 */
static int xmodem_receive_loader(uint8_t *dst, uint32_t *out_size)
{
    loader_header_t hdr = {0};
    uint8_t buf[128];
    uint32_t body_len = 0;
    uint32_t blk = 0;
    uint8_t c;
    int i;
    int have_soh;

    printf("[boot] XMODEM-CRC: 等待发送 [16B loader头 + loader.bin]...\n");

    /* 握手：连发 'C' 请求 CRC 模式。首个 SOH 已读到，必须留给下面的块解析，
     * 否则会把 seq 当成下一包的起始字节，整次传输错位。 */
    have_soh = 0;
    for (i = 0; i < 40; i++) {
        uart_putc('C');
        if (uart_getc(&c, 2000) == 0 && c == X_SOH) {
            have_soh = 1;
            break;
        }
    }
    if (i >= 40) {
        printf("[boot] XMODEM 无响应\n");
        return -1;
    }

    while (1) {
        uint8_t bnum, bnum2, hi, lo;
        int data_ok;

        if (have_soh) {
            have_soh = 0;
            c = X_SOH;
        } else if (uart_getc(&c, 3000) != 0) {
            uart_putc(X_NAK);
            continue;
        }
        if (c == X_EOT) {
            uart_putc(X_ACK);
            break;
        }
        if (c == X_CAN) {
            return -1;
        }
        if (c != X_SOH) {
            continue;
        }

        if (uart_getc(&bnum, 1000) != 0 || uart_getc(&bnum2, 1000) != 0) {
            uart_putc(X_NAK);
            continue;
        }
        if (bnum != (uint8_t)(blk + 1u) || bnum2 != (uint8_t)~bnum) {
            uart_putc(X_NAK);
            continue;
        }

        data_ok = 1;
        for (i = 0; i < 128; i++) {
            if (uart_getc(&c, 1000) != 0) {
                data_ok = 0;
                break;
            }
            buf[i] = c;
        }
        if (!data_ok) {
            uart_putc(X_NAK);
            continue;
        }
        if (uart_getc(&hi, 1000) != 0 || uart_getc(&lo, 1000) != 0) {
            uart_putc(X_NAK);
            continue;
        }
        if (xmodem_crc16(buf, 128) != (uint16_t)((hi << 8) | lo)) {
            uart_putc(X_NAK);
            continue;
        }
        uart_putc(X_ACK);

        if (blk == 0u) {
            memcpy(&hdr, buf, sizeof(hdr));
            if (hdr.magic != LOADER_HDR_MAGIC || hdr.size == 0u ||
                hdr.size > LOADER_MAX_SIZE) {
                printf("[boot] XMODEM loader 头非法 magic=0x%08lx size=%lu\n",
                       (unsigned long)hdr.magic, (unsigned long)hdr.size);
                return -1;
            }
            memcpy(dst, buf + sizeof(hdr), 128u - sizeof(hdr));
            body_len = 128u - sizeof(hdr);
        } else {
            memcpy(dst + body_len, buf, 128);
            body_len += 128u;
        }
        blk++;
    }

    if (blk == 0u) {
        printf("[boot] XMODEM 未收到数据块\n");
        return -1;
    }
    if (body_len < hdr.size) {
        printf("[boot] XMODEM 长度不足 %lu < %lu\n",
               (unsigned long)body_len, (unsigned long)hdr.size);
        return -1;
    }
    if (crc32_checksum(dst, hdr.size) != hdr.crc32) {
        printf("[boot] XMODEM CRC32 校验失败\n");
        return -1;
    }
    *out_size = hdr.size;
    printf("[boot] XMODEM 接收 ok: ver=0x%08lx size=%lu\n",
           (unsigned long)hdr.version, (unsigned long)hdr.size);
    return 0;
}

/* ==================== reset reason ==================== */
/* boot is the first code that runs after ANY reset, so reading RCC_CSR here
 * tells us who reset the board last time. Read+clear so the next reset is
 * not confused with this one.
 * FLASH_OPTCR bit5 (WDG_SW) = IWDG mode: 1 = software (only app arms it),
 *                                         0 = hardware (armed at power-on,
 *                                         cannot be disabled -> boot/loader
 *                                         hang also resets).
 * 注意 bit0 是 OPTLOCK（选项字节锁，正常启动后恒为 1），不能拿来判断模式。 */
static void report_reset_reason(void)
{
    uint32_t csr = RCC->CSR;
    uint32_t iwdg_sw = (FLASH->OPTCR & FLASH_OPTCR_WDG_SW) ? 1u : 0u;
    reset_record_t rec;
    char s_last[32];
    char s_prev[32];

    /* 上一次启动写进备份寄存器的历史（VBAT 有电才有效） */
    reset_record_read(&rec);

    printf("[boot] RST:");
    if (csr & RCC_CSR_LPWRRSTF) { printf(" LPWR"); }
    if (csr & RCC_CSR_WWDGRSTF) { printf(" WWDG"); }
    if (csr & RCC_CSR_WDGRSTF)  { printf(" IWDG"); }
    if (csr & RCC_CSR_SFTRSTF)  { printf(" SW");   }
    if (csr & RCC_CSR_PORRSTF)  { printf(" POR");  }
    if (csr & RCC_CSR_PADRSTF)  { printf(" NRST"); }
    if (csr & RCC_CSR_BORRSTF)  { printf(" BOR");  }
    if ((csr & RESET_FLAG_MASK) == 0u) { printf(" none"); }
    printf(" | IWDG=%s\n", iwdg_sw ? "SW" : "HW");

    if (rec.valid) {
        reset_reason_str(rec.last_csr, s_last, sizeof(s_last));
        reset_reason_str(rec.prev_csr, s_prev, sizeof(s_prev));
        printf("[boot] hist: prev=RST %s | before=RST %s | boots=%lu\n",
               s_last, s_prev, (unsigned long)rec.boot_count);
    } else {
        printf("[boot] hist: empty (VBAT lost or first boot)\n");
    }

    /* 先落盘再清标志：清完 RCC_CSR 就再也读不回来了 */
    reset_record_write(csr);
    RCC->CSR |= RCC_CSR_RMVF;
}

/* ==================== main ==================== */
int main(void)
{
    uint32_t loader_size = 0;
    int i;

    iwdg_kick();
    SysTick_Config(SystemCoreClock / 1000);
    Debug_USART_Config();
    LED_GPIO_Config();
    LED_RGBOFF;

    printf("\n===== boot %s %s =====\n", __DATE__, __TIME__);
    report_reset_reason();

    SPI_FLASH_Init();
    DelayMs(200);

    printf("[boot] spi flash id=0x%06lx\n", (unsigned long)SPI_FLASH_ReadID());
#if APP_DUAL_SLOT
    printf("[boot] ROM: dual app1@0x%08lx/%lu app2@0x%08lx/%lu\n",
           (unsigned long)APP1_ADDRESS, (unsigned long)APP1_FLASH_SIZE,
           (unsigned long)APP2_ADDRESS, (unsigned long)APP2_FLASH_SIZE);
#else
    printf("[boot] ROM: single app@0x%08lx size=%lu\n",
           (unsigned long)APP1_ADDRESS, (unsigned long)APP_FLASH_SIZE);
#endif
    printf("[boot] loader: spi@0x%06lx | spi bk@0x%06lx | xmodem\n",
           (unsigned long)LOADER_SPI_ACTIVE_BASE,
           (unsigned long)LOADER_SPI_BACKUP_BASE);

    /* 1) SPI 主 loader：固定加载，失败重试 3 次（坏 CRC 可能是读到一半） */
    printf("[boot] 1) SPI PART_LOADER\n");
    for (i = 0; i < 3; i++) {
        if (loader_load_from_spi(LOADER_SPI_ACTIVE_BASE) == 0) {
            LED_GREEN;
            jump_to_loader();
        }
        DelayMs(50);
    }
    /* 2) SPI 备份。和主份不在同一段，主份写到一半时这份还是上一份好的。 */
    printf("[boot] 2) SPI PART_LOADER_BK\n");
    for (i = 0; i < 3; i++) {
        if (loader_load_from_spi(LOADER_SPI_BACKUP_BASE) == 0) {
            LED_GREEN;
            jump_to_loader();
        }
        DelayMs(50);
    }

    /* 3) UART XMODEM 兜底 */
    printf("[boot] 3) UART XMODEM\n");
    if (xmodem_receive_loader((uint8_t *)LOADER_RAM_BASE, &loader_size) == 0) {
        LED_GREEN;
        jump_to_loader();
    }

    /* 4) fail-safe：直接跳合法 APP */
    if (app_image_valid(APP1_ADDRESS)) {
        LED_BLUE;
        jump_app(APP1_ADDRESS);
    }
#if APP_DUAL_SLOT
    if (app_image_valid(APP2_ADDRESS)) {
        LED_BLUE;
        jump_app(APP2_ADDRESS);
    }
#endif

    /* 5) 无 loader 也无 APP：循环等待 XMODEM 恢复 */
    printf("[boot] 无可用 loader/APP，进入恢复模式（XMODEM）\n");
    while (1) {
        LED_RED;
        DelayMs(500);
        LED_RGBOFF;
        DelayMs(500);
        if (xmodem_receive_loader((uint8_t *)LOADER_RAM_BASE, &loader_size) == 0) {
            LED_GREEN;
            jump_to_loader();
        }
    }

    return 0;
}
