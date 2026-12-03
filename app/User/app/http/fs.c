/*
 * Copyright (c) 2001-2003 Swedish Institute of Computer Science.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without modification,
 * are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice,
 *    this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 *    this list of conditions and the following disclaimer in the documentation
 *    and/or other materials provided with the distribution.
 * 3. The name of the author may not be used to endorse or promote products
 *    derived from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR IMPLIED
 * WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT
 * SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT
 * OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING
 * IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY
 * OF SUCH DAMAGE.
 *
 * This file is part of the lwIP TCP/IP stack.
 *
 * Author: Adam Dunkels <adam@sics.se>
 *
 */

#include "lwip/apps/httpd_opts.h"
#include "lwip/def.h"
#include "lwip/apps/fs.h"
#include <string.h>

/* added by liuday */
#include <stdio.h>
#include "lwip/apps/fs.h"
#include "flash_manage.h"
#if defined(CONFIG_APP_FATFS)
#include "ff.h"
#endif
#include "malloc.h"
#include "os_debug.h"
#include "os_log.h"
#include "flash_manage.h"
#include "upgrade.h"
#include "os_task.h"

uint8_t byUseBinary;

#include HTTPD_FSDATA_FILE
#if LWIP_HTTPD_CUSTOM_FILES

/*-----------------------------------------------------------------------------------*/
/* web file seq must equal to web.bin */
static WebFileDesc gs_webFileDesc[] = {
  {"index.shtml",                      WEB_HTML },
  {"chart.js",                         WEB_JS,   WEB_FILE_GZIP},
  {"chartjs-adapter-moment.min.js",    WEB_JS,   WEB_FILE_GZIP},
  {"chartjs-plugin-datalabels.min.js", WEB_JS,   WEB_FILE_GZIP},
  {"chartjs-plugin-streaming.min.js",  WEB_JS,   WEB_FILE_GZIP},
  {"favicon.ico",                      WEB_ICO,  WEB_FILE_GZIP},
  {"main.js",                          WEB_JS,   WEB_FILE_GZIP},
  {"moment.min.js",                    WEB_JS,   WEB_FILE_GZIP},
  {"style.css",                        WEB_CSS,  WEB_FILE_GZIP},
  {"esp8266.jpg",                      WEB_JPG },
};

#define WEB_FILE_DESC_SIZE (sizeof(gs_webFileDesc)/sizeof(gs_webFileDesc[0]))

static WebBinHeader gs_webBinHdr = {0};
static uint8_t s_spi_web_tried;
static uint32_t s_web_base;
static uint8_t s_web_prefix;
void parse_web_bin(uint8_t *data);

/* 开机或升级后从 SPI 解析 web 头；空分区（0xFF）不解析，回落 ROM */
static int spi_web_header_ready(void)
{
    char buf[CRCCHECKSUMLEN + WEB_BIN_HDR_SIZE];
    unsigned i;
    int n;

    if (gs_webBinHdr.file_count != 0) {
        return 1;
    }
    if (s_spi_web_tried) {
        return 0;
    }
    s_spi_web_tried = 1;
    {
        static const uint32_t bases[] = {0u, 0x1000u, 0x0F7Bu, 0x2000u};
        unsigned bi;
        for (bi = 0; bi < sizeof(bases) / sizeof(bases[0]); bi++) {
            unsigned pre;
            for (pre = 0; pre <= CRCCHECKSUMLEN; pre += CRCCHECKSUMLEN) {
                uint32_t cnt;
                memset(buf, 0, sizeof(buf));
                n = SPI_FLASH_READ(PART_WEB, bases[bi] + pre, (uint8_t *)buf, sizeof(buf));
                if (n <= 0) {
                    continue;
                }
                cnt = *((uint32_t *)buf);
                if (cnt == 0 || cnt > MAX_FILES) {
                    continue;
                }
                gs_webBinHdr.file_count = 0;
                parse_web_bin((uint8_t *)buf);
                if (gs_webBinHdr.file_count != 0) {
                    s_web_base = bases[bi];
                    s_web_prefix = (uint8_t)pre;
                    os_printf("web base=0x%lX pre=%u cnt=%u\r\n",
                              (unsigned long)s_web_base, (unsigned)pre,
                              (unsigned)gs_webBinHdr.file_count);
                    return 1;
                }
            }
        }
    }
    return 0;
}


