/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "pcnet"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/net/ethernet.h>
#include<kernel/soc/dma.h>
#include"pcnet.h"

static void pcnet_init_descriptor_state(pcnet_private*p){
	for(unsigned i=0;i<PCNET_RX_RING_SIZE;i++){
		pcnet_rx_desc*d=&p->rx_ring[i];
		d->base=pcnet_cpu_to_le32((uint32_t)(p->rx_buffers_dma+i*PCNET_BUFFER_SIZE));
		d->buf_length=pcnet_cpu_to_le16((uint16_t)(0U-PCNET_BUFFER_SIZE));
		d->msg_length=0;
		d->reserved=0;
		__atomic_thread_fence(__ATOMIC_RELEASE);
		d->status=pcnet_cpu_to_le16(PCNET_DESC_OWN);
	}
	for(unsigned i=0;i<PCNET_TX_RING_SIZE;i++){
		pcnet_tx_desc*d=&p->tx_ring[i];
		d->base=0;
		d->length=0;
		d->misc=0;
		d->reserved=0;
		d->status=0;
	}
	p->rx_index=0;
	p->tx_next=0;
	p->tx_clean=0;
	p->tx_used=0;
}

int pcnet_alloc_buffers(pcnet_private*p){
	if(unlikely(!p))RET(EINVAL);
	p->init=dma_alloc_coherent(p->dma_dev,sizeof(*p->init),&p->init_dma);
	p->rx_ring=dma_alloc_coherent(
		p->dma_dev,sizeof(*p->rx_ring)*PCNET_RX_RING_SIZE,&p->rx_ring_dma
	);
	p->tx_ring=dma_alloc_coherent(
		p->dma_dev,sizeof(*p->tx_ring)*PCNET_TX_RING_SIZE,&p->tx_ring_dma
	);
	p->rx_buffers=dma_alloc_coherent(
		p->dma_dev,PCNET_RX_RING_SIZE*PCNET_BUFFER_SIZE,&p->rx_buffers_dma
	);
	p->tx_buffers=dma_alloc_coherent(
		p->dma_dev,PCNET_TX_RING_SIZE*PCNET_BUFFER_SIZE,&p->tx_buffers_dma
	);
	if(!p->init||!p->rx_ring||!p->tx_ring||!p->rx_buffers||!p->tx_buffers){
		pcnet_free_buffers(p);
		RET(ENOMEM);
	}
	if(
		(p->init_dma>>32)||(p->rx_ring_dma>>32)||(p->tx_ring_dma>>32)||
		(p->rx_buffers_dma>>32)||(p->tx_buffers_dma>>32)
	){
		pcnet_free_buffers(p);
		RET(ERANGE);
	}
	memzero(p->init,sizeof(*p->init));
	memzero(p->rx_ring,sizeof(*p->rx_ring)*PCNET_RX_RING_SIZE);
	memzero(p->tx_ring,sizeof(*p->tx_ring)*PCNET_TX_RING_SIZE);
	memzero(p->rx_buffers,PCNET_RX_RING_SIZE*PCNET_BUFFER_SIZE);
	memzero(p->tx_buffers,PCNET_TX_RING_SIZE*PCNET_BUFFER_SIZE);
	pcnet_init_descriptor_state(p);
	return 0;
}

void pcnet_free_buffers(pcnet_private*p){
	if(!p)return;
	if(p->tx_buffers)dma_free_coherent(
		p->dma_dev,PCNET_TX_RING_SIZE*PCNET_BUFFER_SIZE,p->tx_buffers,p->tx_buffers_dma
	);
	if(p->rx_buffers)dma_free_coherent(
		p->dma_dev,PCNET_RX_RING_SIZE*PCNET_BUFFER_SIZE,p->rx_buffers,p->rx_buffers_dma
	);
	if(p->tx_ring)dma_free_coherent(
		p->dma_dev,sizeof(*p->tx_ring)*PCNET_TX_RING_SIZE,p->tx_ring,p->tx_ring_dma
	);
	if(p->rx_ring)dma_free_coherent(
		p->dma_dev,sizeof(*p->rx_ring)*PCNET_RX_RING_SIZE,p->rx_ring,p->rx_ring_dma
	);
	if(p->init)dma_free_coherent(p->dma_dev,sizeof(*p->init),p->init,p->init_dma);
	p->init=NULL;
	p->rx_ring=NULL;
	p->tx_ring=NULL;
	p->rx_buffers=NULL;
	p->tx_buffers=NULL;
	p->init_dma=0;
	p->rx_ring_dma=0;
	p->tx_ring_dma=0;
	p->rx_buffers_dma=0;
	p->tx_buffers_dma=0;
}

