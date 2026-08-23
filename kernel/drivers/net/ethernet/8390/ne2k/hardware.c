/* SPDX-License-Identifier: GPL-2.0-only */

#define TAG "ne2k"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/net/ethernet.h>
#include<platform.h>
#include"ne2k.h"

static int ne2k_wait_reset(ne2k_private*p){
	for(unsigned i=0;i<1000;i++){
		if(ne2k_read8(p,NE2K_ISR)&NE2K_ISR_RESET)return 0;
		usleep(10);
	}
	RET(ETIMEDOUT);
}

static void ne2k_reset(ne2k_private*p){
	uint8_t latch=ne2k_read8(p,NE2K_RESET);
	ne2k_write8(p,NE2K_RESET,latch);
}

static void ne2k_store_value(uint8_t*buffer,size_t length,size_t offset,uint32_t value,unsigned width){
	for(unsigned i=0;i<width&&offset+i<length;i++)buffer[offset+i]=(uint8_t)(value>>(i*8U));
}

static size_t ne2k_transfer_length(ne2k_data_mode mode,size_t length){
	return mode==NE2K_DATA_32_ONLY?(length+3U)&~3U:length;
}

static void ne2k_data_read(
	ne2k_private*p,uint8_t*buffer,size_t length,size_t transfer_length,ne2k_data_mode mode
){
	size_t offset=0;
	if(mode==NE2K_DATA_32_ONLY){
		for(;offset<transfer_length;offset+=sizeof(uint32_t))
			ne2k_store_value(buffer,length,offset,mmio_read32(p->io+NE2K_DATA_PORT),sizeof(uint32_t));
		return;
	}
	if(mode==NE2K_DATA_32){
		for(;offset+sizeof(uint32_t)<=length;offset+=sizeof(uint32_t)){
			uint32_t value=mmio_read32(p->io+NE2K_DATA_PORT);
			ne2k_store_value(buffer,length,offset,value,sizeof(value));
		}
		if(offset+sizeof(uint16_t)<=length){
			uint16_t value=mmio_read16(p->io+NE2K_DATA_PORT);
			ne2k_store_value(buffer,length,offset,value,sizeof(value));
			offset+=sizeof(value);
		}
	}else if(mode==NE2K_DATA_16){
		for(;offset+sizeof(uint16_t)<=length;offset+=sizeof(uint16_t))
			ne2k_store_value(buffer,length,offset,mmio_read16(p->io+NE2K_DATA_PORT),sizeof(uint16_t));
	}
	for(;offset<length;offset++)buffer[offset]=mmio_read8(p->io+NE2K_DATA_PORT);
}

static uint32_t ne2k_data_value(const uint8_t*buffer,size_t length,size_t offset,unsigned width){
	uint32_t value=0;
	for(unsigned i=0;i<width&&offset+i<length;i++)value|=(uint32_t)buffer[offset+i]<<(i*8U);
	return value;
}

static void ne2k_data_write(
	ne2k_private*p,const uint8_t*buffer,size_t length,size_t transfer_length,ne2k_data_mode mode
){
	size_t offset=0;
	if(mode==NE2K_DATA_32_ONLY){
		for(;offset<transfer_length;offset+=sizeof(uint32_t))
			mmio_write32(p->io+NE2K_DATA_PORT,ne2k_data_value(buffer,length,offset,sizeof(uint32_t)));
		return;
	}
	if(mode==NE2K_DATA_32){
		for(;offset+sizeof(uint32_t)<=transfer_length;offset+=sizeof(uint32_t))
			mmio_write32(p->io+NE2K_DATA_PORT,ne2k_data_value(buffer,length,offset,sizeof(uint32_t)));
		if(offset+sizeof(uint16_t)<=transfer_length){
			mmio_write16(p->io+NE2K_DATA_PORT,(uint16_t)ne2k_data_value(buffer,length,offset,sizeof(uint16_t)));
			offset+=sizeof(uint16_t);
		}
	}else if(mode==NE2K_DATA_16){
		for(;offset+sizeof(uint16_t)<=transfer_length;offset+=sizeof(uint16_t))
			mmio_write16(p->io+NE2K_DATA_PORT,(uint16_t)ne2k_data_value(buffer,length,offset,sizeof(uint16_t)));
	}
	for(;offset<transfer_length;offset++)
		mmio_write8(p->io+NE2K_DATA_PORT,offset<length?buffer[offset]:0);
}

