/* SPDX-License-Identifier: GPL-2.0-only */

#define TAG "tulip"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/net/ethernet.h>
#include<platform.h>
#include"tulip.h"

static uint16_t tulip_read_eeprom(tulip_private*p,unsigned location,unsigned address_bits){
	uint32_t command=location|(TULIP_EE_READ_CMD<<address_bits);
	uint16_t value=0;
	tulip_write32(p,TULIP_CSR9,TULIP_EE_ENABLE&~TULIP_EE_CS);
	tulip_write32(p,TULIP_CSR9,TULIP_EE_ENABLE);
	for(uint32_t bit=1U<<(address_bits+3U);bit;bit>>=1U){
		uint32_t data=command&bit?TULIP_EE_DATA_WRITE:0;
		tulip_write32(p,TULIP_CSR9,TULIP_EE_ENABLE|data);
		(void)tulip_read32(p,TULIP_CSR9);
		tulip_write32(p,TULIP_CSR9,TULIP_EE_ENABLE|data|TULIP_EE_SHIFT_CLK);
		(void)tulip_read32(p,TULIP_CSR9);
	}
	tulip_write32(p,TULIP_CSR9,TULIP_EE_ENABLE);
	for(unsigned bit=0;bit<16;bit++){
		value=(uint16_t)((value<<1)|
			(!!(tulip_read32(p,TULIP_CSR9)&TULIP_EE_DATA_READ)));
		tulip_write32(p,TULIP_CSR9,TULIP_EE_ENABLE|TULIP_EE_SHIFT_CLK);
		(void)tulip_read32(p,TULIP_CSR9);
		tulip_write32(p,TULIP_CSR9,TULIP_EE_ENABLE);
		(void)tulip_read32(p,TULIP_CSR9);
	}
	tulip_write32(p,TULIP_CSR9,TULIP_EE_ENABLE&~TULIP_EE_CS);
	return value;
}

int tulip_read_mac(tulip_private*p,uint8_t*address){
	uint8_t eeprom[26];
	unsigned offset;
	if(unlikely(!p||!address))RET(EINVAL);
	for(unsigned i=0;i<ARRAY_SIZE(eeprom)/2U;i++){
		uint16_t word=tulip_read_eeprom(p,i,6);
		eeprom[i*2U]=(uint8_t)word;
		eeprom[i*2U+1U]=(uint8_t)(word>>8);
	}
	offset=memcmp(eeprom,eeprom+16,8)==0?0U:20U;
	memcpy(address,eeprom+offset,6);
	return ethernet_address_valid(address)?0:EADDRNOTAVAIL;
}

static void tulip_queue_setup_frame(
	tulip_private*p,const uint8_t address[6]
){
	unsigned index=p->tx_next;
	unsigned setup_index=index;
	bool dummy=index!=0;
	tulip_desc*d=&p->tx_ring[index];
	uint8_t*frame;
	size_t offset=15U*12U;
	if(dummy){
		d->buffer1=0;
		d->length=tulip_cpu_to_le32(
			index==TULIP_TX_RING_SIZE-1?TULIP_DESC_RING_END:0
		);
		d->status=0;
		dma_sync_single_for_device(
			p->dma_dev,p->tx_ring_dma+index*sizeof(*d),sizeof(*d),DMA_BIDIRECTIONAL
		);
		index=(index+1U)%TULIP_TX_RING_SIZE;
		setup_index=index;
		d=&p->tx_ring[index];
	}
	frame=p->tx_buffers+setup_index*TULIP_BUFFER_SIZE;
	memset(frame,0xff,TULIP_SETUP_FRAME_SIZE);
	for(unsigned word=0;word<3;word++){
		frame[offset+word*4U]=address[word*2U];
		frame[offset+word*4U+1U]=address[word*2U+1U];
		frame[offset+word*4U+2U]=address[word*2U];
		frame[offset+word*4U+3U]=address[word*2U+1U];
	}
	dma_sync_single_for_device(
		p->dma_dev,p->tx_buffers_dma+setup_index*TULIP_BUFFER_SIZE,
		TULIP_SETUP_FRAME_SIZE,DMA_TO_DEVICE
	);
	d->buffer1=tulip_cpu_to_le32((uint32_t)(
		p->tx_buffers_dma+setup_index*TULIP_BUFFER_SIZE
	));
	d->length=tulip_cpu_to_le32(TULIP_DESC_SETUP|TULIP_DESC_IC|
		TULIP_SETUP_FRAME_SIZE|
		(setup_index==TULIP_TX_RING_SIZE-1?TULIP_DESC_RING_END:0));
	__atomic_thread_fence(__ATOMIC_RELEASE);
	d->status=tulip_cpu_to_le32(TULIP_DESC_OWN);
	dma_sync_single_for_device(
		p->dma_dev,p->tx_ring_dma+setup_index*sizeof(*d),sizeof(*d),DMA_BIDIRECTIONAL
	);
	if(dummy){
		d=&p->tx_ring[p->tx_next];
		d->status=tulip_cpu_to_le32(TULIP_DESC_OWN);
		dma_sync_single_for_device(
			p->dma_dev,p->tx_ring_dma+p->tx_next*sizeof(*d),sizeof(*d),DMA_BIDIRECTIONAL
		);
	}
	p->tx_next=(setup_index+1U)%TULIP_TX_RING_SIZE;
	p->tx_used+=dummy?2U:1U;
	if(p->tx_used>=TULIP_TX_RING_SIZE-1U)(void)netdev_tx_stop(p->netdev);
}

