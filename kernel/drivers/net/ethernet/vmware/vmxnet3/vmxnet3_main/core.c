/*
 * VMware vmxnet3 PCI Ethernet driver for AuxiliaryOS.
 *
 * The current network ABI has one software transmit queue, so all vmxnet3
 * queue completions and device events share interrupt index zero.
 */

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
#include"../vmxnet3.h"

#define VMXNET3_TX_RING_BYTES \
	(VMXNET3_RING_SIZE*sizeof(vmxnet3_tx_desc))
#define VMXNET3_TX_COMP_RING_BYTES \
	(VMXNET3_RING_SIZE*sizeof(vmxnet3_tx_comp_desc))
#define VMXNET3_RX_RING_BYTES \
	(VMXNET3_RING_SIZE*sizeof(vmxnet3_rx_desc))
#define VMXNET3_RX_COMP_RING_BYTES \
	(VMXNET3_RX_COMP_RING_SIZE*sizeof(vmxnet3_rx_comp_desc))
#define VMXNET3_TX_DATA_RING_BYTES \
	(VMXNET3_RING_SIZE*VMXNET3_TX_DATA_DESC_SIZE)
#define VMXNET3_BUFFER_BYTES (VMXNET3_RING_SIZE*VMXNET3_BUFFER_SIZE)

static uint32_t vmxnet3_read0(vmxnet3_adapter*a,unsigned reg){
	return mmio_read32(a->bar0+reg);
}

void vmxnet3_write0(vmxnet3_adapter*a,unsigned reg,uint32_t value){
	mmio_write32(a->bar0+reg,value);
}

uint32_t vmxnet3_read1(vmxnet3_adapter*a,unsigned reg){
	return mmio_read32(a->bar1+reg);
}

void vmxnet3_write1(vmxnet3_adapter*a,unsigned reg,uint32_t value){
	mmio_write32(a->bar1+reg,value);
}

uint32_t vmxnet3_command(vmxnet3_adapter*a,uint32_t command){
	uint32_t value;
	uintn_t flags=spinlock_lock_irqsave(&a->command_lock);
	vmxnet3_write1(a,VMXNET3_REG_CMD,command);
	value=vmxnet3_read1(a,VMXNET3_REG_CMD);
	spinlock_unlock_irqrestore(&a->command_lock,flags);
	return value;
}

void vmxnet3_set_shared_address(vmxnet3_adapter*a,dma_addr_t address){
	uintn_t flags=spinlock_lock_irqsave(&a->command_lock);
	vmxnet3_write1(a,VMXNET3_REG_DSAL,(uint32_t)address);
	vmxnet3_write1(a,VMXNET3_REG_DSAH,(uint32_t)(address>>32));
	a->shared_published=true;
	spinlock_unlock_irqrestore(&a->command_lock,flags);
}

static void vmxnet3_clear_shared_address(vmxnet3_adapter*a){
	uintn_t flags=spinlock_lock_irqsave(&a->command_lock);
	vmxnet3_write1(a,VMXNET3_REG_DSAL,0);
	vmxnet3_write1(a,VMXNET3_REG_DSAH,0);
	a->shared_published=false;
	spinlock_unlock_irqrestore(&a->command_lock,flags);
}

int vmxnet3_disable_bus_master(vmxnet3_adapter*a){
	uint16_t command;
	pci_clear_master(a->pdev);
	CHKRET(pci_read_config_word(a->pdev,PCI_COMMAND,&command));
	return command&PCI_COMMAND_MASTER?EBUSY:0;
}

int vmxnet3_quiesce_commands(vmxnet3_adapter*a,bool reset){
	if(!a->shared_published)return 0;
	if(vmxnet3_command(a,VMXNET3_CMD_QUIESCE_DEV)){
		pci_clear_master(a->pdev);
		return EIO;
	}
	if(reset&&vmxnet3_command(a,VMXNET3_CMD_RESET_DEV)){
		pci_clear_master(a->pdev);
		return EIO;
	}
	vmxnet3_clear_shared_address(a);
	mem_barrier();
	return 0;
}

