/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "usb-adb"
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<stdlib.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/usb/usb-composite.h>
#include"adb.h"

static uint32_t adb_checksum(const void*payload,size_t length){
	const uint8_t*bytes=payload;
	uint32_t checksum=0;
	for(size_t index=0;index<length;index++)checksum+=bytes[index];
	return checksum;
}

static adb_tx_frame*adb_current_tx_locked(adb_state*state){
	if(!state||!state->tx_count)return NULL;
	return &state->tx_frames[state->tx_head];
}

static void adb_prepare_tx_locked(adb_state*state){
	adb_tx_frame*frame=adb_current_tx_locked(state);
	usb_request*request=state->in_request;
	if(state->tx_stage==ADB_TX_HEADER){
		request->buf=&frame->message;
		request->length=sizeof(frame->message);
	}else{
		request->buf=frame->payload;
		request->length=frame->payload_length;
	}
	request->zero=false;
	request->short_not_ok=false;
}

static bool adb_start_next_tx_locked(adb_state*state){
	if(state->tx_active||!state->configured||!state->tx_count)return false;
	state->tx_active=true;
	state->tx_stage=ADB_TX_HEADER;
	adb_prepare_tx_locked(state);
	return true;
}

static bool adb_finish_tx_stage_locked(adb_state*state){
	adb_tx_frame*frame=adb_current_tx_locked(state);
	if(state->tx_stage==ADB_TX_HEADER&&frame&&frame->payload_length){
		state->tx_stage=ADB_TX_PAYLOAD;
		adb_prepare_tx_locked(state);
		return true;
	}
	if(state->tx_count){
		state->tx_head=(state->tx_head+1U)%ADB_TX_QUEUE_DEPTH;
		state->tx_count--;
	}
	state->tx_active=false;
	return adb_start_next_tx_locked(state);
}

static bool adb_drop_tx_locked(adb_state*state){
	if(state->tx_count){
		state->tx_head=(state->tx_head+1U)%ADB_TX_QUEUE_DEPTH;
		state->tx_count--;
	}
	state->tx_active=false;
	return adb_start_next_tx_locked(state);
}

static void adb_queue_prepared_tx(adb_state*state){
	bool retry;
	int r;
	do{
		if((r=usb_ep_queue(state->function->endpoints[1],state->in_request))==0)return;
		if(r!=ESHUTDOWN)log_error("queue ADB bulk IN transfer failed: %s",strerror(r));
		uintn_t flags=spinlock_lock_irqsave(&state->tx_lock);
		retry=adb_drop_tx_locked(state);
		spinlock_unlock_irqrestore(&state->tx_lock,flags);
	}while(retry);
}

int adb_queue_message(
	adb_state*state,uint32_t command,uint32_t arg0,uint32_t arg1,
	const void*payload,size_t payload_length
){
	adb_tx_frame*frame;
	unsigned index;
	bool start;
	uintn_t flags;
	if(unlikely(!state||payload_length>ADB_MAX_PAYLOAD||(!payload&&payload_length)))return EINVAL;
	flags=spinlock_lock_irqsave(&state->tx_lock);
	if(!state->configured){
		spinlock_unlock_irqrestore(&state->tx_lock,flags);
		return ESHUTDOWN;
	}
	if(state->tx_count>=ADB_TX_QUEUE_DEPTH){
		spinlock_unlock_irqrestore(&state->tx_lock,flags);
		return ENOSPC;
	}
	index=(state->tx_head+state->tx_count)%ADB_TX_QUEUE_DEPTH;
	frame=&state->tx_frames[index];
	frame->message=(adb_message){
		.command=usb_cpu_to_le32(command),
		.arg0=usb_cpu_to_le32(arg0),
		.arg1=usb_cpu_to_le32(arg1),
		.data_length=usb_cpu_to_le32((uint32_t)payload_length),
		.data_checksum=usb_cpu_to_le32(adb_checksum(payload,payload_length)),
		.magic=usb_cpu_to_le32(command^UINT32_MAX),
	};
	frame->payload_length=payload_length;
	if(payload_length)memcpy(frame->payload,payload,payload_length);
	state->tx_count++;
	start=adb_start_next_tx_locked(state);
	spinlock_unlock_irqrestore(&state->tx_lock,flags);
	if(start)adb_queue_prepared_tx(state);
	return 0;
}