int tulip_alloc_rings(tulip_private*p){
	if(unlikely(!p))RET(EINVAL);
	p->rx_ring=dma_alloc_coherent(
		p->dma_dev,sizeof(*p->rx_ring)*TULIP_RX_RING_SIZE,&p->rx_ring_dma
	);
	p->tx_ring=dma_alloc_coherent(
		p->dma_dev,sizeof(*p->tx_ring)*TULIP_TX_RING_SIZE,&p->tx_ring_dma
	);
	p->rx_buffers=dma_alloc_coherent(
		p->dma_dev,TULIP_RX_RING_SIZE*TULIP_BUFFER_SIZE,&p->rx_buffers_dma
	);
	p->tx_buffers=dma_alloc_coherent(
		p->dma_dev,TULIP_TX_RING_SIZE*TULIP_BUFFER_SIZE,&p->tx_buffers_dma
	);
	if(!p->rx_ring||!p->tx_ring||!p->rx_buffers||!p->tx_buffers){
		tulip_free_rings(p);
		RET(ENOMEM);
	}
	if(
		(p->rx_ring_dma>>32)||(p->tx_ring_dma>>32)||
		(p->rx_buffers_dma>>32)||(p->tx_buffers_dma>>32)
	){
		tulip_free_rings(p);
		RET(ERANGE);
	}
	memzero(p->rx_ring,sizeof(*p->rx_ring)*TULIP_RX_RING_SIZE);
	memzero(p->tx_ring,sizeof(*p->tx_ring)*TULIP_TX_RING_SIZE);
	memzero(p->rx_buffers,TULIP_RX_RING_SIZE*TULIP_BUFFER_SIZE);
	memzero(p->tx_buffers,TULIP_TX_RING_SIZE*TULIP_BUFFER_SIZE);
	for(unsigned i=0;i<TULIP_RX_RING_SIZE;i++){
		tulip_desc*d=&p->rx_ring[i];
		d->length=tulip_cpu_to_le32(TULIP_BUFFER_SIZE|
			(i==TULIP_RX_RING_SIZE-1?TULIP_DESC_RING_END:0));
		d->buffer1=tulip_cpu_to_le32((uint32_t)(p->rx_buffers_dma+i*TULIP_BUFFER_SIZE));
		d->buffer2=tulip_cpu_to_le32((uint32_t)(p->rx_ring_dma+
			((i+1U)%TULIP_RX_RING_SIZE)*sizeof(*p->rx_ring)));
		d->status=tulip_cpu_to_le32(TULIP_DESC_OWN);
	}
	for(unsigned i=0;i<TULIP_TX_RING_SIZE;i++){
		tulip_desc*d=&p->tx_ring[i];
		d->buffer2=tulip_cpu_to_le32((uint32_t)(p->tx_ring_dma+
			((i+1U)%TULIP_TX_RING_SIZE)*sizeof(*p->tx_ring)));
		d->length=tulip_cpu_to_le32(i==TULIP_TX_RING_SIZE-1?TULIP_DESC_RING_END:0);
	}
	p->rx_next=p->tx_next=p->tx_clean=p->tx_used=0;
	dma_sync_single_for_device(p->dma_dev,p->rx_ring_dma,sizeof(*p->rx_ring)*TULIP_RX_RING_SIZE,DMA_BIDIRECTIONAL);
	dma_sync_single_for_device(p->dma_dev,p->tx_ring_dma,sizeof(*p->tx_ring)*TULIP_TX_RING_SIZE,DMA_BIDIRECTIONAL);
	dma_sync_single_for_device(p->dma_dev,p->rx_buffers_dma,TULIP_RX_RING_SIZE*TULIP_BUFFER_SIZE,DMA_FROM_DEVICE);
	dma_sync_single_for_device(p->dma_dev,p->tx_buffers_dma,TULIP_TX_RING_SIZE*TULIP_BUFFER_SIZE,DMA_TO_DEVICE);
	return 0;
}

