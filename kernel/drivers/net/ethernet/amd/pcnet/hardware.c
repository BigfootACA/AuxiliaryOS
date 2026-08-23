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

#define PCNET_SUSPEND_RETRIES 1000U

static void pcnet_store_rx_mode(pcnet_private*p,uint32_t flags){
	uint32_t filter=flags&NETDEV_F_ALLMULTI?UINT32_MAX:0;
	p->init->mode=pcnet_cpu_to_le16(flags&NETDEV_F_PROMISC?PCNET_CSR15_PROMISC:0);
	p->init->filter[0]=pcnet_cpu_to_le32(filter);
	p->init->filter[1]=pcnet_cpu_to_le32(filter);
}

static void pcnet_init_descriptor_state(pcnet_private*p){
	for(unsigned i=0;i<PCNET_RX_RING_SIZE;i++){
		pcnet_rx_desc*d=&p->rx_ring[i];
		d->base=pcnet_cpu_to_le32((uint32_t)(p->rx_buffers_dma+i*PCNET_BUFFER_SIZE));
		d->buf_length=pcnet_cpu_to_le16((uint16_t)(0U-PCNET_BUFFER_SIZE));
		d->msg_length=0;
		d->reserved=0;
		__atomic_store_n(&d->status,pcnet_cpu_to_le16(PCNET_DESC_OWN),__ATOMIC_RELEASE);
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

int pcnet_hw_start_address(pcnet_private*p,const uint8_t address[6]){
	uint16_t status;
	if(unlikely(!p||!address||!p->init||!p->rx_ring||!p->tx_ring))RET(EINVAL);
	(void)pcnet_io_read16(p,PCNET_RESET);
	pcnet_write_bcr(p,PCNET_BCR20,PCNET_BCR20_32BIT);
	pcnet_write_csr(p,PCNET_CSR0,PCNET_CSR0_STOP);
	pcnet_init_descriptor_state(p);
	p->init->tlen_rlen=pcnet_cpu_to_le16((PCNET_TX_RING_ORDER<<12)|(PCNET_RX_RING_ORDER<<4));
	memcpy(p->init->phys_addr,address,6);
	pcnet_store_rx_mode(p,p->netdev->flags);
	p->init->rx_ring=pcnet_cpu_to_le32((uint32_t)p->rx_ring_dma);
	p->init->tx_ring=pcnet_cpu_to_le32((uint32_t)p->tx_ring_dma);
	pcnet_write_csr(p,PCNET_CSR3,0);
	pcnet_write_csr(p,PCNET_CSR4,0x0915);
	pcnet_write_csr(p,PCNET_CSR1,(uint16_t)p->init_dma);
	pcnet_write_csr(p,PCNET_CSR2,(uint16_t)(p->init_dma>>16));
	pcnet_write_csr(p,PCNET_CSR0,PCNET_CSR0_INIT);
	for(unsigned i=0;i<1000;i++){
		status=pcnet_read_csr(p,PCNET_CSR0);
		if(status&PCNET_CSR0_IDON)break;
		usleep(10);
	}
	if(!(status&PCNET_CSR0_IDON))RET(ETIMEDOUT);
	pcnet_write_csr(p,PCNET_CSR0,PCNET_CSR0_START);
	return 0;
}

int pcnet_hw_start(pcnet_private*p){
	return pcnet_hw_start_address(p,p&&p->netdev?p->netdev->dev_addr:NULL);
}

int pcnet_quiesce_dma(pcnet_private*p){
	uint16_t command;
	if(unlikely(!p||!p->pdev))return EINVAL;
	pcnet_write_csr(p,PCNET_CSR0,PCNET_CSR0_STOP);
	pci_clear_master(p->pdev);
	CHKRET(pci_read_config_word(p->pdev,PCI_COMMAND,&command));
	return command&PCI_COMMAND_MASTER?EBUSY:0;
}

int pcnet_program_rx_mode_locked(pcnet_private*p,uint32_t flags){
	uint16_t csr5,csr15,filter;
	bool resume=false;
	unsigned retry;
	if(unlikely(!p))return ENODEV;
	if(!p->init)return 0;
	pcnet_store_rx_mode(p,flags);
	if(!p->running)return 0;
	csr5=pcnet_read_csr(p,PCNET_CSR5);
	if(!(csr5&PCNET_CSR5_SUSPEND)){
		pcnet_write_csr(p,PCNET_CSR5,csr5|PCNET_CSR5_SUSPEND);
		resume=true;
	}
	for(retry=0;retry<PCNET_SUSPEND_RETRIES;retry++){
		if(pcnet_read_csr(p,PCNET_CSR5)&PCNET_CSR5_SUSPEND)break;
		usleep(1);
	}
	if(retry==PCNET_SUSPEND_RETRIES){
		if(resume)pcnet_write_csr(p,PCNET_CSR5,csr5&~PCNET_CSR5_SUSPEND);
		return ETIMEDOUT;
	}
	csr15=pcnet_read_csr(p,PCNET_CSR15)&~PCNET_CSR15_PROMISC;
	if(flags&NETDEV_F_PROMISC)csr15|=PCNET_CSR15_PROMISC;
	pcnet_write_csr(p,PCNET_CSR15,csr15);
	filter=flags&NETDEV_F_ALLMULTI?UINT16_MAX:0;
	for(unsigned index=0;index<4;index++)
		pcnet_write_csr(p,PCNET_CSR_MC_FILTER+index,filter);
	if(resume)pcnet_write_csr(p,PCNET_CSR5,csr5&~PCNET_CSR5_SUSPEND);
	return 0;
}

bool pcnet_link_up_locked(pcnet_private*p){
	if(unlikely(!p||!p->io))return false;
	return pcnet_read_bcr(p,PCNET_BCR4)!=PCNET_BCR4_LINK_DOWN;
}

bool pcnet_tx_reclaim_locked(pcnet_private*p){
	bool freed=false,restart=false;
	while(p->tx_used){
		pcnet_tx_desc*d=&p->tx_ring[p->tx_clean];
		uint16_t status=pcnet_le16_to_cpu(__atomic_load_n(&d->status,__ATOMIC_ACQUIRE));
		if(status&PCNET_DESC_OWN)break;
		if(status&PCNET_DESC_ERR){
			uint32_t misc=pcnet_le32_to_cpu(d->misc);
			uintn_t stat_flags=spinlock_lock_irqsave(&p->netdev->lock);
			p->netdev->stats.tx_errors++;
			spinlock_unlock_irqrestore(&p->netdev->lock,stat_flags);
			if(misc&PCNET_DESC_TX_UFLO)restart=true;
		}
		p->tx_clean=(p->tx_clean+1)%PCNET_TX_RING_SIZE;
		p->tx_used--;
		freed=true;
	}
	if(freed&&!restart)(void)netdev_tx_wake(p->netdev);
	return restart;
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
		status=pcnet_le16_to_cpu(__atomic_load_n(&d->status,__ATOMIC_ACQUIRE));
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
			d->buf_length=pcnet_cpu_to_le16((uint16_t)(0U-PCNET_BUFFER_SIZE));
			__atomic_store_n(&d->status,pcnet_cpu_to_le16(PCNET_DESC_OWN),__ATOMIC_RELEASE);
			p->rx_index=(p->rx_index+1)%PCNET_RX_RING_SIZE;
			spinlock_unlock_irqrestore(&p->lock,flags);
			continue;
		}
		spinlock_unlock_irqrestore(&p->lock,flags);
		(void)ethernet_receive(p->netdev,packet,length);
		flags=spinlock_lock_irqsave(&p->lock);
		if(p->running){
			d->buf_length=pcnet_cpu_to_le16((uint16_t)(0U-PCNET_BUFFER_SIZE));
			__atomic_store_n(&d->status,pcnet_cpu_to_le16(PCNET_DESC_OWN),__ATOMIC_RELEASE);
			p->rx_index=(p->rx_index+1)%PCNET_RX_RING_SIZE;
		}
		spinlock_unlock_irqrestore(&p->lock,flags);
	}
	return true;
}
