/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Realtek RTL-810x/811x/816x PCI Ethernet driver. */

#define TAG "r8169"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<net/if_arp.h>
#include<kernel/soc/dma.h>
#include<kernel/net/ethernet.h>
#include<kernel/core/irq.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/net/netdevice.h>
#include<kernel/pci/pci.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<platform.h>
#include"r8169.h"

static void r8169_stat_error(r8169_private*p,bool receive){
	if(receive)__atomic_add_fetch(&p->pending_rx_errors,1,__ATOMIC_RELAXED);
	else __atomic_add_fetch(&p->pending_tx_errors,1,__ATOMIC_RELAXED);
}

static void r8169_flush_stats(r8169_private*p){
	unsigned rx=__atomic_exchange_n(&p->pending_rx_errors,0,__ATOMIC_ACQ_REL);
	unsigned tx=__atomic_exchange_n(&p->pending_tx_errors,0,__ATOMIC_ACQ_REL);
	if(!rx&&!tx)return;
	spinlock_lock(&p->netdev->lock);
	p->netdev->stats.rx_errors+=rx;
	p->netdev->stats.tx_errors+=tx;
	spinlock_unlock(&p->netdev->lock);
}

static int r8169_reset(r8169_private*p){
	r8169_write8(p,R8169_CHIP_CMD,R8169_CMD_RESET);
	for(unsigned i=0;i<1000;i++){
		if(!(r8169_read8(p,R8169_CHIP_CMD)&R8169_CMD_RESET))return 0;
		usleep(10);
	}
	RET(ETIMEDOUT);
}

int r8169_quiesce_dma(r8169_private*p,bool*safe){
	uint16_t command;
	int reset_result,config_result;
	if(safe)*safe=false;
	r8169_write16(p,R8169_INTR_MASK,0);
	r8169_write8(p,R8169_CHIP_CMD,R8169_CMD_STOP_REQ);
	r8169_flush(p);
	reset_result=r8169_reset(p);
	/* Reset completion alone is not sufficient evidence that DMA stopped.
	 * Disable PCI bus mastering and verify the command register before any
	 * descriptor or packet memory is returned to the allocator. */
	pci_clear_master(p->pdev);
	config_result=pci_read_config_word(p->pdev,PCI_COMMAND,&command);
	if(config_result)return config_result;
	if(command&PCI_COMMAND_MASTER)return EBUSY;
	if(reset_result)return reset_result;
	if(safe)*safe=true;
	return 0;
}

void r8169_program_mac(r8169_private*p,const uint8_t*mac){
	uint32_t low=(uint32_t)mac[0]|((uint32_t)mac[1]<<8)|
		((uint32_t)mac[2]<<16)|((uint32_t)mac[3]<<24);
	uint16_t high=(uint16_t)mac[4]|((uint16_t)mac[5]<<8);
	r8169_write8(p,R8169_CFG9346,R8169_CFG_UNLOCK);
	r8169_write32(p,R8169_MAC4,high);
	r8169_flush(p);
	r8169_write32(p,R8169_MAC0,low);
	r8169_flush(p);
	r8169_write8(p,R8169_CFG9346,0);
}

void r8169_free_rings(r8169_private*p){
	size_t rx_desc_size=R8169_RX_RING_SIZE*sizeof(r8169_desc);
	size_t tx_desc_size=R8169_TX_RING_SIZE*sizeof(r8169_desc);
	size_t rx_buffer_size=R8169_RX_RING_SIZE*R8169_BUFFER_SIZE;
	size_t tx_buffer_size=R8169_TX_RING_SIZE*R8169_BUFFER_SIZE;
	if(p->tx_buffers)dma_free_coherent(
		p->dma_dev,tx_buffer_size,p->tx_buffers,p->tx_buffers_dma
	);
	if(p->rx_buffers)dma_free_coherent(
		p->dma_dev,rx_buffer_size,p->rx_buffers,p->rx_buffers_dma
	);
	if(p->tx_desc)dma_free_coherent(
		p->dma_dev,tx_desc_size,p->tx_desc,p->tx_desc_dma
	);
	if(p->rx_desc)dma_free_coherent(
		p->dma_dev,rx_desc_size,p->rx_desc,p->rx_desc_dma
	);
	p->rx_desc=p->tx_desc=NULL;
	p->rx_buffers=p->tx_buffers=NULL;
	p->rx_desc_dma=p->tx_desc_dma=p->rx_buffers_dma=p->tx_buffers_dma=0;
}

