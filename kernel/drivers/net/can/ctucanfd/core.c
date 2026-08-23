/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "ctucanfd"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<net/if_arp.h>
#include<linux/can.h>
#include<kernel/core/irq.h>
#include<kernel/mm/mmio.h>
#include<kernel/net/can.h>
#include<kernel/net/netdevice.h>
#include "core.h"

#define CTU_RX_BUDGET 64U

static ctucan_priv*ctu_from_dev(net_device*dev){
	return dev?netdev_priv(dev):NULL;
}

static uint32_t ctu_read(ctucan_priv*priv,unsigned reg){
	return mmio_read32(priv->io+reg);
}

static void ctu_write(ctucan_priv*priv,unsigned reg,uint32_t value){
	mmio_write32(priv->io+reg,value);
}

static unsigned ctu_dlc(size_t length){
	if(length<=8)return (unsigned)length;
	if(length<=12)return 9;
	if(length<=16)return 10;
	if(length<=20)return 11;
	if(length<=24)return 12;
	if(length<=32)return 13;
	if(length<=48)return 14;
	return 15;
}

static size_t ctu_dlc_length(unsigned dlc,bool fd){
	static const uint8_t fd_lengths[]={8,12,16,20,24,32,48,64};
	if(dlc<=8)return dlc;
	if(!fd)return 8;
	return fd_lengths[MIN(dlc-8U,7U)];
}

static unsigned ctu_tx_buffer_status(uint32_t status,unsigned buffer){
	return (status>>(buffer*4U))&0xfU;
}

static unsigned ctu_find_empty_tx_buffer(ctucan_priv*priv){
	uint32_t status=ctu_read(priv,CTU_TX_STATUS);
	for(unsigned offset=0;offset<CTU_TX_BUFFER_COUNT;offset++){
		unsigned buffer=(priv->tx_head+offset)%CTU_TX_BUFFER_COUNT;
		if(!(priv->tx_pending&BIT(buffer))&&ctu_tx_buffer_status(status,buffer)==CTU_TX_STATUS_EMPTY)
			return buffer;
	}
	return CTU_TX_BUFFER_COUNT;
}

static void ctu_rotate_tx_priority(ctucan_priv*priv){
	uint32_t priority=ctu_read(priv,CTU_TX_PRIORITY);
	priority=(priority<<4)|((priority>>12)&0xfU);
	ctu_write(priv,CTU_TX_PRIORITY,priority);
}

static bool ctu_complete_tx(ctucan_priv*priv){
	uint32_t status=ctu_read(priv,CTU_TX_STATUS);
	unsigned dropped=0;
	bool completed=false;
	for(unsigned buffer=0;buffer<CTU_TX_BUFFER_COUNT;buffer++){
		unsigned state;
		if(!(priv->tx_pending&BIT(buffer)))continue;
		state=ctu_tx_buffer_status(status,buffer);
		if(state!=CTU_TX_STATUS_OK&&state!=CTU_TX_STATUS_ERROR&&state!=CTU_TX_STATUS_ABORTED)continue;
		if(state!=CTU_TX_STATUS_OK)dropped++;
		ctu_rotate_tx_priority(priv);
		ctu_write(priv,CTU_TX_COMMAND,CTU_TX_CMD_EMPTY|BIT(8U+buffer));
		priv->tx_pending&=~BIT(buffer);
		completed=true;
	}
	if(dropped){
		uintn_t flags=spinlock_lock_irqsave(&priv->netdev->lock);
		priv->netdev->stats.tx_dropped+=dropped;
		spinlock_unlock_irqrestore(&priv->netdev->lock,flags);
	}
	return completed;
}

