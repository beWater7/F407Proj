/**
  ******************************************************************************
  * @file    esp8266.c
  * @author  fire
  * @version V1.0
  * @date    2015-xx-xx
  * @brief   esp8266���ܺ���
  ******************************************************************************
  * @attention
  *
  * ʵ��ƽ̨:Ұ��  STM32 F407 ������
  * ��̳    :http://www.firebbs.cn
  * �Ա�    :https://fire-stm32.taobao.com
  *
  ******************************************************************************
  */
#include "bsp_esp8266.h"
#include "bsp_esp8266_test.h"
#include "common.h"
#include <stdio.h>  
#include <string.h>  
#include <stdbool.h>
#include <stdarg.h>
#include "os_mutex.h"
#include "os_debug.h"
#include "os_log.h"
#include "bsp_systick.h"
#include "core_delay.h"
#include "safe_utils.h"
#include "flash_manage.h"
#include "crc.h"
#include "devConfig.h"

/* USART3 优先级必须低于 SysTick/PendSV，且不要在调度器起来后改 NVIC 分组 */

void ESP8266_Usart_Printf(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    int n;
    int i;

    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0)
    {
        return;
    }
    if (n >= (int)sizeof(buf))
    {
        n = (int)sizeof(buf) - 1;
    }
    for (i = 0; i < n; i++)
    {
        while (USART_GetFlagStatus(macESP8266_USARTx, USART_FLAG_TXE) == RESET)
        {
        }
        USART_SendData(macESP8266_USARTx, (uint16_t)buf[i]);
    }
}


static void                   ESP8266_GPIO_Config                 ( void );
static void                   ESP8266_USART_Config                ( void );
static void                   ESP8266_USART_NVIC_Configuration    ( void );


struct  STRUCT_USARTx_Fram strEsp8266_Fram_Record = { 0 };
struct  STRUCT_USARTx_Fram strUSART_Fram_Record = { 0 };
static char gs_esp8266_ssid[ESP8266_SSID_MAX + 1];
static char gs_esp8266_psk[ESP8266_PSK_MAX + 1];
static volatile wifi_apply_state_t gs_wifi_apply = WIFI_APPLY_IDLE;
static char gs_wifi_apply_err[48];

#define WIFI_CRED_MAGIC  0x57494631u /* 'WIF1' */

typedef struct {
    uint32_t magic;
    uint32_t crc;
    char ssid[ESP8266_SSID_MAX + 1];
    char psk[ESP8266_PSK_MAX + 1];
} wifi_cred_nv_t;

char *getEsp8266Ssid(void)
{
    return gs_esp8266_ssid;
}

char *getEsp8266Psk(void)
{
    return gs_esp8266_psk;
}

static void esp8266_copy_cred(char *dst, size_t dstsz, const char *src)
{
    size_t n;

    if (!dst || dstsz == 0) {
        return;
    }
    memset(dst, 0, dstsz);
    if (!src) {
        return;
    }
    n = strlen(src);
    if (n >= dstsz) {
        n = dstsz - 1U;
    }
    memcpy(dst, src, n);
}

void setEsp8266Ssid(char *ssid)
{
    CUSTOM_ASSERT(!ssid, return);
    esp8266_copy_cred(gs_esp8266_ssid, sizeof(gs_esp8266_ssid), ssid);
}

void setEsp8266Psk(char *psk)
{
    CUSTOM_ASSERT(!psk, return);
    esp8266_copy_cred(gs_esp8266_psk, sizeof(gs_esp8266_psk), psk);
}

static const char *wifi_apply_name(wifi_apply_state_t st)
{
    switch (st) {
    case WIFI_APPLY_PENDING:     return "pending";
    case WIFI_APPLY_CONNECTING:  return "connecting";
    case WIFI_APPLY_OK:          return "ok";
    case WIFI_APPLY_FAIL:        return "fail";
    case WIFI_APPLY_IDLE:
    default:                     return "idle";
    }
}

const char *ESP8266_WifiApplyStateStr(void)
{
    return wifi_apply_name(gs_wifi_apply);
}

wifi_apply_state_t ESP8266_WifiApplyState(void)
{
    return gs_wifi_apply;
}

const char *ESP8266_WifiApplyError(void)
{
    return gs_wifi_apply_err;
}

void ESP8266_WifiApplySet(wifi_apply_state_t st, const char *err)
{
    gs_wifi_apply = st;
    memset(gs_wifi_apply_err, 0, sizeof(gs_wifi_apply_err));
    if (err) {
        esp8266_copy_cred(gs_wifi_apply_err, sizeof(gs_wifi_apply_err), err);
    }
}

int ESP8266_WifiCredSave(void)
{
    if (setWifiStaParam(gs_esp8266_ssid, gs_esp8266_psk) != RET_OK) {
        LOGE(LOG_MOD_ESP8266, "wifi cred save to param fail\r\n");
        return -1;
    }
    /* 只置位，由 devParamMng_task 写 Flash。SaveNow 会在 httpd/tcpip 里擦扇区，ping/网页会一起断 */
    devParamSave();
    return 0;
}

static int wifi_cred_load_legacy(void)
{
    wifi_cred_nv_t nv;
    uint32_t crc;

    memset(&nv, 0, sizeof(nv));
    if (SPI_FLASH_READ(PART_CUSTOM, 0, (uint8_t *)&nv, sizeof(nv)) != 0) {
        return -1;
    }
    if (nv.magic != WIFI_CRED_MAGIC) {
        return -1;
    }
    crc = crc32_checksum((const unsigned char *)nv.ssid,
                         sizeof(nv.ssid) + sizeof(nv.psk));
    if (crc != nv.crc) {
        LOGE(LOG_MOD_ESP8266, "wifi cred crc mismatch\r\n");
        return -1;
    }
    nv.ssid[ESP8266_SSID_MAX] = '\0';
    nv.psk[ESP8266_PSK_MAX] = '\0';
    if (nv.ssid[0] == '\0') {
        return -1;
    }
    setEsp8266Ssid(nv.ssid);
    setEsp8266Psk(nv.psk);
    return 0;
}

int ESP8266_WifiCredLoad(void)
{
    char ssid[WIFI_SSID_MAX + 1];
    char psk[WIFI_PSK_MAX + 1];

    memset(ssid, 0, sizeof(ssid));
    memset(psk, 0, sizeof(psk));
    if (getWifiStaParam(ssid, sizeof(ssid), psk, sizeof(psk)) == RET_OK && ssid[0] != '\0') {
        setEsp8266Ssid(ssid);
        setEsp8266Psk(psk);
        LOGI(LOG_MOD_ESP8266, "wifi cred loaded from param, ssid_len=%u\r\n",
             (unsigned)strlen(ssid));
        return 0;
    }
    if (wifi_cred_load_legacy() == 0) {
        (void)ESP8266_WifiCredSave();
        LOGI(LOG_MOD_ESP8266, "wifi cred migrated to param, ssid_len=%u\r\n",
             (unsigned)strlen(gs_esp8266_ssid));
        return 0;
    }
    return -1;
}

