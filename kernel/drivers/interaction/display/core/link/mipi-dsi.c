/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<stdlib.h>
#include<kernel/interaction/display/display.h>

static spinlock dsi_host_lock=spinlock_initiator;
static display_mipi_dsi_host*dsi_hosts;

int display_mipi_dsi_host_register(display_mipi_dsi_host*host){
	display_mipi_dsi_host*it;
	if(unlikely(!host||!host->dev||!host->ops||!host->ops->transfer))RET(EINVAL);
	spinlock_lock(&dsi_host_lock);
	for(it=dsi_hosts;it;it=it->next)
		if(it==host||it->dev==host->dev)break;
	if(it){
		spinlock_unlock(&dsi_host_lock);
		RET(EEXIST);
	}
	host->next=dsi_hosts,host->attachment_count=0;
	dsi_hosts=host,host->registered=true;
	spinlock_unlock(&dsi_host_lock);
	return 0;
}

int display_mipi_dsi_host_unregister(display_mipi_dsi_host*host){
	display_mipi_dsi_host**at;
	if(unlikely(!host))RET(EINVAL);
	spinlock_lock(&dsi_host_lock);
	for(at=&dsi_hosts;*at&&*at!=host;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&dsi_host_lock);
		RET(ENOENT);
	}
	if(host->attachment_count){
		spinlock_unlock(&dsi_host_lock);
		RET(EBUSY);
	}
	*at=host->next,host->next=NULL,host->registered=false;
	spinlock_unlock(&dsi_host_lock);
	return 0;
}

display_mipi_dsi_host*display_mipi_dsi_host_find(of_node*node){
	display_mipi_dsi_host*it;
	if(unlikely(!node))return NULL;
	spinlock_lock(&dsi_host_lock);
	for(it=dsi_hosts;it;it=it->next)if(it->registered&&it->dev&&it->dev->of.fdt==node->fdt&&it->dev->of.node==node->node)break;
	spinlock_unlock(&dsi_host_lock);
	return it;
}

int display_mipi_dsi_device_init(
	display_mipi_dsi_device*dsi,device*dev,display_mipi_dsi_host*host,
	uint8_t channel,unsigned lanes,uint32_t format,uint32_t mode_flags
){
	if(unlikely(!dsi||!dev||!host||channel>3U||!lanes||lanes>4U||format>MIPI_DSI_FMT_RGB101010))RET(EINVAL);
	*dsi=(display_mipi_dsi_device){
		.dev=dev,
		.host=host,
		.channel=channel,
		.lanes=lanes,
		.format=format,
		.mode_flags=mode_flags,
	};
	mutex_init(&dsi->lock,"mipi-dsi-device");
	return 0;
}

int display_mipi_dsi_attach(display_mipi_dsi_device*dsi){
	display_mipi_dsi_host*host;
	const display_mipi_dsi_host_ops*ops;
	int r=0;
	if(unlikely(!dsi||!dsi->dev||!(host=dsi->host)))RET(ENODEV);
	CHKRET(mutex_lock(&dsi->lock));
	if(dsi->attached)goto out;
	spinlock_lock(&dsi_host_lock);
	if(!host->registered||!(ops=host->ops)||!ops->transfer)r=ENODEV;
	else if(host->attachment_count==UINT_MAX)r=EOVERFLOW;
	else host->attachment_count++;
	spinlock_unlock(&dsi_host_lock);
	if(r)goto out;
	if(ops->attach)r=ops->attach(host,dsi->lanes,dsi->format,dsi->mode_flags);
	if(!r&&dsi->dsc){
		if(!ops->configure_dsc)r=ENOTSUP;
		else r=ops->configure_dsc(host,dsi->dsc);
		if(r&&ops->detach)ops->detach(host);
	}
	if(r){
		spinlock_lock(&dsi_host_lock);
		if(host->attachment_count)host->attachment_count--;
		spinlock_unlock(&dsi_host_lock);
	}else dsi->attached=true;
out:
	mutex_unlock(&dsi->lock);
	return r;
}

