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
#include<kernel/core/kernel.h>
#include<kernel/interaction/display/display.h>

static spinlock dp_aux_lock=spinlock_initiator;
static display_dp_aux*dp_auxiliaries;

int display_dp_aux_register(display_dp_aux*aux){
	display_dp_aux*it;
	if(unlikely(!aux||!aux->dev||!aux->name||!aux->ops||!aux->ops->transfer))RET(EINVAL);
	spinlock_lock(&dp_aux_lock);
	for(it=dp_auxiliaries;it;it=it->next)
		if(it==aux||it->dev==aux->dev)break;
	if(it){
		spinlock_unlock(&dp_aux_lock);
		RET(EEXIST);
	}
	aux->next=dp_auxiliaries,dp_auxiliaries=aux,aux->registered=true;
	spinlock_unlock(&dp_aux_lock);
	return 0;
}

int display_dp_aux_unregister(display_dp_aux*aux){
	display_dp_aux**at;
	if(unlikely(!aux))RET(EINVAL);
	spinlock_lock(&dp_aux_lock);
	for(at=&dp_auxiliaries;*at&&*at!=aux;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&dp_aux_lock);
		RET(ENOENT);
	}
	*at=aux->next,aux->next=NULL,aux->registered=false;
	spinlock_unlock(&dp_aux_lock);
	return 0;
}

int display_dp_aux_transfer(display_dp_aux*aux,uint8_t request,uint32_t address,void*buffer,size_t size){
	if(unlikely(!aux||!aux->registered||!aux->ops||!aux->ops->transfer||(!buffer&&size)))RET(EINVAL);
	if(unlikely(address>0xfffff||size>16))RET(ERANGE);
	return aux->ops->transfer(aux,request,address,buffer,size);
}

static int dp_dpcd_access(
	display_dp_aux*aux,uint8_t request,uint32_t address,void*buffer,size_t size
){
	int r=0,first=0;

	for(unsigned int retry=0;retry<32;retry++){
		if(r&&r!=-ETIMEDOUT)usleep(500);
		r=display_dp_aux_transfer(aux,request,address,buffer,size);
		if(r==(int)size)return 0;
		if(r>=0)r=-EPROTO;
		if(!first)first=r;
	}
	return first;
}

int display_dp_dpcd_read(display_dp_aux*aux,uint32_t address,void*buffer,size_t size){
	uint8_t*at=buffer;
	size_t chunk;
	int r;
	if(unlikely(!buffer&&size))RET(EINVAL);
	while(size){
		chunk=MIN(size,(size_t)16);
		r=dp_dpcd_access(aux,DISPLAY_DP_AUX_NATIVE_READ,address,at,chunk);
		if(r<0)return r;
		address+=(uint32_t)chunk,at+=chunk,size-=chunk;
	}
	return 0;
}

int display_dp_dpcd_write(display_dp_aux*aux,uint32_t address,const void*buffer,size_t size){
	const uint8_t*at=buffer;
	size_t chunk;
	int r;
	if(unlikely(!buffer&&size))RET(EINVAL);
	while(size){
		chunk=MIN(size,(size_t)16);
		r=dp_dpcd_access(aux,DISPLAY_DP_AUX_NATIVE_WRITE,address,(void*)at,chunk);
		if(r<0)return r;
		address+=(uint32_t)chunk,at+=chunk,size-=chunk;
	}
	return 0;
}

int display_dp_link_probe(display_dp_aux*aux,display_dp_link*link){
	uint8_t caps[16];
	uint8_t rates[16];
	if(unlikely(!aux||!link))RET(EINVAL);
	CHKRET(display_dp_dpcd_read(aux,0,caps,sizeof(caps)));
	if(unlikely(caps[0]<0x10||(caps[2]&0x1f)==0))RET(EPROTO);
	memzero(link,sizeof(*link));
	link->revision=caps[0];
	if(caps[1]){
		link->max_rate_khz=(uint32_t)caps[1]*27000U;
		link->supported_rates_khz[0]=link->max_rate_khz;
		link->supported_rate_count=1;
	}else{
		CHKRET(display_dp_dpcd_read(aux,0x10,rates,sizeof(rates)));
		for(unsigned i=0;i<8;i++){
			uint32_t value=(uint32_t)(rates[i*2U]|(uint16_t)rates[i*2U+1U]<<8);
			if(!value)break;
			link->supported_rates_khz[link->supported_rate_count++]=value*200U;
			link->max_rate_khz=MAX(link->max_rate_khz,value*200U);
		}
		if(!link->supported_rate_count)RET(EPROTO);
		link->use_rate_table=true;
	}
	link->max_lanes=caps[2]&0x1f;
	link->enhanced_framing=!!(caps[2]&BIT(7));
	link->tps3_supported=!!(caps[2]&BIT(6));
	link->downspread_supported=!!(caps[3]&BIT(0));
	link->tps4_supported=!!(caps[3]&BIT(7));
	link->training_interval=caps[14]&0x7fU;
	return 0;
}

int display_dp_link_configure(display_dp_aux*aux,display_dp_link*link,uint32_t rate_khz,unsigned lanes){
	int r;
	if(unlikely(!aux||!link||!rate_khz||!lanes||rate_khz>link->max_rate_khz||lanes>link->max_lanes))RET(EINVAL);
	if(!aux->ops->configure_link)RET(ENOTSUP);
	r=aux->ops->configure_link(aux,rate_khz,lanes,link->enhanced_framing);
	if(!r)link->current_rate_khz=rate_khz,link->current_lanes=lanes,link->configured=true;
	return r;
}

int display_dp_stream_enable(display_dp_aux*aux,display_dp_link*link,const display_timing*mode){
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
