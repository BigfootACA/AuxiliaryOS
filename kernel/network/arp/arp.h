/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_NETWORK_ARP_H
#define _KERNEL_NETWORK_ARP_H
#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<linux/if_ether.h>
#include<kernel/net/netdevice.h>

extern int arp_cache_lookup(net_device*dev,uint32_t address,uint8_t hardware[ETH_ALEN],uint16_t*flags);
extern bool arp_cache_learn(net_device*dev,uint32_t address,const uint8_t hardware[ETH_ALEN]);
extern void arp_pending_flush(net_device*dev,uint32_t address);
extern void arp_pending_discard_device(net_device*dev);

#endif