void parse_web_bin(uint8_t* data) 
{
    uint32_t i = 0;
    uint32_t* ptr32 = (uint32_t*)data;
    uint8_t* entry_ptr = NULL;
    uint32_t file_count = 0;

    CUSTOM_ASSERT(NULL == data, return);

    file_count = ptr32[0];
    /* 空 Flash(0xFF) / 未写入时会读出超大值；合法包文件数应很小 */
    if (file_count == 0 || file_count > MAX_FILES) {
        os_debug("parse_web_bin: invalid file_count=%lu (web empty or corrupt)\r\n",
                 (unsigned long)file_count);
        gs_webBinHdr.file_count = 0;
        return;
    }

    gs_webBinHdr.file_count = (uint16_t)file_count;

    // header 每条 12B
    entry_ptr = data + 4;
    for(i = 0; i < file_count; i++) 
    {
        gs_webBinHdr.files[i].type   = *((uint32_t*)(entry_ptr + i*12 + 0));
        gs_webBinHdr.files[i].size   = *((uint32_t*)(entry_ptr + i*12 + 4));
        gs_webBinHdr.files[i].offset = *((uint32_t*)(entry_ptr + i*12 + 8));
        /* 再拦一道明显垃圾，避免刷屏拖垮串口 */
        if (gs_webBinHdr.files[i].size > (8U * 1024U * 1024U) ||
            gs_webBinHdr.files[i].offset > (8U * 1024U * 1024U)) {
            os_debug("parse_web_bin: entry %lu garbage, abort\r\n", (unsigned long)i);
            gs_webBinHdr.file_count = 0;
            return;
        }
        LOGI(LOG_MOD_HTTP, "web file type:%u size:%u offset:%u\r\n", 
                  gs_webBinHdr.files[i].type, 
                  gs_webBinHdr.files[i].size,
                  gs_webBinHdr.files[i].offset);
    }
}


/*
 * 打开只记下「这个文件在 SPI 的哪一段」。
 * data 留空，httpd 看到空指针就会按发送窗口调用 fs_read_custom，
 * 不再为整页申请内存。响应头由 LWIP_HTTPD_DYNAMIC_HEADERS 按扩展名生成。
 */
int fs_open_custom(struct fs_file *file, const char *name)
{
    uint8 i = 0;
    uint8 byIndex = 0;
    uint32_t file_size;

    if (byUseBinary) {
        return 0;
    }

    for (i = 0; i < WEB_FILE_DESC_SIZE; i++) {
        if (0 == strcmp(name + 1, gs_webFileDesc[i].byName)) {
            byIndex = i;
            break;
        }
    }
    if (WEB_FILE_DESC_SIZE == i) {
        LOGW(LOG_MOD_HTTP, "%s not found!\r\n", name);
        return 0;
    }

    /* 升级后强制重解析；开机也尝试加载 SPI，避免只剩 ROM 保底页、没有 Wi-Fi 入口 */
    if (getWebUpgrade()) {
        s_spi_web_tried = 0;
        gs_webBinHdr.file_count = 0;
        setWebUpgrade(0);
    }
    (void)spi_web_header_ready();

    if (0 == gs_webBinHdr.file_count || byIndex >= gs_webBinHdr.file_count) {
        /* SPI web 未就绪：fs_open() 回落到片内 fsdata ROM */
        return 0;
    }

    /*
     * 升级擦写会占着 Flash 锁，可能持续很多扇区。
     * 这里若再读 SPI，读动作跑在 tcpip 线程上，网络会停到擦写结束。
     * 这次请求改走片内保底页。
     */
    if (ota_heap_busy()) {
        os_debug("OTA busy: skip open %s\n", name);
        return 0;
    }

    file_size = gs_webBinHdr.files[byIndex].size;
    if (0 == file_size || file_size > HTTPD_WEB_FILE_LEN) {
        os_debug("bad web file size %lu for %s\n",
                 (unsigned long)file_size, name);
        return 0;
    }

    file->fileIndex = byIndex;
    file->data = NULL;
    file->len = (int)file_size;
    file->index = 0;
    file->pextension = NULL;
    file->flags = FS_FILE_FLAGS_HEADER_PERSISTENT;
    if (gs_webFileDesc[byIndex].byIsGz) {
        file->flags |= FS_FILE_FLAGS_GZIP;
    }
    return 1;
}


