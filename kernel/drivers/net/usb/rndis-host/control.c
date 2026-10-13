/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * RNDIS control protocol ported from Linux drivers/net/usb/rndis_host.c.
 * Copyright (C) 2005 by David Brownell.
 */

#define TAG "rndis-host"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<linux/if_ether.h>
#include<kernel/core/log.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/net/ethernet.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<kernel/usb/usb.h>
#include"rndis-host.h"

static int rndis_control_out(rndis_host*host,const void*buffer,size_t length){
	return usb_control_msg(
		host->control->udev,USB_DIR_OUT|USB_TYPE_CLASS|USB_RECIP_INTERFACE,
		USB_CDC_SEND_ENCAPSULATED_COMMAND,0,host->control->number,(void*)buffer,length,NULL
	);
}

static int rndis_control_in(rndis_host*host,void*buffer,size_t length,size_t*actual){
	return usb_control_msg(
		host->control->udev,USB_DIR_IN|USB_TYPE_CLASS|USB_RECIP_INTERFACE,
		USB_CDC_GET_ENCAPSULATED_RESPONSE,0,host->control->number,buffer,length,actual
	);
}

static void rndis_indicate(rndis_host*host,const void*buffer,size_t length){
	const rndis_indicate_message*message=buffer;
	uint32_t status;
	if(length<sizeof(*message))return;
	status=usb_get_le32(&message->status);
	if(status==RNDIS_STATUS_MEDIA_CONNECT)
		log_info("%s: RNDIS media connect",host->control->udev->name);
	else if(status==RNDIS_STATUS_MEDIA_DISCONNECT)
		log_info("%s: RNDIS media disconnect",host->control->udev->name);
	else log_debug("%s: RNDIS indication 0x%08x",host->control->udev->name,status);
}

static int rndis_keepalive_reply(rndis_host*host,void*buffer,size_t length){
	rndis_keepalive_complete*reply=buffer;
	if(length<sizeof(rndis_keepalive_message))return EPROTO;
	reply->msg_type=usb_cpu_to_le32(RNDIS_MSG_KEEPALIVE_C);
	reply->msg_len=usb_cpu_to_le32(sizeof(*reply));
	reply->status=usb_cpu_to_le32(RNDIS_STATUS_SUCCESS);
	return rndis_control_out(host,reply,sizeof(*reply));
}

static int rndis_poll_status(rndis_host*host){
	uint8_t notification[16];
	size_t actual;
	if(!(host->driver_flags&RNDIS_HOST_POLL_STATUS))return 0;
	if(!host->status)return ENODEV;
	return usb_interrupt_msg(
		host->control->udev,host->status->desc.bEndpointAddress,
		notification,sizeof(notification),host->status->desc.bInterval,&actual
	);
}

static int rndis_command(rndis_host*host,rndis_msg_header*message,size_t buffer_size){
	uint32_t expected,length,request_id,type;
	unsigned count;
	size_t actual;
	int r;
	if(unlikely(!host||!message||buffer_size<8U))return EINVAL;
	type=usb_get_le32(&message->msg_type);
	length=usb_get_le32(&message->msg_len);
	if(length<8U||length>buffer_size)return EMSGSIZE;
	if((r=mutex_lock(&host->control_lock))!=0)return r;
	request_id=0;
	if(type!=RNDIS_MSG_HALT&&type!=RNDIS_MSG_RESET){
		request_id=++host->xid;
		if(!request_id)request_id=++host->xid;
		message->request_id=usb_cpu_to_le32(request_id);
	}
	r=rndis_control_out(host,message,length);
	if(r||!request_id)goto done;
	if((r=rndis_poll_status(host))!=0)goto done;
	expected=type|RNDIS_MSG_COMPLETION;
	for(count=0;count<RNDIS_CONTROL_POLLS;count++){
		memzero(message,buffer_size);
		r=rndis_control_in(host,message,buffer_size,&actual);
		if(!r&&actual>=8U){
			uint32_t response_length=usb_get_le32(&message->msg_len);
			uint32_t response_type=usb_get_le32(&message->msg_type);
			if(response_length<8U||response_length>actual){
				r=EPROTO;
				goto retry;
			}
			if(response_type==expected){
				if(response_length<sizeof(*message)){
					r=EPROTO;
					goto done;
				}
				if(usb_get_le32(&message->request_id)!=request_id)goto retry;
				r=usb_get_le32(&message->status)==RNDIS_STATUS_SUCCESS?0:EIO;
				goto done;
			}
			if(response_type==RNDIS_MSG_INDICATE)rndis_indicate(host,message,response_length);
			else if(response_type==RNDIS_MSG_KEEPALIVE){
				r=rndis_keepalive_reply(host,message,response_length);
				if(r)goto done;
			}
		}
		retry:
		task_msleep(RNDIS_CONTROL_POLL_MS);
	}
	r=ETIMEDOUT;
	done:
	mutex_unlock(&host->control_lock);
	return r;
}

