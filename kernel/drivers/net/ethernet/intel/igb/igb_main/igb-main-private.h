#ifndef KERNEL_DRIVERS_NET_ETHERNET_INTEL_IGB_MAIN_PRIVATE_H
#define KERNEL_DRIVERS_NET_ETHERNET_INTEL_IGB_MAIN_PRIVATE_H

#define TAG "igb"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include "../igb.h"
#include<linux/if_ether.h>
#include<net/if_arp.h>
#include<kernel/soc/dma.h>
#include<kernel/core/driver.h>
#include<kernel/net/ethernet.h>
#include<kernel/core/irq.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/net/netdevice.h>
#include<kernel/pci/pci.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/task.h>
#include<platform.h>

static_assert(sizeof(igb_rx_desc)==16,"igb RX descriptor size mismatch");
static_assert(sizeof(igb_tx_desc)==16,"igb TX descriptor size mismatch");
static_assert((IGB_RING_SIZE*sizeof(igb_rx_desc))%128==0,"igb ring length must be 128-byte aligned");

#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
static inline uint16_t igb_cpu_to_le16(uint16_t value){
	return __builtin_bswap16(value);
}
static inline uint32_t igb_cpu_to_le32(uint32_t value){
	return __builtin_bswap32(value);
}
static inline uint64_t igb_cpu_to_le64(uint64_t value){
	return __builtin_bswap64(value);
}
#else
static inline uint16_t igb_cpu_to_le16(uint16_t value){
	return value;
}
static inline uint32_t igb_cpu_to_le32(uint32_t value){
	return value;
}
static inline uint64_t igb_cpu_to_le64(uint64_t value){
	return value;
}
#endif

extern uint32_t igb_read(igb_adapter*adapter,unsigned reg);
extern void igb_write(igb_adapter*adapter,unsigned reg,uint32_t value);
extern device*igb_dma_device(pci_dev*pdev);
extern void igb_core_irq_disable(igb_adapter*adapter);
extern void igb_irq_hw_disable(igb_adapter*adapter);
extern int igb_hw_reset(igb_adapter*adapter);
extern int igb_quiesce_dma(igb_adapter*adapter,bool*safe);
extern void igb_read_mac(igb_adapter*adapter,uint8_t mac[ETH_ALEN]);
extern void igb_write_mac(igb_adapter*adapter,const uint8_t mac[ETH_ALEN]);
extern igb_media_type igb_detect_media(igb_adapter*adapter);
extern int igb_mdio_read(mii_bus*bus,int addr,int reg);
extern int igb_mdio_write(mii_bus*bus,int addr,int reg,uint16_t value);
extern void igb_free_dma(igb_adapter*adapter);
extern int igb_alloc_dma(igb_adapter*adapter);
extern void igb_desc_sync_device(igb_adapter*adapter,igb_ring*ring,bool rx);
extern void igb_set_filter(igb_adapter*adapter,uint32_t flags);
extern void igb_irq_hw_enable(igb_adapter*adapter);
extern int igb_configure_hw(igb_adapter*adapter);
extern void igb_stop_hw(igb_adapter*adapter);
extern void igb_tx_reclaim_locked(igb_adapter*adapter,igb_ring*ring);
extern void igb_rx_error(igb_adapter*adapter);
extern void igb_tx_error(igb_adapter*adapter);
extern void igb_flush_stats(igb_adapter*adapter);
extern unsigned igb_clean_rx(igb_adapter*adapter,igb_ring*ring,unsigned generation);

extern int igb_worker(void*arg);
extern bool igb_interrupt(unsigned irq,void*arg);
extern const net_device_ops igb_netdev_ops;
extern int igb_release(igb_adapter*adapter,bool quiesced);
extern int igb_probe(pci_dev*pdev,const struct pci_device_id*id);
extern int igb_pci_quiesce(pci_dev*pdev);

#endif