void tulip_free_rings(tulip_private*p){
	if(!p)return;
	if(p->tx_buffers)dma_free_coherent(
		p->dma_dev,TULIP_TX_RING_SIZE*TULIP_BUFFER_SIZE,p->tx_buffers,p->tx_buffers_dma
	);
	if(p->rx_buffers)dma_free_coherent(
		p->dma_dev,TULIP_RX_RING_SIZE*TULIP_BUFFER_SIZE,p->rx_buffers,p->rx_buffers_dma
	);
	if(p->tx_ring)dma_free_coherent(
		p->dma_dev,sizeof(*p->tx_ring)*TULIP_TX_RING_SIZE,p->tx_ring,p->tx_ring_dma
	);
	if(p->rx_ring)dma_free_coherent(
		p->dma_dev,sizeof(*p->rx_ring)*TULIP_RX_RING_SIZE,p->rx_ring,p->rx_ring_dma
	);
	p->tx_buffers=p->rx_buffers=NULL;
	p->tx_ring=p->rx_ring=NULL;
	p->tx_buffers_dma=p->rx_buffers_dma=0;
	p->tx_ring_dma=p->rx_ring_dma=0;
}

int tulip_hw_start(tulip_private*p){
	uint32_t mode;
	if(unlikely(!p||!p->rx_ring||!p->tx_ring))RET(EINVAL);
	tulip_write32(p,TULIP_CSR0,1);
	(void)tulip_read32(p,TULIP_CSR0);
	usleep(100);
	tulip_write32(p,TULIP_CSR0,0);
	(void)tulip_read32(p,TULIP_CSR0);
	usleep(100);
	tulip_write32(p,TULIP_CSR3,(uint32_t)p->rx_ring_dma);
	tulip_write32(p,TULIP_CSR4,(uint32_t)p->tx_ring_dma);
	tulip_write32(p,TULIP_CSR5,0xffffffff);
	tulip_write32(p,TULIP_CSR7,0);
	CHKRET(tulip_media_init(p));
	tulip_queue_setup_frame(p,p->netdev->dev_addr);
	mode=p->media_mode|TULIP_MODE_ACCEPT_BCAST;
	if(p->netdev->flags&NETDEV_F_PROMISC)
		mode|=TULIP_MODE_PROMISC|TULIP_MODE_ACCEPT_MCAST;
	else if(p->netdev->flags&NETDEV_F_ALLMULTI)
		mode|=TULIP_MODE_ACCEPT_MCAST;
	tulip_write32(p,TULIP_CSR6,mode|TULIP_MODE_TX_ON);
	tulip_write32(p,TULIP_CSR1,0);
	tulip_write32(p,TULIP_CSR6,mode|TULIP_MODE_RX_ON|TULIP_MODE_TX_ON);
	tulip_write32(p,TULIP_CSR2,0);
	return 0;
}

void tulip_hw_stop(tulip_private*p){
	if(!p||!p->io)return;
	tulip_write32(p,TULIP_CSR7,0);
	tulip_write32(p,TULIP_CSR6,0);
	tulip_write32(p,TULIP_CSR5,0xffffffff);
}

static bool tulip_wait_rxtx_stopped(tulip_private*p){
	for(unsigned retry=0;retry<130U;retry++){
		uint32_t status=tulip_read32(p,TULIP_CSR5);
		if(!(status&(TULIP_STATUS_TX_STATE_MASK|TULIP_STATUS_RX_STATE_MASK)))return true;
		usleep(10);
	}
	return false;
}