void vmxnet3_mask_interrupt(vmxnet3_adapter*a){
	vmxnet3_write0(a,VMXNET3_REG_IMR,1);
	(void)vmxnet3_read0(a,VMXNET3_REG_IMR);
}

void vmxnet3_unmask_interrupt(vmxnet3_adapter*a){
	vmxnet3_write0(a,VMXNET3_REG_IMR,0);
	(void)vmxnet3_read0(a,VMXNET3_REG_IMR);
}

void vmxnet3_stat_error(vmxnet3_adapter*a,bool receive){
	if(receive)__atomic_add_fetch(&a->pending_rx_errors,1,__ATOMIC_RELAXED);
	else __atomic_add_fetch(&a->pending_tx_errors,1,__ATOMIC_RELAXED);
}

void vmxnet3_flush_stats(vmxnet3_adapter*a){
	unsigned rx=__atomic_exchange_n(&a->pending_rx_errors,0,__ATOMIC_ACQ_REL);
	unsigned tx=__atomic_exchange_n(&a->pending_tx_errors,0,__ATOMIC_ACQ_REL);
	if(!rx&&!tx)return;
	spinlock_lock(&a->netdev->lock);
	a->netdev->stats.rx_errors+=rx;
	a->netdev->stats.tx_errors+=tx;
	spinlock_unlock(&a->netdev->lock);
}

void vmxnet3_free_dma(vmxnet3_adapter*a){
	WARN_ON(a->shared_published);
	if(a->rx_buffers[1])dma_free_coherent(a->dma_dev,VMXNET3_BUFFER_BYTES,a->rx_buffers[1],a->rx_buffers_dma[1]);
	if(a->rx_buffers[0])dma_free_coherent(a->dma_dev,VMXNET3_BUFFER_BYTES,a->rx_buffers[0],a->rx_buffers_dma[0]);
	if(a->tx_buffers)dma_free_coherent(a->dma_dev,VMXNET3_BUFFER_BYTES,a->tx_buffers,a->tx_buffers_dma);
	if(a->tx_data_ring)dma_free_coherent(a->dma_dev,VMXNET3_TX_DATA_RING_BYTES,a->tx_data_ring,a->tx_data_ring_dma);
	if(a->rx_comp_ring)dma_free_coherent(a->dma_dev,VMXNET3_RX_COMP_RING_BYTES,a->rx_comp_ring,a->rx_comp_ring_dma);
	if(a->rx_ring[1])dma_free_coherent(a->dma_dev,VMXNET3_RX_RING_BYTES,a->rx_ring[1],a->rx_ring_dma[1]);
	if(a->rx_ring[0])dma_free_coherent(a->dma_dev,VMXNET3_RX_RING_BYTES,a->rx_ring[0],a->rx_ring_dma[0]);
	if(a->tx_comp_ring)dma_free_coherent(a->dma_dev,VMXNET3_TX_COMP_RING_BYTES,a->tx_comp_ring,a->tx_comp_ring_dma);
	if(a->tx_ring)dma_free_coherent(a->dma_dev,VMXNET3_TX_RING_BYTES,a->tx_ring,a->tx_ring_dma);
	if(a->queues)dma_free_coherent(a->dma_dev,sizeof(*a->queues),a->queues,a->queues_dma);
	if(a->shared)dma_free_coherent(a->dma_dev,sizeof(*a->shared),a->shared,a->shared_dma);
	a->shared=NULL;
	a->queues=NULL;
	a->tx_ring=NULL;
	a->tx_comp_ring=NULL;
	a->tx_data_ring=NULL;
	a->rx_ring[0]=a->rx_ring[1]=NULL;
	a->rx_comp_ring=NULL;
	a->tx_buffers=NULL;
	a->rx_buffers[0]=a->rx_buffers[1]=NULL;
}