static void adb_in_complete(usb_ep*ep,usb_request*request){
	adb_state*state=request?request->context:NULL;
	bool queue=false;
	uintn_t flags;
	(void)ep;
	if(!state)return;
	flags=spinlock_lock_irqsave(&state->tx_lock);
	if(request->status)queue=adb_drop_tx_locked(state);
	else queue=adb_finish_tx_stage_locked(state);
	spinlock_unlock_irqrestore(&state->tx_lock,flags);
	if(request->status&&request->status!=ESHUTDOWN&&request->status!=ECONNRESET)
		log_warn("ADB bulk IN transfer failed: %s",strerror(request->status));
	if(queue)adb_queue_prepared_tx(state);
}

static int adb_queue_out(adb_state*state){
	if(unlikely(!state||!state->configured))return ESHUTDOWN;
	if(!state->rx_received){
		state->out_request->buf=state->rx_buffer;
		state->out_request->length=sizeof(state->rx_buffer);
	}else{
		state->out_request->buf=state->rx_buffer+state->rx_received;
		state->out_request->length=state->rx_expected-state->rx_received;
	}
	state->out_request->zero=false;
	state->out_request->short_not_ok=false;
	return usb_ep_queue(state->function->endpoints[0],state->out_request);
}

static int adb_validate_header(adb_state*state){
	uint32_t command,length,magic;
	memcpy(&state->rx_message,state->rx_buffer,sizeof(state->rx_message));
	command=usb_get_le32(&state->rx_message.command);
	length=usb_get_le32(&state->rx_message.data_length);
	magic=usb_get_le32(&state->rx_message.magic);
	if(magic!=(command^UINT32_MAX)||length>ADB_MAX_PAYLOAD)return EPROTO;
	state->rx_expected=sizeof(adb_message)+length;
	return 0;
}

static int adb_process_rx(adb_state*state){
	const void*payload=state->rx_buffer+sizeof(adb_message);
	size_t payload_length=state->rx_expected-sizeof(adb_message);
	uint32_t expected=usb_get_le32(&state->rx_message.data_checksum);
	uint32_t actual=adb_checksum(payload,payload_length);
	if(expected&&expected!=actual)return EBADMSG;
	return adb_protocol_receive(state,&state->rx_message,payload,payload_length);
}

static void adb_reset_rx(adb_state*state){
	state->rx_received=0;
	state->rx_expected=0;
	memzero(&state->rx_message,sizeof(state->rx_message));
}

static void adb_out_complete(usb_ep*ep,usb_request*request){
	adb_state*state=request?request->context:NULL;
	int r=0;
	(void)ep;
	if(!state||!state->configured)return;
	if(request->status){
		if(request->status!=ESHUTDOWN&&request->status!=ECONNRESET)
			log_warn("ADB bulk OUT transfer failed: %s",strerror(request->status));
		adb_reset_rx(state);
		goto requeue;
	}
	if(!request->actual){
		adb_reset_rx(state);
		goto requeue;
	}
	state->rx_received+=request->actual;
	if(state->rx_received<sizeof(adb_message)){
		r=EPROTO;
		goto reject;
	}
	if(!state->rx_expected&&(r=adb_validate_header(state))!=0)goto reject;
	if(state->rx_received>state->rx_expected){
		r=EOVERFLOW;
		goto reject;
	}
	if(state->rx_received<state->rx_expected)goto requeue;
	if((r=adb_process_rx(state))!=0&&r!=ENOENT&&r!=ENOTSUP)log_warn("ADB message rejected: %s",strerror(r));
	adb_reset_rx(state);
	goto requeue;
reject:
	log_warn("malformed ADB message rejected: %s",strerror(r));
	adb_reset_rx(state);
requeue:
	if((r=adb_queue_out(state))!=0&&r!=ESHUTDOWN)log_error("requeue ADB bulk OUT transfer failed: %s",strerror(r));
}