void tulip_restart_rxtx_locked(tulip_private*p,bool underflow){
	uint32_t control;
	if(unlikely(!p||!p->io))return;
	control=tulip_read32(p,TULIP_CSR6);
	if(underflow){
		if((control&TULIP_MODE_TX_FIFO_MASK)!=TULIP_MODE_TX_FIFO_MASK)
			control+=0x00004000U;
		else control|=TULIP_MODE_TX_STORE;
	}
	tulip_write32(p,TULIP_CSR6,control&~(TULIP_MODE_RX_ON|TULIP_MODE_TX_ON));
	(void)tulip_read32(p,TULIP_CSR6);
	(void)tulip_wait_rxtx_stopped(p);
	usleep(5);
	tulip_write32(p,TULIP_CSR6,control|TULIP_MODE_RX_ON);
	(void)tulip_read32(p,TULIP_CSR6);
	tulip_write32(p,TULIP_CSR6,control|TULIP_MODE_RX_ON|TULIP_MODE_TX_ON);
	(void)tulip_read32(p,TULIP_CSR6);
	tulip_write32(p,TULIP_CSR1,0);
	tulip_write32(p,TULIP_CSR2,0);
}

int tulip_quiesce_dma(tulip_private*p){
	bool stopped;
	uint16_t command;
	if(unlikely(!p||!p->pdev))RET(EINVAL);
	tulip_hw_stop(p);
	stopped=tulip_wait_rxtx_stopped(p);
	pci_clear_master(p->pdev);
	CHKRET(pci_read_config_word(p->pdev,PCI_COMMAND,&command));
	if(command&PCI_COMMAND_MASTER)RET(EBUSY);
	return stopped?0:ETIMEDOUT;
}

void tulip_tx_reclaim_locked(tulip_private*p){
	bool freed=false;
	while(p->tx_used){
		tulip_desc*d=&p->tx_ring[p->tx_clean];
		uint32_t control;
		uint32_t descriptor_status;
		dma_sync_single_for_cpu(
			p->dma_dev,p->tx_ring_dma+p->tx_clean*sizeof(*d),sizeof(*d),DMA_BIDIRECTIONAL
		);
		descriptor_status=tulip_le32_to_cpu(d->status);
		if(descriptor_status&TULIP_DESC_OWN)break;
		control=tulip_le32_to_cpu(d->length);
		if(descriptor_status&TULIP_DESC_TX_ERROR&&
			(control&(TULIP_DESC_FIRST|TULIP_DESC_LAST))==
				(TULIP_DESC_FIRST|TULIP_DESC_LAST)
		){
			uintn_t stat_flags=spinlock_lock_irqsave(&p->netdev->lock);
			p->netdev->stats.tx_errors++;
			spinlock_unlock_irqrestore(&p->netdev->lock,stat_flags);
		}
		d->status=tulip_cpu_to_le32(0);
		d->buffer1=0;
		dma_sync_single_for_device(
			p->dma_dev,p->tx_ring_dma+p->tx_clean*sizeof(*d),sizeof(*d),DMA_BIDIRECTIONAL
		);
		p->tx_clean=(p->tx_clean+1U)%TULIP_TX_RING_SIZE;
		p->tx_used--;
		freed=true;
	}
	if(freed)(void)netdev_tx_wake(p->netdev);
}

int tulip_program_mac(tulip_private*p,const uint8_t address[6]){
	if(unlikely(!p||!address))RET(EINVAL);
	for(unsigned i=0;i<TULIP_WAIT_TX_LOOPS;i++){
		uintn_t flags=spinlock_lock_irqsave(&p->lock);
		unsigned required=p->tx_next?2U:1U;
		if(!p->running){
			spinlock_unlock_irqrestore(&p->lock,flags);
			RET(ENETDOWN);
		}
		tulip_tx_reclaim_locked(p);
		if(p->tx_used+required<TULIP_TX_RING_SIZE){
			tulip_queue_setup_frame(p,address);
			tulip_write32(p,TULIP_CSR1,0);
			spinlock_unlock_irqrestore(&p->lock,flags);
			return 0;
		}
		spinlock_unlock_irqrestore(&p->lock,flags);
		usleep(i>20?5:1);
	}
	RET(ETIMEDOUT);
}

