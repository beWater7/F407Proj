/*
 * usb_shell.c — USB demo 的串口命令
 *
 * 命令只做“看得见”的事：查看枚举状态、列目录、读小文件、写/删文件。
 * 这样读写 U 盘时能同时验证 USB 链路和 FatFs 两层。
 *
 * FatFs 没开 _FS_REENTRANT，所有文件操作都在 usb_fs_lock() 里做，
 * 避免和 usb_host_task 的挂载/卸载撞上。
 */

#include <string.h>

#include "ff.h"
#include "shell_src.h"
#include "shell_control.h"
#include "usb_host.h"

#include "usbh_core.h"
#include "usbh_msc_scsi.h"
#include "usb_hcd.h"

/* 主机栈全局实例（usbh_usr.c 定义） */
extern USBH_HOST USB_Host;

#define USB_DRIVE     "0:"

/* FIL 里带 _MAX_SS(4096) 的扇区窗口，放栈上会顶穿小任务栈。
 * shell 命令串行执行，所有命令共用这一份即可。 */
static FIL s_file;

/* 把用户输入的相对路径补成 "0:xxx"，已经是 "N:" 的原样返回 */
static void make_path(char *dst, unsigned dst_len, const char *src)
{
    if (src == NULL || src[0] == '\0') {
        strncpy(dst, USB_DRIVE, dst_len - 1);
    } else if (src[1] == ':') {
        strncpy(dst, src, dst_len - 1);
    } else {
        strncpy(dst, USB_DRIVE, dst_len - 1);
        strncat(dst, src, dst_len - strlen(dst) - 1);
    }
    dst[dst_len - 1] = '\0';
}

/* 取一个以空格分隔的 token，把分隔符改成 '\0' 并让 *pp 越过它 */
static char *take_token(char **pp)
{
    char *s = *pp;
    char *start;

    while (*s == ' ') {
        s++;
    }
    if (*s == '\0') {
        *pp = s;
        return NULL;
    }
    start = s;
    while (*s != '\0' && *s != ' ') {
        s++;
    }
    if (*s == ' ') {
        *s++ = '\0';
    }
    *pp = s;
    return start;
}

/* 进入文件操作前的公共检查：拿锁 + 确认已挂载。
 * 返回 0 表示可以继续，调用方最终要走 fs_done()。 */
static int fs_begin(const char *who)
{
    usb_fs_lock();
    if (!usb_host_mounted()) {
        printk("\r\n%s: no mounted volume\r\n%s", who, SHELL_PROMPT);
        usb_fs_unlock();
        return -1;
    }
    return 0;
}

static void fs_done(void)
{
    usb_fs_unlock();
    printk("%s", SHELL_PROMPT);
}

/* usbhelp */
static void cmd_help(void *arg)
{
    (void)arg;
    printk("\r\nusb commands:\r\n");
    printk("  usb             enumeration / mount state\r\n");
    printk("  df              free / total space on the U-disk\r\n");
    printk("  ls [dir]        list directory\r\n");
    printk("  cat <file>      print a text file (max 64KB)\r\n");
    printk("  write <file> <text>\r\n");
    printk("  rm <file>       delete a file\r\n");
    printk("  mkdir <dir>     create a directory\r\n");
    printk("%s", SHELL_PROMPT);
}

/* usb —— 打印 USB 链路状态和枚举结果 */
static void cmd_usb(void *arg)
{
    (void)arg;

    printk("\r\nusb: connected=%d mounted=%d\r\n",
           usb_host_connected(), usb_host_mounted());

    if (usb_host_connected()) {
        USBH_DevDesc_TypeDef *d = &USB_Host.device_prop.Dev_Desc;
        uint32_t sectors = usb_host_capacity_sectors();

        printk("  VID:PID  %04X:%04X\r\n",
               (unsigned)d->idVendor, (unsigned)d->idProduct);
        /* OTG_FS 只有全速；HPRT0 编码 0=high 1=full 2=low */
        printk("  speed    %s\r\n",
               USB_Host.device_prop.speed == 1 ? "full (12Mbps)" : "not full");
        printk("  capacity %lu sectors = %lu MB\r\n",
               (unsigned long)sectors, (unsigned long)(sectors / 2048U));
    } else {
        printk("  no device (in host mode, waiting for a U-disk)\r\n");
    }
    printk("  FatFs volume %s, MSCapacity=%lu\r\n",
           USB_DRIVE, (unsigned long)USBH_MSC_Param.MSCapacity);
    printk("%s", SHELL_PROMPT);
}

/* df —— FatFs 空间统计 */
static void cmd_df(void *arg)
{
    DWORD nclst = 0;
    FATFS *fs = NULL;
    FRESULT res;

    (void)arg;

    if (fs_begin("df") != 0) {
        return;
    }

    res = f_getfree(USB_DRIVE, &nclst, &fs);
    if (res == FR_OK && fs != NULL && fs->csize != 0) {
        /* nclst 是空闲簇数；每簇 csize 个扇区，每扇区 512 字节 */
        unsigned long long bytes = (unsigned long long)nclst * fs->csize * 512U;
        printk("\r\ndf: free=%lu MB cluster=%u sectors\r\n",
               (unsigned long)(bytes / (1024U * 1024U)), (unsigned)fs->csize);
    } else {
        printk("\r\ndf: f_getfree res=%d\r\n", (int)res);
    }
    fs_done();
}