int r8169_alloc_rings(r8169_private*p){
	size_t rx_desc_size=R8169_RX_RING_SIZE*sizeof(r8169_desc);
	size_t tx_desc_size=R8169_TX_RING_SIZE*sizeof(r8169_desc);
	size_t rx_buffer_size=R8169_RX_RING_SIZE*R8169_BUFFER_SIZE;
	size_t tx_buffer_size=R8169_TX_RING_SIZE*R8169_BUFFER_SIZE;
	p->rx_desc=dma_alloc_coherent(p->dma_dev,rx_desc_size,&p->rx_desc_dma);
	p->tx_desc=dma_alloc_coherent(p->dma_dev,tx_desc_size,&p->tx_desc_dma);
	p->rx_buffers=dma_alloc_coherent(p->dma_dev,rx_buffer_size,&p->rx_buffers_dma);
	p->tx_buffers=dma_alloc_coherent(p->dma_dev,tx_buffer_size,&p->tx_buffers_dma);
	if(!p->rx_desc||!p->tx_desc||!p->rx_buffers||!p->tx_buffers){
		r8169_free_rings(p);
		RET(ENOMEM);
	}
	if((p->rx_desc_dma&0xff)||(p->tx_desc_dma&0xff)){
		r8169_free_rings(p);
		RET(EFAULT);
	}
	return 0;
}

void r8169_init_rings(r8169_private*p){
	size_t rx_desc_size=R8169_RX_RING_SIZE*sizeof(r8169_desc);
	size_t tx_desc_size=R8169_TX_RING_SIZE*sizeof(r8169_desc);
	size_t rx_buffer_size=R8169_RX_RING_SIZE*R8169_BUFFER_SIZE;
	size_t tx_buffer_size=R8169_TX_RING_SIZE*R8169_BUFFER_SIZE;
	memzero(p->rx_desc,rx_desc_size);
	memzero(p->tx_desc,tx_desc_size);
	memzero(p->rx_buffers,rx_buffer_size);
	memzero(p->tx_buffers,tx_buffer_size);
	for(unsigned i=0;i<R8169_RX_RING_SIZE;i++){
		p->rx_desc[i].address=p->rx_buffers_dma+i*R8169_BUFFER_SIZE;
		p->rx_desc[i].opts1=R8169_DESC_OWN|R8169_BUFFER_SIZE|
			(i==R8169_RX_RING_SIZE-1?R8169_DESC_RING_END:0);
	}
	for(unsigned i=0;i<R8169_TX_RING_SIZE;i++)
		p->tx_desc[i].address=p->tx_buffers_dma+i*R8169_BUFFER_SIZE;
	p->rx_next=p->tx_next=p->tx_clean=p->tx_used=0;
	dma_sync_single_for_device(
		p->dma_dev,p->rx_buffers_dma,rx_buffer_size,DMA_FROM_DEVICE
	);
	dma_sync_single_for_device(
		p->dma_dev,p->tx_buffers_dma,tx_buffer_size,DMA_TO_DEVICE
	);
	dma_sync_single_for_device(
		p->dma_dev,p->rx_desc_dma,rx_desc_size,DMA_BIDIRECTIONAL
	);
	dma_sync_single_for_device(
		p->dma_dev,p->tx_desc_dma,tx_desc_size,DMA_BIDIRECTIONAL
	);
}

uint32_t r8169_rx_mode(uint32_t flags){
	uint32_t mode=R8169_RX_FIFO_NONE|R8169_RX_DMA_BURST|
		R8169_RX_ACCEPT_PHYS|R8169_RX_ACCEPT_BCAST;
	if(flags&NETDEV_F_PROMISC)mode|=R8169_RX_ACCEPT_ALL|R8169_RX_ACCEPT_MCAST;
	else if(flags&(NETDEV_F_ALLMULTI|NETDEV_F_MULTICAST))
		mode|=R8169_RX_ACCEPT_MCAST;
	return mode;
}

