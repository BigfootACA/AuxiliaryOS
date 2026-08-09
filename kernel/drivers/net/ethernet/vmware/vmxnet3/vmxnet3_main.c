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
#include<kernel/dma.h>
#include<kernel/ethernet.h>
#include<kernel/irq.h>
#include<kernel/log.h>
#include<kernel/mmio.h>
#include<kernel/netdevice.h>
#include<kernel/pci.h>
#include<platform.h>
#include"vmxnet3.h"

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

static void vmxnet3_write0(vmxnet3_adapter*a,unsigned reg,uint32_t value){
	mmio_write32(a->bar0+reg,value);
}

static uint32_t vmxnet3_read1(vmxnet3_adapter*a,unsigned reg){
	return mmio_read32(a->bar1+reg);
}

static void vmxnet3_write1(vmxnet3_adapter*a,unsigned reg,uint32_t value){
	mmio_write32(a->bar1+reg,value);
}

static uint32_t vmxnet3_command(vmxnet3_adapter*a,uint32_t command){
	uint32_t value;
	uintn_t flags=spinlock_lock_irqsave(&a->command_lock);
	vmxnet3_write1(a,VMXNET3_REG_CMD,command);
	value=vmxnet3_read1(a,VMXNET3_REG_CMD);
	spinlock_unlock_irqrestore(&a->command_lock,flags);
	return value;
}

static void vmxnet3_set_shared_address(vmxnet3_adapter*a,dma_addr_t address){
	uintn_t flags=spinlock_lock_irqsave(&a->command_lock);
	vmxnet3_write1(a,VMXNET3_REG_DSAL,(uint32_t)address);
	vmxnet3_write1(a,VMXNET3_REG_DSAH,(uint32_t)(address>>32));
	spinlock_unlock_irqrestore(&a->command_lock,flags);
}

static void vmxnet3_mask_interrupt(vmxnet3_adapter*a){
	vmxnet3_write0(a,VMXNET3_REG_IMR,1);
	(void)vmxnet3_read0(a,VMXNET3_REG_IMR);
}

static void vmxnet3_unmask_interrupt(vmxnet3_adapter*a){
	vmxnet3_write0(a,VMXNET3_REG_IMR,0);
	(void)vmxnet3_read0(a,VMXNET3_REG_IMR);
}

static void vmxnet3_stat_error(vmxnet3_adapter*a,bool receive){
	spinlock_lock(&a->netdev->lock);
	if(receive)a->netdev->stats.rx_errors++;
	else a->netdev->stats.tx_errors++;
	spinlock_unlock(&a->netdev->lock);
}

static void vmxnet3_free_dma(vmxnet3_adapter*a){
	if(a->rx_buffers[1])dma_free_coherent(a->dma_dev,VMXNET3_BUFFER_BYTES,
		a->rx_buffers[1],a->rx_buffers_dma[1]);
	if(a->rx_buffers[0])dma_free_coherent(a->dma_dev,VMXNET3_BUFFER_BYTES,
		a->rx_buffers[0],a->rx_buffers_dma[0]);
	if(a->tx_buffers)dma_free_coherent(a->dma_dev,VMXNET3_BUFFER_BYTES,
		a->tx_buffers,a->tx_buffers_dma);
	if(a->tx_data_ring)dma_free_coherent(a->dma_dev,
		VMXNET3_TX_DATA_RING_BYTES,a->tx_data_ring,a->tx_data_ring_dma);
	if(a->rx_comp_ring)dma_free_coherent(a->dma_dev,
		VMXNET3_RX_COMP_RING_BYTES,a->rx_comp_ring,a->rx_comp_ring_dma);
	if(a->rx_ring[1])dma_free_coherent(a->dma_dev,VMXNET3_RX_RING_BYTES,
		a->rx_ring[1],a->rx_ring_dma[1]);
	if(a->rx_ring[0])dma_free_coherent(a->dma_dev,VMXNET3_RX_RING_BYTES,
		a->rx_ring[0],a->rx_ring_dma[0]);
	if(a->tx_comp_ring)dma_free_coherent(a->dma_dev,
		VMXNET3_TX_COMP_RING_BYTES,a->tx_comp_ring,a->tx_comp_ring_dma);
	if(a->tx_ring)dma_free_coherent(a->dma_dev,VMXNET3_TX_RING_BYTES,
		a->tx_ring,a->tx_ring_dma);
	if(a->queues)dma_free_coherent(a->dma_dev,sizeof(*a->queues),
		a->queues,a->queues_dma);
	if(a->shared)dma_free_coherent(a->dma_dev,sizeof(*a->shared),
		a->shared,a->shared_dma);
	a->shared=NULL,a->queues=NULL;
	a->tx_ring=NULL,a->tx_comp_ring=NULL,a->tx_data_ring=NULL;
	a->rx_ring[0]=a->rx_ring[1]=NULL,a->rx_comp_ring=NULL;
	a->tx_buffers=NULL,a->rx_buffers[0]=a->rx_buffers[1]=NULL;
}

