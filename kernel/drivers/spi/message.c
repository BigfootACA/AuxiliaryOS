/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Synchronous SPI message handling
 *
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<list.h>
#include<kernel/kernel.h>
#include<kernel/spinlock.h>
#include<kernel/task.h>
#include<kernel/sync.h>
#include<kernel/spi.h>

void spi_message_init(spi_message*message){
	if(message)memzero(message,sizeof(*message));
}

int spi_message_add_tail(spi_transfer*transfer,spi_message*message){
	unsigned seen=0;
	spi_transfer*it;
	if(unlikely(!transfer||!message))RET(EINVAL);
	if(unlikely(message->count>=SPI_MAX_TRANSFERS))RET(ENOSPC);
	for(it=message->head;it;it=it->next){
		if(unlikely(++seen>SPI_MAX_TRANSFERS))RET(ELOOP);
		if(it==transfer)RET(EEXIST);
	}
	transfer->next=NULL;
	if(message->tail)message->tail->next=transfer;
	else message->head=transfer;
	message->tail=transfer;
	message->count++;
	return 0;
}

static bool valid_width(uint8_t width){
	return width==0||width==SPI_NBITS_SINGLE||width==SPI_NBITS_DUAL||
		width==SPI_NBITS_QUAD||width==SPI_NBITS_OCTAL;
}

static uint32_t width_mode(uint8_t width,bool tx){
	if(width==SPI_NBITS_DUAL)return tx?SPI_TX_DUAL:SPI_RX_DUAL;
	if(width==SPI_NBITS_QUAD)return tx?SPI_TX_QUAD:SPI_RX_QUAD;
	if(width==SPI_NBITS_OCTAL)return tx?SPI_TX_OCTAL:SPI_RX_OCTAL;
	return 0;
}

static int validate_transfer(spi_device*spi,spi_transfer*transfer){
	spi_controller*ctlr=spi->controller;
	uint32_t speed=transfer->speed_hz?:spi->max_speed_hz;
	uint8_t bits=transfer->bits_per_word?:spi->bits_per_word;
	uint8_t tx_width=transfer->tx_nbits?:SPI_NBITS_SINGLE;
	uint8_t rx_width=transfer->rx_nbits?:SPI_NBITS_SINGLE;
	size_t word_bytes;
	if(unlikely(transfer->len&&!transfer->tx_buf&&!transfer->rx_buf))return EINVAL;
	if(unlikely(!speed||speed>spi->max_speed_hz))return EINVAL;
	if(unlikely(ctlr->max_speed_hz&&speed>ctlr->max_speed_hz))return EINVAL;
	if(unlikely(ctlr->min_speed_hz&&speed<ctlr->min_speed_hz))return EINVAL;
	if(unlikely(!bits||bits>32||
		!(ctlr->bits_per_word_mask&SPI_BPW_MASK(bits))))return ENOTSUP;
	word_bytes=(bits+7U)/8U;
	if(unlikely(transfer->len%word_bytes))return EINVAL;
	if(unlikely((spi->mode&SPI_3WIRE)&&transfer->tx_buf&&transfer->rx_buf))return EINVAL;
	if(unlikely(!valid_width(transfer->tx_nbits)||!valid_width(transfer->rx_nbits)))
		return EINVAL;
	if(unlikely(!transfer->tx_buf&&transfer->tx_nbits))return EINVAL;
	if(unlikely(!transfer->rx_buf&&transfer->rx_nbits))return EINVAL;
	if(unlikely(transfer->tx_buf&&tx_width>SPI_NBITS_SINGLE&&
		!(spi->mode&width_mode(tx_width,true))))return ENOTSUP;
	if(unlikely(transfer->rx_buf&&rx_width>SPI_NBITS_SINGLE&&
		!(spi->mode&width_mode(rx_width,false))))return ENOTSUP;
	return 0;
}