void display_mipi_dsi_detach(display_mipi_dsi_device*dsi){
	display_mipi_dsi_host*host;
	if(!dsi||mutex_lock_uninterruptible(&dsi->lock))return;
	if(!dsi->attached)goto out;
	host=dsi->host;
	if(host&&host->ops&&host->ops->detach)host->ops->detach(host);
	spinlock_lock(&dsi_host_lock);
	if(host&&host->attachment_count)host->attachment_count--;
	spinlock_unlock(&dsi_host_lock);
	dsi->attached=false;
out:
	mutex_unlock(&dsi->lock);
}

int display_mipi_dsi_transfer(display_mipi_dsi_device *dsi, uint8_t type, const void *tx,
			      size_t tx_len, void *rx, size_t rx_len)
{
	display_mipi_dsi_host *host;
	int r;
	if (unlikely(!dsi || (!tx && tx_len) || (!rx && rx_len)))
		return -EINVAL;
	if (tx_len > INT_MAX || rx_len > INT_MAX)
		return -EOVERFLOW;
	r = mutex_lock(&dsi->lock);
	if (r)
		return -r;
	host = dsi->host;
	if (unlikely(!dsi->attached || !host || !host->registered || !host->ops ||
		     !host->ops->transfer))
		r = -ENODEV;
	else if (host->ops->transfer_flags)
		r = host->ops->transfer_flags(
		    host, dsi->channel, type, tx, tx_len, rx, rx_len,
		    (dsi->mode_flags & MIPI_DSI_MODE_LPM) ? MIPI_DSI_MSG_USE_LPM : 0);
	else
		r = host->ops->transfer(host, dsi->channel, type, tx, tx_len, rx, rx_len);
	mutex_unlock(&dsi->lock);
	return r;
}

int display_mipi_dsi_generic_write(display_mipi_dsi_device*dsi,const void*data,size_t length){
	uint8_t type;
	int r;
	if(unlikely(!data&&length))RET(EINVAL);
	switch(length){
	case 0:type=MIPI_DSI_GENERIC_SHORT_WRITE_0_PARAM;break;
	case 1:type=MIPI_DSI_GENERIC_SHORT_WRITE_1_PARAM;break;
	case 2:type=MIPI_DSI_GENERIC_SHORT_WRITE_2_PARAM;break;
	default:type=MIPI_DSI_GENERIC_LONG_WRITE;break;
	}
	r=display_mipi_dsi_transfer(dsi,type,data,length,NULL,0);
	return r < 0 ? -r : (r == (int)length ? 0 : EIO);
}

int display_mipi_dsi_dcs_write_buffer(display_mipi_dsi_device*dsi,const void*data,size_t length){
	uint8_t type;
	int r;
	if(unlikely(!data||!length))RET(EINVAL);
	type=length==1U?MIPI_DSI_DCS_SHORT_WRITE:length==2U?MIPI_DSI_DCS_SHORT_WRITE_PARAM:MIPI_DSI_DCS_LONG_WRITE;
	r=display_mipi_dsi_transfer(dsi,type,data,length,NULL,0);
	return r < 0 ? -r : (r == (int)length ? 0 : EIO);
}

int display_mipi_dsi_dcs_write(display_mipi_dsi_device*dsi,uint8_t command,const void*data,size_t length){
	uint8_t stack[32],*buffer=stack;
	int r;
	if(unlikely((!data&&length)||length==SIZE_MAX))RET(EINVAL);
	if(length+1U>sizeof(stack)&&!(buffer=malloc(length+1U)))RET(ENOMEM);
	buffer[0]=command;
	if(length)memcpy(buffer+1U,data,length);
	r=display_mipi_dsi_dcs_write_buffer(dsi,buffer,length+1U);
	if(buffer!=stack)free(buffer);
	return r;
}

int display_mipi_dsi_picture_parameter_set(display_mipi_dsi_device*dsi,const uint8_t pps[128]){
	int r;
	if(unlikely(!pps))RET(EINVAL);
	r=display_mipi_dsi_transfer(dsi,MIPI_DSI_PICTURE_PARAMETER_SET,pps,128,NULL,0);
	return r < 0 ? -r : (r == 128 ? 0 : EIO);
}
