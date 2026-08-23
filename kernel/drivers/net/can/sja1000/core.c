/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "sja1000"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<net/if_arp.h>
#include<linux/can.h>
#include<linux/can/error.h>
#include<kernel/core/irq.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/mmio.h>
#include<kernel/net/can.h>
#include<kernel/net/netdevice.h>
#include<kernel/task/sync.h>
#include "core.h"

#define SJA1000_CMD_CDO 0x08
#define SJA1000_IRQ_DOI 0x08
#define SJA1000_IRQ_BUDGET 20U
#define SJA1000_RX_BUDGET 64U

static sja1000_priv*sja_from_dev(net_device*dev){
	return dev?netdev_priv(dev):NULL;
}

static uint8_t sja_read(sja1000_priv*priv,unsigned reg){
	return mmio_read8(priv->io+(size_t)reg*priv->stride);
}

static void sja_write(sja1000_priv*priv,unsigned reg,uint8_t value){
	mmio_write8(priv->io+(size_t)reg*priv->stride,value);
}

static int sja_open(net_device*dev){
	sja1000_priv*priv=sja_from_dev(dev);
	uintn_t flags;
	int r;
	if(!priv)RET(ENODEV);
	flags=spinlock_lock_irqsave(&priv->lock);
	if(priv->running){
		spinlock_unlock_irqrestore(&priv->lock,flags);
		return 0;
	}
	priv->removing=false;
	priv->bus_off=false;
	sja_write(priv,SJA1000_IER,0);
	sja_write(priv,SJA1000_MOD,SJA1000_MOD_RM);
	sja_write(priv,SJA1000_CDR,0x88);
	sja_write(priv,SJA1000_BTR0,0x00);
	sja_write(priv,SJA1000_BTR1,0x1c);
	sja_write(priv,SJA1000_OCR,0x1a);
	for(unsigned reg=SJA1000_ACCC0;reg<=SJA1000_ACCC3;reg++)sja_write(priv,reg,0);
	for(unsigned reg=SJA1000_ACCM0;reg<=SJA1000_ACCM3;reg++)sja_write(priv,reg,0xff);
	(void)sja_read(priv,SJA1000_IR);
	spinlock_unlock_irqrestore(&priv->lock,flags);
	if((r=irq_register(priv->irq,sja1000_interrupt,priv,"sja1000"))!=0){
		return r;
	}
	priv->irq_registered=true;
	irq_enable(priv->irq);
	flags=spinlock_lock_irqsave(&priv->lock);
	priv->running=true;
	sja_write(priv,SJA1000_MOD,0);
	sja_write(priv,SJA1000_IER,0xff);
	spinlock_unlock_irqrestore(&priv->lock,flags);
	if(priv->irq_gate)priv->irq_gate(priv,true);
	(void)netdev_set_carrier(dev,true);
	return 0;
}

static int sja_stop(net_device*dev){
	sja1000_priv*priv=sja_from_dev(dev);
	uintn_t flags;
	if(!priv)return 0;
	flags=spinlock_lock_irqsave(&priv->lock);
	priv->running=false;
	sja_write(priv,SJA1000_IER,0);
	sja_write(priv,SJA1000_MOD,SJA1000_MOD_RM);
	spinlock_unlock_irqrestore(&priv->lock,flags);
	if(priv->irq_gate)priv->irq_gate(priv,false);
	if(priv->irq_registered){
		(void)irq_unregister_handler(priv->irq,sja1000_interrupt,priv);
		priv->irq_registered=false;
	}
	(void)netdev_set_carrier(dev,false);
	return 0;
}

static int sja_start_xmit(net_device*dev,const void*packet,size_t length){
	sja1000_priv*priv=sja_from_dev(dev);
	const struct can_frame*frame=packet;
	canid_t id;
	unsigned reg;
	uint8_t fi;
	uintn_t flags;
	if(!priv||!packet||length!=CAN_MTU)RET(EINVAL);
	if(frame->len>CAN_MAX_DLEN)RET(EINVAL);
	flags=spinlock_lock_irqsave(&priv->lock);
	if(!priv->running||priv->bus_off){
		spinlock_unlock_irqrestore(&priv->lock,flags);
		RET(ENETDOWN);
	}
	if(!(sja_read(priv,SJA1000_SR)&SJA1000_SR_TBS)){
		(void)netdev_tx_stop(dev);
		spinlock_unlock_irqrestore(&priv->lock,flags);
		RET(ENOSPC);
	}
	id=frame->can_id;
	fi=frame->len|(id&CAN_RTR_FLAG?SJA1000_FI_RTR:0);
	if(id&CAN_EFF_FLAG){
		fi|=SJA1000_FI_FF;
		reg=SJA1000_EFF_BUF;
		sja_write(priv,SJA1000_FI,fi);
		sja_write(priv,reg++,(uint8_t)(id>>21));
		sja_write(priv,reg++,(uint8_t)(id>>13));
		sja_write(priv,reg++,(uint8_t)(id>>5));
		sja_write(priv,reg++,(uint8_t)(id<<3));
	}else{
		reg=SJA1000_SFF_BUF;
		sja_write(priv,SJA1000_FI,fi);
		sja_write(priv,reg++,(uint8_t)(id>>3));
		sja_write(priv,reg++,(uint8_t)(id<<5));
	}
	for(unsigned i=0;i<frame->len;i++)sja_write(priv,reg++,frame->data[i]);
	(void)netdev_tx_stop(dev);
	sja_write(priv,SJA1000_CMR,SJA1000_CMD_TR);
	spinlock_unlock_irqrestore(&priv->lock,flags);
	return 0;
}

