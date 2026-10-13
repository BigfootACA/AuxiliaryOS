#ifndef KERNEL_DRIVERS_NET_ETHERNET_VMWARE_VMXNET3_MAIN_PRIVATE_H
#define KERNEL_DRIVERS_NET_ETHERNET_VMWARE_VMXNET3_MAIN_PRIVATE_H

#define TAG "vmxnet3"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<linux/if_ether.h>
#include<net/if_arp.h>
#include<kernel/soc/dma.h>
#include<kernel/net/ethernet.h>
#include<kernel/core/irq.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/net/netdevice.h>
#include<kernel/pci/pci.h>
#include<platform.h>
#include "../vmxnet3.h"

#define VMXNET3_TX_RING_BYTES (VMXNET3_RING_SIZE*sizeof(vmxnet3_tx_desc))
#define VMXNET3_TX_COMP_RING_BYTES \
	(VMXNET3_RING_SIZE*sizeof(vmxnet3_tx_comp_desc))
#define VMXNET3_RX_RING_BYTES (VMXNET3_RING_SIZE*sizeof(vmxnet3_rx_desc))
#define VMXNET3_RX_COMP_RING_BYTES \
	(VMXNET3_RX_COMP_RING_SIZE*sizeof(vmxnet3_rx_comp_desc))
#define VMXNET3_TX_DATA_RING_BYTES \
	(VMXNET3_RING_SIZE*VMXNET3_TX_DATA_DESC_SIZE)
#define VMXNET3_BUFFER_BYTES (VMXNET3_RING_SIZE*VMXNET3_BUFFER_SIZE)

extern void vmxnet3_write0(vmxnet3_adapter*a,unsigned reg,uint32_t value);
extern uint32_t vmxnet3_read1(vmxnet3_adapter*a,unsigned reg);
extern void vmxnet3_write1(vmxnet3_adapter*a,unsigned reg,uint32_t value);
extern uint32_t vmxnet3_command(vmxnet3_adapter*a,uint32_t command);
extern void vmxnet3_set_shared_address(vmxnet3_adapter*a,dma_addr_t address);
extern int vmxnet3_disable_bus_master(vmxnet3_adapter*a);
extern int vmxnet3_quiesce_commands(vmxnet3_adapter*a,bool reset);
extern void vmxnet3_mask_interrupt(vmxnet3_adapter*a);
extern void vmxnet3_unmask_interrupt(vmxnet3_adapter*a);
extern void vmxnet3_stat_error(vmxnet3_adapter*a,bool receive);
extern void vmxnet3_flush_stats(vmxnet3_adapter*a);
extern void vmxnet3_free_dma(vmxnet3_adapter*a);
extern int vmxnet3_alloc_dma(vmxnet3_adapter*a);
extern void vmxnet3_init_dma(vmxnet3_adapter*a);
extern void vmxnet3_set_interrupt_control(vmxnet3_adapter*a,bool disable);
extern void vmxnet3_write_mac(vmxnet3_adapter*a,const uint8_t mac[6]);
extern int vmxnet3_read_perm_mac(vmxnet3_adapter*a,uint8_t mac[6]);
extern void vmxnet3_update_rx_filter(vmxnet3_adapter*a,uint32_t flags);
extern void vmxnet3_update_link(vmxnet3_adapter*a);
extern void vmxnet3_tx_reclaim_locked(vmxnet3_adapter*a);
extern void vmxnet3_rx_process(vmxnet3_adapter*a);
extern bool vmxnet3_interrupt(unsigned irq,void*arg);
extern const net_device_ops vmxnet3_netdev_ops;
extern const char*vmxnet3_irq_mode(const pci_dev*pdev);

#endif