/**
  * @brief  ESP8266��ʼ������
  * @param  ��
  * @retval ��
  */
void ESP8266_Init ( void )
{
	ESP8266_GPIO_Config (); 
	
	ESP8266_USART_Config (); 

	macESP8266_RST_HIGH_LEVEL();

	macESP8266_CH_DISABLE();

	setEsp8266Ssid(macUser_ESP8266_ApSsid);

	setEsp8266Psk(macUser_ESP8266_ApPwd);

	if (ESP8266_WifiCredLoad() == 0) {
		LOGI(LOG_MOD_ESP8266, "cred ok, auto-connect after recv task starts\r\n");
	} else {
		LOGI(LOG_MOD_ESP8266, "no saved cred, use default ssid=%s\r\n",
		     getEsp8266Ssid());
	}
	/* 只把凭据装进 RAM、CH_PD 仍为低。真正 AT+CWJAP 在 recv 任务里异步做，
	 * 避免在 app_main 里忙等把 httpd 卡死。 */
	if (getEsp8266Ssid() && getEsp8266Ssid()[0] != '\0') {
		ESP8266_RequestWifiReconfig();
	} else {
		ESP8266_WifiApplySet(WIFI_APPLY_IDLE, NULL);
	}
}


/**
  * @brief  ��ʼ��ESP8266�õ���GPIO����
  * @param  ��
  * @retval ��
  */
static void ESP8266_GPIO_Config ( void )
{
	/*����һ��GPIO_InitTypeDef���͵Ľṹ��*/
	GPIO_InitTypeDef GPIO_InitStructure;

	/* ���� CH_PD ����*/
	macESP8266_CH_PD_APBxClock_FUN ( macESP8266_CH_PD_CLK, ENABLE ); 
								   
	GPIO_InitStructure.GPIO_Pin = macESP8266_CH_PD_PIN;	

	GPIO_InitStructure.GPIO_OType = GPIO_OType_PP;
	GPIO_InitStructure.GPIO_PuPd = GPIO_PuPd_UP;
	GPIO_InitStructure.GPIO_Mode = GPIO_Mode_OUT; 

	GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz; 

	GPIO_Init ( macESP8266_CH_PD_PORT, & GPIO_InitStructure );	 

	/* ���� RST ����*/
	macESP8266_RST_APBxClock_FUN ( macESP8266_RST_CLK, ENABLE ); 
			   
	GPIO_InitStructure.GPIO_Pin = macESP8266_RST_PIN;	

	GPIO_Init ( macESP8266_RST_PORT, & GPIO_InitStructure );	 

}


/**
  * @brief  ��ʼ��ESP8266�õ��� USART
  * @param  ��
  * @retval ��
  */
static void ESP8266_USART_Config ( void )
{
	GPIO_InitTypeDef GPIO_InitStructure;
	USART_InitTypeDef USART_InitStructure;
	
	
	/* config USART clock */
	macESP8266_USART_APBxClock_FUN ( macESP8266_USART_CLK, ENABLE );
	macESP8266_USART_GPIO_APBxClock_FUN ( macESP8266_USART_GPIO_CLK, ENABLE );
	
	/* USART GPIO config */
	/* Configure USART Tx as alternate function push-pull */
	GPIO_InitStructure.GPIO_Pin =  macESP8266_USART_TX_PIN;
	GPIO_InitStructure.GPIO_OType = GPIO_OType_PP;
	GPIO_InitStructure.GPIO_PuPd = GPIO_PuPd_UP;
	GPIO_InitStructure.GPIO_Mode = GPIO_Mode_AF;
	GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;
	GPIO_Init(macESP8266_USART_TX_PORT, &GPIO_InitStructure);  
  
	/* Configure USART Rx as input floating */
	GPIO_InitStructure.GPIO_Pin = macESP8266_USART_RX_PIN;
	GPIO_Init(macESP8266_USART_RX_PORT, &GPIO_InitStructure);
  
	/* ���� PXx �� USARTx_Tx*/
	GPIO_PinAFConfig(macESP8266_USART_TX_PORT,macESP8266_USART_TX_SOURCE, macESP8266_USART_TX_AF);

	/*  ���� PXx �� USARTx__Rx*/
	GPIO_PinAFConfig(macESP8266_USART_RX_PORT,macESP8266_USART_RX_SOURCE,macESP8266_USART_RX_AF);

	/* USART1 mode config */
	USART_InitStructure.USART_BaudRate = macESP8266_USART_BAUD_RATE;
	USART_InitStructure.USART_WordLength = USART_WordLength_8b;
	USART_InitStructure.USART_StopBits = USART_StopBits_1;
	USART_InitStructure.USART_Parity = USART_Parity_No ;
	USART_InitStructure.USART_HardwareFlowControl = USART_HardwareFlowControl_None;
	USART_InitStructure.USART_Mode = USART_Mode_Rx | USART_Mode_Tx;
	USART_Init(macESP8266_USARTx, &USART_InitStructure);

	/* 先配好 NVIC，RX 中断等 CH_PD 拉高再开，避免模组 TX 浮空/噪声打满 ISR */
	USART_ITConfig(macESP8266_USARTx, USART_IT_RXNE, DISABLE);
	USART_ITConfig(macESP8266_USARTx, USART_IT_IDLE, DISABLE);

	ESP8266_USART_NVIC_Configuration();

	USART_Cmd(macESP8266_USARTx, ENABLE);
}


/**
  * @brief  ���� ESP8266 USART �� NVIC �ж�
  * @param  ��
  * @retval ��
  */
static void ESP8266_USART_NVIC_Configuration ( void )
{
	NVIC_InitTypeDef NVIC_InitStructure;

	/* 不要在这里改 PriorityGroup：Debug USART 已设 Group_2，调度后再改会打乱 SysTick/ETH */
	NVIC_InitStructure.NVIC_IRQChannel = macESP8266_USART_IRQ;
	NVIC_InitStructure.NVIC_IRQChannelPreemptionPriority = 6;
	NVIC_InitStructure.NVIC_IRQChannelSubPriority = 0;
	NVIC_InitStructure.NVIC_IRQChannelCmd = ENABLE;
	NVIC_Init(&NVIC_InitStructure);
}

void ESP8266_USART_RxIrqCtrl(int enable)
{
	if (enable) {
		(void)macESP8266_USARTx->SR;
		(void)macESP8266_USARTx->DR;
		USART_ITConfig(macESP8266_USARTx, USART_IT_RXNE, ENABLE);
		USART_ITConfig(macESP8266_USARTx, USART_IT_IDLE, ENABLE);
	} else {
		USART_ITConfig(macESP8266_USARTx, USART_IT_RXNE, DISABLE);
		USART_ITConfig(macESP8266_USARTx, USART_IT_IDLE, DISABLE);
		(void)macESP8266_USARTx->SR;
		(void)macESP8266_USARTx->DR;
	}
}