static int rndis_query(rndis_host*host,uint32_t oid,size_t input_length,void*reply,size_t*reply_length){
	rndis_query_complete*complete;
	rndis_query_message*query;
	uint8_t*buffer;
	uint32_t length,offset,response_length;
	size_t expected;
	int r;
	if(unlikely(!host||!reply||!reply_length))return EINVAL;
	if(input_length>UINT32_MAX||input_length>RNDIS_CONTROL_BUFFER_SIZE-sizeof(*query))return EMSGSIZE;
	if(unlikely(!(buffer=zalloc(RNDIS_CONTROL_BUFFER_SIZE))))return ENOMEM;
	query=(void*)buffer;
	query->msg_type=usb_cpu_to_le32(RNDIS_MSG_QUERY);
	query->msg_len=usb_cpu_to_le32((uint32_t)(sizeof(*query)+input_length));
	query->oid=usb_cpu_to_le32(oid);
	query->len=usb_cpu_to_le32((uint32_t)input_length);
	query->offset=usb_cpu_to_le32(20U);
	if((r=rndis_command(host,(rndis_msg_header*)query,RNDIS_CONTROL_BUFFER_SIZE))!=0)goto done;
	complete=(void*)buffer;
	response_length=usb_get_le32(&complete->msg_len);
	offset=usb_get_le32(&complete->offset);
	length=usb_get_le32(&complete->len);
	if(
		response_length<sizeof(*complete)||offset>response_length-8U||
		length>response_length-8U-offset
	){
		r=EPROTO;
		goto done;
	}
	expected=*reply_length;
	if(expected!=SIZE_MAX&&expected!=length){
		r=EDOM;
		goto done;
	}
	memcpy(reply,buffer+8U+offset,length);
	*reply_length=length;
	done:
	free(buffer);
	return r;
}

int rndis_host_set_filter(rndis_host*host,uint32_t filter){
	rndis_set_message*set;
	uint8_t*buffer;
	int r;
	if(unlikely(!host))return EINVAL;
	if(unlikely(!(buffer=zalloc(RNDIS_CONTROL_BUFFER_SIZE))))return ENOMEM;
	set=(void*)buffer;
	set->msg_type=usb_cpu_to_le32(RNDIS_MSG_SET);
	set->msg_len=usb_cpu_to_le32(sizeof(*set)+sizeof(uint32_t));
	set->oid=usb_cpu_to_le32(RNDIS_OID_GEN_CURRENT_PACKET_FILTER);
	set->len=usb_cpu_to_le32(sizeof(uint32_t));
	set->offset=usb_cpu_to_le32(sizeof(*set)-8U);
	*(uint32_t*)(buffer+sizeof(*set))=usb_cpu_to_le32(filter);
	r=rndis_command(host,(rndis_msg_header*)set,RNDIS_CONTROL_BUFFER_SIZE);
	free(buffer);
	return r;
}

