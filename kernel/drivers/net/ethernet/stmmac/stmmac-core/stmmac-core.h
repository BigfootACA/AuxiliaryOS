/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_NET_ETHERNET_STMMAC_CORE_H
#define _KERNEL_DRIVERS_NET_ETHERNET_STMMAC_CORE_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<libfdt.h>
#include<net/if_arp.h>
#include<linux/if_ether.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/soc/dma.h>
#include<kernel/net/ethernet.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/time/timer.h>
#include<platform.h>
#include"../stmmac.h"

extern int stmmac_dma_encode(stmmac_priv *priv, dma_addr_t address,
			     size_t length, dma_addr_t *out);
extern int stmmac_alloc_dma(stmmac_priv *priv);
extern int stmmac_free_dma(stmmac_priv *priv);
extern int stmmac_quiesce(stmmac_priv *priv);
extern int stmmac_irq_enable_all(stmmac_priv *priv, bool enable);
extern void stmmac_read_mac(stmmac_priv*priv,uint8_t mac[ETH_ALEN]);
extern void stmmac_wait_rx_idle(stmmac_priv*priv);
extern int stmmac_rx_worker(void*arg);
extern unsigned int stmmac_rx_poll(stmmac_priv*priv);
extern bool stmmac_irq(unsigned irq,void*arg);
extern void stmmac_adjust_link(net_device*dev,phy_device*phydev);
extern const net_device_ops stmmac_netdev_ops;

#endif