/*
 * USART3 RX：启动文件里 USART3_IRQHandler 是弱符号 Default_Handler。
 * CH_PD 拉高后模组会立刻吐启动日志，没有本 ISR 就会卡死在 enable ESP8266 之后。
 * 一次读 SR+DR，同时清 RXNE/IDLE/ORE，避免标志清不掉造成中断风暴饿死 ETH 轮询。
 */
void macESP8266_USART_INT_FUN(void)
{
	uint32_t sr = macESP8266_USARTx->SR;
	uint8_t ucCh = (uint8_t)macESP8266_USARTx->DR;

	if (sr & USART_FLAG_RXNE) {
		if (strEsp8266_Fram_Record.InfBit.FramLength < (RX_BUF_MAX_LEN - 1U)) {
			strEsp8266_Fram_Record.Data_RX_BUF[strEsp8266_Fram_Record.InfBit.FramLength++] = (char)ucCh;
		}
	}
	if (sr & USART_FLAG_IDLE) {
		strEsp8266_Fram_Record.InfBit.FramFinishFlag = 1;
	}
}


/*
 * ��������ESP8266_Rst
 * ����  ������WF-ESP8266ģ��
 * ����  ����
 * ����  : ��
 * ����  ���� ESP8266_AT_Test ����
 */
void ESP8266_Rst ( void )
{
	#if 0
	 ESP8266_Cmd ( "AT+RST", "OK", "ready", 2500 );   	
	
	#else
	 macESP8266_RST_LOW_LEVEL();
	 Delay_ms ( 500 ); 
	 macESP8266_RST_HIGH_LEVEL();
	 
	#endif

}

bool ESP8266_DHCP_CUR ( )
{
	char cCmd [40] = {0};

	sprintf ( cCmd, "AT+CWDHCP=1,1");
	
	return ESP8266_Cmd ( cCmd, "OK", NULL, 500 );
	
}


/*
 * ��������ESP8266_Cmd
 * ����  ����WF-ESP8266ģ�鷢��ATָ��
 * ����  ��cmd�������͵�ָ��
 *         reply1��reply2���ڴ�����Ӧ��ΪNULL��������Ӧ������Ϊ���߼���ϵ
 *         waittime���ȴ���Ӧ��ʱ��
 * ����  : 1��ָ��ͳɹ�
 *         0��ָ���ʧ��
 * ����  �����ⲿ����
 */
bool ESP8266_Cmd ( char * cmd, char * reply1, char * reply2, u32 waittime )
{    
	strEsp8266_Fram_Record .InfBit .FramLength = 0;               //���¿�ʼ�����µ����ݰ�
	/* send cmd to esp8266 */
	macESP8266_Usart ( "%s\r\n", cmd );

	if ( ( reply1 == 0 ) && ( reply2 == 0 ) )                      //����Ҫ��������
		return true;
	
	Delay_ms ( waittime );                 //��ʱ
	
	/* resp from esp8266 */
	if (strEsp8266_Fram_Record.InfBit.FramLength >= RX_BUF_MAX_LEN) {
		strEsp8266_Fram_Record.InfBit.FramLength = RX_BUF_MAX_LEN - 1U;
	}
	strEsp8266_Fram_Record .Data_RX_BUF [ strEsp8266_Fram_Record .InfBit .FramLength ]  = '\0';

	/* AT 应答原样转显;归 ESP8266 模块日志,`dbg esp8266 0` 可整体静默 */
	LOGI(LOG_MOD_ESP8266, "%s", strEsp8266_Fram_Record.Data_RX_BUF);

	if ( ( reply1 != 0 ) && ( reply2 != 0 ) )
		return ( ( bool ) strstr ( strEsp8266_Fram_Record .Data_RX_BUF, reply1 ) || 
						 ( bool ) strstr ( strEsp8266_Fram_Record .Data_RX_BUF, reply2 ) ); 
 	
	else if ( reply1 != 0 )
		return ( ( bool ) strstr ( strEsp8266_Fram_Record .Data_RX_BUF, reply1 ) );
	
	else
		return ( ( bool ) strstr ( strEsp8266_Fram_Record .Data_RX_BUF, reply2 ) );
}


bool ESP8266_get_cmd_reply ( char * cmd, char * reply1, uint32 len, u32 waittime )
{
	/* send cmd to esp8266 */
	macESP8266_Usart ( "%s\r\n", cmd );

	if (( reply1 == 0 ))                      //
		return true;

	Delay_ms ( waittime );                 //
	LOGI(LOG_MOD_ESP8266, "1len :%d \r\n", strEsp8266_Fram_Record.InfBit.FramLength);
	/* resp from esp8266 */
	strEsp8266_Fram_Record.Data_RX_BUF[ strEsp8266_Fram_Record .InfBit .FramLength ]  = '\0';

	//macPC_Usart ( "%s", strEsp8266_Fram_Record.Data_RX_BUF );

	if(len < strEsp8266_Fram_Record.InfBit.FramLength)
	{
		return false;
	}
	LOGI(LOG_MOD_ESP8266, "2len :%d \r\n", strEsp8266_Fram_Record.InfBit.FramLength);
	memcpy(reply1, strEsp8266_Fram_Record.Data_RX_BUF, strEsp8266_Fram_Record .InfBit .FramLength);

	strEsp8266_Fram_Record .InfBit .FramLength = 0;            
	strEsp8266_Fram_Record.Data_RX_BUF[ strEsp8266_Fram_Record .InfBit .FramLength ]  = '\0';
	return true;
}


/*
 * ��������ESP8266_AT_Test
 * ����  ����WF-ESP8266ģ�����AT��������
 * ����  ����
 * ����  : ��
 * ����  �����ⲿ����
 */
//void ESP8266_AT_Test ( void )
//{
//	macESP8266_RST_HIGH_LEVEL();
//	
//	Delay_ms ( 1000 ); 
//	
//	while ( ! ESP8266_Cmd ( "AT", "OK", NULL, 200 ) ) ESP8266_Rst ();  	

//}
void ESP8266_SetBaud(uint32_t baud)
{
    USART_InitTypeDef u;

    u.USART_BaudRate = baud;
    u.USART_WordLength = USART_WordLength_8b;
    u.USART_StopBits = USART_StopBits_1;
    u.USART_Parity = USART_Parity_No;
    u.USART_HardwareFlowControl = USART_HardwareFlowControl_None;
    u.USART_Mode = USART_Mode_Rx | USART_Mode_Tx;
    USART_Init(macESP8266_USARTx, &u);
    (void)macESP8266_USARTx->SR;
    (void)macESP8266_USARTx->DR;
}

