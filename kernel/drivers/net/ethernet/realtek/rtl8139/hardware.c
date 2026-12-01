/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Realtek RTL-8129/8139 PCI Fast Ethernet driver. */

#define TAG "rtl8139"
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
#include<kernel/task/handoff.h>
#include<kernel/net/netdevice.h>
#include<kernel/pci/pci.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<platform.h>
#include"rtl8139.h"

static void rtl8139_stat_error(rtl8139_private*p,bool receive){
	if(receive)__atomic_add_fetch(&p->pending_rx_errors,1,__ATOMIC_RELAXED);
	else __atomic_add_fetch(&p->pending_tx_errors,1,__ATOMIC_RELAXED);
}

static void rtl8139_flush_stats(rtl8139_private*p){
	unsigned rx=__atomic_exchange_n(&p->pending_rx_errors,0,__ATOMIC_ACQ_REL);
	unsigned tx=__atomic_exchange_n(&p->pending_tx_errors,0,__ATOMIC_ACQ_REL);
	if(!rx&&!tx)return;
	spinlock_lock(&p->netdev->lock);
	p->netdev->stats.rx_errors+=rx;
	p->netdev->stats.tx_errors+=tx;
	spinlock_unlock(&p->netdev->lock);
}

static int rtl8139_reset(rtl8139_private*p){
	rtl8139_write8(p,RTL8139_CHIP_CMD,RTL8139_CMD_RESET);
	for(unsigned i=0;i<1000;i++){
		if(!(rtl8139_read8(p,RTL8139_CHIP_CMD)&RTL8139_CMD_RESET))return 0;
		usleep(10);
	}
	RET(ETIMEDOUT);
}

int rtl8139_quiesce_dma(rtl8139_private*p){
	uint16_t command;
	if(unlikely(!p||!p->pdev))return EINVAL;
	rtl8139_write16(p,RTL8139_INTR_MASK,0);
	rtl8139_write8(p,RTL8139_CHIP_CMD,0);
	rtl8139_flush(p);
	pci_clear_master(p->pdev);
	CHKRET(pci_read_config_word(p->pdev,PCI_COMMAND,&command));
	return command&PCI_COMMAND_MASTER?EBUSY:0;
}

void rtl8139_program_mac(rtl8139_private*p,const uint8_t*mac){
	uint32_t low=(uint32_t)mac[0]|((uint32_t)mac[1]<<8)|
		((uint32_t)mac[2]<<16)|((uint32_t)mac[3]<<24);
	uint16_t high=(uint16_t)mac[4]|((uint16_t)mac[5]<<8);
	rtl8139_write8(p,RTL8139_CFG9346,RTL8139_CFG_UNLOCK);
	rtl8139_write32(p,RTL8139_MAC0,low);
	rtl8139_write16(p,RTL8139_MAC0+4,high);
	rtl8139_write8(p,RTL8139_CFG9346,0);
	rtl8139_flush(p);
}

void rtl8139_free_buffers(rtl8139_private*p){
	if(p->tx_buffers)dma_free_coherent(
		p->dma_dev,RTL8139_TX_ALLOC_SIZE,p->tx_buffers,p->tx_dma
	);
	if(p->rx_ring)dma_free_coherent(
		p->dma_dev,RTL8139_RX_ALLOC_SIZE,p->rx_ring,p->rx_dma
	);
	p->tx_buffers=NULL;
	p->rx_ring=NULL;
	p->tx_dma=p->rx_dma=0;
}

int rtl8139_alloc_buffers(rtl8139_private*p){
	bool out_of_range;
	p->rx_ring=dma_alloc_coherent(p->dma_dev,RTL8139_RX_ALLOC_SIZE,&p->rx_dma);
	p->tx_buffers=dma_alloc_coherent(p->dma_dev,RTL8139_TX_ALLOC_SIZE,&p->tx_dma);
	if(!p->rx_ring||!p->tx_buffers){
		rtl8139_free_buffers(p);
		RET(ENOMEM);
	}
	out_of_range=(p->rx_dma>>32)||(p->tx_dma>>32)||((p->tx_dma+RTL8139_TX_ALLOC_SIZE-1)>>32);
	if(out_of_range){
		rtl8139_free_buffers(p);
		RET(ERANGE);
	}
	return 0;
}