static int sja_set_mtu(net_device*dev,uint32_t mtu){
	(void)dev;
	return mtu==CAN_MTU?0:EINVAL;
}

static const net_device_ops sja1000_netdev_ops_impl={
	.open=sja_open,
	.stop=sja_stop,
	.start_xmit=sja_start_xmit,
	.set_mtu=sja_set_mtu,
};

const net_device_ops sja1000_netdev_ops=sja1000_netdev_ops_impl;

int sja1000_attach(
	net_device*dev,pci_dev*pdev,void*io,unsigned stride,unsigned irq,
	unsigned irq_mode,sja1000_irq_gate irq_gate
){
	sja1000_priv*priv;
	if(!dev||!io||!stride||!irq)RET(EINVAL);
	priv=netdev_priv(dev);
	memzero(priv,sizeof(*priv));
	spinlock_init(&priv->lock);
	priv->netdev=dev;
	priv->pdev=pdev;
	priv->io=io;
	priv->stride=stride;
	priv->irq=irq;
	priv->irq_mode=irq_mode;
	priv->irq_gate=irq_gate;
	dev->type=ARPHRD_CAN;
	dev->flags=0;
	dev->mtu=CAN_MTU;
	dev->tx_queue_len=1;
	dev->addr_len=0;
	return 0;
}

static bool sja_receive_frame(sja1000_priv*priv){
	struct can_frame frame={0};
	uint8_t fi=sja_read(priv,SJA1000_FI);
	unsigned reg;
	if(!(fi&SJA1000_FI_FF)){
		frame.can_id=((canid_t)sja_read(priv,SJA1000_SFF_BUF)<<3)|
			((canid_t)sja_read(priv,SJA1000_SFF_BUF+1)>>5);
		reg=SJA1000_SFF_BUF+2;
	}else{
		frame.can_id=((canid_t)sja_read(priv,SJA1000_EFF_BUF)<<21)|
			((canid_t)sja_read(priv,SJA1000_EFF_BUF+1)<<13)|
			((canid_t)sja_read(priv,SJA1000_EFF_BUF+2)<<5)|
			((canid_t)sja_read(priv,SJA1000_EFF_BUF+3)>>3)|CAN_EFF_FLAG;
		reg=SJA1000_EFF_BUF+4;
	}
	if(fi&SJA1000_FI_RTR)frame.can_id|=CAN_RTR_FLAG;
	frame.len=fi&0x0f;
	if(frame.len>CAN_MAX_DLEN)frame.len=CAN_MAX_DLEN;
	for(unsigned i=0;i<frame.len;i++)frame.data[i]=sja_read(priv,reg+i);
	sja_write(priv,SJA1000_CMR,SJA1000_CMD_RRB);
	(void)can_receive(priv->netdev,&frame,sizeof(frame));
	return true;
}