/* 有些模块/AT 固件默认不是 115200。依次探测常见波特率，
 * 成功一次就固定下来；全失败返回 false。 */
bool ESP8266_AtProbe(void)
{
    int i;

    /* 这个模块之前就是在 115200 连上的。启动/入网期间会主动吐
     * "WIFI GOT IP"/"WIFI CONNECTED"，不要因为没先看到 OK 就切波特率。 */
    ESP8266_SetBaud(115200U);
    os_sleep_ms(1500);
    ESP8266_ExitUnvarnishSend();   /* 若上次停在透传模式，先退出 */

    for (i = 0; i < 6; i++) {
        const char *buf;

        if (i) {
            os_sleep_ms(800);
        }
        (void)ESP8266_Cmd("AT", "OK", NULL, 1200);
        buf = strEsp8266_Fram_Record.Data_RX_BUF;
        if (buf[0] != '\0' &&
            (strstr(buf, "OK") || strstr(buf, "WIFI") ||
             strstr(buf, "ready") || strstr(buf, "AT"))) {
            LOGI(LOG_MOD_ESP8266, "AT ok #%d: %s\r\n", i, buf);
            return true;
        }
        /* 诊断期保留：无应答时看 len/buf */
    }

    /* 115200 无应答时再扫一次冷门波特率；找到就留在该波特率。 */
    {
        static const uint32_t alt[] = { 74880U, 19200U, 230400U, 9600U, 57600U, 38400U };
        unsigned a;
        for (a = 0; a < sizeof(alt) / sizeof(alt[0]); a++) {
            const char *buf;
            ESP8266_SetBaud(alt[a]);
            os_sleep_ms(500);
            (void)ESP8266_Cmd("AT", "OK", NULL, 1200);
            buf = strEsp8266_Fram_Record.Data_RX_BUF;
            if (buf[0] != '\0' &&
                (strstr(buf, "OK") || strstr(buf, "WIFI") ||
                 strstr(buf, "ready") || strstr(buf, "AT"))) {
                LOGI(LOG_MOD_ESP8266, "AT ok at alt %lu baud: %s\r\n",
                     (unsigned long)alt[a], buf);
                return true;
            }
            /* 诊断期保留 */
        }
    }
    ESP8266_SetBaud(115200U);
    return false;
}

bool ESP8266_AT_Test ( void )
{
	char count=0;

	macESP8266_RST_HIGH_LEVEL();	
  	printf("\r\n111AT����.....\r\n");
	Delay_ms ( 2000 );
	//os_sleep_ms(2000);
	while ( count < 10 )
	{
		printf("\r\nAT���Դ��� %d......\r\n", count);
		if( ESP8266_Cmd ( "AT", "OK", NULL, 500 ) )
		{
			printf("\r\nAT���������ɹ� %d......\r\n", count);
			return 1;
		}
		ESP8266_Rst();
		++ count;
	}
	return 0;
}


/*
 * ��������ESP8266_Net_Mode_Choose
 * ����  ��ѡ��WF-ESP8266ģ��Ĺ���ģʽ
 * ����  ��enumMode������ģʽ
 * ����  : 1��ѡ��ɹ�
 *         0��ѡ��ʧ��
 * ����  �����ⲿ����
 */
bool ESP8266_Net_Mode_Choose ( ENUM_Net_ModeTypeDef enumMode )
{
	switch ( enumMode )
	{
		case STA:
			return ESP8266_Cmd ( "AT+CWMODE=1", "OK", "no change", 2500 ); 
		
	  case AP:
		  return ESP8266_Cmd ( "AT+CWMODE=2", "OK", "no change", 2500 ); 
		
		case STA_AP:
		  return ESP8266_Cmd ( "AT+CWMODE=3", "OK", "no change", 2500 ); 

	  default:
		  return false;
  }
	
}


/*
 * ��������ESP8266_JoinAP
 * ����  ��WF-ESP8266ģ�������ⲿWiFi
 * ����  ��pSSID��WiFi�����ַ���
 *       ��pPassWord��WiFi�����ַ���
 * ����  : 1�����ӳɹ�
 *         0������ʧ��
 * ����  �����ⲿ����
 */
/* AT 字符串转义：\ -> \\ , " -> \" */
static int esp8266_at_escape(char *dst, size_t dstsz, const char *src)
{
    size_t o = 0;

    if (!dst || dstsz == 0 || !src) {
        return -1;
    }
    while (*src) {
        if (*src == '\\' || *src == '"') {
            if (o + 2 >= dstsz) {
                return -1;
            }
            dst[o++] = '\\';
            dst[o++] = *src++;
        } else {
            if (o + 1 >= dstsz) {
                return -1;
            }
            dst[o++] = *src++;
        }
    }
    dst[o] = '\0';
    return 0;
}

bool ESP8266_JoinAP ( char * pSSID, char * pPassWord )
{
    char err[32];
    return ESP8266_JoinAPEx(pSSID, pPassWord, true, err, sizeof(err));
}

/* ==================== 静态 IP / 状态缓存 ==================== */
static esp8266_ip_cfg_t s_ip_cfg;
static esp8266_status_t s_status;
static uint8_t s_ip_cfg_dirty;
static uint8_t s_ip_cfg_loaded;
static os_mutex_t s_cfg_lock;

static void esp_cfg_lock_init(void)
{
    static uint8_t s_cfg_inited;
    if (!s_cfg_lock) {
        os_mutex_init(s_cfg_lock);
    }
    if (!s_cfg_inited) {
        s_ip_cfg.dhcp = 1;   /* 默认 DHCP，避免未读到模块配置时被当成静态 0.0.0.0 */
        s_cfg_inited = 1;
    }
}

static void esp_str_copy(char *dst, unsigned n, const char *src)
{
    if (!dst || n == 0) {
        return;
    }
    dst[0] = '\0';
    if (!src) {
        return;
    }
    while (*src && n > 1) {
        *dst++ = *src++;
        n--;
    }
    *dst = '\0';
}

static bool esp_quoted_after(const char *buf, const char *needle,
                             char *out, unsigned n)
{
    const char *p;
    const char *e;
    unsigned len;

    if (!buf || !needle || !out || n == 0) {
        return false;
    }
    p = strstr(buf, needle);
    if (!p) {
        return false;
    }
    p = strchr(p, '"');
    if (!p) {
        return false;
    }
    p++;
    e = strchr(p, '"');
    if (!e) {
        return false;
    }
    len = (unsigned)(e - p);
    if (len >= n) {
        len = n - 1;
    }
    memcpy(out, p, len);
    out[len] = '\0';
    return true;
}

static bool esp_parse_cwjap(const char *buf, int *ch, int *rssi)
{
    const char *p = strstr(buf, "+CWJAP:");
    const char *last;
    const char *prev;

    if (!p) {
        return false;
    }
    p = strchr(p, ':');
    if (!p) {
        return false;
    }
    p++;
    last = strrchr(p, ',');
    if (!last) {
        return false;
    }
    prev = last;
    while (prev > p && *(prev - 1) != ',') {
        prev--;
    }
    if (ch) {
        *ch = atoi(prev);
    }
    if (rssi) {
        *rssi = atoi(last + 1);
    }
    return true;
}