/* ls [dir] */
static void cmd_ls(void *arg)
{
    char *p = (char *)arg;
    (void)take_token(&p);       /* 第一个 token 是命令名 */
    char *d = take_token(&p);
    char path[64];
    DIR dir;
    FILINFO fno;
    FRESULT res;
    unsigned n = 0;

    /* FatFs 开了 _USE_LFN，f_readdir 会检查 fno.lfname；不清零的话它是栈上的
     * 垃圾指针，会把长文件名写进随机地址。这里不要长文件名，lfname 保持 NULL。 */
    memset(&fno, 0, sizeof(fno));

    if (fs_begin("ls") != 0) {
        return;
    }

    make_path(path, sizeof(path), d);
    res = f_opendir(&dir, path);
    if (res != FR_OK) {
        printk("\r\nls %s: res=%d\r\n", path, (int)res);
        fs_done();
        return;
    }

    printk("\r\n%s\r\n", path);
    for (;;) {
        res = f_readdir(&dir, &fno);
        if (res != FR_OK || fno.fname[0] == '\0') {
            break;
        }
        printk("  %c %-12s %8lu\r\n",
               (fno.fattrib & AM_DIR) ? 'd' : '-',
               fno.fname, (unsigned long)fno.fsize);
        n++;
    }
    f_closedir(&dir);
    printk("  %u item(s), res=%d\r\n", n, (int)res);
    fs_done();
}

/* cat <file> */
static void cmd_cat(void *arg)
{
    char *p = (char *)arg;
    (void)take_token(&p);       /* 第一个 token 是命令名 */
    char *name = take_token(&p);
    char path[64];
    FIL *fil = &s_file;
    FRESULT res;
    UINT br = 0;
    char buf[129];
    unsigned total = 0;

    if (name == NULL) {
        printk("\r\nusage: cat <file>\r\n%s", SHELL_PROMPT);
        return;
    }
    if (fs_begin("cat") != 0) {
        return;
    }

    make_path(path, sizeof(path), name);
    res = f_open(fil, path, FA_READ);
    if (res != FR_OK) {
        printk("\r\ncat %s: res=%d\r\n", path, (int)res);
        fs_done();
        return;
    }

    printk("\r\n--- %s (%lu bytes) ---\r\n", path, (unsigned long)fil->fsize);
    for (;;) {
        res = f_read(fil, buf, sizeof(buf) - 1, &br);
        if (res != FR_OK || br == 0) {
            break;
        }
        buf[br] = '\0';
        printk("%s", buf);
        total += br;
        if (total >= 64U * 1024U) {
            printk("\r\n... truncated at %u bytes\r\n", total);
            break;
        }
    }
    f_close(fil);
    printk("\r\n--- end, %u bytes ---\r\n", total);
    fs_done();
}

/* write <file> <text> */
static void cmd_write(void *arg)
{
    char *p = (char *)arg;
    (void)take_token(&p);       /* 第一个 token 是命令名 */
    char *name = take_token(&p);
    char *text;
    char path[64];
    FIL *fil = &s_file;
    FRESULT res;
    UINT bw = 0;

    if (name == NULL) {
        printk("\r\nusage: write <file> <text>\r\n%s", SHELL_PROMPT);
        return;
    }
    while (*p == ' ') {
        p++;
    }
    text = p;

    if (fs_begin("write") != 0) {
        return;
    }

    make_path(path, sizeof(path), name);
    res = f_open(fil, path, FA_WRITE | FA_CREATE_ALWAYS);
    if (res != FR_OK) {
        printk("\r\nwrite %s: res=%d\r\n", path, (int)res);
        fs_done();
        return;
    }
    res = f_write(fil, text, (UINT)strlen(text), &bw);
    f_close(fil);
    printk("\r\nwrite %s: %u byte(s), res=%d\r\n", path, (unsigned)bw, (int)res);
    fs_done();
}

/* rm <file> */
static void cmd_rm(void *arg)
{
    char *p = (char *)arg;
    (void)take_token(&p);       /* 第一个 token 是命令名 */
    char *name = take_token(&p);
    char path[64];
    FRESULT res;

    if (name == NULL) {
        printk("\r\nusage: rm <file>\r\n%s", SHELL_PROMPT);
        return;
    }
    if (fs_begin("rm") != 0) {
        return;
    }

    make_path(path, sizeof(path), name);
    res = f_unlink(path);
    printk("\r\nrm %s: res=%d\r\n", path, (int)res);
    fs_done();
}

/* mkdir <dir> */
static void cmd_mkdir(void *arg)
{
    char *p = (char *)arg;
    (void)take_token(&p);       /* 第一个 token 是命令名 */
    char *name = take_token(&p);
    char path[64];
    FRESULT res;

    if (name == NULL) {
        printk("\r\nusage: mkdir <dir>\r\n%s", SHELL_PROMPT);
        return;
    }
    if (fs_begin("mkdir") != 0) {
        return;
    }

    make_path(path, sizeof(path), name);
    res = f_mkdir(path);
    printk("\r\nmkdir %s: res=%d\r\n", path, (int)res);
    fs_done();
}

/* shell_init_all() -> shell_conteol_register() 落到这里。
 * 产品版的同名函数在 app/User/app/shell/shell_control.c，本 demo 不带那份文件。 */
void shell_conteol_register(void)
{
    shell_register_command("usb", cmd_usb);
    shell_register_command("usbhelp", cmd_help);
    shell_register_command("df", cmd_df);
    shell_register_command("ls", cmd_ls);
    shell_register_command("cat", cmd_cat);
    shell_register_command("write", cmd_write);
    shell_register_command("rm", cmd_rm);
    shell_register_command("mkdir", cmd_mkdir);
}
