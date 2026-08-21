/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Intel 8255x command, receive and transmit engine. */

#define TAG "e100"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<net/if_arp.h>
#include<kernel/core/kernel.h>
#include<kernel/net/ethernet.h>
#include<kernel/core/log.h>
#include<kernel/soc/dma.h>
#include<platform.h>
#include"e100.h"

#define E100_RUS_MASK 0x3cU

static void e100_flush(e100_private*p){
	(void)e100_read8(p,E100_SCB_STATUS);
}

static int e100_wait_scb(e100_private*p){
	for(unsigned i=0;i<E100_WAIT_SCB_LOOPS;i++){
		if(!e100_read8(p,E100_SCB_CMD_LO))return 0;
		if(i>20)usleep(5);
	}
	RET(ETIMEDOUT);
}

static void e100_issue_cmd_ready(e100_private*p,uint8_t command,dma_addr_t address){
	if(command!=E100_CUC_RESUME)e100_write32(p,E100_SCB_GEN_PTR,(uint32_t)address);
	e100_write8(p,E100_SCB_CMD_LO,command);
}

static int e100_exec_cmd(e100_private*p,uint8_t command,dma_addr_t address){
	CHKRET(e100_wait_scb(p));
	e100_issue_cmd_ready(p,command,address);
	return 0;
}

static void e100_hw_reset(e100_private*p){
	e100_write32(p,E100_PORT,E100_PORT_SELECTIVE_RESET);
	e100_flush(p);
	usleep(20);
	e100_write32(p,E100_PORT,E100_PORT_RESET);
	e100_flush(p);
	usleep(20);
	e100_write8(p,E100_SCB_CMD_HI,E100_IRQ_DISABLE);
	e100_flush(p);
}

static void e100_eeprom_clock(e100_private*p,uint8_t control){
	e100_write8(p,E100_EEPROM_CTRL,control);
	e100_flush(p);
	usleep(1);
}

static uint16_t e100_eeprom_read_word(e100_private*p,unsigned address){
	uint32_t command=(E100_EEPROM_READ<<E100_EEPROM_ADDR_BITS)|address;
	uint16_t value=0;
	e100_eeprom_clock(p,E100_EEPROM_CS|E100_EEPROM_SK);
	for(int bit=8;bit>=0;bit--){
		uint8_t control=E100_EEPROM_CS|
			((command&(1U<<bit))?E100_EEPROM_DI:0);
		e100_eeprom_clock(p,control);
		e100_eeprom_clock(p,control|E100_EEPROM_SK);
	}
	for(unsigned bit=0;bit<16;bit++){
		e100_eeprom_clock(p,E100_EEPROM_CS);
		e100_eeprom_clock(p,E100_EEPROM_CS|E100_EEPROM_SK);
		value=(uint16_t)((value<<1)|
			((e100_read8(p,E100_EEPROM_CTRL)&E100_EEPROM_DO)?1U:0U));
	}
	e100_eeprom_clock(p,0);
	return value;
}

int e100_read_mac(e100_private*p,uint8_t mac[6]){
	for(unsigned word=0;word<3;word++){
		uint16_t value=e100_eeprom_read_word(p,word);
		mac[word*2]=(uint8_t)value;
		mac[word*2+1]=(uint8_t)(value>>8);
	}
	if(!ethernet_address_valid(mac))RET(EADDRNOTAVAIL);
	return 0;
}

static void e100_init_rings(e100_private*p){
	memzero(p->rx_ring,E100_RX_RING_SIZE*E100_RX_STRIDE);
	memzero(p->tx_ring,sizeof(*p->tx_ring)*E100_TX_RING_SIZE);
	memzero(p->tx_buffers,E100_TX_RING_SIZE*E100_BUFFER_SIZE);
	for(unsigned i=0;i<E100_RX_RING_SIZE;i++){
		e100_rfd*rfd=e100_rx_rfd(p,i);
		dma_addr_t next=p->rx_ring_dma+((i+1U)%E100_RX_RING_SIZE)*E100_RX_STRIDE;
		rfd->link=e100_cpu_to_le32((uint32_t)next);
		rfd->rbd=e100_cpu_to_le32(UINT32_MAX);
		rfd->size=e100_cpu_to_le16(E100_BUFFER_SIZE);
	}
	e100_rx_rfd(p,E100_RX_RING_SIZE-1U)->command=e100_cpu_to_le16(E100_CB_EL);
	for(unsigned i=0;i<E100_TX_RING_SIZE;i++){
		e100_cb*cb=&p->tx_ring[i];
		cb->link=e100_cpu_to_le32((uint32_t)(p->tx_ring_dma+
			((i+1U)%E100_TX_RING_SIZE)*sizeof(*cb)));
	}
	p->rx_next=p->tx_next=p->tx_clean=p->tx_used=0;
	dma_sync_single_for_device(
		p->dma_dev,p->rx_ring_dma,E100_RX_RING_SIZE*E100_RX_STRIDE,
		DMA_BIDIRECTIONAL
	);
	dma_sync_single_for_device(
		p->dma_dev,p->tx_ring_dma,sizeof(*p->tx_ring)*E100_TX_RING_SIZE,
		DMA_BIDIRECTIONAL
	);
	dma_sync_single_for_device(
		p->dma_dev,p->tx_buffers_dma,E100_TX_RING_SIZE*E100_BUFFER_SIZE,
		DMA_TO_DEVICE
	);
}