int vmxnet3_alloc_dma(vmxnet3_adapter*a){
	a->shared=dma_alloc_coherent(a->dma_dev,sizeof(*a->shared),&a->shared_dma);
	a->queues=dma_alloc_coherent(a->dma_dev,sizeof(*a->queues),&a->queues_dma);
	a->tx_ring=dma_alloc_coherent(a->dma_dev,VMXNET3_TX_RING_BYTES,&a->tx_ring_dma);
	a->tx_comp_ring=dma_alloc_coherent(a->dma_dev,VMXNET3_TX_COMP_RING_BYTES,&a->tx_comp_ring_dma);
	a->rx_ring[0]=dma_alloc_coherent(a->dma_dev,VMXNET3_RX_RING_BYTES,&a->rx_ring_dma[0]);
	a->rx_ring[1]=dma_alloc_coherent(a->dma_dev,VMXNET3_RX_RING_BYTES,&a->rx_ring_dma[1]);
	a->rx_comp_ring=dma_alloc_coherent(a->dma_dev,VMXNET3_RX_COMP_RING_BYTES,&a->rx_comp_ring_dma);
	a->tx_data_ring=dma_alloc_coherent(a->dma_dev,VMXNET3_TX_DATA_RING_BYTES,&a->tx_data_ring_dma);
	a->tx_buffers=dma_alloc_coherent(a->dma_dev,VMXNET3_BUFFER_BYTES,&a->tx_buffers_dma);
	a->rx_buffers[0]=dma_alloc_coherent(a->dma_dev,VMXNET3_BUFFER_BYTES,&a->rx_buffers_dma[0]);
	a->rx_buffers[1]=dma_alloc_coherent(a->dma_dev,VMXNET3_BUFFER_BYTES,&a->rx_buffers_dma[1]);
	if(
		!a->shared||!a->queues||!a->tx_ring||!a->tx_comp_ring||!a->rx_ring[0]||!a->rx_ring[1]||!a->rx_comp_ring||
		!a->tx_data_ring||!a->tx_buffers||!a->rx_buffers[0]||!a->rx_buffers[1]
	){
		vmxnet3_free_dma(a);
		RET(ENOMEM);
	}
	if(
		(a->queues_dma&127U)||(a->tx_ring_dma&511U)||(a->tx_comp_ring_dma&511U)||(a->rx_ring_dma[0]&511U)||
		(a->rx_ring_dma[1]&511U)||(a->rx_comp_ring_dma&511U)
	){
		vmxnet3_free_dma(a);
		RET(EFAULT);
	}
	return 0;
}

static uint32_t vmxnet3_rx_mode(uint32_t flags){
	uint32_t mode=VMXNET3_RXM_UCAST|VMXNET3_RXM_BCAST;
	if(flags&NETDEV_F_PROMISC)mode|=VMXNET3_RXM_PROMISC;
	if(flags&(NETDEV_F_MULTICAST|NETDEV_F_ALLMULTI))
		mode|=VMXNET3_RXM_MCAST|VMXNET3_RXM_ALL_MULTI;
	return mode;
}

