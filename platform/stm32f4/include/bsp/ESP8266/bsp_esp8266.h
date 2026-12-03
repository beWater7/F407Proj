#ifndef  __BSP_ESP8266_H
#define	 __BSP_ESP8266_H



#include "stm32f4xx.h"
#include "common.h"
#include <stdio.h>
#include <stdbool.h>



#if defined ( __CC_ARM   )
#pragma anon_unions
#endif



/******************************* ESP8266 �������Ͷ��� ***************************/
typedef enum{
	STA,
  AP,
  STA_AP  
} ENUM_Net_ModeTypeDef;


typedef enum{
	 enumTCP,
	 enumUDP,
	 enumSSL,
} ENUM_NetPro_TypeDef;
	

typedef enum{
	Multiple_ID_0 = 0,
	Multiple_ID_1 = 1,
	Multiple_ID_2 = 2,
	Multiple_ID_3 = 3,
	Multiple_ID_4 = 4,
	Single_ID_0 = 5,
} ENUM_ID_NO_TypeDef;
	

typedef enum{
	OPEN = 0,
	WEP = 1,
	WPA_PSK = 2,
	WPA2_PSK = 3,
	WPA_WPA2_PSK = 4,
} ENUM_AP_PsdMode_TypeDef;



/******************************* ESP8266 �ⲿȫ�ֱ������� ***************************/
#define RX_BUF_MAX_LEN     1024                                     //�����ջ����ֽ���

extern struct  STRUCT_USARTx_Fram                                  //��������֡�Ĵ����ṹ��
{
	char  Data_RX_BUF [ RX_BUF_MAX_LEN ];
	
  union {
    __IO u16 InfAll;
    struct {
		  __IO u16 FramLength       :15;                               // 14:0 
		  __IO u16 FramFinishFlag   :1;                                // 15 
	  } InfBit;
  }; 
	
} strEsp8266_Fram_Record;

extern struct STRUCT_USARTx_Fram strUSART_Fram_Record;

/******************************** ESP8266 �������Ŷ��� ***********************************/
#define      macESP8266_CH_PD_APBxClock_FUN                   RCC_AHB1PeriphClockCmd
#define      macESP8266_CH_PD_CLK                             RCC_AHB1Periph_GPIOE 
#define      macESP8266_CH_PD_PORT                            GPIOE
#define      macESP8266_CH_PD_PIN                             GPIO_Pin_2

#define      macESP8266_RST_APBxClock_FUN                     RCC_AHB1PeriphClockCmd
#define      macESP8266_RST_CLK                               RCC_AHB1Periph_GPIOG
#define      macESP8266_RST_PORT                              GPIOG
#define      macESP8266_RST_PIN                               GPIO_Pin_15




#define      macESP8266_USART_BAUD_RATE                       115200

#define      macESP8266_USARTx                                USART3
#define      macESP8266_USART_APBxClock_FUN                   RCC_APB1PeriphClockCmd
#define      macESP8266_USART_CLK                             RCC_APB1Periph_USART3
#define      macESP8266_USART_GPIO_APBxClock_FUN              RCC_AHB1PeriphClockCmd
#define      macESP8266_USART_GPIO_CLK                        RCC_AHB1Periph_GPIOB     
#define      macESP8266_USART_TX_PORT                         GPIOB   
#define      macESP8266_USART_TX_PIN                          GPIO_Pin_10
#define      macESP8266_USART_TX_AF                           GPIO_AF_USART3
#define      macESP8266_USART_TX_SOURCE                       GPIO_PinSource10 

#define      macESP8266_USART_RX_PORT                         GPIOB
#define      macESP8266_USART_RX_PIN                          GPIO_Pin_11
#define      macESP8266_USART_RX_AF                           GPIO_AF_USART3
#define      macESP8266_USART_RX_SOURCE                       GPIO_PinSource11

#define      macESP8266_USART_IRQ                             USART3_IRQn
#define      macESP8266_USART_INT_FUN                         USART3_IRQHandler



/*********************************************** ESP8266 串口打印宏 *******************************************/
void ESP8266_Usart_Printf(const char *fmt, ...);
#define     macESP8266_Usart( fmt, ... )           ESP8266_Usart_Printf(fmt, ##__VA_ARGS__)
#define     macPC_Usart( fmt, ... )                printf ( fmt, ##__VA_ARGS__ )
//#define     macPC_Usart( fmt, ... )                

#define     macESP8266_CH_ENABLE()                 GPIO_SetBits ( macESP8266_CH_PD_PORT, macESP8266_CH_PD_PIN )
#define     macESP8266_CH_DISABLE()                GPIO_ResetBits ( macESP8266_CH_PD_PORT, macESP8266_CH_PD_PIN )

#define     macESP8266_RST_HIGH_LEVEL()            GPIO_SetBits ( macESP8266_RST_PORT, macESP8266_RST_PIN )
#define     macESP8266_RST_LOW_LEVEL()             GPIO_ResetBits ( macESP8266_RST_PORT, macESP8266_RST_PIN )