void fs_close_custom(struct fs_file *file)
{
    /* 窗口缓冲在 httpd 的 hs->buf，不挂在 file->data 上。 */
    if (file && file->data) {
        os_free((void *)file->data);
    }
}


#if LWIP_HTTPD_FS_ASYNC_READ
u8_t fs_canread_custom(struct fs_file *file);
u8_t fs_wait_read_custom(struct fs_file *file, fs_wait_cb callback_fn, void *callback_arg);
int fs_read_async_custom(struct fs_file *file, char *buffer, int count, fs_wait_cb callback_fn, void *callback_arg);
#else /* LWIP_HTTPD_FS_ASYNC_READ */
/*
 * web flash: [crc 9B][count][HDR...][file0][file1]...
 * file->index 是已经交给 httpd 的字节数。
 */
int fs_read_custom(struct fs_file *file, char *buffer, int count)
{
    int idx;
    int left;
    int n;
    uint32_t off;

    if (file == NULL || buffer == NULL || count <= 0) {
        return FS_READ_EOF;
    }
    idx = file->fileIndex;
    if (idx < 0 || (uint32_t)idx >= gs_webBinHdr.file_count) {
        return FS_READ_EOF;
    }
    if (file->index < 0 || file->index >= file->len) {
        return FS_READ_EOF;
    }
    left = file->len - file->index;
    if (count > left) {
        count = left;
    }
    off = s_web_base + s_web_prefix + gs_webBinHdr.files[idx].offset + (uint32_t)file->index;
    n = SPI_FLASH_READ(PART_WEB, off, (uint8_t *)buffer, (uint32_t)count);
    if (n <= 0) {
        return FS_READ_EOF;
    }
    if (n > count) {
        n = count;
    }
    file->index += n;
    return n;
}
#endif /* LWIP_HTTPD_FS_ASYNC_READ */
#endif /* LWIP_HTTPD_CUSTOM_FILES */

/*-----------------------------------------------------------------------------------*/
err_t
fs_open(struct fs_file *file, const char *name)
{
  const struct fsdata_file *f;
  char namebuf[64];
  const char *q;

  if ((file == NULL) || (name == NULL)) {
    return ERR_ARG;
  }
  /* 静态资源允许 main.js?v=2 这类缓存版本号：查表前剥掉 ? 后面的查询串 */
  q = strchr(name, '?');
  if (q != NULL) {
    size_t n = (size_t)(q - name);
    if (n >= sizeof(namebuf)) {
      n = sizeof(namebuf) - 1u;
    }
    memcpy(namebuf, name, n);
    namebuf[n] = '\0';
    name = namebuf;
  }

#if LWIP_HTTPD_CUSTOM_FILES
  if (fs_open_custom(file, name)) {
    file->is_custom_file = 1;
    return ERR_OK;
  }
  file->is_custom_file = 0;
#endif /* LWIP_HTTPD_CUSTOM_FILES */

  for (f = FS_ROOT; f != NULL; f = f->next) {
    if (!strcmp(name, (const char *)f->name)) {
      file->data = (const char *)f->data;
      file->len = f->len;
      file->index = f->len;
      file->pextension = NULL;
      file->flags = f->flags;
#if HTTPD_PRECALCULATED_CHECKSUM
      file->chksum_count = f->chksum_count;
      file->chksum = f->chksum;
#endif /* HTTPD_PRECALCULATED_CHECKSUM */
#if LWIP_HTTPD_FILE_STATE
      file->state = fs_state_init(file, name);
#endif /* #if LWIP_HTTPD_FILE_STATE */
      return ERR_OK;
    }
  }
  /* file not found */
  return ERR_VAL;
}