void vmxnet3_init_dma(vmxnet3_adapter*a){
	vmxnet3_misc_conf*misc;
	vmxnet3_tx_queue_conf*tx;
	vmxnet3_rx_queue_conf*rx;
	uint32_t gos=(sizeof(void*)==4?VMXNET3_GOS_BITS_32:VMXNET3_GOS_BITS_64)|
		(VMXNET3_GOS_TYPE_LINUX<<2);
	dma_sync_single_for_cpu(a->dma_dev,a->shared_dma,sizeof(*a->shared),DMA_BIDIRECTIONAL);
	dma_sync_single_for_cpu(a->dma_dev,a->queues_dma,sizeof(*a->queues),DMA_BIDIRECTIONAL);
	dma_sync_single_for_cpu(a->dma_dev,a->tx_ring_dma,VMXNET3_TX_RING_BYTES,DMA_BIDIRECTIONAL);
	dma_sync_single_for_cpu(a->dma_dev,a->tx_comp_ring_dma,VMXNET3_TX_COMP_RING_BYTES,DMA_BIDIRECTIONAL);
	dma_sync_single_for_cpu(a->dma_dev,a->rx_ring_dma[0],VMXNET3_RX_RING_BYTES,DMA_BIDIRECTIONAL);
	dma_sync_single_for_cpu(a->dma_dev,a->rx_ring_dma[1],VMXNET3_RX_RING_BYTES,DMA_BIDIRECTIONAL);
	dma_sync_single_for_cpu(a->dma_dev,a->rx_comp_ring_dma,VMXNET3_RX_COMP_RING_BYTES,DMA_BIDIRECTIONAL);
	memzero(a->shared,sizeof(*a->shared));
	memzero(a->queues,sizeof(*a->queues));
	memzero(a->tx_ring,VMXNET3_TX_RING_BYTES);
	memzero(a->tx_comp_ring,VMXNET3_TX_COMP_RING_BYTES);
	memzero(a->rx_ring[0],VMXNET3_RX_RING_BYTES);
	memzero(a->rx_ring[1],VMXNET3_RX_RING_BYTES);
	memzero(a->rx_comp_ring,VMXNET3_RX_COMP_RING_BYTES);

	a->tx_prod=a->tx_clean=a->tx_used=a->tx_comp_next=0;
	a->tx_gen=a->tx_comp_gen=VMXNET3_INIT_GEN;
	a->rx_comp_next=0;
	a->rx_comp_gen=VMXNET3_INIT_GEN;
	a->rx_frame_length=0;
	a->rx_assembling=false;
	a->rx_bad=false;
	for(unsigned ring=0;ring<2;ring++){
		a->rx_prod[ring]=VMXNET3_RING_SIZE-1;
		a->rx_gen[ring]=VMXNET3_INIT_GEN;
		for(unsigned i=0;i<VMXNET3_RING_SIZE;i++){
			uint32_t value=VMXNET3_BUFFER_SIZE|
				(ring?VMXNET3_RXD_BTYPE_BODY:0);
			if(i<VMXNET3_RING_SIZE-1)value|=VMXNET3_RXD_GEN;
			a->rx_ring[ring][i].addr=vmxnet3_le64(
				a->rx_buffers_dma[ring]+i*VMXNET3_BUFFER_SIZE
			);
			a->rx_ring[ring][i].flags=vmxnet3_le32(value);
		}
	}

	a->shared->magic=vmxnet3_le32(VMXNET3_REV1_MAGIC);
	a->shared->size=vmxnet3_le32(sizeof(*a->shared));
	misc=&a->shared->device_read.misc;
	misc->driver_info.version=vmxnet3_le32(VMXNET3_DRIVER_VERSION);
	misc->driver_info.gos=vmxnet3_le32(gos);
	misc->driver_info.vmxnet3_rev_supported=vmxnet3_le32(VMXNET3_REVISION_1);
	misc->driver_info.upt_version_supported=vmxnet3_le32(VMXNET3_UPT_VERSION_1);
	misc->queue_desc_pa=vmxnet3_le64(a->queues_dma);
	misc->queue_desc_len=vmxnet3_le32(sizeof(*a->queues));
	misc->mtu=vmxnet3_le32(a->netdev->mtu);
	misc->max_num_rx_sg=vmxnet3_le16(1);
	misc->num_tx_queues=1;
	misc->num_rx_queues=1;
	a->shared->device_read.intr.num_intrs=1;
	a->shared->device_read.intr.event_intr_idx=0;
	a->shared->device_read.intr.mod_levels[0]=0;
	a->shared->device_read.intr.intr_ctrl=
		vmxnet3_le32(VMXNET3_IC_DISABLE_ALL);
	a->shared->device_read.rx_filter.rx_mode=
		vmxnet3_le32(vmxnet3_rx_mode(a->netdev->flags));
	for(unsigned i=0;i<VMXNET3_VFT_SIZE;i++)
		a->shared->device_read.rx_filter.vlan_filter[i]=UINT32_MAX;

	tx=&a->queues->tx.conf;
	tx->tx_ring_pa=vmxnet3_le64(a->tx_ring_dma);
	tx->data_ring_pa=vmxnet3_le64(a->tx_data_ring_dma);
	tx->comp_ring_pa=vmxnet3_le64(a->tx_comp_ring_dma);
	tx->driver_data_pa=vmxnet3_le64(UINT64_MAX);
	tx->tx_ring_size=vmxnet3_le32(VMXNET3_RING_SIZE);
	tx->data_ring_size=vmxnet3_le32(VMXNET3_RING_SIZE);
	tx->comp_ring_size=vmxnet3_le32(VMXNET3_RING_SIZE);
	tx->intr_idx=0;
	tx->data_desc_size=vmxnet3_le16(VMXNET3_TX_DATA_DESC_SIZE);

	rx=&a->queues->rx.conf;
	rx->rx_ring_pa[0]=vmxnet3_le64(a->rx_ring_dma[0]);
	rx->rx_ring_pa[1]=vmxnet3_le64(a->rx_ring_dma[1]);
	rx->comp_ring_pa=vmxnet3_le64(a->rx_comp_ring_dma);
	rx->driver_data_pa=vmxnet3_le64(UINT64_MAX);
	rx->rx_ring_size[0]=vmxnet3_le32(VMXNET3_RING_SIZE);
	rx->rx_ring_size[1]=vmxnet3_le32(VMXNET3_RING_SIZE);
	rx->comp_ring_size=vmxnet3_le32(VMXNET3_RX_COMP_RING_SIZE);
	rx->intr_idx=0;

	dma_sync_single_for_device(a->dma_dev,a->tx_buffers_dma,VMXNET3_BUFFER_BYTES,DMA_TO_DEVICE);
	dma_sync_single_for_device(a->dma_dev,a->rx_buffers_dma[0],VMXNET3_BUFFER_BYTES,DMA_FROM_DEVICE);
	dma_sync_single_for_device(a->dma_dev,a->rx_buffers_dma[1],VMXNET3_BUFFER_BYTES,DMA_FROM_DEVICE);
	dma_sync_single_for_device(a->dma_dev,a->tx_data_ring_dma,VMXNET3_TX_DATA_RING_BYTES,DMA_TO_DEVICE);
	dma_sync_single_for_device(a->dma_dev,a->tx_ring_dma,VMXNET3_TX_RING_BYTES,DMA_BIDIRECTIONAL);
	dma_sync_single_for_device(a->dma_dev,a->tx_comp_ring_dma,VMXNET3_TX_COMP_RING_BYTES,DMA_BIDIRECTIONAL);
	dma_sync_single_for_device(a->dma_dev,a->rx_ring_dma[0],VMXNET3_RX_RING_BYTES,DMA_BIDIRECTIONAL);
	dma_sync_single_for_device(a->dma_dev,a->rx_ring_dma[1],VMXNET3_RX_RING_BYTES,DMA_BIDIRECTIONAL);
	dma_sync_single_for_device(a->dma_dev,a->rx_comp_ring_dma,VMXNET3_RX_COMP_RING_BYTES,DMA_BIDIRECTIONAL);
	dma_sync_single_for_device(a->dma_dev,a->queues_dma,sizeof(*a->queues),DMA_BIDIRECTIONAL);
	dma_sync_single_for_device(a->dma_dev,a->shared_dma,sizeof(*a->shared),DMA_BIDIRECTIONAL);
}