/****************************************** ESP8266 �������� ***********************************************/
void                     ESP8266_Init                        ( void );
void                     ESP8266_USART_RxIrqCtrl             ( int enable );
void                     ESP8266_Rst                         ( void );
bool                     ESP8266_Cmd                         ( char * cmd, char * reply1, char * reply2, u32 waittime );
bool                     ESP8266_AT_Test                     ( void );
bool                     ESP8266_Net_Mode_Choose             ( ENUM_Net_ModeTypeDef enumMode );
bool                     ESP8266_JoinAP                      ( char * pSSID, char * pPassWord );
bool                     ESP8266_BuildAP                     ( char * pSSID, char * pPassWord, ENUM_AP_PsdMode_TypeDef enunPsdMode );
bool                     ESP8266_Enable_MultipleId           ( FunctionalState enumEnUnvarnishTx );
bool                     ESP8266_Link_Server                 ( ENUM_NetPro_TypeDef enumE, char * ip, char * ComNum, ENUM_ID_NO_TypeDef id);
bool                     ESP8266_StartOrShutServer           ( FunctionalState enumMode, char * pPortNum, char * pTimeOver );
uint8_t                  ESP8266_Get_LinkStatus              ( void );
uint8_t                  ESP8266_Get_IdLinkStatus            ( void );
uint8_t                  ESP8266_Inquire_ApIp                ( char * pApIp, uint8_t ucArrayLength );
uint8_t                  ESP8266_Inquire_StaIp               ( char * pApIp, uint8_t ucArrayLength ); // new
bool                     ESP8266_UnvarnishSend               ( void );
void                     ESP8266_ExitUnvarnishSend           ( void );
bool                     ESP8266_SendString                  ( FunctionalState enumEnUnvarnishTx, char * pStr, u32 ulStrLength, ENUM_ID_NO_TypeDef ucId );
char *                   ESP8266_ReceiveString               ( FunctionalState enumEnUnvarnishTx );
bool                     ESP8266_DHCP_CUR                    ( void );


uint8_t                  ESP8266_CWLIF                       ( char * pStaIp );
uint8_t                  ESP8266_CIPAP                       ( char * pApIp );
uint8_t                  ESP8266_CIPSTA                      ( char * pStaIp );  // new

bool ESP8266_get_cmd_reply ( char * cmd, char * reply1, uint32 len, u32 waittime );
bool ESP8266_leave_AP ( void );
char *getEsp8266Ssid(void);
char *getEsp8266Psk(void);

#ifndef ESP8266_SSID_MAX
#define ESP8266_SSID_MAX 32
#endif
#ifndef ESP8266_PSK_MAX
#define ESP8266_PSK_MAX  63
#endif

void setEsp8266Ssid(char *ssid);
void setEsp8266Psk(char *psk);

typedef enum {
    WIFI_APPLY_IDLE = 0,
    WIFI_APPLY_PENDING,
    WIFI_APPLY_CONNECTING,
    WIFI_APPLY_OK,
    WIFI_APPLY_FAIL
} wifi_apply_state_t;

const char *ESP8266_WifiApplyStateStr(void);
wifi_apply_state_t ESP8266_WifiApplyState(void);
const char *ESP8266_WifiApplyError(void);
void ESP8266_WifiApplySet(wifi_apply_state_t st, const char *err);
int ESP8266_WifiCredLoad(void);
int ESP8266_WifiCredSave(void);

/* 静态 IP / 状态缓存：AT 查询只允许在 esp8266 任务里做，
 * 网页线程只读这里的内存快照，避免阻塞 lwIP。 */
typedef struct {
    uint8_t dhcp;         /* 1=DHCP，0=静态 IP */
    char ip[20];
    char gw[20];
    char mask[20];
    char dns[20];
} esp8266_ip_cfg_t;

typedef struct {
    int  rssi;
    int  channel;
    char ip[20];
    char gw[20];
    char mask[20];
    char version[96];
    uint8_t dhcp;
} esp8266_status_t;

void ESP8266_SetIpConfig(const esp8266_ip_cfg_t *cfg);
void ESP8266_GetIpConfig(esp8266_ip_cfg_t *cfg);
void ESP8266_GetStatus(esp8266_status_t *st);
bool ESP8266_JoinAPEx(const char *ssid, const char *psk, bool wait_ip,
                      char *err, unsigned err_len);
bool ESP8266_SetDhcp(bool enable);
bool ESP8266_ApplyStaticIp(const char *ip, const char *gw, const char *mask,
                           const char *dns, bool save);
bool ESP8266_LoadIpConfig(void);
void ESP8266_QueryStatus(void);
void ESP8266_SetBaud(uint32_t baud);
bool ESP8266_AtProbe(void);
uint8_t ESP8266_IpConfigLoaded(void);
uint8_t ESP8266_TakeIpConfigDirty(void);
#endif


