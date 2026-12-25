/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "usb-diagnostic"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<stdlib.h>
#include<kernel/core/log.h>
#include<kernel/usb/usb-composite.h>

#define DIAGNOSTIC_BUFFER_SIZE 4096U

typedef struct diagnostic_state{
	usb_function*function;
	usb_request*out_request;
	usb_request*in_request;
	usb_endpoint_descriptor out_descriptor;
	usb_endpoint_descriptor in_descriptor;
	uint8_t out_buffer[DIAGNOSTIC_BUFFER_SIZE] usb_dma_aligned;
	uint8_t in_buffer[DIAGNOSTIC_BUFFER_SIZE] usb_dma_aligned;
	bool configured usb_dma_aligned;
}diagnostic_state;

USB_DMA_OWN_LINES(diagnostic_state,out_buffer,in_buffer);
USB_DMA_OWN_LINES(diagnostic_state,in_buffer,configured);

typedef struct diagnostic_descriptors{
	usb_interface_descriptor interface;
	usb_endpoint_descriptor bulk_out;
	usb_endpoint_descriptor bulk_in;
}cdecl_attr_packed diagnostic_descriptors;

static_assert(sizeof(diagnostic_descriptors)==23,"diagnostic descriptor size mismatch");

static int diagnostic_queue_out(diagnostic_state*state){
	if(unlikely(!state||!state->configured))return ESHUTDOWN;
	state->out_request->buf=state->out_buffer;
	state->out_request->length=sizeof(state->out_buffer);
	state->out_request->zero=false;
	state->out_request->short_not_ok=false;
	return usb_ep_queue(state->function->endpoints[0],state->out_request);
}

static void diagnostic_in_complete(usb_ep*ep,usb_request*request){
	diagnostic_state*state=request?request->context:NULL;
	int r;
	(void)ep;
	if(!state||!state->configured)return;
	if(request->status&&request->status!=ESHUTDOWN&&request->status!=ECONNRESET)
		log_warn("bulk IN transfer failed: %s",strerror(request->status));
	if((r=diagnostic_queue_out(state))!=0&&r!=ESHUTDOWN)
		log_error("queue bulk OUT transfer failed: %s",strerror(r));
}

static void diagnostic_out_complete(usb_ep*ep,usb_request*request){
	diagnostic_state*state=request?request->context:NULL;
	int r;
	(void)ep;
	if(!state||!state->configured)return;
	if(request->status){
		if(request->status!=ESHUTDOWN&&request->status!=ECONNRESET)
			log_warn("bulk OUT transfer failed: %s",strerror(request->status));
		if((r=diagnostic_queue_out(state))!=0&&r!=ESHUTDOWN)
			log_error("requeue bulk OUT transfer failed: %s",strerror(r));
		return;
	}
	if(!request->actual){
		if((r=diagnostic_queue_out(state))!=0&&r!=ESHUTDOWN)
			log_error("requeue bulk OUT transfer failed: %s",strerror(r));
		return;
	}
	memcpy(state->in_buffer,state->out_buffer,request->actual);
	state->in_request->buf=state->in_buffer;
	state->in_request->length=request->actual;
	state->in_request->zero=false;
	state->in_request->short_not_ok=false;
	if((r=usb_ep_queue(state->function->endpoints[1],state->in_request))!=0){
		if(r!=ESHUTDOWN)log_error("queue bulk IN transfer failed: %s",strerror(r));
		if((r=diagnostic_queue_out(state))!=0&&r!=ESHUTDOWN)
			log_error("recover bulk OUT transfer failed: %s",strerror(r));
	}
}

static int diagnostic_disable(diagnostic_state*state){
	int first=0,r;
	if(unlikely(!state))return EINVAL;
	state->configured=false;
	if((r=usb_ep_disable(state->function->endpoints[1]))!=0)first=r;
	if((r=usb_ep_disable(state->function->endpoints[0]))!=0&&!first)first=r;
	return first;
}