void vmxnet3_set_interrupt_control(vmxnet3_adapter*a,bool disable){
	size_t offset=offsetof(vmxnet3_driver_shared,device_read.intr.intr_ctrl);
	uint32_t*control=&a->shared->device_read.intr.intr_ctrl;
	dma_sync_single_for_cpu(a->dma_dev,a->shared_dma+offset,sizeof(*control),DMA_BIDIRECTIONAL);
	*control=vmxnet3_le32(disable?VMXNET3_IC_DISABLE_ALL:0);
	dma_sync_single_for_device(a->dma_dev,a->shared_dma+offset,sizeof(*control),DMA_BIDIRECTIONAL);
}

void vmxnet3_write_mac(vmxnet3_adapter*a,const uint8_t mac[6]){
	uint32_t low=(uint32_t)mac[0]|((uint32_t)mac[1]<<8)|
		((uint32_t)mac[2]<<16)|((uint32_t)mac[3]<<24);
	uint32_t high=(uint32_t)mac[4]|((uint32_t)mac[5]<<8);
	uintn_t flags=spinlock_lock_irqsave(&a->command_lock);
	vmxnet3_write1(a,VMXNET3_REG_MACL,low);
	vmxnet3_write1(a,VMXNET3_REG_MACH,high);
	spinlock_unlock_irqrestore(&a->command_lock,flags);
}