static void rtl8139_init_buffer_state(rtl8139_private*p){
	memzero(p->rx_ring,RTL8139_RX_ALLOC_SIZE);
	memzero(p->tx_buffers,RTL8139_TX_ALLOC_SIZE);
	dma_sync_single_for_device(
		p->dma_dev,p->rx_dma,RTL8139_RX_ALLOC_SIZE,DMA_FROM_DEVICE
	);
	dma_sync_single_for_device(
		p->dma_dev,p->tx_dma,RTL8139_TX_ALLOC_SIZE,DMA_TO_DEVICE
	);
	p->cur_rx=p->tx_next=p->tx_clean=p->tx_used=0;
	p->tx_threshold=RTL8139_TX_FIFO;
}

uint32_t rtl8139_rx_mode(rtl8139_private*p,uint32_t flags){
	uint32_t value=RTL8139_RX_FIFO_NONE|RTL8139_RX_DMA_BURST|
		RTL8139_RX_32K|RTL8139_RX_NO_WRAP|RTL8139_RX_ACCEPT_PHYS|
		RTL8139_RX_ACCEPT_BCAST;
	(void)p;
	if(flags&NETDEV_F_PROMISC)value|=RTL8139_RX_ACCEPT_ALL|
		RTL8139_RX_ACCEPT_MCAST;
	else if(flags&(NETDEV_F_ALLMULTI|NETDEV_F_MULTICAST))
		value|=RTL8139_RX_ACCEPT_MCAST;
	return value;
}

int rtl8139_hw_start(rtl8139_private*p){
	int r=rtl8139_reset(p);
	if(r)return r;
	/* A reset invalidates both the hardware producer position and all TX
	 * ownership.  Reinitialize the complete DMA-visible state before the
	 * receiver is enabled, including error-recovery resets. */
	rtl8139_init_buffer_state(p);
	rtl8139_program_mac(p,p->netdev->dev_addr);
	rtl8139_write16(p,RTL8139_INTR_MASK,0);
	rtl8139_write16(p,RTL8139_INTR_STATUS,UINT16_MAX);
	rtl8139_write32(p,RTL8139_RX_BUF,(uint32_t)p->rx_dma);
	rtl8139_write16(p,RTL8139_RX_BUF_PTR,0);
	rtl8139_write8(
		p,RTL8139_CHIP_CMD,RTL8139_CMD_RX_ENABLE|RTL8139_CMD_TX_ENABLE
	);
	rtl8139_write32(
		p,RTL8139_RX_CONFIG,rtl8139_rx_mode(p,p->netdev->flags)
	);
	rtl8139_write32(
		p,RTL8139_TX_CONFIG,RTL8139_TX_IFG96|RTL8139_TX_DMA_BURST|RTL8139_TX_RETRY
	);
	rtl8139_write32(p,RTL8139_MAR0,UINT32_MAX);
	rtl8139_write32(p,RTL8139_MAR0+4,UINT32_MAX);
	for(unsigned i=0;i<RTL8139_TX_SLOTS;i++)
		rtl8139_write32(
			p,RTL8139_TX_ADDR0+i*4,(uint32_t)(p->tx_dma+i*RTL8139_TX_BUFFER_SIZE)
		);
	rtl8139_write32(p,RTL8139_RX_MISSED,0);
	rtl8139_write16(
		p,RTL8139_MULTI_INTR,rtl8139_read16(p,RTL8139_MULTI_INTR)&0x0fffU
	);
	rtl8139_flush(p);
	return 0;
}