static int ne2k_remote_dma_width_locked(
	ne2k_private*p,uint16_t address,void*buffer,size_t length,bool write,ne2k_data_mode mode
){
	uint8_t*bytes=buffer;
	uint8_t command;
	size_t transfer_length;
	if(unlikely(!p||!buffer||!length||length>UINT16_MAX))RET(EINVAL);
	transfer_length=ne2k_transfer_length(mode,length);
	if(unlikely(
		transfer_length<length||transfer_length>UINT16_MAX||address>UINT16_MAX-(transfer_length-1U)
	))RET(EINVAL);
	ne2k_write8(p,NE2K_RSAR0,(uint8_t)address);
	ne2k_write8(p,NE2K_RSAR1,(uint8_t)(address>>8));
	ne2k_write8(p,NE2K_RBCR0,(uint8_t)transfer_length);
	ne2k_write8(p,NE2K_RBCR1,(uint8_t)(transfer_length>>8));
	ne2k_write8(p,NE2K_ISR,NE2K_ISR_RDC);
	command=(uint8_t)(NE2K_CMD_START|(write?NE2K_CMD_RWRITE:NE2K_CMD_RREAD));
	ne2k_write8(p,NE2K_CMD,command);
	if(write)ne2k_data_write(p,bytes,length,transfer_length,mode);
	else ne2k_data_read(p,bytes,length,transfer_length,mode);
	for(unsigned i=0;i<10000;i++){
		if(ne2k_read8(p,NE2K_ISR)&NE2K_ISR_RDC){
			ne2k_write8(p,NE2K_ISR,NE2K_ISR_RDC);
			ne2k_write8(p,NE2K_CMD,NE2K_CMD_START|NE2K_CMD_NODMA);
			return 0;
		}
		cpu_relax();
	}
	ne2k_write8(p,NE2K_CMD,NE2K_CMD_START|NE2K_CMD_NODMA);
	RET(ETIMEDOUT);
}

static int ne2k_remote_dma_locked(
	ne2k_private*p,uint16_t address,void*buffer,size_t length,bool write
){
	return ne2k_remote_dma_width_locked(p,address,buffer,length,write,p->data_mode);
}

int ne2k_read_prom(ne2k_private*p,uint8_t*address){
	uint8_t prom[32];
	int r;
	if(unlikely(!p||!address))RET(EINVAL);
	ne2k_reset(p);
	if((r=ne2k_wait_reset(p))!=0)return r;
	ne2k_select_page(p,0);
	ne2k_write8(
		p,NE2K_DCR,
		p->prom_doubled?NE2K_DCR_FIFO_8:
			NE2K_DCR_FIFO_8|NE2K_DCR_NORMAL|NE2K_DCR_WORD
	);
	ne2k_write8(p,NE2K_RBCR0,0);
	ne2k_write8(p,NE2K_RBCR1,0);
	ne2k_write8(p,NE2K_RCR,NE2K_RCR_MONITOR);
	ne2k_write8(p,NE2K_TCR,NE2K_TCR_LOOPBACK);
	ne2k_write8(p,NE2K_IMR,0);
	ne2k_write8(p,NE2K_ISR,0xff);
	if(p->data_mode==NE2K_DATA_32_ONLY){
		ne2k_write8(p,NE2K_RBCR0,sizeof(prom));
		ne2k_write8(p,NE2K_RBCR1,0);
		ne2k_write8(p,NE2K_RSAR0,0);
		ne2k_write8(p,NE2K_RSAR1,0);
		ne2k_write8(p,NE2K_CMD,NE2K_CMD_START|NE2K_CMD_RREAD);
		for(unsigned i=0;i<4;i++){
			uint32_t value=mmio_read32(p->io+NE2K_DATA_PORT);
			ne2k_store_value(prom,sizeof(prom),i*sizeof(value),value,sizeof(value));
		}
		memcpy(address,prom,6);
	}else{
		if((r=ne2k_remote_dma_width_locked(p,0,prom,sizeof(prom),false,NE2K_DATA_8))!=0)return r;
		if(p->prom_doubled)for(unsigned i=0;i<6;i++)address[i]=prom[i*2U];
		else memcpy(address,prom,6);
	}
	return ethernet_address_valid(address)?0:EADDRNOTAVAIL;
}