bool tulip_rx_process(tulip_private*p){
	bool more=false;
	for(unsigned budget=0;budget<TULIP_RX_BUDGET;budget++){
		uint32_t status,length;
		uint8_t*packet;
		unsigned index;
		uintn_t flags=spinlock_lock_irqsave(&p->lock);
		if(!p->running){
			spinlock_unlock_irqrestore(&p->lock,flags);
			break;
		}
		index=p->rx_next;
		dma_sync_single_for_cpu(
			p->dma_dev,p->rx_ring_dma+index*sizeof(*p->rx_ring),sizeof(*p->rx_ring),DMA_BIDIRECTIONAL
		);
		status=tulip_le32_to_cpu(p->rx_ring[index].status);
		if(status&TULIP_DESC_OWN){
			spinlock_unlock_irqrestore(&p->lock,flags);
			break;
		}
		length=(status&TULIP_DESC_RX_LENGTH_MASK)>>16;
		packet=p->rx_buffers+index*TULIP_BUFFER_SIZE;
		dma_sync_single_for_cpu(
			p->dma_dev,p->rx_buffers_dma+index*TULIP_BUFFER_SIZE,TULIP_BUFFER_SIZE,DMA_FROM_DEVICE
		);
		if((status&TULIP_DESC_RX_ERROR)||length<18U||length-4U>p->netdev->mtu+TULIP_ETH_HLEN){
			uintn_t stat_flags=spinlock_lock_irqsave(&p->netdev->lock);
			p->netdev->stats.rx_errors++;
			spinlock_unlock_irqrestore(&p->netdev->lock,stat_flags);
		}else{
			spinlock_unlock_irqrestore(&p->lock,flags);
			(void)ethernet_receive(p->netdev,packet,length-4U);
			flags=spinlock_lock_irqsave(&p->lock);
		}
		p->rx_ring[index].status=tulip_cpu_to_le32(TULIP_DESC_OWN);
		dma_sync_single_for_device(
			p->dma_dev,p->rx_ring_dma+index*sizeof(*p->rx_ring),sizeof(*p->rx_ring),DMA_BIDIRECTIONAL
		);
		p->rx_next=(index+1U)%TULIP_RX_RING_SIZE;
		spinlock_unlock_irqrestore(&p->lock,flags);
	}
	{
		uintn_t flags=spinlock_lock_irqsave(&p->lock);
		if(p->running){
			dma_sync_single_for_cpu(
				p->dma_dev,p->rx_ring_dma+p->rx_next*sizeof(*p->rx_ring),sizeof(*p->rx_ring),DMA_BIDIRECTIONAL
			);
			more=!(tulip_le32_to_cpu(p->rx_ring[p->rx_next].status)&TULIP_DESC_OWN);
		}
		spinlock_unlock_irqrestore(&p->lock,flags);
	}
	return more;
}

int tulip_tx_start_locked(tulip_private*p,const void*packet,size_t length){
	size_t wire_length=length<60U?60U:length;
	uint8_t*buffer;
	unsigned index;
	tulip_desc*d;
	if(unlikely(!p||!packet||length<TULIP_ETH_HLEN||length>p->netdev->mtu+TULIP_ETH_HLEN))RET(EINVAL);
	if(p->tx_used>=TULIP_TX_RING_SIZE-1U){
		(void)netdev_tx_stop(p->netdev);
		RET(ENOSPC);
	}
	index=p->tx_next;
	d=&p->tx_ring[index];
	buffer=p->tx_buffers+index*TULIP_BUFFER_SIZE;
	memcpy(buffer,packet,length);
	if(wire_length>length)memzero(buffer+length,wire_length-length);
	dma_sync_single_for_device(
		p->dma_dev,p->tx_buffers_dma+index*TULIP_BUFFER_SIZE,wire_length,DMA_TO_DEVICE
	);
	d->buffer1=tulip_cpu_to_le32((uint32_t)(p->tx_buffers_dma+index*TULIP_BUFFER_SIZE));
	d->length=tulip_cpu_to_le32(TULIP_DESC_INTERRUPT|TULIP_DESC_FIRST|TULIP_DESC_LAST|wire_length|
		(index==TULIP_TX_RING_SIZE-1U?TULIP_DESC_RING_END:0));
	__atomic_thread_fence(__ATOMIC_RELEASE);
	d->status=tulip_cpu_to_le32(TULIP_DESC_OWN);
	dma_sync_single_for_device(
		p->dma_dev,p->tx_ring_dma+index*sizeof(*d),sizeof(*d),DMA_BIDIRECTIONAL
	);
	p->tx_next=(index+1U)%TULIP_TX_RING_SIZE;
	p->tx_used++;
	if(p->tx_used>=TULIP_TX_RING_SIZE-1U)(void)netdev_tx_stop(p->netdev);
	tulip_write32(p,TULIP_CSR1,0);
	return 0;
}