/*-----------------------------------------------------------------------------------*/
void
fs_close(struct fs_file *file)
{
#if LWIP_HTTPD_CUSTOM_FILES
  if (file->is_custom_file) {
    fs_close_custom(file);
  }
#endif /* LWIP_HTTPD_CUSTOM_FILES */
#if LWIP_HTTPD_FILE_STATE
  fs_state_free(file, file->state);
#endif /* #if LWIP_HTTPD_FILE_STATE */
  LWIP_UNUSED_ARG(file);
}
/*-----------------------------------------------------------------------------------*/
#if LWIP_HTTPD_DYNAMIC_FILE_READ
#if LWIP_HTTPD_FS_ASYNC_READ
int
fs_read_async(struct fs_file *file, char *buffer, int count, fs_wait_cb callback_fn, void *callback_arg)
#else /* LWIP_HTTPD_FS_ASYNC_READ */
int
fs_read(struct fs_file *file, char *buffer, int count)
#endif /* LWIP_HTTPD_FS_ASYNC_READ */
{
  int read;
  if (file->index == file->len) {
    return FS_READ_EOF;
  }
#if LWIP_HTTPD_FS_ASYNC_READ
  LWIP_UNUSED_ARG(callback_fn);
  LWIP_UNUSED_ARG(callback_arg);
#endif /* LWIP_HTTPD_FS_ASYNC_READ */
#if LWIP_HTTPD_CUSTOM_FILES
  if (file->is_custom_file) {
#if LWIP_HTTPD_FS_ASYNC_READ
    return fs_read_async_custom(file, buffer, count, callback_fn, callback_arg);
#else /* LWIP_HTTPD_FS_ASYNC_READ */
    return fs_read_custom(file, buffer, count);
#endif /* LWIP_HTTPD_FS_ASYNC_READ */
  }
#endif /* LWIP_HTTPD_CUSTOM_FILES */

  read = file->len - file->index;
  if (read > count) {
    read = count;
  }

  MEMCPY(buffer, (file->data + file->index), read);
  file->index += read;

  return (read);
}
#endif /* LWIP_HTTPD_DYNAMIC_FILE_READ */
/*-----------------------------------------------------------------------------------*/
#if LWIP_HTTPD_FS_ASYNC_READ
int
fs_is_file_ready(struct fs_file *file, fs_wait_cb callback_fn, void *callback_arg)
{
  if (file != NULL) {
#if LWIP_HTTPD_FS_ASYNC_READ
#if LWIP_HTTPD_CUSTOM_FILES
    if (!fs_canread_custom(file)) {
      if (fs_wait_read_custom(file, callback_fn, callback_arg)) {
        return 0;
      }
    }
#else /* LWIP_HTTPD_CUSTOM_FILES */
    LWIP_UNUSED_ARG(callback_fn);
    LWIP_UNUSED_ARG(callback_arg);
#endif /* LWIP_HTTPD_CUSTOM_FILES */
#endif /* LWIP_HTTPD_FS_ASYNC_READ */
  }
  return 1;
}
#endif /* LWIP_HTTPD_FS_ASYNC_READ */
/*-----------------------------------------------------------------------------------*/
int
fs_bytes_left(struct fs_file *file)
{
  return file->len - file->index;
}