static bool sja_error_frame(
	sja1000_priv*priv,uint8_t isrc,uint8_t status,struct can_frame*frame
){
	uint8_t rxerr=sja_read(priv,SJA1000_RXERR);
	uint8_t txerr=sja_read(priv,SJA1000_TXERR);
	bool error=false;
	frame->can_id=CAN_ERR_FLAG;
	frame->len=CAN_ERR_DLC;
	if(isrc&SJA1000_IRQ_DOI){
		frame->can_id|=CAN_ERR_CRTL;
		frame->data[1]|=CAN_ERR_CRTL_RX_OVERFLOW;
		sja_write(priv,SJA1000_CMR,SJA1000_CMD_CDO);
		priv->netdev->stats.rx_errors++;
		priv->netdev->stats.rx_dropped++;
		error=true;
	}
	if(isrc&SJA1000_IRQ_BEI){
		uint8_t ecc=sja_read(priv,SJA1000_ECC);
		frame->can_id|=CAN_ERR_PROT|CAN_ERR_BUSERROR;
		switch(ecc&SJA1000_ECC_MASK){
			case SJA1000_ECC_BIT: frame->data[2]|=CAN_ERR_PROT_BIT; break;
			case SJA1000_ECC_FORM: frame->data[2]|=CAN_ERR_PROT_FORM; break;
			case SJA1000_ECC_STUFF: frame->data[2]|=CAN_ERR_PROT_STUFF; break;
		}
		frame->data[3]=ecc&SJA1000_ECC_SEG;
		if(!(ecc&SJA1000_ECC_DIR)){
			frame->data[2]|=CAN_ERR_PROT_TX;
			priv->netdev->stats.tx_errors++;
		}else priv->netdev->stats.rx_errors++;
		error=true;
	}
	if(isrc&SJA1000_IRQ_ALI){
		frame->can_id|=CAN_ERR_LOSTARB;
		frame->data[0]=sja_read(priv,SJA1000_ALC)&0x1f;
		priv->netdev->stats.tx_errors++;
		error=true;
	}
	if(isrc&(SJA1000_IRQ_EI|SJA1000_IRQ_EPI)){
		if(status&SJA1000_SR_BS){
			frame->can_id|=CAN_ERR_BUSOFF;
			priv->bus_off=true;
		}else{
			frame->can_id|=CAN_ERR_CRTL|CAN_ERR_CNT;
			if(rxerr>=CAN_ERROR_PASSIVE_THRESHOLD)frame->data[1]|=CAN_ERR_CRTL_RX_PASSIVE;
			else if(rxerr>=CAN_ERROR_WARNING_THRESHOLD)frame->data[1]|=CAN_ERR_CRTL_RX_WARNING;
			if(txerr>=CAN_ERROR_PASSIVE_THRESHOLD)frame->data[1]|=CAN_ERR_CRTL_TX_PASSIVE;
			else if(txerr>=CAN_ERROR_WARNING_THRESHOLD)frame->data[1]|=CAN_ERR_CRTL_TX_WARNING;
			if(!frame->data[1])frame->data[1]=CAN_ERR_CRTL_ACTIVE;
			frame->data[6]=txerr;
			frame->data[7]=rxerr;
		}
		error=true;
	}
	return error;
}

bool sja1000_interrupt(unsigned irq,void*arg){
	sja1000_priv*priv=arg;
	struct can_frame error_frames[SJA1000_IRQ_BUDGET]={0};
	uint8_t isrc,status;
	unsigned error_count=0;
	unsigned rx_budget=SJA1000_RX_BUDGET;
	bool handled=false;
	bool absent=false;
	bool bus_off=false;
	(void)irq;
	if(!priv)return false;
	spinlock_lock(&priv->lock);
	if(!priv->running||priv->removing){
		spinlock_unlock(&priv->lock);
		return false;
	}
	for(unsigned pass=0;pass<SJA1000_IRQ_BUDGET;pass++){
		isrc=sja_read(priv,SJA1000_IR);
		if(!isrc)break;
		handled=true;
		status=sja_read(priv,SJA1000_SR);
		if(status==UINT8_MAX&&sja_read(priv,SJA1000_MOD)==UINT8_MAX){
			priv->running=false;
			priv->removing=true;
			absent=true;
			goto done;
		}
		if(isrc&SJA1000_IRQ_RI){
			while(rx_budget&&(status&SJA1000_SR_RBS)){
				if(!sja_receive_frame(priv))break;
				rx_budget--;
				status=sja_read(priv,SJA1000_SR);
				if(status==UINT8_MAX&&sja_read(priv,SJA1000_MOD)==UINT8_MAX){
					priv->running=false;
					priv->removing=true;
					absent=true;
					goto done;
				}
			}
		}
		if((isrc&SJA1000_IRQ_TI)&&!priv->bus_off)
			(void)netdev_tx_wake(priv->netdev);
		if(
			isrc&(SJA1000_IRQ_DOI|SJA1000_IRQ_EI|SJA1000_IRQ_BEI|
			SJA1000_IRQ_EPI|SJA1000_IRQ_ALI)
		){
			uintn_t flags=spinlock_lock_irqsave(&priv->netdev->lock);
			if(
				error_count<ARRAY_SIZE(error_frames)&&
				sja_error_frame(priv,isrc,status,&error_frames[error_count])
			)error_count++;
			bus_off=priv->bus_off;
			spinlock_unlock_irqrestore(&priv->netdev->lock,flags);
		}
		if(!rx_budget&&(status&SJA1000_SR_RBS))break;
	}
	done:
	spinlock_unlock(&priv->lock);
	if(bus_off)(void)netdev_tx_stop(priv->netdev);
	if(absent||bus_off)(void)netdev_set_carrier(priv->netdev,false);
	for(unsigned index=0;index<error_count;index++)
		(void)can_receive(priv->netdev,&error_frames[index],CAN_MTU);
	return handled;
}
