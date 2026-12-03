#ifndef __ETHERNETIF_H__
#define __ETHERNETIF_H__


#include "lwip/err.h"
#include "lwip/netif.h"

err_t ethernetif_init(struct netif *netif);
void ethernetif_input(struct netif *netif);
/* 累计收发字节数，用于网页“模块检测”的活动指示灯 */
void ethernetif_get_stats(uint32_t *rx_bytes, uint32_t *tx_bytes);

#endif