static int validate_message(spi_device*spi,spi_message*message){
	unsigned count=0;
	spi_transfer*transfer,*tail=NULL;
	if(unlikely(!spi||!spi->registered||!spi->controller||
		!spi->controller->registered))return ENODEV;
	if(unlikely(!spi->controller->ops||!spi->controller->ops->transfer_one))
		return ENODEV;
	if(unlikely(spi->chip_select>=spi->controller->num_chipselect))return EINVAL;
	if(unlikely(!message||!message->head||!message->count||
		message->count>SPI_MAX_TRANSFERS))return EINVAL;
	if(unlikely(spi->mode&~SPI_MODE_MASK))return EINVAL;
	if(unlikely(spi->mode&~spi->controller->mode_bits))return ENOTSUP;
	for(transfer=message->head;transfer;transfer=transfer->next){
		int r;
		if(unlikely(++count>SPI_MAX_TRANSFERS))return ELOOP;
		if(unlikely((r=validate_transfer(spi,transfer))!=0))return r;
		tail=transfer;
	}
	if(unlikely(count!=message->count||tail!=message->tail))return EINVAL;
	return 0;
}

int spi_sync(spi_device*spi,spi_message*message){
	int r,unprepare;
	bool prepared=false,cs_active=false;
	spi_transfer*transfer;
	spi_controller*ctlr;
	if(unlikely(!message))RET(EINVAL);
	message->spi=spi;
	message->actual_length=0;
	message->status=0;
	if(unlikely((r=validate_message(spi,message))!=0)){
		message->status=r;
		RET(r);
	}
	ctlr=spi->controller;
	if(unlikely((r=mutex_lock(&ctlr->bus_lock))!=0))goto done;
	if(ctlr->ops->prepare_message){
		if(unlikely((r=ctlr->ops->prepare_message(ctlr,message))!=0))goto unlock;
	}
	prepared=true;
	if(!(spi->mode&SPI_NO_CS)&&ctlr->ops->set_cs){
		ctlr->ops->set_cs(spi,true);
		cs_active=true;
	}
	for(transfer=message->head;transfer;transfer=transfer->next){
		if(unlikely((r=ctlr->ops->transfer_one(ctlr,spi,transfer))!=0))break;
		message->actual_length+=transfer->len;
		if(transfer->delay_usecs)usleep(transfer->delay_usecs);
		if(transfer->cs_change&&transfer->next&&cs_active){
			ctlr->ops->set_cs(spi,false);
			ctlr->ops->set_cs(spi,true);
		}
	}
	if(cs_active)ctlr->ops->set_cs(spi,false);
	if(prepared&&ctlr->ops->unprepare_message){
		unprepare=ctlr->ops->unprepare_message(ctlr,message);
		if(!r&&unprepare)r=unprepare;
	}
	unlock:mutex_unlock(&ctlr->bus_lock);
	done:message->status=r;
	return r;
}

int spi_sync_transfer(spi_device*spi,spi_transfer*transfers,unsigned count){
	unsigned i;
	int r;
	spi_message message;
	if(unlikely(!transfers||!count||count>SPI_MAX_TRANSFERS))RET(EINVAL);
	spi_message_init(&message);
	for(i=0;i<count;i++)
		if(unlikely((r=spi_message_add_tail(&transfers[i],&message))!=0))return r;
	return spi_sync(spi,&message);
}

int spi_write(spi_device*spi,const void*buf,size_t len){
	spi_transfer transfer={.tx_buf=buf,.len=len};
	if(unlikely(len&&!buf))RET(EINVAL);
	return spi_sync_transfer(spi,&transfer,1);
}

int spi_read(spi_device*spi,void*buf,size_t len){
	spi_transfer transfer={.rx_buf=buf,.len=len};
	if(unlikely(len&&!buf))RET(EINVAL);
	return spi_sync_transfer(spi,&transfer,1);
}

int spi_write_then_read(spi_device*spi,const void*txbuf,size_t txlen,
	void*rxbuf,size_t rxlen){
	spi_transfer transfers[2]={
		{.tx_buf=txbuf,.len=txlen},
		{.rx_buf=rxbuf,.len=rxlen},
	};
	if(unlikely((txlen&&!txbuf)||(rxlen&&!rxbuf)))RET(EINVAL);
	if(!txlen)return spi_read(spi,rxbuf,rxlen);
	if(!rxlen)return spi_write(spi,txbuf,txlen);
	return spi_sync_transfer(spi,transfers,ARRAYLEN(transfers));
}