static void esp_parse_dhcp(const char *buf, uint8_t *dhcp)
{
    const char *p = strstr(buf, "+CWDHCP:");
    const char *comma;
    if (!p) {
        return;
    }
    comma = strchr(p, ',');
    if (!comma) {
        return;
    }
    if (dhcp) {
        *dhcp = (atoi(comma + 1) != 0) ? 1U : 0U;
    }
}

static void esp_copy_version(const char *src, char *dst, unsigned n)
{
    unsigned o = 0;

    if (!dst || n == 0) {
        return;
    }
    while (src && *src && o + 1U < n) {
        char c = *src++;
        if (c == '\r' || c == '\n') {
            if (o > 0 && dst[o - 1U] != ' ') {
                dst[o++] = ' ';
            }
        } else if (c >= 32 && c < 127) {
            dst[o++] = c;
        }
    }
    while (o > 0 && dst[o - 1U] == ' ') {
        o--;
    }
    dst[o] = '\0';
}

void ESP8266_SetIpConfig(const esp8266_ip_cfg_t *cfg)
{
    if (!cfg) {
        return;
    }
    esp_cfg_lock_init();
    os_mutex_lock(s_cfg_lock, OS_WAIT_FOREVER);
    s_ip_cfg = *cfg;
    s_ip_cfg_dirty = 1;
    s_ip_cfg_loaded = 1;
    os_mutex_unlock(s_cfg_lock);
}

void ESP8266_GetIpConfig(esp8266_ip_cfg_t *cfg)
{
    if (!cfg) {
        return;
    }
    esp_cfg_lock_init();
    os_mutex_lock(s_cfg_lock, OS_WAIT_FOREVER);
    *cfg = s_ip_cfg;
    os_mutex_unlock(s_cfg_lock);
}

uint8_t ESP8266_IpConfigLoaded(void)
{
    uint8_t v;
    esp_cfg_lock_init();
    os_mutex_lock(s_cfg_lock, OS_WAIT_FOREVER);
    v = s_ip_cfg_loaded;
    os_mutex_unlock(s_cfg_lock);
    return v;
}

uint8_t ESP8266_TakeIpConfigDirty(void)
{
    uint8_t v;
    esp_cfg_lock_init();
    os_mutex_lock(s_cfg_lock, OS_WAIT_FOREVER);
    v = s_ip_cfg_dirty;
    s_ip_cfg_dirty = 0;
    os_mutex_unlock(s_cfg_lock);
    return v;
}

void ESP8266_GetStatus(esp8266_status_t *st)
{
    if (!st) {
        return;
    }
    esp_cfg_lock_init();
    os_mutex_lock(s_cfg_lock, OS_WAIT_FOREVER);
    *st = s_status;
    os_mutex_unlock(s_cfg_lock);
}

bool ESP8266_SetDhcp(bool enable)
{
    char cmd[32];
    snprintf(cmd, sizeof(cmd), "AT+CWDHCP=%d,1", enable ? 1 : 0);
    return ESP8266_Cmd(cmd, "OK", NULL, 1500);
}

bool ESP8266_ApplyStaticIp(const char *ip, const char *gw, const char *mask,
                           const char *dns, bool save)
{
    char cmd[160];

    if (!ip || !ip[0] || !gw || !gw[0] || !mask || !mask[0]) {
        return false;
    }
    if (!ESP8266_SetDhcp(false)) {
        return false;
    }
    snprintf(cmd, sizeof(cmd), "AT+CIPSTA_CUR=\"%s\",\"%s\",\"%s\"", ip, gw, mask);
    if (!ESP8266_Cmd(cmd, "OK", NULL, 1500)) {
        return false;
    }
    if (dns && dns[0]) {
        snprintf(cmd, sizeof(cmd), "AT+CIPDNS_CUR=1,\"%s\"", dns);
        (void)ESP8266_Cmd(cmd, "OK", NULL, 1000);
    }
    if (save) {
        (void)ESP8266_Cmd("AT+CWDHCP_DEF=0,1", "OK", NULL, 1500);
        snprintf(cmd, sizeof(cmd), "AT+CIPSTA_DEF=\"%s\",\"%s\",\"%s\"", ip, gw, mask);
        (void)ESP8266_Cmd(cmd, "OK", NULL, 1500);
        if (dns && dns[0]) {
            snprintf(cmd, sizeof(cmd), "AT+CIPDNS_DEF=1,\"%s\"", dns);
            (void)ESP8266_Cmd(cmd, "OK", NULL, 1000);
        }
    }
    return true;
}

bool ESP8266_LoadIpConfig(void)
{
    esp8266_ip_cfg_t cfg;
    const char *buf;
    bool ok = false;

    memset(&cfg, 0, sizeof(cfg));
    cfg.dhcp = 1;
    if (ESP8266_Cmd("AT+CWDHCP?", "OK", NULL, 800)) {
        buf = strEsp8266_Fram_Record.Data_RX_BUF;
        esp_parse_dhcp(buf, &cfg.dhcp);
        ok = true;
    }
    if (!cfg.dhcp && ESP8266_Cmd("AT+CIPSTA?", "OK", NULL, 1200)) {
        buf = strEsp8266_Fram_Record.Data_RX_BUF;
        if (!esp_quoted_after(buf, "CIPSTA:ip:", cfg.ip, sizeof(cfg.ip))) {
            (void)esp_quoted_after(buf, "+CIPSTA:", cfg.ip, sizeof(cfg.ip));
        }
        (void)esp_quoted_after(buf, "CIPSTA:gateway:", cfg.gw, sizeof(cfg.gw));
        (void)esp_quoted_after(buf, "CIPSTA:netmask:", cfg.mask, sizeof(cfg.mask));
    }
    if (!ok) {
        return false;   /* 模块忙/无应答：保留现有配置，下次重试 */
    }
    esp_cfg_lock_init();
    os_mutex_lock(s_cfg_lock, OS_WAIT_FOREVER);
    s_ip_cfg = cfg;
    s_ip_cfg_dirty = 0;
    s_ip_cfg_loaded = 1;
    os_mutex_unlock(s_cfg_lock);
    return true;
}

void ESP8266_SetIpConfigRaw(unsigned char dhcp,
                            const char *ip, const char *gw,
                            const char *mask, const char *dns)
{
    esp8266_ip_cfg_t cfg;

    memset(&cfg, 0, sizeof(cfg));
    cfg.dhcp = dhcp ? 1U : 0U;
    esp_str_copy(cfg.ip, sizeof(cfg.ip), ip);
    esp_str_copy(cfg.gw, sizeof(cfg.gw), gw);
    esp_str_copy(cfg.mask, sizeof(cfg.mask), mask);
    esp_str_copy(cfg.dns, sizeof(cfg.dns), dns);
    ESP8266_SetIpConfig(&cfg);
}