void ne2k_program_rx_mode_locked(ne2k_private*p,uint32_t mode){
	uint8_t multicast;
	if(unlikely(!p))return;
	p->rx_mode=mode;
	ne2k_select_page(p,0);
	ne2k_write8(p,NE2K_RCR,NE2K_RCR_BROADCAST|NE2K_RCR_PHYSICAL);
	ne2k_select_page(p,NE2K_CMD_PAGE1);
	multicast=mode&(NETDEV_F_PROMISC|NETDEV_F_ALLMULTI)?UINT8_MAX:0;
	for(unsigned i=0;i<8;i++)ne2k_write8(p,NE2K_MAR+i,multicast);
	ne2k_select_page(p,0);
	ne2k_write8(p,NE2K_RCR,ne2k_rx_config(mode));
}

int ne2k_hw_init_address(ne2k_private*p,const uint8_t address[6]){
	if(unlikely(!p||!p->netdev||!address))RET(EINVAL);
	ne2k_reset(p);
	CHKRET(ne2k_wait_reset(p));
	ne2k_select_page(p,0);
	ne2k_write8(p,NE2K_DCR,NE2K_DCR_FIFO_8|NE2K_DCR_NORMAL|NE2K_DCR_WORD);
	ne2k_write8(p,NE2K_IMR,0);
	ne2k_write8(p,NE2K_ISR,0xff);
	ne2k_write8(p,NE2K_RCR,NE2K_RCR_MONITOR);
	ne2k_write8(p,NE2K_TCR,NE2K_TCR_LOOPBACK);
	ne2k_write8(p,NE2K_PSTART,NE2K_RX_START_PAGE);
	ne2k_write8(p,NE2K_PSTOP,p->rx_stop_page);
	ne2k_write8(p,NE2K_BOUNDARY,p->rx_stop_page-1U);
	ne2k_select_page(p,NE2K_CMD_PAGE1);
	for(unsigned i=0;i<6;i++)ne2k_write8(p,NE2K_PAR+i,address[i]);
	ne2k_write8(p,NE2K_CURR,NE2K_RX_START_PAGE);
	ne2k_program_rx_mode_locked(p,p->rx_mode);
	ne2k_write8(p,NE2K_TCR,0);
	ne2k_write8(p,NE2K_CMD,NE2K_CMD_START|NE2K_CMD_NODMA);
	p->tx_busy=false;
	return 0;
}

int ne2k_hw_init(ne2k_private*p){
	return ne2k_hw_init_address(p,p&&p->netdev?p->netdev->dev_addr:NULL);
}

void ne2k_hw_stop(ne2k_private*p){
	if(!p||!p->io)return;
	ne2k_write8(p,NE2K_IMR,0);
	ne2k_write8(p,NE2K_CMD,NE2K_CMD_STOP|NE2K_CMD_NODMA);
	ne2k_write8(p,NE2K_ISR,0xff);
	p->tx_busy=false;
}

int ne2k_tx_start_locked(ne2k_private*p,const void*packet,size_t length){
	uint8_t*copy=(uint8_t*)packet;
	uint8_t command;
	size_t wire_length=length<NE2K_MIN_FRAME?NE2K_MIN_FRAME:length;
	size_t transfer_length;
	wire_length=(wire_length+1U)&~1U;
	if(unlikely(!p||!p->netdev||!packet||length<14U||wire_length>p->netdev->mtu+14U))RET(EINVAL);
	transfer_length=ne2k_transfer_length(p->data_mode,wire_length);
	if(p->tx_busy){
		(void)netdev_tx_stop(p->netdev);
		RET(ENOSPC);
	}
	ne2k_write8(p,NE2K_TPSR,NE2K_TX_START_PAGE);
	ne2k_write8(p,NE2K_TBCR0,(uint8_t)wire_length);
	ne2k_write8(p,NE2K_TBCR1,(uint8_t)(wire_length>>8));
	ne2k_write8(p,NE2K_CMD,NE2K_CMD_START|NE2K_CMD_NODMA);
	ne2k_write8(p,NE2K_RSAR0,0);
	ne2k_write8(p,NE2K_RSAR1,(uint8_t)NE2K_TX_START_PAGE);
	ne2k_write8(p,NE2K_RBCR0,(uint8_t)transfer_length);
	ne2k_write8(p,NE2K_RBCR1,(uint8_t)(transfer_length>>8));
	ne2k_write8(p,NE2K_ISR,NE2K_ISR_RDC);
	command=NE2K_CMD_START|NE2K_CMD_RWRITE;
	ne2k_write8(p,NE2K_CMD,command);
	ne2k_data_write(p,copy,length,transfer_length,p->data_mode);
	{
		bool done=false;
		for(unsigned i=0;i<10000;i++)if(ne2k_read8(p,NE2K_ISR)&NE2K_ISR_RDC){
			done=true;
			break;
		}
		if(!done){
			ne2k_write8(p,NE2K_CMD,NE2K_CMD_START|NE2K_CMD_NODMA);
			RET(ETIMEDOUT);
		}
	}
	ne2k_write8(p,NE2K_ISR,NE2K_ISR_RDC);
	ne2k_write8(p,NE2K_CMD,NE2K_CMD_START|NE2K_CMD_TRANS);
	p->tx_busy=true;
	(void)netdev_tx_stop(p->netdev);
	return 0;
}