static void adb_prepare_endpoints(adb_state*state,usb_speed speed){
	uint16_t packet=speed>=USB_SPEED_SUPER?1024U:speed==USB_SPEED_HIGH?512U:64U;
	state->out_descriptor=(usb_endpoint_descriptor){
		.bLength=sizeof(state->out_descriptor),
		.bDescriptorType=USB_DT_ENDPOINT,
		.bEndpointAddress=state->function->endpoints[0]->address,
		.bmAttributes=USB_ENDPOINT_XFER_BULK,
		.wMaxPacketSize=usb_cpu_to_le16(packet),
		.bInterval=0,
	};
	state->in_descriptor=state->out_descriptor;
	state->in_descriptor.bEndpointAddress=state->function->endpoints[1]->address;
}

static int adb_disable(adb_state*state){
	uintn_t flags;
	int first=0,r;
	if(unlikely(!state))return EINVAL;
	state->configured=false;
	if((r=usb_ep_disable(state->function->endpoints[1]))!=0)first=r;
	if((r=usb_ep_disable(state->function->endpoints[0]))!=0&&!first)first=r;
	flags=spinlock_lock_irqsave(&state->tx_lock);
	state->tx_head=0;
	state->tx_count=0;
	state->tx_active=false;
	state->tx_stage=ADB_TX_HEADER;
	spinlock_unlock_irqrestore(&state->tx_lock,flags);
	adb_reset_rx(state);
	adb_protocol_reset(state);
	return first;
}

static int adb_set_configuration(usb_function*function,uint8_t configuration){
	adb_state*state=function?function->private:NULL;
	int r;
	if(unlikely(!state||configuration>1U))return EINVAL;
	if((r=adb_disable(state))!=0)return r;
	if(!configuration)return 0;
	adb_prepare_endpoints(state,function->gadget->speed);
	if((r=usb_ep_enable(function->endpoints[0],&state->out_descriptor,NULL))!=0)return r;
	if((r=usb_ep_enable(function->endpoints[1],&state->in_descriptor,NULL))!=0){
		(void)usb_ep_disable(function->endpoints[0]);
		return r;
	}
	state->configured=true;
	if((r=adb_queue_out(state))!=0){
		(void)adb_disable(state);
		return r;
	}
	return 0;
}

static int adb_bind(usb_function*function){
	adb_state*state;
	int r=ENOMEM;
	if(unlikely(!function||function->endpoint_count!=2U))return EINVAL;
	if(unlikely(!(state=zalloc(sizeof(*state)))))return ENOMEM;
	state->function=function;
	state->next_local_id=1;
	spinlock_init(&state->tx_lock);
	function->private=state;
	if(!(state->out_request=usb_ep_alloc_request(function->endpoints[0])))goto fail;
	if(!(state->in_request=usb_ep_alloc_request(function->endpoints[1])))goto fail;
	state->out_request->complete=adb_out_complete;
	state->out_request->context=state;
	state->in_request->complete=adb_in_complete;
	state->in_request->context=state;
	return 0;
fail:
	r=errno?:ENOMEM;
	if(state->in_request)usb_ep_free_request(function->endpoints[1],state->in_request);
	if(state->out_request)usb_ep_free_request(function->endpoints[0],state->out_request);
	function->private=NULL;
	free(state);
	return r;
}

static void adb_unbind(usb_function*function){
	adb_state*state=function?function->private:NULL;
	if(!state)return;
	(void)adb_disable(state);
	if(state->in_request)usb_ep_free_request(function->endpoints[1],state->in_request);
	if(state->out_request)usb_ep_free_request(function->endpoints[0],state->out_request);
	function->private=NULL;
	free(state);
}

static const usb_function_endpoint adb_endpoints[]={
	{.direction=USB_DIR_OUT,.type=USB_ENDPOINT_XFER_BULK},
	{.direction=USB_DIR_IN,.type=USB_ENDPOINT_XFER_BULK},
};

static const usb_function_driver adb_driver={
	.name="adb",
	.order=50,
	.interface_count=1,
	.endpoints=adb_endpoints,
	.endpoint_count=ARRAY_SIZE(adb_endpoints),
	.bind=adb_bind,
	.unbind=adb_unbind,
	.describe=adb_describe,
	.setup=NULL,
	.set_configuration=adb_set_configuration,
	.set_interface=NULL,
	.disconnect=NULL,
	.reset=NULL,
};

REGISTER_USB_FUNCTION(adb_function,&adb_driver);