void ESP8266_GetStatusRaw(int *rssi, int *channel,
                          char *ip, unsigned ip_len,
                          char *gw, unsigned gw_len,
                          char *mask, unsigned mask_len,
                          char *version, unsigned version_len,
                          unsigned char *dhcp)
{
    esp8266_status_t st;

    ESP8266_GetStatus(&st);
    if (rssi) *rssi = st.rssi;
    if (channel) *channel = st.channel;
    if (ip) esp_str_copy(ip, ip_len, st.ip);
    if (gw) esp_str_copy(gw, gw_len, st.gw);
    if (mask) esp_str_copy(mask, mask_len, st.mask);
    if (version) esp_str_copy(version, version_len, st.version);
    if (dhcp) *dhcp = st.dhcp;
}

void ESP8266_QueryStatus(void)
{
    esp8266_status_t st;
    const char *buf;

    memset(&st, 0, sizeof(st));
    st.rssi = 0;
    st.channel = 0;

    if (ESP8266_Cmd("AT+CWJAP?", "OK", NULL, 1200)) {
        buf = strEsp8266_Fram_Record.Data_RX_BUF;
        (void)esp_parse_cwjap(buf, &st.channel, &st.rssi);
    }
    if (ESP8266_Cmd("AT+CIPSTA?", "OK", NULL, 1200)) {
        buf = strEsp8266_Fram_Record.Data_RX_BUF;
        if (!esp_quoted_after(buf, "CIPSTA:ip:", st.ip, sizeof(st.ip))) {
            (void)esp_quoted_after(buf, "+CIPSTA:", st.ip, sizeof(st.ip));
        }
        (void)esp_quoted_after(buf, "CIPSTA:gateway:", st.gw, sizeof(st.gw));
        (void)esp_quoted_after(buf, "CIPSTA:netmask:", st.mask, sizeof(st.mask));
    }
    if (ESP8266_Cmd("AT+CWDHCP?", "OK", NULL, 800)) {
        esp_parse_dhcp(strEsp8266_Fram_Record.Data_RX_BUF, &st.dhcp);
    }
    if (ESP8266_Cmd("AT+GMR", "OK", NULL, 1200)) {
        esp_copy_version(strEsp8266_Fram_Record.Data_RX_BUF, st.version,
                         sizeof(st.version));
    }

    esp_cfg_lock_init();
    os_mutex_lock(s_cfg_lock, OS_WAIT_FOREVER);
    if (st.version[0] == '\0') {
        memcpy(st.version, s_status.version, sizeof(st.version));
    }
    s_status = st;
    os_mutex_unlock(s_cfg_lock);
}

bool ESP8266_JoinAPEx(const char *ssid, const char *psk, bool wait_ip,
                      char *err, unsigned err_len)
{
    char cmd[180];
    char ssid_esc[ESP8266_SSID_MAX * 2 + 1];
    char psk_esc[ESP8266_PSK_MAX * 2 + 1];
    const char *buf;
    const char *p;
    bool ok;

    if (err && err_len) {
        err[0] = '\0';
    }
    if (!ssid) {
        esp_str_copy(err, err_len, "missing ssid");
        return false;
    }
    if (esp8266_at_escape(ssid_esc, sizeof(ssid_esc), ssid) != 0 ||
        esp8266_at_escape(psk_esc, sizeof(psk_esc), psk ? psk : "") != 0) {
        esp_str_copy(err, err_len, "ssid/password too long");
        return false;
    }
    snprintf(cmd, sizeof(cmd), "AT+CWJAP=\"%s\",\"%s\"", ssid_esc, psk_esc);
    ok = ESP8266_Cmd(cmd,
                     wait_ip ? "WIFI GOT IP" : "OK",
                     wait_ip ? NULL : "WIFI GOT IP",
                     20000);
    if (ok) {
        return true;
    }

    buf = strEsp8266_Fram_Record.Data_RX_BUF;
    p = strstr(buf, "+CWJAP:");
    if (p) {
        int code = atoi(p + 7);
        switch (code) {
        case 1:  esp_str_copy(err, err_len, "join timeout"); break;
        case 2:  esp_str_copy(err, err_len, "wrong password"); break;
        case 3:  esp_str_copy(err, err_len, "AP not found (2.4G only)"); break;
        case 4:  esp_str_copy(err, err_len, "connect failed"); break;
        default: esp_str_copy(err, err_len, "join failed"); break;
        }
    } else if (strstr(buf, "FAIL")) {
        esp_str_copy(err, err_len, "join failed");
    } else {
        esp_str_copy(err, err_len, "join timeout");
    }
    return false;
}

bool ESP8266_leave_AP ( void )
{
	char cCmd [120] = {0};

	// 构造断开连接的 AT 指令
	sprintf(cCmd, "AT+CWQAP");

	return ESP8266_Cmd(cCmd, "OK", NULL, 5000);

}


/*
 * ��������ESP8266_BuildAP
 * ����  ��WF-ESP8266ģ�鴴��WiFi�ȵ�
 * ����  ��pSSID��WiFi�����ַ���
 *       ��pPassWord��WiFi�����ַ���
 *       ��enunPsdMode��WiFi���ܷ�ʽ�����ַ���
 * ����  : 1�������ɹ�
 *         0������ʧ��
 * ����  �����ⲿ����
 */
bool ESP8266_BuildAP ( char * pSSID, char * pPassWord, ENUM_AP_PsdMode_TypeDef enunPsdMode )
{
	char cCmd [120] = {0};

	sprintf ( cCmd, "AT+CWSAP=\"%s\",\"%s\",1,%d", pSSID, pPassWord, enunPsdMode );

	return ESP8266_Cmd ( cCmd, "OK", 0, 1000 );
}


/*
 * ��������ESP8266_Enable_MultipleId
 * ����  ��WF-ESP8266ģ������������
 * ����  ��enumEnUnvarnishTx�������Ƿ������
 * ����  : 1�����óɹ�
 *         0������ʧ��
 * ����  �����ⲿ����
 */
bool ESP8266_Enable_MultipleId ( FunctionalState enumEnUnvarnishTx )
{
	char cStr [20] = {0};

	sprintf ( cStr, "AT+CIPMUX=%d", ( enumEnUnvarnishTx ? 1 : 0 ) );

	return ESP8266_Cmd ( cStr, "OK", 0, 500 );

}


/*
 * ��������ESP8266_Link_Server
 * ����  ��WF-ESP8266ģ�������ⲿ������
 * ����  ��enumE������Э��
 *       ��ip��������IP�ַ���
 *       ��ComNum���������˿��ַ���
 *       ��id��ģ�����ӷ�������ID
 * ����  : 1�����ӳɹ�
 *         0������ʧ��
 * ����  �����ⲿ����
 */