static uint8_t ne2k_next_page(ne2k_private*p,uint8_t page){
	return page+1U>=p->rx_stop_page?NE2K_RX_START_PAGE:(uint8_t)(page+1U);
}

static uint8_t ne2k_advance_page(ne2k_private*p,uint8_t page,unsigned count){
	while(count--)page=ne2k_next_page(p,page);
	return page;
}

static bool ne2k_packet_available_locked(ne2k_private*p,uint8_t*page,uint8_t*current_page){
	uint8_t boundary,current;
	ne2k_select_page(p,0);
	boundary=ne2k_read8(p,NE2K_BOUNDARY);
	ne2k_select_page(p,NE2K_CMD_PAGE1);
	current=ne2k_read8(p,NE2K_CURR);
	ne2k_select_page(p,0);
	*page=ne2k_next_page(p,boundary);
	if(current_page)*current_page=current;
	return *page!=current;
}

bool ne2k_rx_process(ne2k_private*p){
	bool more=false;
	uint8_t page=0;
	for(unsigned budget=0;budget<NE2K_RX_BUDGET;budget++){
		uint8_t header[4],page,next,current,expected;
		uint16_t count;
		size_t length;
		uintn_t flags=spinlock_lock_irqsave(&p->lock);
		if(!p->running||!ne2k_packet_available_locked(p,&page,&current)){
			spinlock_unlock_irqrestore(&p->lock,flags);
			break;
		}
		if(ne2k_remote_dma_locked(p,(uint16_t)page<<8,header,sizeof(header),false)!=0){
			uintn_t stat_flags=spinlock_lock_irqsave(&p->netdev->lock);
			p->netdev->stats.rx_errors++;
			spinlock_unlock_irqrestore(&p->netdev->lock,stat_flags);
			spinlock_unlock_irqrestore(&p->lock,flags);
			break;
		}
		next=header[1];
		count=(uint16_t)header[2]|(uint16_t)header[3]<<8;
		length=count>=4U?count-4U:0;
		expected=ne2k_advance_page(p,page,1U+(count>>8));
		if(
			next<NE2K_RX_START_PAGE||next>=p->rx_stop_page||
			length<14U||length>NE2K_MAX_FRAME||
			(next!=expected&&next!=ne2k_next_page(p,expected))
		){
			uintn_t stat_flags=spinlock_lock_irqsave(&p->netdev->lock);
			p->netdev->stats.rx_errors++;
			spinlock_unlock_irqrestore(&p->netdev->lock,stat_flags);
			if(current>=NE2K_RX_START_PAGE&&current<p->rx_stop_page)
				ne2k_write8(p,NE2K_BOUNDARY,current==NE2K_RX_START_PAGE?p->rx_stop_page-1U:current-1U);
			else ne2k_write8(p,NE2K_BOUNDARY,p->rx_stop_page-1U);
			spinlock_unlock_irqrestore(&p->lock,flags);
			break;
		}
		if((header[0]&0x0fU)!=NE2K_RSR_RX_OK){
			uintn_t stat_flags=spinlock_lock_irqsave(&p->netdev->lock);
			p->netdev->stats.rx_errors++;
			spinlock_unlock_irqrestore(&p->netdev->lock,stat_flags);
			ne2k_write8(p,NE2K_BOUNDARY,next==NE2K_RX_START_PAGE?p->rx_stop_page-1U:next-1U);
			spinlock_unlock_irqrestore(&p->lock,flags);
			continue;
		}
		{
			uint16_t address=((uint16_t)page<<8)+4U;
			size_t first=length;
			if(address+first>(uint16_t)p->rx_stop_page<<8)
				first=((uint16_t)p->rx_stop_page<<8)-address;
			if(
				ne2k_remote_dma_locked(p,address,p->rx_scratch,first,false)!=0||
				(first<length&&ne2k_remote_dma_locked(
					p,(uint16_t)NE2K_RX_START_PAGE<<8,p->rx_scratch+first,length-first,false
				)!=0)
			){
				uintn_t stat_flags=spinlock_lock_irqsave(&p->netdev->lock);
				p->netdev->stats.rx_errors++;
				spinlock_unlock_irqrestore(&p->netdev->lock,stat_flags);
				spinlock_unlock_irqrestore(&p->lock,flags);
				break;
			}
		}
		ne2k_write8(p,NE2K_BOUNDARY,next==NE2K_RX_START_PAGE?p->rx_stop_page-1U:next-1U);
		spinlock_unlock_irqrestore(&p->lock,flags);
		(void)ethernet_receive(p->netdev,p->rx_scratch,length);
	}
	{
		uintn_t flags=spinlock_lock_irqsave(&p->lock);
		if(p->running)more=ne2k_packet_available_locked(p,&page,NULL);
		spinlock_unlock_irqrestore(&p->lock,flags);
	}
	return more;
}

