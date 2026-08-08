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
#include<kernel/driver/display.h>

static spinlock link_lock=spinlock_initiator;
static display_mipi_dsi_host*dsi_hosts;
static display_dp_aux*dp_auxiliaries;

int display_mipi_dsi_host_register(display_mipi_dsi_host*host){
	display_mipi_dsi_host*it;
	if(unlikely(!host||!host->dev||!host->ops||!host->ops->transfer))RET(EINVAL);
	spinlock_lock(&link_lock);
	for(it=dsi_hosts;it;it=it->next)
		if(it==host||it->dev==host->dev)break;
	if(it){spinlock_unlock(&link_lock);RET(EEXIST);}
	host->next=dsi_hosts,dsi_hosts=host,host->registered=true;
	spinlock_unlock(&link_lock);
	return 0;
}

int display_mipi_dsi_host_unregister(display_mipi_dsi_host*host){
	display_mipi_dsi_host**at;
	if(unlikely(!host))RET(EINVAL);
	spinlock_lock(&link_lock);
	for(at=&dsi_hosts;*at&&*at!=host;at=&(*at)->next);
	if(!*at){spinlock_unlock(&link_lock);RET(ENOENT);}
	*at=host->next,host->next=NULL,host->registered=false;
	spinlock_unlock(&link_lock);
	return 0;
}

display_mipi_dsi_host*display_mipi_dsi_host_find(of_node*node){
	display_mipi_dsi_host*it;
	if(unlikely(!node))return NULL;
	spinlock_lock(&link_lock);
	for(it=dsi_hosts;it;it=it->next)if(it->registered&&it->dev&&
	   it->dev->of.fdt==node->fdt&&it->dev->of.node==node->node)break;
	spinlock_unlock(&link_lock);
	return it;
}

int display_dp_aux_register(display_dp_aux*aux){
	display_dp_aux*it;
	if(unlikely(!aux||!aux->dev||!aux->name||!aux->ops||
	   !aux->ops->transfer))RET(EINVAL);
	spinlock_lock(&link_lock);
	for(it=dp_auxiliaries;it;it=it->next)
		if(it==aux||it->dev==aux->dev)break;
	if(it){spinlock_unlock(&link_lock);RET(EEXIST);}
	aux->next=dp_auxiliaries,dp_auxiliaries=aux,aux->registered=true;
	spinlock_unlock(&link_lock);
	return 0;
}

int display_dp_aux_unregister(display_dp_aux*aux){
	display_dp_aux**at;
	if(unlikely(!aux))RET(EINVAL);
	spinlock_lock(&link_lock);
	for(at=&dp_auxiliaries;*at&&*at!=aux;at=&(*at)->next);
	if(!*at){spinlock_unlock(&link_lock);RET(ENOENT);}
	*at=aux->next,aux->next=NULL,aux->registered=false;
	spinlock_unlock(&link_lock);
	return 0;
}

int display_dp_aux_transfer(display_dp_aux*aux,uint8_t request,
	uint32_t address,void*buffer,size_t size
){
	if(unlikely(!aux||!aux->registered||!aux->ops||!aux->ops->transfer||
	   (!buffer&&size)))RET(EINVAL);
	if(unlikely(address>0xfffff||size>16))RET(ERANGE);
	return aux->ops->transfer(aux,request,address,buffer,size);
}

int display_dp_dpcd_read(display_dp_aux*aux,uint32_t address,void*buffer,size_t size){
	uint8_t*at=buffer;
	size_t chunk;
	int r;
	if(unlikely(!buffer&&size))RET(EINVAL);
	while(size){
		chunk=MIN(size,(size_t)16);
		if((r=display_dp_aux_transfer(aux,DISPLAY_DP_AUX_NATIVE_READ,
		   address,at,chunk))<0)return r;
		if((size_t)r!=chunk)RET(EIO);
		address+=(uint32_t)chunk,at+=chunk,size-=chunk;
	}
	return 0;
}

int display_dp_dpcd_write(display_dp_aux*aux,uint32_t address,
	const void*buffer,size_t size
){
	const uint8_t*at=buffer;
	size_t chunk;
	int r;
	if(unlikely(!buffer&&size))RET(EINVAL);
	while(size){
		chunk=MIN(size,(size_t)16);
		if((r=display_dp_aux_transfer(aux,DISPLAY_DP_AUX_NATIVE_WRITE,
		   address,(void*)at,chunk))<0)return r;
		if((size_t)r!=chunk)RET(EIO);
		address+=(uint32_t)chunk,at+=chunk,size-=chunk;
	}
	return 0;
}

int display_dp_link_probe(display_dp_aux*aux,display_dp_link*link){
	uint8_t caps[3];
	if(unlikely(!aux||!link))RET(EINVAL);
	CHKRET(display_dp_dpcd_read(aux,0,caps,sizeof(caps)));
	if(unlikely(caps[0]<0x10||caps[1]==0||(caps[2]&0x1f)==0))RET(EPROTO);
	memzero(link,sizeof(*link));
	link->revision=caps[0];
	link->max_rate_khz=(uint32_t)caps[1]*27000U;
	link->max_lanes=caps[2]&0x1f;
	link->enhanced_framing=!!(caps[2]&BIT(7));
	link->tps3_supported=!!(caps[2]&BIT(6));
	return 0;
}

int display_dp_link_configure(display_dp_aux*aux,display_dp_link*link,
	uint32_t rate_khz,unsigned lanes
){
	int r;
	if(unlikely(!aux||!link||!rate_khz||!lanes||
	   rate_khz>link->max_rate_khz||lanes>link->max_lanes))RET(EINVAL);
	if(!aux->ops->configure_link)RET(ENOTSUP);
	r=aux->ops->configure_link(aux,rate_khz,lanes,link->enhanced_framing);
	if(!r)link->current_rate_khz=rate_khz,link->current_lanes=lanes,
		link->configured=true;
	return r;
}

int display_dp_stream_enable(display_dp_aux*aux,display_dp_link*link,
	const display_timing*mode
){
	int r;
	if(unlikely(!aux||!link||!mode||!link->configured))RET(EINVAL);
	if(!aux->ops->enable_stream)RET(ENOTSUP);
	r=aux->ops->enable_stream(aux,mode);
	if(!r)link->stream_enabled=true;
	return r;
}

void display_dp_stream_disable(display_dp_aux*aux,display_dp_link*link){
	if(!aux||!link||!link->stream_enabled)return;
	if(aux->ops->disable_stream)aux->ops->disable_stream(aux);
	link->stream_enabled=false;
}