int r8169_hw_start(r8169_private*p){
	uint16_t cplus;
	int r=r8169_reset(p);
	if(r)return r;
	r8169_program_mac(p,p->netdev->dev_addr);
	r8169_write16(p,R8169_INTR_MASK,0);
	r8169_write16(p,R8169_INTR_STATUS,UINT16_MAX);
	r8169_write8(p,R8169_CFG9346,R8169_CFG_UNLOCK);
	cplus=r8169_read16(p,R8169_CPLUS_CMD)|R8169_CPLUS_MULTI_RW;
	if((p->rx_desc_dma|p->tx_desc_dma|p->rx_buffers_dma|p->tx_buffers_dma)>>32)
		cplus|=R8169_CPLUS_DAC;
	r8169_write16(p,R8169_CPLUS_CMD,cplus);
	r8169_write16(p,R8169_INTR_MITIGATE,0);
	r8169_write16(p,R8169_RX_MAX_SIZE,R8169_BUFFER_SIZE+1U);
	r8169_write32(p,R8169_TX_DESC_HIGH,(uint32_t)(p->tx_desc_dma>>32));
	r8169_write32(p,R8169_TX_DESC_LOW,(uint32_t)p->tx_desc_dma);
	r8169_write32(p,R8169_RX_DESC_HIGH,(uint32_t)(p->rx_desc_dma>>32));
	r8169_write32(p,R8169_RX_DESC_LOW,(uint32_t)p->rx_desc_dma);
	r8169_write8(p,R8169_TX_THRESHOLD,0x3f);
	r8169_write32(p,R8169_TX_CONFIG,R8169_TX_IFG96|R8169_TX_DMA_BURST);
	r8169_write32(p,R8169_RX_CONFIG,r8169_rx_mode(p->netdev->flags));
	r8169_write32(p,R8169_MAR0,UINT32_MAX);
	r8169_write32(p,R8169_MAR0+4,UINT32_MAX);
	r8169_write8(p,R8169_CFG9346,0);
	r8169_write8(p,R8169_CHIP_CMD,R8169_CMD_TX_ENABLE|R8169_CMD_RX_ENABLE);
	r8169_flush(p);
	return 0;
}

void r8169_tx_reclaim_locked(r8169_private*p){
	bool freed=false;
	while(p->tx_used){
		unsigned index=p->tx_clean;
		r8169_desc*d=&p->tx_desc[index];
		dma_sync_single_for_cpu(
			p->dma_dev,p->tx_desc_dma+index*sizeof(*d),sizeof(*d),DMA_BIDIRECTIONAL
		);
		if(d->opts1&R8169_DESC_OWN){
			dma_sync_single_for_device(
				p->dma_dev,p->tx_desc_dma+index*sizeof(*d),sizeof(*d),DMA_BIDIRECTIONAL
			);
			break;
		}
		d->opts1=d->opts2=0;
		d->address=p->tx_buffers_dma+index*R8169_BUFFER_SIZE;
		dma_sync_single_for_device(
			p->dma_dev,p->tx_desc_dma+index*sizeof(*d),sizeof(*d),DMA_BIDIRECTIONAL
		);
		p->tx_clean=(index+1)%R8169_TX_RING_SIZE;
		p->tx_used--;
		freed=true;
	}
	if(freed)(void)netdev_tx_wake(p->netdev);
}

static bool r8169_rx_process(r8169_private*p){
	unsigned count=0;
	while(count++<R8169_RX_BUDGET){
		r8169_desc*d;
		uint32_t status,length,index;
		uint8_t*packet;
		bool invalid;
		uintn_t flags=spinlock_lock_irqsave(&p->lock);
		if(!__atomic_load_n(&p->running,__ATOMIC_ACQUIRE)){
			spinlock_unlock_irqrestore(&p->lock,flags);
			return false;
		}
		index=p->rx_next;
		d=&p->rx_desc[index];
		dma_sync_single_for_cpu(
			p->dma_dev,p->rx_desc_dma+index*sizeof(*d),sizeof(*d),DMA_BIDIRECTIONAL
		);
		status=d->opts1;
		if(status&R8169_DESC_OWN){
			dma_sync_single_for_device(
				p->dma_dev,p->rx_desc_dma+index*sizeof(*d),sizeof(*d),DMA_BIDIRECTIONAL
			);
			spinlock_unlock_irqrestore(&p->lock,flags);
			return false;
		}
		length=status&R8169_DESC_LENGTH;
		packet=p->rx_buffers+index*R8169_BUFFER_SIZE;
		dma_sync_single_for_cpu(
			p->dma_dev,p->rx_buffers_dma+index*R8169_BUFFER_SIZE,R8169_BUFFER_SIZE,DMA_FROM_DEVICE
		);
		spinlock_unlock_irqrestore(&p->lock,flags);
		invalid=!!(status&(R8169_DESC_RX_ERROR|R8169_DESC_RX_RUNT|R8169_DESC_RX_CRC));
		invalid=invalid||(status&(R8169_DESC_FIRST|R8169_DESC_LAST))!=(R8169_DESC_FIRST|R8169_DESC_LAST);
		invalid=invalid||length<R8169_ETH_HLEN+4U||length>(size_t)p->netdev->mtu+R8169_ETH_HLEN+4U;
		if(invalid)r8169_stat_error(p,true);
		else (void)ethernet_receive(p->netdev,packet,length-4);
		flags=spinlock_lock_irqsave(&p->lock);
		if(!__atomic_load_n(&p->running,__ATOMIC_ACQUIRE)){
			spinlock_unlock_irqrestore(&p->lock,flags);
			return false;
		}
		dma_sync_single_for_device(
			p->dma_dev,p->rx_buffers_dma+index*R8169_BUFFER_SIZE,R8169_BUFFER_SIZE,DMA_FROM_DEVICE
		);
		d->opts2=0;
		d->opts1=R8169_DESC_OWN|R8169_BUFFER_SIZE|
			(index==R8169_RX_RING_SIZE-1?R8169_DESC_RING_END:0);
		dma_sync_single_for_device(
			p->dma_dev,p->rx_desc_dma+index*sizeof(*d),sizeof(*d),DMA_BIDIRECTIONAL
		);
		p->rx_next=(index+1)%R8169_RX_RING_SIZE;
		spinlock_unlock_irqrestore(&p->lock,flags);
	}
	{
		uintn_t flags=spinlock_lock_irqsave(&p->lock);
		unsigned index;
		bool ready;
		if(!__atomic_load_n(&p->running,__ATOMIC_ACQUIRE)){
			spinlock_unlock_irqrestore(&p->lock,flags);
			return false;
		}
		index=p->rx_next;
		dma_sync_single_for_cpu(
			p->dma_dev,p->rx_desc_dma+index*sizeof(r8169_desc),sizeof(r8169_desc),DMA_BIDIRECTIONAL
		);
		ready=!(p->rx_desc[index].opts1&R8169_DESC_OWN);
		dma_sync_single_for_device(
			p->dma_dev,p->rx_desc_dma+index*sizeof(r8169_desc),sizeof(r8169_desc),DMA_BIDIRECTIONAL
		);
		spinlock_unlock_irqrestore(&p->lock,flags);
		return ready;
	}
}