int e100_alloc_buffers(e100_private*p){
	if(unlikely(!p))RET(EINVAL);
	p->rx_ring=dma_alloc_coherent(
		p->dma_dev,E100_RX_RING_SIZE*E100_RX_STRIDE,&p->rx_ring_dma
	);
	p->tx_ring=dma_alloc_coherent(
		p->dma_dev,sizeof(*p->tx_ring)*E100_TX_RING_SIZE,&p->tx_ring_dma
	);
	p->tx_buffers=dma_alloc_coherent(
		p->dma_dev,E100_TX_RING_SIZE*E100_BUFFER_SIZE,&p->tx_buffers_dma
	);
	if(!p->rx_ring||!p->tx_ring||!p->tx_buffers){
		e100_free_buffers(p);
		RET(ENOMEM);
	}
	if(
		(p->rx_ring_dma>>32)||
		(p->tx_ring_dma>>32)||(p->tx_buffers_dma>>32)
	){
		e100_free_buffers(p);
		RET(ERANGE);
	}
	e100_init_rings(p);
	return 0;
}

void e100_free_buffers(e100_private*p){
	if(!p)return;
	if(p->tx_buffers)dma_free_coherent(
		p->dma_dev,E100_TX_RING_SIZE*E100_BUFFER_SIZE,
		p->tx_buffers,p->tx_buffers_dma
	);
	if(p->tx_ring)dma_free_coherent(
		p->dma_dev,sizeof(*p->tx_ring)*E100_TX_RING_SIZE,
		p->tx_ring,p->tx_ring_dma
	);
	if(p->rx_ring)dma_free_coherent(
		p->dma_dev,E100_RX_RING_SIZE*E100_RX_STRIDE,
		p->rx_ring,p->rx_ring_dma
	);
	p->tx_buffers=NULL;
	p->tx_ring=NULL;
	p->rx_ring=NULL;
	p->tx_buffers_dma=p->tx_ring_dma=0;
	p->rx_ring_dma=0;
}

static int e100_wait_cb(e100_private*p,e100_cb*cb){
	for(unsigned i=0;i<E100_WAIT_CB_LOOPS;i++){
		dma_sync_single_for_cpu(
			p->dma_dev,p->tx_ring_dma+(uint8_t*)cb-(uint8_t*)p->tx_ring,
			sizeof(*cb),DMA_BIDIRECTIONAL
		);
		if(e100_le16_to_cpu(cb->status)&E100_CB_COMPLETE)
			return e100_le16_to_cpu(cb->status)&E100_CB_OK?0:EIO;
		usleep(i>20?5:1);
	}
	RET(ETIMEDOUT);
}

static int e100_wait_tx_idle(e100_private*p){
	for(unsigned i=0;i<E100_WAIT_CB_LOOPS;i++){
		bool busy;
		uintn_t flags=spinlock_lock_irqsave(&p->lock);
		e100_tx_reclaim_locked(p);
		busy=p->tx_used!=0;
		spinlock_unlock_irqrestore(&p->lock,flags);
		if(!busy)return 0;
		usleep(i>20?5:1);
	}
	RET(ETIMEDOUT);
}

static void e100_build_config(uint8_t config[24],uint32_t flags){
	/* Byte layout from Linux e100_configure(), using the common 82557
	 * baseline shared by QEMU's i8255x models. */
	static const uint8_t baseline[22]={
		0x16,0x08,0x00,0x00,0x00,0x00,0x32,0x07,
		0x01,0x00,0x2e,0x00,0x60,0x00,0xf2,0x48,
		0x00,0x40,0xf2,0x82,0x3f,0x05,
	};
	memzero(config,24);
	memcpy(config,baseline,sizeof(baseline));
	if(flags&NETDEV_F_PROMISC){
		config[6]|=0x80U;
		config[7]&=~0x01U;
		config[15]|=0x01U;
	}
	if(flags&NETDEV_F_ALLMULTI)config[21]|=0x08U;
}