static void rndis_zte_randomize_address(uint8_t address[ETH_ALEN]){
	uint64_t seed;
	if(!hwrng_read_random(address,ETH_ALEN,true))goto fixup;
	seed=timer_read_tick()^(uintptr_t)address;
	for(unsigned i=0;i<ETH_ALEN;i++){
		seed=seed*UINT64_C(6364136223846793005)+UINT64_C(1442695040888963407);
		address[i]=(uint8_t)(seed>>56);
	}
	fixup:
	address[0]=(address[0]&0xfeU)|0x02U;
}

int rndis_host_initialize(rndis_host*host){
	rndis_init_complete*complete;
	rndis_init_message*init;
	uint8_t address[ETH_ALEN];
	uint8_t*buffer;
	uint32_t max_transfer,physical=RNDIS_PHYSICAL_MEDIUM_UNSPECIFIED;
	size_t hard_mtu,reply_length;
	int r;
	if(unlikely(!host||!host->netdev||!host->rx_buffer_size))return EINVAL;
	if(unlikely(!(buffer=zalloc(RNDIS_CONTROL_BUFFER_SIZE))))return ENOMEM;
	init=(void*)buffer;
	init->msg_type=usb_cpu_to_le32(RNDIS_MSG_INIT);
	init->msg_len=usb_cpu_to_le32(sizeof(*init));
	init->major_version=usb_cpu_to_le32(RNDIS_MAJOR_VERSION);
	init->minor_version=usb_cpu_to_le32(RNDIS_MINOR_VERSION);
	init->max_transfer_size=usb_cpu_to_le32((uint32_t)host->rx_buffer_size);
	if((r=rndis_command(host,(rndis_msg_header*)init,RNDIS_CONTROL_BUFFER_SIZE))!=0)goto done;
	complete=(void*)buffer;
	if(usb_get_le32(&complete->msg_len)<sizeof(*complete)){
		r=EPROTO;
		goto halt;
	}
	max_transfer=usb_get_le32(&complete->max_transfer_size);
	hard_mtu=host->max_segment_size+sizeof(rndis_data_header);
	if(max_transfer<hard_mtu){
		if(max_transfer<=sizeof(rndis_data_header)+ETH_HLEN){
			r=EMSGSIZE;
			goto halt;
		}
		host->max_segment_size=max_transfer-sizeof(rndis_data_header);
		host->netdev->mtu=(uint32_t)host->max_segment_size-ETH_HLEN;
	}
	reply_length=sizeof(physical);
	if(rndis_query(host,RNDIS_OID_GEN_PHYSICAL_MEDIUM,sizeof(physical),&physical,&reply_length)!=0)
		physical=RNDIS_PHYSICAL_MEDIUM_UNSPECIFIED;
	physical=usb_get_le32(&physical);
	if(physical==RNDIS_PHYSICAL_MEDIUM_WIRELESS_LAN){
		r=ENODEV;
		goto halt;
	}
	reply_length=sizeof(address);
	if((r=rndis_query(host,RNDIS_OID_802_3_PERMANENT_ADDRESS,48U,address,&reply_length))!=0)goto halt;
	if(!ethernet_address_valid(address)){
		r=EADDRNOTAVAIL;
		goto halt;
	}
	if((host->driver_flags&RNDIS_HOST_ZTE_FIXUP)&&(address[0]&0x02U))rndis_zte_randomize_address(address);
	if((r=netdev_set_address(host->netdev,address,sizeof(address)))!=0)goto halt;
	if((r=rndis_host_set_filter(host,RNDIS_DEFAULT_FILTER))!=0)goto halt;
	goto done;
	halt:
	(void)rndis_host_halt(host);
	done:
	free(buffer);
	return r;
}

int rndis_host_halt(rndis_host*host){
	rndis_halt_message halt={
		.msg_type=usb_cpu_to_le32(RNDIS_MSG_HALT),
		.msg_len=usb_cpu_to_le32(sizeof(halt)),
	};
	if(unlikely(!host||!host->control))return EINVAL;
	return rndis_command(host,(rndis_msg_header*)&halt,sizeof(halt));
}