bool ESP8266_Link_Server ( ENUM_NetPro_TypeDef enumE, char * ip, char * ComNum, ENUM_ID_NO_TypeDef id)
{
	char cStr [100] = { 0 };
	char cCmd [120] = { 0 };

  switch (  enumE )
  {
		case enumTCP:
		  sprintf ( cStr, "\"%s\",\"%s\",%s", "TCP", ip, ComNum );
		  break;
		
		case enumUDP:
		  sprintf ( cStr, "\"%s\",\"%s\",%s", "UDP", ip, ComNum );
		  break;

		case enumSSL:
		  sprintf ( cStr, "\"%s\",\"%s\",%s", "SSL", ip, ComNum );
		  break;
		
		default:
			break;
  }

  if ( id < 5 )
    sprintf ( cCmd, "AT+CIPSTART=%d,%s", id, cStr);

  else
	  sprintf ( cCmd, "AT+CIPSTART=%s", cStr );

	/* SSL 握手耗时较长，给足时间 */
	return ESP8266_Cmd ( cCmd, "OK", "ALREAY CONNECT", (enumE == enumSSL) ? 10000 : 4000 );
	
}


/*
 * ��������ESP8266_StartOrShutServer
 * ����  ��WF-ESP8266ģ�鿪����رշ�����ģʽ
 * ����  ��enumMode������/�ر�
 *       ��pPortNum���������˿ں��ַ���
 *       ��pTimeOver����������ʱʱ���ַ�������λ����
 * ����  : 1�������ɹ�
 *         0������ʧ��
 * ����  �����ⲿ����
 */
bool ESP8266_StartOrShutServer ( FunctionalState enumMode, char * pPortNum, char * pTimeOver )
{
	char cCmd1 [120] = {0};
	char cCmd2 [120] = {0};

	if ( enumMode )
	{
		sprintf ( cCmd1, "AT+CIPSERVER=%d,%s", 1, pPortNum );
		
		sprintf ( cCmd2, "AT+CIPSTO=%s", pTimeOver );

		return ( ESP8266_Cmd ( cCmd1, "OK", 0, 500 ) &&
						 ESP8266_Cmd ( cCmd2, "OK", 0, 500 ) );
	}
	
	else
	{
		sprintf ( cCmd1, "AT+CIPSERVER=%d,%s", 0, pPortNum );

		return ESP8266_Cmd ( cCmd1, "OK", 0, 500 );
	}
	
}


/*
 * ��������ESP8266_Get_LinkStatus
 * ����  ����ȡ WF-ESP8266 ������״̬�����ʺϵ��˿�ʱʹ��
 * ����  ����
 * ����  : 2�����ip
 *         3����������
 *         3��ʧȥ����
 *         0����ȡ״̬ʧ��
 * ����  �����ⲿ����
 */
uint8_t ESP8266_Get_LinkStatus ( void )
{
	if ( ESP8266_Cmd ( "AT+CIPSTATUS", "OK", 0, 500 ) )
	{
		if ( strstr ( strEsp8266_Fram_Record .Data_RX_BUF, "STATUS:2\r\n" ) )
			return 2;
		
		else if ( strstr ( strEsp8266_Fram_Record .Data_RX_BUF, "STATUS:3\r\n" ) )
			return 3;
		
		else if ( strstr ( strEsp8266_Fram_Record .Data_RX_BUF, "STATUS:4\r\n" ) )
			return 4;		

	}
	
	return 0;
	
}


/*
 * ��������ESP8266_Get_IdLinkStatus
 * ����  ����ȡ WF-ESP8266 �Ķ˿ڣ�Id������״̬�����ʺ϶�˿�ʱʹ��
 * ����  ����
 * ����  : �˿ڣ�Id��������״̬����5λΪ��Чλ���ֱ��ӦId5~0��ĳλ����1����Id���������ӣ�������0����Idδ��������
 * ����  �����ⲿ����
 */
uint8_t ESP8266_Get_IdLinkStatus ( void )
{
	uint8_t ucIdLinkStatus = 0x00;
	
	
	if ( ESP8266_Cmd ( "AT+CIPSTATUS", "OK", 0, 500 ) )
	{
		if ( strstr ( strEsp8266_Fram_Record .Data_RX_BUF, "+CIPSTATUS:0," ) )
			ucIdLinkStatus |= 0x01;
		else 
			ucIdLinkStatus &= ~ 0x01;
		
		if ( strstr ( strEsp8266_Fram_Record .Data_RX_BUF, "+CIPSTATUS:1," ) )
			ucIdLinkStatus |= 0x02;
		else 
			ucIdLinkStatus &= ~ 0x02;
		
		if ( strstr ( strEsp8266_Fram_Record .Data_RX_BUF, "+CIPSTATUS:2," ) )
			ucIdLinkStatus |= 0x04;
		else 
			ucIdLinkStatus &= ~ 0x04;
		
		if ( strstr ( strEsp8266_Fram_Record .Data_RX_BUF, "+CIPSTATUS:3," ) )
			ucIdLinkStatus |= 0x08;
		else 
			ucIdLinkStatus &= ~ 0x08;
		
		if ( strstr ( strEsp8266_Fram_Record .Data_RX_BUF, "+CIPSTATUS:4," ) )
			ucIdLinkStatus |= 0x10;
		else 
			ucIdLinkStatus &= ~ 0x10;	

	}
	
	return ucIdLinkStatus;
	
}


/*
 * ��������ESP8266_Inquire_ApIp
 * ����  ����ȡ F-ESP8266 �� AP IP
 * ����  ��pApIp����� AP IP ��������׵�ַ
 *         ucArrayLength����� AP IP ������ĳ���
 * ����  : 0����ȡʧ��
 *         1����ȡ�ɹ�
 * ����  �����ⲿ����
 */
uint8_t ESP8266_Inquire_ApIp ( char * pApIp, uint8_t ucArrayLength )
{
	uint8_t uc;
	
	char * pCh;
	
	
  ESP8266_Cmd ( "AT+CIFSR", "OK", 0, 500 );
	
	pCh = strstr ( strEsp8266_Fram_Record .Data_RX_BUF, "APIP,\"" );
	
	if ( pCh )
		pCh += 6;
	
	else
		return 0;
	
	for ( uc = 0; uc < ucArrayLength; uc ++ )
	{
		pApIp [ uc ] = * ( pCh + uc);
		
		if ( pApIp [ uc ] == '\"' )
		{
			pApIp [ uc ] = '\0';
			break;
		}
		
	}
	
	return 1;
	
}


/*
 * ��������ESP8266_Inquire_StaIp
 * ����  ����ȡ F-ESP8266 �� STA IP
 * ����  ��pStaIp����� STA IP ��������׵�ַ
 *         ucArrayLength����� STA IP ������ĳ���
 * ����  : 0����ȡʧ��
 *         1����ȡ�ɹ�
 * ����  �����ⲿ����
 */