static int e100_program_rx_mode_command(e100_private*p,uint32_t flags){
	e100_cb*cb;
	dma_addr_t address;
	uintn_t lock_flags;
	int r;
	if(unlikely(!p||!p->tx_ring))RET(EINVAL);
	CHKRET(e100_wait_tx_idle(p));
	lock_flags=spinlock_lock_irqsave(&p->lock);
	cb=&p->tx_ring[p->tx_next];
	address=p->tx_ring_dma+p->tx_next*sizeof(*cb);
	memzero(cb,sizeof(*cb));
	cb->link=e100_cpu_to_le32(UINT32_MAX);
	e100_build_config(cb->u.config,flags);
	cb->command=e100_cpu_to_le16(E100_CB_CONFIG|E100_CB_S);
	dma_sync_single_for_device(p->dma_dev,address,sizeof(*cb),DMA_BIDIRECTIONAL);
	r=e100_exec_cmd(p,E100_CUC_START,address);
	spinlock_unlock_irqrestore(&p->lock,lock_flags);
	if(!r)r=e100_wait_cb(p,cb);
	if(r)e100_hw_reset(p);
	lock_flags=spinlock_lock_irqsave(&p->lock);
	memzero(cb,sizeof(*cb));
	cb->link=e100_cpu_to_le32((uint32_t)(
		p->tx_ring_dma+((p->tx_next+1U)%E100_TX_RING_SIZE)*sizeof(*cb)
	));
	dma_sync_single_for_device(p->dma_dev,address,sizeof(*cb),DMA_BIDIRECTIONAL);
	spinlock_unlock_irqrestore(&p->lock,lock_flags);
	return r;
}

int e100_program_mac(e100_private*p,const uint8_t address[6]){
	e100_cb*cb;
	dma_addr_t command_dma;
	uintn_t flags;
	int r;
	if(unlikely(!p||!p->tx_ring||!address))RET(EINVAL);
	CHKRET(e100_wait_tx_idle(p));
	flags=spinlock_lock_irqsave(&p->lock);
	cb=&p->tx_ring[p->tx_next];
	command_dma=p->tx_ring_dma+p->tx_next*sizeof(*cb);
	memzero(cb,sizeof(*cb));
	cb->link=e100_cpu_to_le32(UINT32_MAX);
	memcpy(cb->u.iaaddr,address,6);
	cb->command=e100_cpu_to_le16(E100_CB_IAADDR|E100_CB_S);
	dma_sync_single_for_device(p->dma_dev,command_dma,sizeof(*cb),DMA_BIDIRECTIONAL);
	r=e100_exec_cmd(p,E100_CUC_START,command_dma);
	spinlock_unlock_irqrestore(&p->lock,flags);
	if(!r)r=e100_wait_cb(p,cb);
	if(r)e100_hw_reset(p);
	flags=spinlock_lock_irqsave(&p->lock);
	memzero(cb,sizeof(*cb));
	cb->link=e100_cpu_to_le32((uint32_t)(
		p->tx_ring_dma+((p->tx_next+1U)%E100_TX_RING_SIZE)*sizeof(*cb)
	));
	dma_sync_single_for_device(p->dma_dev,command_dma,sizeof(*cb),DMA_BIDIRECTIONAL);
	spinlock_unlock_irqrestore(&p->lock,flags);
	return r;
}

static int e100_hw_start_flags(e100_private*p,uint32_t flags){
	int r;
	if(unlikely(!p||!p->netdev||!p->rx_ring||!p->tx_ring))RET(EINVAL);
	e100_hw_reset(p);
	e100_write8(p,E100_SCB_STAT_ACK,UINT8_MAX);
	CHKRET(e100_exec_cmd(p,E100_CUC_LOAD_BASE,0));
	CHKRET(e100_exec_cmd(p,E100_RUC_LOAD_BASE,0));
	if((r=e100_program_mac(p,p->netdev->dev_addr))!=0)return r;
	if((r=e100_program_rx_mode_command(p,flags))!=0)return r;
	e100_init_rings(p);
	CHKRET(e100_exec_cmd(p,E100_RUC_START,p->rx_ring_dma));
	e100_write8(p,E100_SCB_CMD_HI,E100_IRQ_DISABLE);
	e100_flush(p);
	return 0;
}

