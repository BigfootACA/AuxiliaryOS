#ifndef KERNEL_DRIVERS_NET_ETHERNET_INTEL_E1000E_NETDEV_PRIVATE_H
#define KERNEL_DRIVERS_NET_ETHERNET_INTEL_E1000E_NETDEV_PRIVATE_H

#define TAG "e1000e"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<net/if_arp.h>
#include<linux/if_ether.h>
#include<kernel/soc/dma.h>
#include<kernel/net/ethernet.h>
#include<kernel/core/irq.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/net/netdevice.h>
#include<kernel/pci/pci.h>
#include<kernel/task/task.h>
#include<platform.h>
#include "../e1000e.h"
#include "../e1000e_regs.h"

#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
#define e1000e_le16(v) __builtin_bswap16((uint16_t)(v))
#define e1000e_le64(v) __builtin_bswap64((uint64_t)(v))
#else
#define e1000e_le16(v) ((uint16_t)(v))
#define e1000e_le64(v) ((uint64_t)(v))
#endif

extern e1000e_priv*e1000e_from_netdev(net_device*dev);
extern int e1000e_quiesce_dma(e1000e_priv*priv,bool*safe);
extern void e1000e_free_dma(e1000e_priv*priv);
extern int e1000e_alloc_dma(e1000e_priv*priv);
extern void e1000e_set_rx_filter_locked(e1000e_priv*priv,uint32_t flags);
extern void e1000e_configure_rings(e1000e_priv*priv);
extern int e1000e_rx_worker(void*arg);
extern int e1000e_open(net_device*dev);
extern int e1000e_stop(net_device*dev);
extern int e1000e_start_xmit(net_device*dev,const void*packet,size_t length);

#endif