uint8_t ESP8266_Inquire_StaIp ( char * pApIp, uint8_t ucArrayLength )
{
	uint8_t uc;
	
	char * pCh;
	
	
  ESP8266_Cmd ( "AT+CIFSR", "OK", 0, 500 );
	
	pCh = strstr ( strEsp8266_Fram_Record .Data_RX_BUF, "STAIP,\"" );
	
	if ( pCh )
		pCh += 7;
	
	else
		return 0;
	
	for ( uc = 0; uc < ucArrayLength; uc ++ )
	{
		pApIp [ uc ] = * ( pCh + uc);
		
		if ( pApIp [ uc ] == '\"' )
		{
			pApIp [ uc ] = '\0';
			break;
		}
		
	}
	
	return 1;
	
}


/*
 * ��������ESP8266_UnvarnishSend
 * ����  ������WF-ESP8266ģ�����͸������
 * ����  ����
 * ����  : 1�����óɹ�
 *         0������ʧ��
 * ����  �����ⲿ����
 */
bool ESP8266_UnvarnishSend ( void )
{
	if ( ! ESP8266_Cmd ( "AT+CIPMODE=1", "OK", 0, 500 ) )
		return false;
	
	return 
	  ESP8266_Cmd ( "AT+CIPSEND", "OK", ">", 500 );
	
}


/*
 * ��������ESP8266_ExitUnvarnishSend
 * ����  ������WF-ESP8266ģ���˳�͸��ģʽ
 * ����  ����
 * ����  : ��
 * ����  �����ⲿ����
 */
void ESP8266_ExitUnvarnishSend ( void )
{
	/* 透传退出要求：前后都有 >=1s 静默，+++ 不能带 CRLF */
	Delay_ms ( 1200 );
	macESP8266_Usart ( "+++" );
	Delay_ms ( 1200 );
}


/*
 * ��������ESP8266_SendString
 * ����  ��WF-ESP8266ģ�鷢���ַ���
 * ����  ��enumEnUnvarnishTx�������Ƿ���ʹ����͸��ģʽ
 *       ��pStr��Ҫ���͵��ַ���
 *       ��ulStrLength��Ҫ���͵��ַ������ֽ���
 *       ��ucId���ĸ�ID���͵��ַ���
 * ����  : 1�����ͳɹ�
 *         0������ʧ��
 * ����  �����ⲿ����
 */
bool ESP8266_SendString ( FunctionalState enumEnUnvarnishTx, char * pStr, u32 ulStrLength, ENUM_ID_NO_TypeDef ucId )
{
	char cStr [20];
	bool bRet = false;
	
		
	if ( enumEnUnvarnishTx )
	{
		macESP8266_Usart ( "%s", pStr );
		
		bRet = true;
		
	}

	else
	{
		if ( ucId < 5 )
			sprintf ( cStr, "AT+CIPSEND=%d,%u", ucId, (unsigned)(ulStrLength + 2) );

		else
			sprintf ( cStr, "AT+CIPSEND=%u", (unsigned)(ulStrLength + 2) );
		
		ESP8266_Cmd ( cStr, "> ", 0, 100 );

		bRet = ESP8266_Cmd ( pStr, "SEND OK", 0, 500 );
  }

	return bRet;

}


/*
 * ��������ESP8266_ReceiveString
 * ����  ��WF-ESP8266ģ������ַ���
 * ����  ��enumEnUnvarnishTx�������Ƿ���ʹ����͸��ģʽ
 * ����  : ���յ����ַ����׵�ַ
 * ����  �����ⲿ����
 */
char * ESP8266_ReceiveString ( FunctionalState enumEnUnvarnishTx )
{
	char * pRecStr = 0;
	
	
	strEsp8266_Fram_Record .InfBit .FramLength = 0;
	strEsp8266_Fram_Record .InfBit .FramFinishFlag = 0;
	
	while ( ! strEsp8266_Fram_Record .InfBit .FramFinishFlag );
	strEsp8266_Fram_Record .Data_RX_BUF [ strEsp8266_Fram_Record .InfBit .FramLength ] = '\0';
	
	if ( enumEnUnvarnishTx )
		pRecStr = strEsp8266_Fram_Record .Data_RX_BUF;
	
	else 
	{
		if ( strstr ( strEsp8266_Fram_Record .Data_RX_BUF, "+IPD" ) )
			pRecStr = strEsp8266_Fram_Record .Data_RX_BUF;

	}

	return pRecStr;
	
}


/*
 * ��������ESP8266_CWLIF
 * ����  ����ѯ�ѽ����豸��IP
 * ����  ��pStaIp������ѽ����豸��IP
 * ����  : 1���н����豸
 *         0���޽����豸
 * ����  �����ⲿ����
 */
uint8_t ESP8266_CWLIF ( char * pStaIp )
{
	uint8_t uc, ucLen;
	
	char * pCh, * pCh1;
	
	
  ESP8266_Cmd ( "AT+CWLIF", "OK", 0, 100 );
	
	pCh = strstr ( strEsp8266_Fram_Record .Data_RX_BUF, "," );
	
	if ( pCh )
	{
		pCh1 = strstr ( strEsp8266_Fram_Record .Data_RX_BUF, "AT+CWLIF\r\r\n" ) + 11;
	  ucLen = pCh - pCh1;
	}

	else
		return 0;
	
	for ( uc = 0; uc < ucLen; uc ++ )
		pStaIp [ uc ] = * ( pCh1 + uc);
	
	pStaIp [ ucLen ] = '\0';
	
	return 1;
	
}


/*
 * ��������ESP8266_CIPAP
 * ����  ������ģ��� AP IP
 * ����  ��pApIp��ģ��� AP IP
 * ����  : 1�����óɹ�
 *         0������ʧ��
 * ����  �����ⲿ����
 */
uint8_t ESP8266_CIPAP ( char * pApIp )
{
	char cCmd [ 30 ];
		
	
	sprintf ( cCmd, "AT+CIPAP=\"%s\"", pApIp );
	
  if ( ESP8266_Cmd ( cCmd, "OK", 0, 5000 ) )
		return 1;
 
	else 
		return 0;
	
}


/*
 * ��������ESP8266_CIPSTA
 * ����  ������ģ��� STA IP
 * ����  ��pStaIp��ģ��� STA IP
 * ����  : 1�����óɹ�
 *         0������ʧ��
 * ����  �����ⲿ����
 */
uint8_t ESP8266_CIPSTA ( char * pStaIp )
{
	char cCmd [ 30 ];
		
	
	sprintf ( cCmd, "AT+CIPSTA=\"%s\"", pStaIp );
	
  if ( ESP8266_Cmd ( cCmd, "OK", 0, 5000 ) )
		return 1;
 
	else 
		return 0;
	
}