static void diagnostic_prepare_endpoints(diagnostic_state*state,usb_speed speed){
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

static int diagnostic_set_configuration(usb_function*function,uint8_t configuration){
	diagnostic_state*state=function?function->private:NULL;
	int r;
	if(unlikely(!state||configuration>1U))return EINVAL;
	if((r=diagnostic_disable(state))!=0)return r;
	if(!configuration)return 0;
	diagnostic_prepare_endpoints(state,function->gadget->speed);
	if((r=usb_ep_enable(function->endpoints[0],&state->out_descriptor,NULL))!=0)return r;
	if((r=usb_ep_enable(function->endpoints[1],&state->in_descriptor,NULL))!=0){
		(void)usb_ep_disable(function->endpoints[0]);
		return r;
	}
	state->configured=true;
	if((r=diagnostic_queue_out(state))!=0){
		(void)diagnostic_disable(state);
		return r;
	}
	return 0;
}

static int diagnostic_describe(
	usb_function*function,usb_speed speed,bool other_speed,
	void*buffer,size_t capacity,size_t*length
){
	diagnostic_descriptors descriptor;
	uint16_t packet;
	if(unlikely(!function||!buffer||!length))return EINVAL;
	if(capacity<sizeof(descriptor))return ENOSPC;
	if(other_speed)speed=speed==USB_SPEED_HIGH?USB_SPEED_FULL:USB_SPEED_HIGH;
	packet=speed>=USB_SPEED_SUPER?1024U:speed==USB_SPEED_HIGH?512U:64U;
	memzero(&descriptor,sizeof(descriptor));
	descriptor.interface.bLength=sizeof(descriptor.interface);
	descriptor.interface.bDescriptorType=USB_DT_INTERFACE;
	descriptor.interface.bInterfaceNumber=usb_function_interface(function,0);
	descriptor.interface.bNumEndpoints=2;
	descriptor.interface.bInterfaceClass=USB_CLASS_VENDOR_SPEC;
	descriptor.bulk_out.bLength=sizeof(descriptor.bulk_out);
	descriptor.bulk_out.bDescriptorType=USB_DT_ENDPOINT;
	descriptor.bulk_out.bEndpointAddress=function->endpoints[0]->address;
	descriptor.bulk_out.bmAttributes=USB_ENDPOINT_XFER_BULK;
	descriptor.bulk_out.wMaxPacketSize=usb_cpu_to_le16(packet);
	descriptor.bulk_in=descriptor.bulk_out;
	descriptor.bulk_in.bEndpointAddress=function->endpoints[1]->address;
	memcpy(buffer,&descriptor,sizeof(descriptor));
	*length=sizeof(descriptor);
	return 0;
}

static int diagnostic_bind(usb_function*function){
	diagnostic_state*state;
	int r=ENOMEM;
	if(unlikely(!function||function->endpoint_count!=2U))return EINVAL;
	if(unlikely(!(state=memalign(USB_DMA_ALIGN,sizeof(*state)))))return ENOMEM;
	memzero(state,sizeof(*state));
	state->function=function;
	function->private=state;
	if(!(state->out_request=usb_ep_alloc_request(function->endpoints[0])))goto fail;
	if(!(state->in_request=usb_ep_alloc_request(function->endpoints[1])))goto fail;
	state->out_request->complete=diagnostic_out_complete;
	state->out_request->context=state;
	state->in_request->complete=diagnostic_in_complete;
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

static void diagnostic_unbind(usb_function*function){
	diagnostic_state*state=function?function->private:NULL;
	if(!state)return;
	(void)diagnostic_disable(state);
	if(state->in_request)usb_ep_free_request(function->endpoints[1],state->in_request);
	if(state->out_request)usb_ep_free_request(function->endpoints[0],state->out_request);
	function->private=NULL;
	free(state);
}

static const usb_function_endpoint diagnostic_endpoints[]={
	{.direction=USB_DIR_OUT,.type=USB_ENDPOINT_XFER_BULK},
	{.direction=USB_DIR_IN,.type=USB_ENDPOINT_XFER_BULK},
};

static const usb_function_driver diagnostic_driver={
	.name="diagnostic",
	.order=10,
	.interface_count=1,
	.endpoints=diagnostic_endpoints,
	.endpoint_count=ARRAY_SIZE(diagnostic_endpoints),
	.bind=diagnostic_bind,
	.unbind=diagnostic_unbind,
	.describe=diagnostic_describe,
	.setup=NULL,
	.set_configuration=diagnostic_set_configuration,
	.set_interface=NULL,
	.disconnect=NULL,
	.reset=NULL,
};

REGISTER_USB_FUNCTION(diagnostic_function,&diagnostic_driver);