void r8169_update_link(r8169_private*p){
	uint8_t status=r8169_read8(p,R8169_PHY_STATUS);
	bool link=!!(status&R8169_PHY_LINK);
	if(link!=p->link_up){
		unsigned speed=status&R8169_PHY_1000?1000:
			status&R8169_PHY_100?100:10;
		p->link_up=link;
		if(link)log_debug(
			"%s: link up, %u Mbps, %s duplex",p->netdev->name,speed,status&R8169_PHY_FULL?"full":"half"
		);
		else log_debug("%s: link down",p->netdev->name);
	}
	(void)netdev_set_carrier(p->netdev,link);
}

static bool r8169_worker_idle(r8169_private*p){
	return !p->worker_stopping&&!p->pending&&!__atomic_load_n(&p->pending_rx_errors,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&p->pending_tx_errors,__ATOMIC_ACQUIRE);
}

int r8169_worker(void*arg){
	r8169_private*p=arg;
	for(;;){
		uint16_t pending;
		uintn_t flags=spinlock_lock_irqsave(&p->lock);
		while(r8169_worker_idle(p)){
			int r=wait_queue_wait_guarded_irqsave(
				&p->worker_wait,&p->lock,&flags
			);
			if(r){
				spinlock_unlock_irqrestore(&p->lock,flags);
				return r;
			}
		}
		if(p->worker_stopping){
			spinlock_unlock_irqrestore(&p->lock,flags);
			break;
		}
		pending=p->pending;
		p->pending=0;
		spinlock_unlock_irqrestore(&p->lock,flags);
		if(pending&R8169_INT_TX){
			flags=spinlock_lock_irqsave(&p->lock);
			r8169_tx_reclaim_locked(p);
			spinlock_unlock_irqrestore(&p->lock,flags);
		}
		if(pending&R8169_INT_RX){
			bool more=r8169_rx_process(p);
			pending&=~R8169_INT_RX;
			if(more)pending|=R8169_INT_RX;
		}
		if(pending&R8169_INT_LINK)r8169_update_link(p);
		if(pending&R8169_INT_ERROR)r8169_stat_error(p,true);
		if(pending&R8169_INT_TX_ERROR)r8169_stat_error(p,false);
		r8169_flush_stats(p);

		flags=spinlock_lock_irqsave(&p->lock);
		if(__atomic_load_n(&p->running,__ATOMIC_ACQUIRE)){
			uint16_t status=r8169_read16(p,R8169_INTR_STATUS)&R8169_INT_MASK;
			if(status){
				r8169_write16(p,R8169_INTR_STATUS,status);
				p->pending|=status;
			}
			if(pending&R8169_INT_RX)p->pending|=R8169_INT_RX;
			if(!p->pending)r8169_write16(p,R8169_INTR_MASK,R8169_INT_MASK);
		}
		spinlock_unlock_irqrestore(&p->lock,flags);
	}
	return 0;
}