int e100_hw_start(e100_private*p){
	return e100_hw_start_flags(p,p&&p->netdev?p->netdev->flags:0);
}

int e100_program_rx_mode(e100_private*p,uint32_t flags){
	int r,recover;
	if(unlikely(!p||!p->netdev||!p->tx_ring))RET(EINVAL);
	r=e100_program_rx_mode_command(p,flags);
	if(!r)return 0;
	recover=e100_hw_start_flags(p,p->netdev->flags);
	if(recover){
		uintn_t lock_flags=spinlock_lock_irqsave(&p->lock);
		p->running=false;
		spinlock_unlock_irqrestore(&p->lock,lock_flags);
		(void)netdev_set_carrier(p->netdev,false);
		log_error("e100 receive-mode recovery failed: %s",strerror(recover));
	}else{
		uintn_t lock_flags=spinlock_lock_irqsave(&p->lock);
		if(p->running&&!p->stopping){
			e100_write8(p,E100_SCB_CMD_HI,E100_IRQ_ENABLE);
			e100_flush(p);
		}
		spinlock_unlock_irqrestore(&p->lock,lock_flags);
	}
	return r;
}

int e100_quiesce_dma(e100_private*p){
	uint16_t command;
	if(unlikely(!p||!p->pdev))RET(EINVAL);
	e100_hw_reset(p);
	pci_clear_master(p->pdev);
	CHKRET(pci_read_config_word(p->pdev,PCI_COMMAND,&command));
	return command&PCI_COMMAND_MASTER?EBUSY:0;
}

void e100_tx_reclaim_locked(e100_private*p){
	bool freed=false;
	while(p->tx_used){
		e100_cb*cb=&p->tx_ring[p->tx_clean];
		uint16_t status;
		dma_sync_single_for_cpu(
			p->dma_dev,p->tx_ring_dma+p->tx_clean*sizeof(*cb),
			sizeof(*cb),DMA_BIDIRECTIONAL
		);
		status=e100_le16_to_cpu(cb->status);
		if(!(status&E100_CB_COMPLETE))break;
		if(!(status&E100_CB_OK)){
			uintn_t stat_flags=spinlock_lock_irqsave(&p->netdev->lock);
			p->netdev->stats.tx_errors++;
			spinlock_unlock_irqrestore(&p->netdev->lock,stat_flags);
		}
		cb->status=0;
		cb->command=0;
		dma_sync_single_for_device(
			p->dma_dev,p->tx_ring_dma+p->tx_clean*sizeof(*cb),
			sizeof(*cb),DMA_BIDIRECTIONAL
		);
		p->tx_clean=(p->tx_clean+1U)%E100_TX_RING_SIZE;
		p->tx_used--;
		freed=true;
	}
	if(freed)(void)netdev_tx_wake(p->netdev);
}

static void e100_rx_error(e100_private*p){
	uintn_t flags=spinlock_lock_irqsave(&p->netdev->lock);
	p->netdev->stats.rx_errors++;
	spinlock_unlock_irqrestore(&p->netdev->lock,flags);
}

void e100_rx_process(e100_private*p){
	uintn_t flags;
	int restart=0;
	for(unsigned budget=0;budget<E100_RX_BUDGET;budget++){
		e100_rfd*rfd=e100_rx_rfd(p,p->rx_next);
		uint16_t status,length;
		uint8_t*packet;
		flags=spinlock_lock_irqsave(&p->lock);
		if(!p->running){
			spinlock_unlock_irqrestore(&p->lock,flags);
			break;
		}
		dma_sync_single_for_cpu(
			p->dma_dev,p->rx_ring_dma+p->rx_next*E100_RX_STRIDE,
			E100_RX_STRIDE,DMA_BIDIRECTIONAL
		);
		status=e100_le16_to_cpu(rfd->status);
		if(!(status&E100_CB_COMPLETE)){
			spinlock_unlock_irqrestore(&p->lock,flags);
			break;
		}
		length=e100_le16_to_cpu(rfd->actual_size)&0x3fffU;
		packet=e100_rx_buffer(p,p->rx_next);
		spinlock_unlock_irqrestore(&p->lock,flags);
		if((status&E100_CB_OK)&&length>=E100_ETH_HLEN&&
			length<=p->netdev->mtu+E100_ETH_HLEN)
			(void)ethernet_receive(p->netdev,packet,length);
		else e100_rx_error(p);
		flags=spinlock_lock_irqsave(&p->lock);
		if(p->running){
			rfd->status=0;
			rfd->actual_size=0;
			dma_sync_single_for_device(
				p->dma_dev,p->rx_ring_dma+p->rx_next*E100_RX_STRIDE,
				E100_RX_STRIDE,DMA_BIDIRECTIONAL
			);
			p->rx_next=(p->rx_next+1U)%E100_RX_RING_SIZE;
		}
		spinlock_unlock_irqrestore(&p->lock,flags);
	}
	flags=spinlock_lock_irqsave(&p->lock);
	if(p->running&&(e100_read8(p,E100_SCB_STATUS)&E100_RUS_MASK)==E100_SCB_RUS_NO_RES){
		restart=e100_exec_cmd(
			p,E100_RUC_START,p->rx_ring_dma+p->rx_next*E100_RX_STRIDE
		);
		if(restart)p->running=false;
	}
	spinlock_unlock_irqrestore(&p->lock,flags);
	if(restart){
		(void)netdev_set_carrier(p->netdev,false);
		log_error("e100 receive-unit restart failed: %s",strerror(restart));
	}
}