static int rtl8139_recover_rx(rtl8139_private*p){
	uintn_t flags=spinlock_lock_irqsave(&p->lock);
	bool stop;
	int r;
	if(!__atomic_load_n(&p->running,__ATOMIC_ACQUIRE)){
		spinlock_unlock_irqrestore(&p->lock,flags);
		return ENETDOWN;
	}
	rtl8139_write16(p,RTL8139_INTR_MASK,0);
	__atomic_store_n(&p->running,false,__ATOMIC_RELEASE);
	p->recovering=true;
	p->pending=0;
	spinlock_unlock_irqrestore(&p->lock,flags);

	/* Reset polls may sleep.  running=false keeps TX and configuration out
	 * while the worker owns the hardware recovery sequence. */
	r=rtl8139_hw_start(p);
	flags=spinlock_lock_irqsave(&p->lock);
	p->recovering=false;
	stop=r||p->worker_stopping||__atomic_load_n(&p->removing,__ATOMIC_ACQUIRE);
	if(stop){
		rtl8139_write16(p,RTL8139_INTR_MASK,0);
		rtl8139_write8(p,RTL8139_CHIP_CMD,0);
		rtl8139_flush(p);
		if(r)p->worker_stopping=true;
	}else{
		__atomic_store_n(&p->running,true,__ATOMIC_RELEASE);
		/* An already acknowledged MSI can race the temporary running=false
		 * state and be classified as unhandled by the IRQ core.  Restore the
		 * vector while stop() is still excluded by the state lock. */
		irq_enable(p->irq);
	}
	wait_queue_wake_all(&p->worker_wait);
	spinlock_unlock_irqrestore(&p->lock,flags);
	if(r)log_error(
		"%s: RX recovery reset failed: %s",p->netdev->name,strerror(r)
	);
	return r;
}

void rtl8139_tx_reclaim_locked(rtl8139_private*p){
	bool freed=false;
	while(p->tx_used){
		unsigned index=p->tx_clean;
		uint32_t status=rtl8139_read32(p,RTL8139_TX_STATUS0+index*4);
		if(!(status&RTL8139_TX_COMPLETE))break;
		if(status&(RTL8139_TX_ABORTED|RTL8139_TX_WINDOW)){
			rtl8139_stat_error(p,false);
			if(status&RTL8139_TX_ABORTED)
				rtl8139_write32(
					p,RTL8139_TX_CONFIG,rtl8139_read32(p,RTL8139_TX_CONFIG)|1U
				);
		}else if(status&RTL8139_TX_UNDERRUN){
			if(p->tx_threshold<0x00300000U)p->tx_threshold+=0x00020000U;
		}
		p->tx_clean=(index+1)%RTL8139_TX_SLOTS;
		p->tx_used--;
		freed=true;
	}
	if(freed)(void)netdev_tx_wake(p->netdev);
}

static bool rtl8139_rx_process(rtl8139_private*p){
	unsigned count=0;
	while(count++<RTL8139_RX_BUDGET){
		uint32_t offset,status_word;
		uint16_t status,length;
		uint8_t*packet;
		bool invalid;
		uintn_t flags=spinlock_lock_irqsave(&p->lock);
		if(!__atomic_load_n(&p->running,__ATOMIC_ACQUIRE)||(rtl8139_read8(p,RTL8139_CHIP_CMD)&RTL8139_CMD_RX_EMPTY)){
			spinlock_unlock_irqrestore(&p->lock,flags);
			return false;
		}
		offset=p->cur_rx%RTL8139_RX_RING_SIZE;
		dma_sync_single_for_cpu(
			p->dma_dev,p->rx_dma+offset,RTL8139_RX_WRAP_PAD,DMA_FROM_DEVICE
		);
		memcpy(&status_word,p->rx_ring+offset,sizeof(status_word));
		status=(uint16_t)status_word;
		length=(uint16_t)(status_word>>16);
		packet=p->rx_ring+offset+4;
		invalid=length<RTL8139_ETH_HLEN+4U||length>(size_t)p->netdev->mtu+RTL8139_ETH_HLEN+4U;
		invalid=invalid||!(status&RTL8139_RX_OK)||(status&RTL8139_RX_ERROR_BITS);
		if(invalid){
			spinlock_unlock_irqrestore(&p->lock,flags);
			rtl8139_stat_error(p,true);
			(void)rtl8139_recover_rx(p);
			return false;
		}
		spinlock_unlock_irqrestore(&p->lock,flags);
		(void)ethernet_receive(p->netdev,packet,length-4);
		flags=spinlock_lock_irqsave(&p->lock);
		if(!__atomic_load_n(&p->running,__ATOMIC_ACQUIRE)){
			spinlock_unlock_irqrestore(&p->lock,flags);
			return false;
		}
		p->cur_rx=(p->cur_rx+length+7U)&~3U;
		rtl8139_write16(p,RTL8139_RX_BUF_PTR,(uint16_t)(p->cur_rx-16U));
		dma_sync_single_for_device(
			p->dma_dev,p->rx_dma+offset,RTL8139_RX_WRAP_PAD,DMA_FROM_DEVICE
		);
		spinlock_unlock_irqrestore(&p->lock,flags);
	}
	return !(rtl8139_read8(p,RTL8139_CHIP_CMD)&RTL8139_CMD_RX_EMPTY);
}