int vmxnet3_read_perm_mac(vmxnet3_adapter*a,uint8_t mac[6]){
	uint32_t low=vmxnet3_command(a,VMXNET3_CMD_GET_PERM_MAC_LO);
	uint32_t high=vmxnet3_command(a,VMXNET3_CMD_GET_PERM_MAC_HI);
	mac[0]=(uint8_t)low;
	mac[1]=(uint8_t)(low>>8);
	mac[2]=(uint8_t)(low>>16);
	mac[3]=(uint8_t)(low>>24);
	mac[4]=(uint8_t)high;
	mac[5]=(uint8_t)(high>>8);
	return ethernet_address_valid(mac)?0:EADDRNOTAVAIL;
}

void vmxnet3_update_rx_filter(vmxnet3_adapter*a,uint32_t flags){
	size_t offset=offsetof(vmxnet3_driver_shared,device_read.rx_filter.rx_mode);
	uint32_t*mode=&a->shared->device_read.rx_filter.rx_mode;
	dma_sync_single_for_cpu(a->dma_dev,a->shared_dma+offset,sizeof(*mode),DMA_BIDIRECTIONAL);
	*mode=vmxnet3_le32(vmxnet3_rx_mode(flags));
	dma_sync_single_for_device(a->dma_dev,a->shared_dma+offset,sizeof(*mode),DMA_BIDIRECTIONAL);
	(void)vmxnet3_command(a,VMXNET3_CMD_UPDATE_RX_MODE);
}

void vmxnet3_update_link(vmxnet3_adapter*a){
	uint32_t value=vmxnet3_command(a,VMXNET3_CMD_GET_LINK);
	bool link=!!(value&1U);
	unsigned speed=value>>16;
	if(link!=a->link_up){
		a->link_up=link;
		if(link)log_debug("%s: link up, %u Mbps",a->netdev->name,speed);
		else log_debug("%s: link down",a->netdev->name);
	}
	(void)netdev_set_carrier(a->netdev,link);
}

void vmxnet3_tx_reclaim_locked(vmxnet3_adapter*a){
	bool freed=false;
	while(a->tx_used){
		vmxnet3_tx_comp_desc*comp=&a->tx_comp_ring[a->tx_comp_next];
		uint32_t flags,index;
		dma_sync_single_for_cpu(
			a->dma_dev,a->tx_comp_ring_dma+a->tx_comp_next*sizeof(*comp),
			sizeof(*comp),DMA_BIDIRECTIONAL
		);
		flags=vmxnet3_le32(comp->flags);
		if(!!(flags&VMXNET3_TCD_GEN)!=!!a->tx_comp_gen)break;
		index=vmxnet3_le32(comp->index)&VMXNET3_TCD_INDEX_MASK;
		if(index!=a->tx_clean||index>=VMXNET3_RING_SIZE){
			vmxnet3_stat_error(a,false);
			if(index<VMXNET3_RING_SIZE)a->tx_clean=(index+1)%VMXNET3_RING_SIZE;
			else a->tx_clean=(a->tx_clean+1)%VMXNET3_RING_SIZE;
		}else a->tx_clean=(a->tx_clean+1)%VMXNET3_RING_SIZE;
		a->tx_used--;
		freed=true;
		a->tx_comp_next++;
		if(a->tx_comp_next==VMXNET3_RING_SIZE){
			a->tx_comp_next=0;
			a->tx_comp_gen^=1U;
		}
	}
	if(freed)(void)netdev_tx_wake(a->netdev);
}