static int vmxnet3_alloc_dma(vmxnet3_adapter*a){
	a->shared=dma_alloc_coherent(a->dma_dev,sizeof(*a->shared),&a->shared_dma);
	a->queues=dma_alloc_coherent(a->dma_dev,sizeof(*a->queues),&a->queues_dma);
	a->tx_ring=dma_alloc_coherent(a->dma_dev,VMXNET3_TX_RING_BYTES,
		&a->tx_ring_dma);
	a->tx_comp_ring=dma_alloc_coherent(a->dma_dev,VMXNET3_TX_COMP_RING_BYTES,
		&a->tx_comp_ring_dma);
	a->rx_ring[0]=dma_alloc_coherent(a->dma_dev,VMXNET3_RX_RING_BYTES,
		&a->rx_ring_dma[0]);
	a->rx_ring[1]=dma_alloc_coherent(a->dma_dev,VMXNET3_RX_RING_BYTES,
		&a->rx_ring_dma[1]);
	a->rx_comp_ring=dma_alloc_coherent(a->dma_dev,VMXNET3_RX_COMP_RING_BYTES,
		&a->rx_comp_ring_dma);
	a->tx_data_ring=dma_alloc_coherent(a->dma_dev,VMXNET3_TX_DATA_RING_BYTES,
		&a->tx_data_ring_dma);
	a->tx_buffers=dma_alloc_coherent(a->dma_dev,VMXNET3_BUFFER_BYTES,
		&a->tx_buffers_dma);
	a->rx_buffers[0]=dma_alloc_coherent(a->dma_dev,VMXNET3_BUFFER_BYTES,
		&a->rx_buffers_dma[0]);
	a->rx_buffers[1]=dma_alloc_coherent(a->dma_dev,VMXNET3_BUFFER_BYTES,
		&a->rx_buffers_dma[1]);
	if(!a->shared||!a->queues||!a->tx_ring||!a->tx_comp_ring||
	   !a->rx_ring[0]||!a->rx_ring[1]||!a->rx_comp_ring||
	   !a->tx_data_ring||!a->tx_buffers||!a->rx_buffers[0]||
	   !a->rx_buffers[1]){
		vmxnet3_free_dma(a);
		RET(ENOMEM);
	}
	if((a->queues_dma&127U)||(a->tx_ring_dma&511U)||
	   (a->tx_comp_ring_dma&511U)||(a->rx_ring_dma[0]&511U)||
	   (a->rx_ring_dma[1]&511U)||(a->rx_comp_ring_dma&511U)){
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

static void vmxnet3_init_dma(vmxnet3_adapter*a){
	vmxnet3_misc_conf*misc;
	vmxnet3_tx_queue_conf*tx;
	vmxnet3_rx_queue_conf*rx;
	uint32_t gos=(sizeof(void*)==4?VMXNET3_GOS_BITS_32:VMXNET3_GOS_BITS_64)|
		(VMXNET3_GOS_TYPE_LINUX<<2);
	dma_sync_single_for_cpu(a->dma_dev,a->shared_dma,sizeof(*a->shared),
		DMA_BIDIRECTIONAL);
	dma_sync_single_for_cpu(a->dma_dev,a->queues_dma,sizeof(*a->queues),
		DMA_BIDIRECTIONAL);
	dma_sync_single_for_cpu(a->dma_dev,a->tx_ring_dma,VMXNET3_TX_RING_BYTES,
		DMA_BIDIRECTIONAL);
	dma_sync_single_for_cpu(a->dma_dev,a->tx_comp_ring_dma,
		VMXNET3_TX_COMP_RING_BYTES,DMA_BIDIRECTIONAL);
	dma_sync_single_for_cpu(a->dma_dev,a->rx_ring_dma[0],VMXNET3_RX_RING_BYTES,
		DMA_BIDIRECTIONAL);
	dma_sync_single_for_cpu(a->dma_dev,a->rx_ring_dma[1],VMXNET3_RX_RING_BYTES,
		DMA_BIDIRECTIONAL);
	dma_sync_single_for_cpu(a->dma_dev,a->rx_comp_ring_dma,
		VMXNET3_RX_COMP_RING_BYTES,DMA_BIDIRECTIONAL);
	memzero(a->shared,sizeof(*a->shared));
	memzero(a->queues,sizeof(*a->queues));
	memzero(a->tx_ring,VMXNET3_TX_RING_BYTES);
	memzero(a->tx_comp_ring,VMXNET3_TX_COMP_RING_BYTES);
	memzero(a->rx_ring[0],VMXNET3_RX_RING_BYTES);
	memzero(a->rx_ring[1],VMXNET3_RX_RING_BYTES);
	memzero(a->rx_comp_ring,VMXNET3_RX_COMP_RING_BYTES);

	a->tx_prod=a->tx_clean=a->tx_used=a->tx_comp_next=0;
	a->tx_gen=a->tx_comp_gen=VMXNET3_INIT_GEN;
	a->rx_comp_next=0,a->rx_comp_gen=VMXNET3_INIT_GEN;
	a->rx_frame_length=0,a->rx_assembling=false,a->rx_bad=false;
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
	misc->num_tx_queues=1,misc->num_rx_queues=1;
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

	dma_sync_single_for_device(a->dma_dev,a->tx_buffers_dma,
		VMXNET3_BUFFER_BYTES,DMA_TO_DEVICE);
	dma_sync_single_for_device(a->dma_dev,a->rx_buffers_dma[0],
		VMXNET3_BUFFER_BYTES,DMA_FROM_DEVICE);
	dma_sync_single_for_device(a->dma_dev,a->rx_buffers_dma[1],
		VMXNET3_BUFFER_BYTES,DMA_FROM_DEVICE);
	dma_sync_single_for_device(a->dma_dev,a->tx_data_ring_dma,
		VMXNET3_TX_DATA_RING_BYTES,DMA_TO_DEVICE);
	dma_sync_single_for_device(a->dma_dev,a->tx_ring_dma,VMXNET3_TX_RING_BYTES,
		DMA_BIDIRECTIONAL);
	dma_sync_single_for_device(a->dma_dev,a->tx_comp_ring_dma,
		VMXNET3_TX_COMP_RING_BYTES,DMA_BIDIRECTIONAL);
	dma_sync_single_for_device(a->dma_dev,a->rx_ring_dma[0],VMXNET3_RX_RING_BYTES,
		DMA_BIDIRECTIONAL);
	dma_sync_single_for_device(a->dma_dev,a->rx_ring_dma[1],VMXNET3_RX_RING_BYTES,
		DMA_BIDIRECTIONAL);
	dma_sync_single_for_device(a->dma_dev,a->rx_comp_ring_dma,
		VMXNET3_RX_COMP_RING_BYTES,DMA_BIDIRECTIONAL);
	dma_sync_single_for_device(a->dma_dev,a->queues_dma,sizeof(*a->queues),
		DMA_BIDIRECTIONAL);
	dma_sync_single_for_device(a->dma_dev,a->shared_dma,sizeof(*a->shared),
		DMA_BIDIRECTIONAL);
}

static void vmxnet3_set_interrupt_control(vmxnet3_adapter*a,bool disable){
	size_t offset=offsetof(vmxnet3_driver_shared,device_read.intr.intr_ctrl);
	uint32_t*control=&a->shared->device_read.intr.intr_ctrl;
	dma_sync_single_for_cpu(a->dma_dev,a->shared_dma+offset,sizeof(*control),
		DMA_BIDIRECTIONAL);
	*control=vmxnet3_le32(disable?VMXNET3_IC_DISABLE_ALL:0);
	dma_sync_single_for_device(a->dma_dev,a->shared_dma+offset,sizeof(*control),
		DMA_BIDIRECTIONAL);
}

static void vmxnet3_write_mac(vmxnet3_adapter*a,const uint8_t mac[6]){
	uint32_t low=(uint32_t)mac[0]|((uint32_t)mac[1]<<8)|
		((uint32_t)mac[2]<<16)|((uint32_t)mac[3]<<24);
	uint32_t high=(uint32_t)mac[4]|((uint32_t)mac[5]<<8);
	uintn_t flags=spinlock_lock_irqsave(&a->command_lock);
	vmxnet3_write1(a,VMXNET3_REG_MACL,low);
	vmxnet3_write1(a,VMXNET3_REG_MACH,high);
	spinlock_unlock_irqrestore(&a->command_lock,flags);
}

static int vmxnet3_read_perm_mac(vmxnet3_adapter*a,uint8_t mac[6]){
	uint32_t low=vmxnet3_command(a,VMXNET3_CMD_GET_PERM_MAC_LO);
	uint32_t high=vmxnet3_command(a,VMXNET3_CMD_GET_PERM_MAC_HI);
	mac[0]=(uint8_t)low,mac[1]=(uint8_t)(low>>8);
	mac[2]=(uint8_t)(low>>16),mac[3]=(uint8_t)(low>>24);
	mac[4]=(uint8_t)high,mac[5]=(uint8_t)(high>>8);
	return ethernet_address_valid(mac)?0:EADDRNOTAVAIL;
}

static void vmxnet3_update_rx_filter(vmxnet3_adapter*a,uint32_t flags){
	size_t offset=offsetof(vmxnet3_driver_shared,device_read.rx_filter.rx_mode);
	uint32_t*mode=&a->shared->device_read.rx_filter.rx_mode;
	dma_sync_single_for_cpu(a->dma_dev,a->shared_dma+offset,sizeof(*mode),
		DMA_BIDIRECTIONAL);
	*mode=vmxnet3_le32(vmxnet3_rx_mode(flags));
	dma_sync_single_for_device(a->dma_dev,a->shared_dma+offset,sizeof(*mode),
		DMA_BIDIRECTIONAL);
	(void)vmxnet3_command(a,VMXNET3_CMD_UPDATE_RX_MODE);
}

static void vmxnet3_update_link(vmxnet3_adapter*a){
	uint32_t value=vmxnet3_command(a,VMXNET3_CMD_GET_LINK);
	bool link=!!(value&1U);
	unsigned speed=value>>16;
	if(link!=a->link_up){
		a->link_up=link;
		if(link)log_info("%s: link up, %u Mbps",a->netdev->name,speed);
		else log_info("%s: link down",a->netdev->name);
	}
	(void)netdev_set_carrier(a->netdev,link);
}

static void vmxnet3_tx_reclaim_locked(vmxnet3_adapter*a){
	while(a->tx_used){
		vmxnet3_tx_comp_desc*comp=&a->tx_comp_ring[a->tx_comp_next];
		uint32_t flags,index;
		dma_sync_single_for_cpu(a->dma_dev,a->tx_comp_ring_dma+
			a->tx_comp_next*sizeof(*comp),sizeof(*comp),DMA_BIDIRECTIONAL);
		flags=vmxnet3_le32(comp->flags);
		if(!!(flags&VMXNET3_TCD_GEN)!=!!a->tx_comp_gen)break;
		index=vmxnet3_le32(comp->index)&VMXNET3_TCD_INDEX_MASK;
		if(index!=a->tx_clean||index>=VMXNET3_RING_SIZE){
			vmxnet3_stat_error(a,false);
			if(index<VMXNET3_RING_SIZE)a->tx_clean=(index+1)%VMXNET3_RING_SIZE;
			else a->tx_clean=(a->tx_clean+1)%VMXNET3_RING_SIZE;
		}else a->tx_clean=(a->tx_clean+1)%VMXNET3_RING_SIZE;
		a->tx_used--;
		a->tx_comp_next++;
		if(a->tx_comp_next==VMXNET3_RING_SIZE){
			a->tx_comp_next=0,a->tx_comp_gen^=1U;
		}
	}
}

static void vmxnet3_publish_rx_locked(vmxnet3_adapter*a,unsigned ring){
	unsigned index=a->rx_prod[ring];
	vmxnet3_rx_desc*desc=&a->rx_ring[ring][index];
	uint32_t value=VMXNET3_BUFFER_SIZE|
		(ring?VMXNET3_RXD_BTYPE_BODY:0)|
		(a->rx_gen[ring]?VMXNET3_RXD_GEN:0);
	dma_sync_single_for_cpu(a->dma_dev,a->rx_ring_dma[ring]+index*sizeof(*desc),
		sizeof(*desc),DMA_BIDIRECTIONAL);
	desc->flags=vmxnet3_le32(value);
	desc->reserved=0;
	dma_sync_single_for_device(a->dma_dev,a->rx_ring_dma[ring]+index*sizeof(*desc),
		sizeof(*desc),DMA_BIDIRECTIONAL);
	a->rx_prod[ring]++;
	if(a->rx_prod[ring]==VMXNET3_RING_SIZE){
		a->rx_prod[ring]=0,a->rx_gen[ring]^=1U;
	}
	mem_barrier();
	vmxnet3_write0(a,ring?VMXNET3_REG_RXPROD2:VMXNET3_REG_RXPROD,
		a->rx_prod[ring]);
}

static void vmxnet3_rx_process(vmxnet3_adapter*a){
	for(unsigned budget=0;budget<VMXNET3_RX_COMP_RING_SIZE;budget++){
		vmxnet3_rx_comp_desc*comp;
		uint32_t index_word,length_word,flags_word;
		unsigned descriptor,ring;
		size_t length,delivery_length=0;
		bool delivery=false,error=false,eop,sop,valid;
		uintn_t irq_flags=spinlock_lock_irqsave(&a->ring_lock);
		if(!__atomic_load_n(&a->running,__ATOMIC_ACQUIRE)){
			spinlock_unlock_irqrestore(&a->ring_lock,irq_flags);
			break;
		}
		comp=&a->rx_comp_ring[a->rx_comp_next];
		dma_sync_single_for_cpu(a->dma_dev,a->rx_comp_ring_dma+
			a->rx_comp_next*sizeof(*comp),sizeof(*comp),DMA_BIDIRECTIONAL);
		flags_word=vmxnet3_le32(comp->flags);
		if(!!(flags_word&VMXNET3_RCD_GEN)!=!!a->rx_comp_gen){
			spinlock_unlock_irqrestore(&a->ring_lock,irq_flags);
			break;
		}
		index_word=vmxnet3_le32(comp->index);
		length_word=vmxnet3_le32(comp->length);
		descriptor=index_word&VMXNET3_RCD_INDEX_MASK;
		ring=(index_word>>VMXNET3_RCD_RQID_SHIFT)&VMXNET3_RCD_RQID_MASK;
		sop=!!(index_word&VMXNET3_RCD_SOP);
		eop=!!(index_word&VMXNET3_RCD_EOP);
		length=length_word&VMXNET3_RCD_LEN_MASK;
		valid=ring<2&&descriptor<VMXNET3_RING_SIZE&&length&&
			length<=VMXNET3_BUFFER_SIZE;
		a->rx_comp_next++;
		if(a->rx_comp_next==VMXNET3_RX_COMP_RING_SIZE){
			a->rx_comp_next=0,a->rx_comp_gen^=1U;
		}
		if(sop){
			if(a->rx_assembling)error=true;
			a->rx_assembling=true,a->rx_bad=false,a->rx_frame_length=0;
			if(ring!=0)a->rx_bad=true;
		}else if(!a->rx_assembling){
			a->rx_assembling=true,a->rx_bad=true,a->rx_frame_length=0;
		}
		if(!valid)a->rx_bad=true;
		if(valid){
			uint8_t*buffer=a->rx_buffers[ring]+descriptor*VMXNET3_BUFFER_SIZE;
			dma_addr_t buffer_dma=a->rx_buffers_dma[ring]+
				descriptor*VMXNET3_BUFFER_SIZE;
			dma_sync_single_for_cpu(a->dma_dev,buffer_dma,
				VMXNET3_BUFFER_SIZE,DMA_FROM_DEVICE);
			if(a->rx_frame_length+length>sizeof(a->rx_frame))a->rx_bad=true;
			else if(!a->rx_bad){
				memcpy(a->rx_frame+a->rx_frame_length,buffer,length);
				a->rx_frame_length+=length;
			}
			dma_sync_single_for_device(a->dma_dev,buffer_dma,
				VMXNET3_BUFFER_SIZE,DMA_FROM_DEVICE);
			vmxnet3_publish_rx_locked(a,ring);
		}
		if(eop){
			if(length_word&VMXNET3_RCD_ERR)a->rx_bad=true;
			if(!a->rx_assembling||a->rx_bad||
			   a->rx_frame_length<ETH_HLEN||
			   a->rx_frame_length>a->netdev->mtu+ETH_HLEN)error=true;
			else delivery=true,delivery_length=a->rx_frame_length;
			a->rx_assembling=false,a->rx_bad=false,a->rx_frame_length=0;
		}
		spinlock_unlock_irqrestore(&a->ring_lock,irq_flags);
		if(error)vmxnet3_stat_error(a,true);
		if(delivery)(void)ethernet_receive(a->netdev,a->rx_frame,delivery_length);
	}
}

static void vmxnet3_process_events(vmxnet3_adapter*a){
	size_t offset=offsetof(vmxnet3_driver_shared,event_cause);
	uint32_t events;
	dma_sync_single_for_cpu(a->dma_dev,a->shared_dma+offset,sizeof(uint32_t),
		DMA_BIDIRECTIONAL);
	events=vmxnet3_le32(a->shared->event_cause);
	if(!events)return;
	vmxnet3_write1(a,VMXNET3_REG_ECR,events);
	if(events&VMXNET3_ECR_LINK)vmxnet3_update_link(a);
	if(events&(VMXNET3_ECR_RQERR|VMXNET3_ECR_TQERR)){
		(void)vmxnet3_command(a,VMXNET3_CMD_GET_QUEUE_STATUS);
		dma_sync_single_for_cpu(a->dma_dev,a->queues_dma,sizeof(*a->queues),
			DMA_BIDIRECTIONAL);
		if(events&VMXNET3_ECR_RQERR){
			vmxnet3_stat_error(a,true);
			log_warn("%s: receive queue error 0x%08x",a->netdev->name,
				vmxnet3_le32(a->queues->rx.status.error));
		}
		if(events&VMXNET3_ECR_TQERR){
			vmxnet3_stat_error(a,false);
			log_warn("%s: transmit queue error 0x%08x",a->netdev->name,
				vmxnet3_le32(a->queues->tx.status.error));
		}
	}
	if(events&(VMXNET3_ECR_DIC|VMXNET3_ECR_DEBUG))
		log_warn("%s: device event 0x%08x",a->netdev->name,events);
}

static int vmxnet3_worker(void*arg){
	vmxnet3_adapter*a=arg;
	for(;;){
		uintn_t flags=spinlock_lock_irqsave(&a->ring_lock);
		while(!a->worker_stopping&&!a->work_pending){
			int r=wait_queue_wait_guarded_irqsave(
				&a->worker_wait,&a->ring_lock,&flags
			);
			if(r){
				spinlock_unlock_irqrestore(&a->ring_lock,flags);
				return r;
			}
		}
		if(a->worker_stopping){
			spinlock_unlock_irqrestore(&a->ring_lock,flags);
			break;
		}
		a->work_pending=false;
		if(__atomic_load_n(&a->running,__ATOMIC_ACQUIRE))
			vmxnet3_tx_reclaim_locked(a);
		spinlock_unlock_irqrestore(&a->ring_lock,flags);

		if(__atomic_load_n(&a->running,__ATOMIC_ACQUIRE))
			vmxnet3_rx_process(a);
		if(__atomic_load_n(&a->running,__ATOMIC_ACQUIRE))
			vmxnet3_process_events(a);

		flags=spinlock_lock_irqsave(&a->ring_lock);
		if(__atomic_load_n(&a->running,__ATOMIC_ACQUIRE)&&
		   !__atomic_load_n(&a->removing,__ATOMIC_ACQUIRE))
			vmxnet3_unmask_interrupt(a);
		spinlock_unlock_irqrestore(&a->ring_lock,flags);
	}
	return 0;
}

static bool vmxnet3_interrupt(unsigned irq,void*arg){
	vmxnet3_adapter*a=arg;
	bool legacy,handled=true;
	(void)irq;
	if(unlikely(!a))return false;
	__atomic_add_fetch(&a->irq_active,1,__ATOMIC_ACQUIRE);
	legacy=a->pdev->irq_mode==PCI_IRQ_LEGACY;
	if(legacy&&!vmxnet3_read1(a,VMXNET3_REG_ICR)){
		__atomic_sub_fetch(&a->irq_active,1,__ATOMIC_RELEASE);
		return false;
	}
	if(!__atomic_load_n(&a->running,__ATOMIC_ACQUIRE)||
	   __atomic_load_n(&a->removing,__ATOMIC_ACQUIRE))goto done;
	vmxnet3_mask_interrupt(a);
	{
		uintn_t flags=spinlock_lock_irqsave(&a->ring_lock);
		if(__atomic_load_n(&a->running,__ATOMIC_ACQUIRE)&&
		   !__atomic_load_n(&a->removing,__ATOMIC_ACQUIRE)){
			a->work_pending=true;
			wait_queue_wake_all(&a->worker_wait);
		}
		spinlock_unlock_irqrestore(&a->ring_lock,flags);
	}
done:
	__atomic_sub_fetch(&a->irq_active,1,__ATOMIC_RELEASE);
	return handled;
}

static int vmxnet3_open(net_device*dev){
	vmxnet3_adapter*a=dev?*(vmxnet3_adapter**)netdev_priv(dev):NULL;
	uint32_t activation;
	int r;
	if(unlikely(!a||a->removing))RET(ENODEV);
	if(__atomic_load_n(&a->running,__ATOMIC_ACQUIRE))return 0;
	if((r=vmxnet3_alloc_dma(a))!=0)return r;
	vmxnet3_init_dma(a);
	vmxnet3_mask_interrupt(a);
	if((r=irq_register(a->irq,vmxnet3_interrupt,a,"vmxnet3"))!=0)
		goto free_dma;
	a->irq_registered=true;
	vmxnet3_set_shared_address(a,a->shared_dma);
	activation=vmxnet3_command(a,VMXNET3_CMD_ACTIVATE_DEV);
	if(activation){r=EIO;goto deactivate;}
	vmxnet3_write_mac(a,dev->dev_addr);
	vmxnet3_update_rx_filter(a,dev->flags);
	(void)vmxnet3_command(a,VMXNET3_CMD_UPDATE_VLAN_FILTERS);
	a->work_pending=false,a->worker_stopping=false;
	if(unlikely(!(a->worker=task_create_kernel_ex(
		"vmxnet3-rx",vmxnet3_worker,a,TASK_PRIORITY_DEFAULT,false
	)))){r=errno?:ENOMEM;goto deactivate;}
	if((r=task_start(a->worker))!=0){
		task_free(a->worker),a->worker=NULL;
		goto deactivate;
	}
	mem_barrier();
	vmxnet3_write0(a,VMXNET3_REG_RXPROD,a->rx_prod[0]);
	vmxnet3_write0(a,VMXNET3_REG_RXPROD2,a->rx_prod[1]);
	__atomic_store_n(&a->running,true,__ATOMIC_RELEASE);
	irq_enable(a->irq);
	vmxnet3_set_interrupt_control(a,false);
	vmxnet3_unmask_interrupt(a);
	vmxnet3_update_link(a);
	return 0;
	deactivate:
	vmxnet3_mask_interrupt(a);
	if(a->worker){
		uintn_t flags=spinlock_lock_irqsave(&a->ring_lock);
		a->worker_stopping=true;
		wait_queue_wake_all(&a->worker_wait);
		spinlock_unlock_irqrestore(&a->ring_lock,flags);
		(void)task_join(a->worker,NULL);
		a->worker=NULL;
	}
	(void)vmxnet3_command(a,VMXNET3_CMD_QUIESCE_DEV);
	vmxnet3_set_shared_address(a,0);
	(void)irq_unregister_handler(a->irq,vmxnet3_interrupt,a);
	a->irq_registered=false;
	while(__atomic_load_n(&a->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	free_dma:
	vmxnet3_free_dma(a);
	return r;
}

static int vmxnet3_stop(net_device*dev){
	vmxnet3_adapter*a=dev?*(vmxnet3_adapter**)netdev_priv(dev):NULL;
	uintn_t flags;
	if(!a||!__atomic_load_n(&a->running,__ATOMIC_ACQUIRE))return 0;
	flags=spinlock_lock_irqsave(&a->ring_lock);
	vmxnet3_mask_interrupt(a);
	vmxnet3_set_interrupt_control(a,true);
	__atomic_store_n(&a->running,false,__ATOMIC_RELEASE);
	a->worker_stopping=true,a->work_pending=false;
	wait_queue_wake_all(&a->worker_wait);
	spinlock_unlock_irqrestore(&a->ring_lock,flags);
	if(a->irq_registered){
		(void)irq_unregister_handler(a->irq,vmxnet3_interrupt,a);
		a->irq_registered=false;
	}
	while(__atomic_load_n(&a->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	if(a->worker)(void)task_join(a->worker,NULL);
	a->worker=NULL;
	(void)vmxnet3_command(a,VMXNET3_CMD_QUIESCE_DEV);
	vmxnet3_set_shared_address(a,0);
	mem_barrier();
	vmxnet3_free_dma(a);
	a->link_up=false;
	(void)netdev_set_carrier(dev,false);
	return 0;
}

static int vmxnet3_start_xmit(net_device*dev,const void*packet,size_t length){
	vmxnet3_adapter*a=dev?*(vmxnet3_adapter**)netdev_priv(dev):NULL;
	vmxnet3_tx_desc*desc;
	uint8_t*buffer;
	dma_addr_t buffer_dma;
	unsigned index;
	uint32_t flags;
	uintn_t irq_flags;
	if(unlikely(!a||!packet||length<ETH_HLEN||
	   length>dev->mtu+ETH_HLEN||length>VMXNET3_BUFFER_SIZE))RET(EINVAL);
	irq_flags=spinlock_lock_irqsave(&a->ring_lock);
	if(!__atomic_load_n(&a->running,__ATOMIC_ACQUIRE)){
		spinlock_unlock_irqrestore(&a->ring_lock,irq_flags);
		RET(ENETDOWN);
	}
	vmxnet3_tx_reclaim_locked(a);
	if(a->tx_used>=VMXNET3_RING_SIZE-1){
		spinlock_unlock_irqrestore(&a->ring_lock,irq_flags);
		RET(ENOSPC);
	}
	index=a->tx_prod,desc=&a->tx_ring[index];
	buffer=a->tx_buffers+index*VMXNET3_BUFFER_SIZE;
	buffer_dma=a->tx_buffers_dma+index*VMXNET3_BUFFER_SIZE;
	dma_sync_single_for_cpu(a->dma_dev,buffer_dma,VMXNET3_BUFFER_SIZE,
		DMA_TO_DEVICE);
	memcpy(buffer,packet,length);
	dma_sync_single_for_device(a->dma_dev,buffer_dma,length,DMA_TO_DEVICE);
	dma_sync_single_for_cpu(a->dma_dev,a->tx_ring_dma+index*sizeof(*desc),
		sizeof(*desc),DMA_BIDIRECTIONAL);
	flags=(uint32_t)length|(!a->tx_gen?VMXNET3_TXD_GEN:0);
	desc->addr=vmxnet3_le64(buffer_dma);
	desc->flags=vmxnet3_le32(flags);
	desc->control=vmxnet3_le32(VMXNET3_TXD_EOP|VMXNET3_TXD_CQ);
	dma_sync_single_for_device(a->dma_dev,a->tx_ring_dma+index*sizeof(*desc),
		sizeof(*desc),DMA_BIDIRECTIONAL);
	mem_barrier();
	desc->flags=vmxnet3_le32((uint32_t)length|
		(a->tx_gen?VMXNET3_TXD_GEN:0));
	dma_sync_single_for_device(a->dma_dev,a->tx_ring_dma+index*sizeof(*desc)+
		offsetof(vmxnet3_tx_desc,flags),sizeof(desc->flags),DMA_BIDIRECTIONAL);
	a->tx_prod++;
	if(a->tx_prod==VMXNET3_RING_SIZE)a->tx_prod=0,a->tx_gen^=1U;
	a->tx_used++;
	mem_barrier();
	vmxnet3_write0(a,VMXNET3_REG_TXPROD,a->tx_prod);
	spinlock_unlock_irqrestore(&a->ring_lock,irq_flags);
	return 0;
}

static int vmxnet3_set_mtu(net_device*dev,uint32_t mtu){
	vmxnet3_adapter*a=dev?*(vmxnet3_adapter**)netdev_priv(dev):NULL;
	if(unlikely(!a))RET(ENODEV);
	if(mtu<ETH_MIN_MTU||mtu>ETH_DATA_LEN)RET(EINVAL);
	return __atomic_load_n(&a->running,__ATOMIC_ACQUIRE)?EBUSY:0;
}

static int vmxnet3_set_mac(net_device*dev,const void*address,size_t length){
	vmxnet3_adapter*a=dev?*(vmxnet3_adapter**)netdev_priv(dev):NULL;
	if(unlikely(!a||!address||length!=ETH_ALEN||
	   !ethernet_address_valid(address)))RET(EADDRNOTAVAIL);
	if(__atomic_load_n(&a->running,__ATOMIC_ACQUIRE))
		vmxnet3_write_mac(a,address);
	return 0;
}

static int vmxnet3_set_rx_mode(net_device*dev,uint32_t flags){
	vmxnet3_adapter*a=dev?*(vmxnet3_adapter**)netdev_priv(dev):NULL;
	if(unlikely(!a))RET(ENODEV);
	if(__atomic_load_n(&a->running,__ATOMIC_ACQUIRE))
		vmxnet3_update_rx_filter(a,flags);
	return 0;
}

static const net_device_ops vmxnet3_netdev_ops={
	.open=vmxnet3_open,
	.stop=vmxnet3_stop,
	.start_xmit=vmxnet3_start_xmit,
	.set_mtu=vmxnet3_set_mtu,
	.set_mac_address=vmxnet3_set_mac,
	.set_rx_mode=vmxnet3_set_rx_mode,
};

static const char*vmxnet3_irq_mode(const pci_dev*pdev){
	if(pdev->irq_mode==PCI_IRQ_MSIX)return "MSI-X";
	if(pdev->irq_mode==PCI_IRQ_MSI)return "MSI";
	return "INTx";
}

int vmxnet3_probe(pci_dev*pdev,const struct pci_device_id*id){
	vmxnet3_adapter*a=NULL;
	net_device*netdev=NULL;
	uint8_t mac[ETH_ALEN];
	uint32_t versions;
	int count,r;
	if(unlikely(!pdev||!id||!irq_is_ready()))RET(EPROBE_DEFER);
	if(unlikely(id->vendor!=VMXNET3_VENDOR_ID||id->device!=VMXNET3_DEVICE_ID))
		RET(ENODEV);
	if(unlikely(!(a=zalloc(sizeof(*a)))))RET(ENOMEM);
	a->pdev=pdev,a->irq=-1;
	spinlock_init(&a->ring_lock);
	spinlock_init(&a->command_lock);
	a->worker_wait=(wait_queue)wait_queue_initiator("vmxnet3-worker");
	if((r=pci_enable_device(pdev))!=0)goto fail;
	pci_clear_master(pdev);
	if(!(pdev->resource[VMXNET3_BAR0].flags&PCI_RESOURCE_MEM)||
	   !(pdev->resource[VMXNET3_BAR1].flags&PCI_RESOURCE_MEM)||
	   pci_resource_len(pdev,VMXNET3_BAR0)<VMXNET3_BAR0_SIZE||
	   pci_resource_len(pdev,VMXNET3_BAR1)<VMXNET3_BAR1_SIZE||
	   !(a->bar0=pci_iomap(pdev,VMXNET3_BAR0))||
	   !(a->bar1=pci_iomap(pdev,VMXNET3_BAR1))){r=ENODEV;goto disable;}
	a->dma_dev=pdev->bus&&pdev->bus->domain&&pdev->bus->domain->host?
		pdev->bus->domain->host->dev:NULL;
	versions=vmxnet3_read1(a,VMXNET3_REG_VRRS);
	if(!(versions&VMXNET3_REVISION_1)){r=ENOTSUP;goto disable;}
	vmxnet3_write1(a,VMXNET3_REG_VRRS,VMXNET3_REVISION_1);
	a->revision=1;
	versions=vmxnet3_read1(a,VMXNET3_REG_UVRS);
	if(!(versions&VMXNET3_UPT_VERSION_1)){r=ENOTSUP;goto disable;}
	vmxnet3_write1(a,VMXNET3_REG_UVRS,VMXNET3_UPT_VERSION_1);
	if((r=vmxnet3_read_perm_mac(a,mac))!=0)goto disable;
	pci_set_master(pdev);
	count=pci_alloc_irq_vectors(pdev,1,1,
		PCI_IRQ_MSIX|PCI_IRQ_MSI|PCI_IRQ_LEGACY);
	if(count!=1){r=count?:ENOSPC;goto disable;}
	a->vectors_allocated=true;
	a->irq=pci_irq_vector(pdev,0);
	if(a->irq<0){r=ENXIO;goto vectors;}
	if(!(netdev=netdev_alloc(sizeof(vmxnet3_adapter*),"eth%d",
		&vmxnet3_netdev_ops))){r=ENOMEM;goto vectors;}
	*(vmxnet3_adapter**)netdev_priv(netdev)=a;
	netdev->parent=a->dma_dev;
	netdev->type=ARPHRD_ETHER;
	netdev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	netdev->mtu=ETH_DATA_LEN;
	netdev->tx_queue_len=VMXNET3_RING_SIZE-1;
	a->netdev=netdev;
	if((r=netdev_set_address(netdev,mac,sizeof(mac)))!=0||
	   (r=netdev_register(netdev))!=0)goto netdev_fail;
	pci_set_drvdata(pdev,a);
	(void)netdev_set_carrier(netdev,false);
	if((r=netdev_set_up(netdev,true))!=0)goto registered;
	log_info("%s: VMware vmxnet3 rev %u BAR0=%p BAR1=%p irq %d (%s), "
		"%02x:%02x:%02x:%02x:%02x:%02x",netdev->name,a->revision,
		a->bar0,a->bar1,a->irq,vmxnet3_irq_mode(pdev),mac[0],mac[1],
		mac[2],mac[3],mac[4],mac[5]);
	return 0;
	registered:
	pci_set_drvdata(pdev,NULL);
	(void)netdev_unregister(netdev);
	netdev_fail:
	a->netdev=NULL;
	netdev_put(netdev);
	vectors:
	pci_free_irq_vectors(pdev);
	a->vectors_allocated=false;
	disable:
	pci_clear_master(pdev);
	pci_disable_device(pdev);
	fail:
	free(a);
	return r;
}

void vmxnet3_remove(pci_dev*pdev){
	vmxnet3_adapter*a=pci_get_drvdata(pdev);
	if(!a)return;
	__atomic_store_n(&a->removing,true,__ATOMIC_RELEASE);
	if(a->netdev&&a->netdev->registered)(void)netdev_unregister(a->netdev);
	while(__atomic_load_n(&a->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	if(a->irq_registered){
		(void)irq_unregister_handler(a->irq,vmxnet3_interrupt,a);
		a->irq_registered=false;
	}
	if(a->worker){
		uintn_t flags=spinlock_lock_irqsave(&a->ring_lock);
		a->worker_stopping=true;
		wait_queue_wake_all(&a->worker_wait);
		spinlock_unlock_irqrestore(&a->ring_lock,flags);
		(void)task_join(a->worker,NULL);
		a->worker=NULL;
	}
	vmxnet3_free_dma(a);
	if(a->vectors_allocated)pci_free_irq_vectors(pdev);
	pci_clear_master(pdev);
	pci_disable_device(pdev);
	pci_set_drvdata(pdev,NULL);
	if(a->netdev)netdev_put(a->netdev);
	free(a);
}