void rtl8139_update_link(rtl8139_private*p){
	bool link=!!(rtl8139_read16(p,RTL8139_BM_STATUS)&RTL8139_LINK_STATUS);
	if(link!=p->link_up){
		p->link_up=link;
		log_debug("%s: link %s",p->netdev->name,link?"up":"down");
	}
	(void)netdev_set_carrier(p->netdev,link);
}

static bool rtl8139_worker_idle(rtl8139_private*p){
	return !p->worker_stopping&&!p->pending&&!__atomic_load_n(&p->pending_rx_errors,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&p->pending_tx_errors,__ATOMIC_ACQUIRE);
}

int rtl8139_worker(void*arg){
	rtl8139_private*p=arg;
	for(;;){
		uint16_t pending;
		uintn_t flags=spinlock_lock_irqsave(&p->lock);
		while(rtl8139_worker_idle(p)){
			// where a kexec or firmware handoff can freeze it, holding nothing but the lock it gives up
			int r=sched_handoff_wait(&p->worker_wait,&p->lock,&flags,0);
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

		if(pending&RTL8139_INT_TX){
			flags=spinlock_lock_irqsave(&p->lock);
			rtl8139_tx_reclaim_locked(p);
			spinlock_unlock_irqrestore(&p->lock,flags);
		}
		if(pending&RTL8139_INT_RX){
			bool more=rtl8139_rx_process(p);
			pending&=~RTL8139_INT_RX;
			if(more)pending|=RTL8139_INT_RX;
		}
		if((pending&RTL8139_INT_LINK)&&__atomic_load_n(&p->running,__ATOMIC_ACQUIRE))
			rtl8139_update_link(p);
		if(pending&RTL8139_INT_ERROR)rtl8139_stat_error(p,true);
		rtl8139_flush_stats(p);

		flags=spinlock_lock_irqsave(&p->lock);
		if(__atomic_load_n(&p->running,__ATOMIC_ACQUIRE)){
			uint16_t status=rtl8139_read16(p,RTL8139_INTR_STATUS)&RTL8139_INT_MASK;
			if(status){
				rtl8139_write16(p,RTL8139_INTR_STATUS,status);
				p->pending|=status;
			}
			if(pending&RTL8139_INT_RX)p->pending|=RTL8139_INT_RX;
			if(!p->pending)rtl8139_write16(p,RTL8139_INTR_MASK,RTL8139_INT_MASK);
		}
		spinlock_unlock_irqrestore(&p->lock,flags);
	}
	return 0;
}

bool rtl8139_interrupt(unsigned irq,void*arg){
	rtl8139_private*p=arg;
	uint16_t status;
	bool running;
	(void)irq;
	if(unlikely(!p))return false;
	__atomic_add_fetch(&p->irq_active,1,__ATOMIC_ACQUIRE);
	running=__atomic_load_n(&p->running,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&p->removing,__ATOMIC_ACQUIRE);
	if(!running){
		__atomic_sub_fetch(&p->irq_active,1,__ATOMIC_RELEASE);
		return false;
	}
	status=rtl8139_read16(p,RTL8139_INTR_STATUS)&RTL8139_INT_MASK;
	if(!status||status==UINT16_MAX){
		__atomic_sub_fetch(&p->irq_active,1,__ATOMIC_RELEASE);
		return false;
	}
	rtl8139_write16(p,RTL8139_INTR_MASK,0);
	rtl8139_write16(p,RTL8139_INTR_STATUS,status);
	{
		uintn_t flags=spinlock_lock_irqsave(&p->lock);
		p->pending|=status;
		wait_queue_wake_all(&p->worker_wait);
		spinlock_unlock_irqrestore(&p->lock,flags);
	}
	__atomic_sub_fetch(&p->irq_active,1,__ATOMIC_RELEASE);
	return true;
}