bool ne2k_rx_overrun(ne2k_private*p,uint16_t pending){
	bool more=false,must_resend=false,was_txing;
	uintn_t flags=spinlock_lock_irqsave(&p->lock);
	if(!p->running||p->stopping){
		spinlock_unlock_irqrestore(&p->lock,flags);
		return false;
	}
	p->recovering=true;
	(void)netdev_tx_stop(p->netdev);
	was_txing=(ne2k_read8(p,NE2K_CMD)&NE2K_CMD_TRANS)!=0;
	ne2k_write8(p,NE2K_CMD,NE2K_CMD_STOP|NE2K_CMD_NODMA);
	{
		uintn_t stat_flags=spinlock_lock_irqsave(&p->netdev->lock);
		p->netdev->stats.rx_errors++;
		spinlock_unlock_irqrestore(&p->netdev->lock,stat_flags);
	}
	spinlock_unlock_irqrestore(&p->lock,flags);
	msleep(10);
	flags=spinlock_lock_irqsave(&p->lock);
	if(!p->running||p->stopping)goto done;
	ne2k_write8(p,NE2K_RBCR0,0);
	ne2k_write8(p,NE2K_RBCR1,0);
	if(was_txing&&!(pending&(NE2K_ISR_TX|NE2K_ISR_TX_ERR))&&
		!(ne2k_read8(p,NE2K_ISR)&(NE2K_ISR_TX|NE2K_ISR_TX_ERR)))
		must_resend=true;
	ne2k_write8(p,NE2K_TCR,NE2K_TCR_LOOPBACK);
	ne2k_write8(p,NE2K_CMD,NE2K_CMD_START|NE2K_CMD_NODMA);
	spinlock_unlock_irqrestore(&p->lock,flags);
	more=ne2k_rx_process(p);
	flags=spinlock_lock_irqsave(&p->lock);
	if(p->running&&!p->stopping){
		ne2k_write8(p,NE2K_ISR,NE2K_ISR_OVER);
		ne2k_write8(p,NE2K_TCR,0);
		ne2k_program_rx_mode_locked(p,p->rx_mode);
		ne2k_write8(
			p,NE2K_CMD,NE2K_CMD_START|NE2K_CMD_NODMA|(must_resend?NE2K_CMD_TRANS:0)
		);
		if(!p->tx_busy)(void)netdev_tx_wake(p->netdev);
	}
done:
	p->recovering=false;
	wait_queue_wake_all(&p->worker_wait);
	spinlock_unlock_irqrestore(&p->lock,flags);
	return more;
}

void ne2k_tx_reclaim_locked(ne2k_private*p,uint16_t status){
	if(!p->tx_busy)return;
	p->tx_busy=false;
	if(status&NE2K_ISR_TX_ERR){
		uintn_t stat_flags=spinlock_lock_irqsave(&p->netdev->lock);
		p->netdev->stats.tx_errors++;
		spinlock_unlock_irqrestore(&p->netdev->lock,stat_flags);
	}
	(void)netdev_tx_wake(p->netdev);
}

int ne2k_quiesce_dma(ne2k_private*p){
	uint16_t command;
	if(unlikely(!p||!p->pdev))RET(EINVAL);
	ne2k_hw_stop(p);
	pci_clear_master(p->pdev);
	CHKRET(pci_read_config_word(p->pdev,PCI_COMMAND,&command));
	return command&PCI_COMMAND_MASTER?EBUSY:0;
}
