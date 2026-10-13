#ifndef KERNEL_DRIVERS_NET_ETHERNET_INTEL_E1000_MAIN_PRIVATE_H
#define KERNEL_DRIVERS_NET_ETHERNET_INTEL_E1000_MAIN_PRIVATE_H

#define TAG "e1000"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<net/if_arp.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/pci/pci.h>
#include<kernel/soc/dma.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/ethernet.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<platform.h>
#include "../e1000.h"

extern int e1000_open(net_device*dev);
extern int e1000_stop(net_device*dev);
extern int e1000_start_xmit(net_device*dev,const void*packet,size_t length);
extern int e1000_quiesce_dma(e1000_adapter*a,bool*safe);
extern void e1000_free_rings(e1000_adapter*a);
extern void e1000_stat_error(e1000_adapter*a,bool receive);
extern void e1000_tx_reclaim_locked(e1000_adapter*a);
extern void e1000_rx_process(e1000_adapter*a);
extern void e1000_update_link(e1000_adapter*a);
extern int e1000_rx_worker(void*arg);
extern bool e1000_interrupt(unsigned irq,void*arg);

#endif