static int ctu_open(net_device*dev){
	ctucan_priv*priv=ctu_from_dev(dev);
	uintn_t flags;
	int r;
	if(!priv)RET(ENODEV);
	flags=spinlock_lock_irqsave(&priv->lock);
	if(priv->running){
		spinlock_unlock_irqrestore(&priv->lock,flags);
		return 0;
	}
	priv->removing=false;
	priv->tx_head=0;
	priv->tx_pending=0;
	ctu_write(priv,CTU_MODE,CTU_MODE_RST);
	ctu_write(priv,CTU_INT_ENA_CLR,0xfffU);
	ctu_write(priv,CTU_TX_PRIORITY,0x01234567U);
	ctu_write(priv,CTU_BTR,0x00031c00U);
	ctu_write(priv,CTU_BTR_FD,0x00010c00U);
	ctu_write(priv,CTU_COMMAND,CTU_COMMAND_RRB|BIT(5)|BIT(6));
	ctu_write(priv,CTU_INT_STAT,0xfffU);
	spinlock_unlock_irqrestore(&priv->lock,flags);
	if((r=irq_register(priv->irq,ctucan_interrupt,priv,"ctucanfd"))!=0)return r;
	priv->irq_registered=true;
	irq_enable(priv->irq);
	flags=spinlock_lock_irqsave(&priv->lock);
	priv->running=true;
	ctu_write(priv,CTU_MODE,CTU_MODE_FDE|CTU_MODE_ENA);
	ctu_write(priv,CTU_INT_ENA_SET,CTU_INT_RXI|CTU_INT_TXI|CTU_INT_RBNEI);
	ctu_write(priv,CTU_INT_MASK_CLR,CTU_INT_RXI|CTU_INT_TXI|CTU_INT_RBNEI);
	spinlock_unlock_irqrestore(&priv->lock,flags);
	(void)netdev_set_carrier(dev,true);
	return 0;
}

static int ctu_stop(net_device*dev){
	ctucan_priv*priv=ctu_from_dev(dev);
	uintn_t flags;
	if(!priv)return 0;
	flags=spinlock_lock_irqsave(&priv->lock);
	priv->running=false;
	priv->removing=true;
	ctu_write(priv,CTU_INT_ENA_CLR,0xfffU);
	ctu_write(priv,CTU_MODE,CTU_MODE_RST);
	spinlock_unlock_irqrestore(&priv->lock,flags);
	if(priv->irq_registered){
		(void)irq_unregister_handler(priv->irq,ctucan_interrupt,priv);
		priv->irq_registered=false;
	}
	(void)netdev_set_carrier(dev,false);
	return 0;
}

static int ctu_start_xmit(net_device*dev,const void*packet,size_t length){
	ctucan_priv*priv=ctu_from_dev(dev);
	const struct canfd_frame*frame=packet;
	bool fd=length==CANFD_MTU;
	unsigned buffer,base,dlc,words;
	uint32_t ffw,idw;
	uintn_t flags;
	if(!priv||!packet||(length!=CAN_MTU&&length!=CANFD_MTU))RET(EINVAL);
	if(frame->len>(fd?CANFD_MAX_DLEN:CAN_MAX_DLEN))RET(EINVAL);
	if(fd&&(frame->can_id&CAN_RTR_FLAG))RET(EINVAL);
	flags=spinlock_lock_irqsave(&priv->lock);
	if(!priv->running){
		spinlock_unlock_irqrestore(&priv->lock,flags);
		RET(ENETDOWN);
	}
	if(!(ctu_read(priv,CTU_STATUS)&CTU_STATUS_TXNF)){
		(void)netdev_tx_stop(dev);
		spinlock_unlock_irqrestore(&priv->lock,flags);
		RET(ENOSPC);
	}
	buffer=ctu_find_empty_tx_buffer(priv);
	if(buffer>=CTU_TX_BUFFER_COUNT){
		(void)netdev_tx_stop(dev);
		spinlock_unlock_irqrestore(&priv->lock,flags);
		RET(ENOSPC);
	}
	priv->tx_head=(buffer+1U)%CTU_TX_BUFFER_COUNT;
	priv->tx_pending|=BIT(buffer);
	base=(buffer+1U)*0x100U;
	dlc=ctu_dlc(frame->len);
	words=(frame->len+3U)/4U;
	ffw=dlc|(frame->can_id&CAN_RTR_FLAG?BIT(5):0)|
		(frame->can_id&CAN_EFF_FLAG?BIT(6):0)|
		(fd?BIT(7):0)|(fd&&(frame->flags&CANFD_BRS)?BIT(9):0);
	idw=frame->can_id&CAN_EFF_FLAG?
		frame->can_id&CAN_EFF_MASK:(frame->can_id&CAN_SFF_MASK)<<18;
	ctu_write(priv,base+0,ffw);
	ctu_write(priv,base+0x04,idw);
	if(!(frame->can_id&CAN_RTR_FLAG))for(unsigned i=0;i<words;i++){
		uint32_t data=0;
		for(unsigned byte=0;byte<4&&i*4U+byte<frame->len;byte++)
			data|=(uint32_t)frame->data[i*4U+byte]<<(byte*8U);
		ctu_write(priv,base+0x10U+i*4U,data);
	}
	ctu_write(priv,CTU_TX_COMMAND,CTU_TX_CMD_READY|BIT(8U+buffer));
	if(priv->tx_pending==(BIT(CTU_TX_BUFFER_COUNT)-1U)||!(ctu_read(priv,CTU_STATUS)&CTU_STATUS_TXNF))
		(void)netdev_tx_stop(dev);
	spinlock_unlock_irqrestore(&priv->lock,flags);
	return 0;
}