int pcnet_hw_start(pcnet_private*p){
	uint16_t status;
	if(unlikely(!p||!p->init||!p->rx_ring||!p->tx_ring))RET(EINVAL);
	(void)pcnet_io_read16(p,PCNET_RESET);
	pcnet_write_bcr(p,PCNET_BCR20,PCNET_BCR20_32BIT);
	pcnet_write_csr(p,PCNET_CSR0,PCNET_CSR0_STOP);
	pcnet_init_descriptor_state(p);
	p->init->mode=0;
	p->init->tlen_rlen=pcnet_cpu_to_le16((2U<<12)|(4U<<4));
	memcpy(p->init->phys_addr,p->netdev->dev_addr,6);
	p->init->filter[0]=0;
	p->init->filter[1]=0;
	p->init->rx_ring=pcnet_cpu_to_le32((uint32_t)p->rx_ring_dma);
	p->init->tx_ring=pcnet_cpu_to_le32((uint32_t)p->tx_ring_dma);
	pcnet_write_csr(p,PCNET_CSR3,0);
	pcnet_write_csr(p,PCNET_CSR4,0x0915);
	pcnet_write_csr(p,PCNET_CSR1,(uint16_t)p->init_dma);
	pcnet_write_csr(p,PCNET_CSR2,(uint16_t)(p->init_dma>>16));
	pcnet_write_csr(p,PCNET_CSR0,PCNET_CSR0_INIT|PCNET_CSR0_INTEN);
	for(unsigned i=0;i<1000;i++){
		status=pcnet_read_csr(p,PCNET_CSR0);
		if(status&PCNET_CSR0_IDON)break;
		usleep(10);
	}
	if(!(status&PCNET_CSR0_IDON))RET(ETIMEDOUT);
	pcnet_write_csr(p,PCNET_CSR0,PCNET_CSR0_NORMAL);
	return 0;
}

int pcnet_quiesce_dma(pcnet_private*p){
	uint16_t command;
	if(unlikely(!p||!p->pdev))return EINVAL;
	pcnet_write_csr(p,PCNET_CSR0,PCNET_CSR0_STOP);
	pci_clear_master(p->pdev);
	CHKRET(pci_read_config_word(p->pdev,PCI_COMMAND,&command));
	return command&PCI_COMMAND_MASTER?EBUSY:0;
}

void pcnet_tx_reclaim_locked(pcnet_private*p){
	bool freed=false;
	while(p->tx_used){
		pcnet_tx_desc*d=&p->tx_ring[p->tx_clean];
		uint16_t status=pcnet_le16_to_cpu(d->status);
		if(status&PCNET_DESC_OWN)break;
		if(status&PCNET_DESC_ERR){
			uintn_t stat_flags=spinlock_lock_irqsave(&p->netdev->lock);
			p->netdev->stats.tx_errors++;
			spinlock_unlock_irqrestore(&p->netdev->lock,stat_flags);
		}
		p->tx_clean=(p->tx_clean+1)%PCNET_TX_RING_SIZE;
		p->tx_used--;
		freed=true;
	}
	if(freed)(void)netdev_tx_wake(p->netdev);
}

bool pcnet_rx_process(pcnet_private*p){
	unsigned count=0;
	while(count++<PCNET_RX_BUDGET){
		pcnet_rx_desc*d;
		uint16_t status;
		uint32_t message_length;
		size_t length;
		uint8_t*packet;
		uintn_t flags=spinlock_lock_irqsave(&p->lock);
		if(!p->running){
			spinlock_unlock_irqrestore(&p->lock,flags);
			return false;
		}
		d=&p->rx_ring[p->rx_index];
		status=pcnet_le16_to_cpu(d->status);
		if(status&PCNET_DESC_OWN){
			spinlock_unlock_irqrestore(&p->lock,flags);
			return false;
		}
		message_length=pcnet_le32_to_cpu(d->msg_length)&0x0fffU;
		length=message_length>=4U?message_length-4U:0;
		packet=p->rx_buffers+p->rx_index*PCNET_BUFFER_SIZE;
		if(
			(status&PCNET_DESC_ERR)||!(status&PCNET_DESC_STP)||!(status&PCNET_DESC_ENP)||
			length<14U||length>p->netdev->mtu+14U
		){
			uintn_t stat_flags=spinlock_lock_irqsave(&p->netdev->lock);
			p->netdev->stats.rx_errors++;
			spinlock_unlock_irqrestore(&p->netdev->lock,stat_flags);
			d->status=pcnet_cpu_to_le16(PCNET_DESC_OWN);
			p->rx_index=(p->rx_index+1)%PCNET_RX_RING_SIZE;
			spinlock_unlock_irqrestore(&p->lock,flags);
			continue;
		}
		spinlock_unlock_irqrestore(&p->lock,flags);
		(void)ethernet_receive(p->netdev,packet,length);
		flags=spinlock_lock_irqsave(&p->lock);
		if(p->running){
			d->status=pcnet_cpu_to_le16(PCNET_DESC_OWN);
			p->rx_index=(p->rx_index+1)%PCNET_RX_RING_SIZE;
		}
		spinlock_unlock_irqrestore(&p->lock,flags);
	}
	return true;
}