int e100_xmit(e100_private*p,const void*packet,size_t length){
	e100_cb*cb,*previous;
	uintn_t flags;
	int r;
	if(unlikely(!p||!packet||length<E100_ETH_HLEN||length>p->netdev->mtu+E100_ETH_HLEN))RET(EINVAL);
	flags=spinlock_lock_irqsave(&p->lock);
	if(!p->running){
		spinlock_unlock_irqrestore(&p->lock,flags);
		RET(ENETDOWN);
	}
	e100_tx_reclaim_locked(p);
	if(p->tx_used>=E100_TX_RING_SIZE-1U){
		(void)netdev_tx_stop(p->netdev);
		spinlock_unlock_irqrestore(&p->lock,flags);
		RET(ENOSPC);
	}
	if((r=e100_wait_scb(p))!=0){
		spinlock_unlock_irqrestore(&p->lock,flags);
		return r;
	}
	cb=&p->tx_ring[p->tx_next];
	memcpy(p->tx_buffers+p->tx_next*E100_BUFFER_SIZE,packet,length);
	cb->status=0;
	cb->command=e100_cpu_to_le16(E100_CB_TX|E100_CB_TX_SF|E100_CB_S|E100_CB_I);
	cb->u.tcb.tbd_array=e100_cpu_to_le32((uint32_t)(
		p->tx_ring_dma+p->tx_next*sizeof(*cb)+offsetof(e100_cb,u.tcb.tbd)
	));
	cb->u.tcb.byte_count=0;
	cb->u.tcb.threshold=0xe0;
	cb->u.tcb.tbd_count=1;
	cb->u.tcb.tbd.buffer_addr=e100_cpu_to_le32((uint32_t)(
		p->tx_buffers_dma+p->tx_next*E100_BUFFER_SIZE
	));
	cb->u.tcb.tbd.size=e100_cpu_to_le16((uint16_t)length);
	cb->u.tcb.tbd.eol=0;
	previous=p->tx_used?&p->tx_ring[(p->tx_next+E100_TX_RING_SIZE-1U)%E100_TX_RING_SIZE]:NULL;
	dma_sync_single_for_device(
		p->dma_dev,p->tx_buffers_dma+p->tx_next*E100_BUFFER_SIZE,
		E100_BUFFER_SIZE,DMA_TO_DEVICE
	);
	dma_sync_single_for_device(
		p->dma_dev,p->tx_ring_dma+p->tx_next*sizeof(*cb),
		sizeof(*cb),DMA_BIDIRECTIONAL
	);
	__atomic_thread_fence(__ATOMIC_RELEASE);
	if(previous){
		previous->command=e100_cpu_to_le16(
			e100_le16_to_cpu(previous->command)&~E100_CB_S
		);
		dma_sync_single_for_device(
			p->dma_dev,p->tx_ring_dma+((uint8_t*)previous-(uint8_t*)p->tx_ring),
			sizeof(*previous),DMA_BIDIRECTIONAL
		);
		e100_issue_cmd_ready(p,E100_CUC_RESUME,0);
	}else e100_issue_cmd_ready(p,E100_CUC_START,p->tx_ring_dma+p->tx_next*sizeof(*cb));
	p->tx_next=(p->tx_next+1U)%E100_TX_RING_SIZE;
	p->tx_used++;
	if(p->tx_used>=E100_TX_RING_SIZE-1U)(void)netdev_tx_stop(p->netdev);
	spinlock_unlock_irqrestore(&p->lock,flags);
	return 0;
}