static int ctu_set_mtu(net_device*dev,uint32_t mtu){
	(void)dev;
	return mtu==CAN_MTU||mtu==CANFD_MTU?0:EINVAL;
}

const net_device_ops ctucan_netdev_ops={
	.open=ctu_open,
	.stop=ctu_stop,
	.start_xmit=ctu_start_xmit,
	.set_mtu=ctu_set_mtu,
};

int ctucan_attach(
	net_device*dev,pci_dev*pdev,void*io,unsigned irq,unsigned irq_mode
){
	ctucan_priv*priv;
	if(!dev||!io||!irq)RET(EINVAL);
	priv=netdev_priv(dev);
	memzero(priv,sizeof(*priv));
	spinlock_init(&priv->lock);
	priv->netdev=dev;
	priv->pdev=pdev;
	priv->io=io;
	priv->irq=irq;
	priv->irq_mode=irq_mode;
	dev->type=ARPHRD_CAN;
	dev->flags=0;
	dev->mtu=CANFD_MTU;
	dev->tx_queue_len=4;
	return 0;
}

static bool ctu_receive_frame(ctucan_priv*priv){
	struct canfd_frame fd={0};
	uint32_t ffw,idw;
	unsigned words;
	bool isfd;
	ffw=ctu_read(priv,CTU_RX_DATA);
	words=(ffw>>11)&0x1fU;
	if(words<3||words>19){
		uintn_t flags;
		ctu_write(priv,CTU_COMMAND,CTU_COMMAND_RRB);
		flags=spinlock_lock_irqsave(&priv->netdev->lock);
		priv->netdev->stats.rx_errors++;
		priv->netdev->stats.rx_dropped++;
		spinlock_unlock_irqrestore(&priv->netdev->lock,flags);
		return true;
	}
	idw=ctu_read(priv,CTU_RX_DATA);
	isfd=(ffw&BIT(7))!=0;
	if(ffw&BIT(6))fd.can_id=(idw&CAN_EFF_MASK)|CAN_EFF_FLAG;
	else fd.can_id=(idw>>18)&CAN_SFF_MASK;
	if(!isfd&&(ffw&BIT(5)))fd.can_id|=CAN_RTR_FLAG;
	if(isfd){
		if(ffw&BIT(9))fd.flags|=CANFD_BRS;
		if(ffw&BIT(10))fd.flags|=CANFD_ESI;
		fd.len=(uint8_t)ctu_dlc_length(ffw&0xfU,true);
	}else fd.len=(uint8_t)ctu_dlc_length(ffw&0xfU,false);
	if(fd.len>words*4U-12U)fd.len=(uint8_t)(words*4U-12U);
	(void)ctu_read(priv,CTU_RX_DATA);
	(void)ctu_read(priv,CTU_RX_DATA);
	for(unsigned i=0;i<(words-3U);i++){
		uint32_t data=ctu_read(priv,CTU_RX_DATA);
		for(unsigned byte=0;byte<4;byte++)if(i*4U+byte<fd.len)
			fd.data[i*4U+byte]=(uint8_t)(data>>(byte*8U));
	}
	(void)can_receive(priv->netdev,&fd,isfd?CANFD_MTU:CAN_MTU);
	return true;
}

bool ctucan_interrupt(unsigned irq,void*arg){
	ctucan_priv*priv=arg;
	uint32_t status;
	bool handled=false;
	(void)irq;
	if(!priv)return false;
	spinlock_lock(&priv->lock);
	if(!priv->running||priv->removing){
		spinlock_unlock(&priv->lock);
		return false;
	}
	status=ctu_read(priv,CTU_INT_STAT);
	ctu_write(priv,CTU_INT_STAT,status);
	if(status&(CTU_INT_RXI|CTU_INT_RBNEI)){
		for(unsigned budget=0;budget<CTU_RX_BUDGET;budget++){
			if(!(ctu_read(priv,CTU_STATUS)&CTU_STATUS_RXNE))break;
			if(!ctu_receive_frame(priv))break;
		}
		handled=true;
	}
	if(status&CTU_INT_TXI){
		if(ctu_complete_tx(priv))(void)netdev_tx_wake(priv->netdev);
		handled=true;
	}
	spinlock_unlock(&priv->lock);
	return handled;
}
