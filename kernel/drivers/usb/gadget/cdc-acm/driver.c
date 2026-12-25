/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "usb-cdc-acm"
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

#define USB_DT_INTERFACE_ASSOCIATION 0x0b
#define USB_DT_CS_INTERFACE 0x24
#define USB_CDC_HEADER_TYPE 0x00
#define USB_CDC_CALL_MANAGEMENT_TYPE 0x01
#define USB_CDC_ACM_TYPE 0x02
#define USB_CDC_UNION_TYPE 0x06
#define USB_CDC_REQ_SET_LINE_CODING 0x20
#define USB_CDC_REQ_GET_LINE_CODING 0x21
#define USB_CDC_REQ_SET_CONTROL_LINE_STATE 0x22
#define USB_CDC_REQ_SEND_BREAK 0x23
#define CDC_ACM_BUFFER_SIZE 4096U

typedef struct usb_interface_association_descriptor{
	uint8_t bLength;
	uint8_t bDescriptorType;
	uint8_t bFirstInterface;
	uint8_t bInterfaceCount;
	uint8_t bFunctionClass;
	uint8_t bFunctionSubClass;
	uint8_t bFunctionProtocol;
	uint8_t iFunction;
}cdecl_attr_packed usb_interface_association_descriptor;

typedef struct cdc_header_descriptor{
	uint8_t bFunctionLength;
	uint8_t bDescriptorType;
	uint8_t bDescriptorSubType;
	uint16_t bcdCDC;
}cdecl_attr_packed cdc_header_descriptor;

typedef struct cdc_call_management_descriptor{
	uint8_t bFunctionLength;
	uint8_t bDescriptorType;
	uint8_t bDescriptorSubType;
	uint8_t bmCapabilities;
	uint8_t bDataInterface;
}cdecl_attr_packed cdc_call_management_descriptor;

typedef struct cdc_acm_descriptor{
	uint8_t bFunctionLength;
	uint8_t bDescriptorType;
	uint8_t bDescriptorSubType;
	uint8_t bmCapabilities;
}cdecl_attr_packed cdc_acm_descriptor;

typedef struct cdc_union_descriptor{
	uint8_t bFunctionLength;
	uint8_t bDescriptorType;
	uint8_t bDescriptorSubType;
	uint8_t bMasterInterface0;
	uint8_t bSlaveInterface0;
}cdecl_attr_packed cdc_union_descriptor;

typedef struct cdc_acm_descriptors{
	usb_interface_association_descriptor association;
	usb_interface_descriptor control_interface;
	cdc_header_descriptor header;
	cdc_call_management_descriptor call_management;
	cdc_acm_descriptor acm;
	cdc_union_descriptor function_union;
	usb_endpoint_descriptor notification;
	usb_interface_descriptor data_interface;
	usb_endpoint_descriptor bulk_out;
	usb_endpoint_descriptor bulk_in;
}cdecl_attr_packed cdc_acm_descriptors;

typedef struct cdc_acm_state{
	usb_function*function;
	usb_request*out_request;
	usb_request*in_request;
	usb_endpoint_descriptor notification_descriptor;
	usb_endpoint_descriptor out_descriptor;
	usb_endpoint_descriptor in_descriptor;
	uint8_t line_coding[7] usb_dma_aligned;
	uint8_t out_buffer[CDC_ACM_BUFFER_SIZE] usb_dma_aligned;
	uint8_t in_buffer[CDC_ACM_BUFFER_SIZE] usb_dma_aligned;
	uint16_t control_line_state usb_dma_aligned;
	uint16_t break_duration;
	bool configured;
}cdc_acm_state;

static_assert(sizeof(cdc_acm_descriptors)==66,"CDC ACM descriptor size mismatch");
USB_DMA_OWN_LINES(cdc_acm_state,line_coding,out_buffer);
USB_DMA_OWN_LINES(cdc_acm_state,out_buffer,in_buffer);
USB_DMA_OWN_LINES(cdc_acm_state,in_buffer,control_line_state);

static int cdc_acm_queue_out(cdc_acm_state*state){
	if(unlikely(!state||!state->configured))return ESHUTDOWN;
	state->out_request->buf=state->out_buffer;
	state->out_request->length=sizeof(state->out_buffer);
	state->out_request->zero=false;
	state->out_request->short_not_ok=false;
	return usb_ep_queue(state->function->endpoints[1],state->out_request);
}

static void cdc_acm_in_complete(usb_ep*ep,usb_request*request){
	cdc_acm_state*state=request?request->context:NULL;
	int r;
	(void)ep;
	if(!state||!state->configured)return;
	if(request->status&&request->status!=ESHUTDOWN&&request->status!=ECONNRESET)
		log_warn("CDC ACM IN transfer failed: %s",strerror(request->status));
	if((r=cdc_acm_queue_out(state))!=0&&r!=ESHUTDOWN)
		log_error("queue CDC ACM OUT transfer failed: %s",strerror(r));
}

static void cdc_acm_out_complete(usb_ep*ep,usb_request*request){
	cdc_acm_state*state=request?request->context:NULL;
	int r;
	(void)ep;
	if(!state||!state->configured)return;
	if(request->status||!request->actual){
		if(request->status&&request->status!=ESHUTDOWN&&request->status!=ECONNRESET)
			log_warn("CDC ACM OUT transfer failed: %s",strerror(request->status));
		if((r=cdc_acm_queue_out(state))!=0&&r!=ESHUTDOWN)
			log_error("requeue CDC ACM OUT transfer failed: %s",strerror(r));
		return;
	}
	memcpy(state->in_buffer,state->out_buffer,request->actual);
	state->in_request->buf=state->in_buffer;
	state->in_request->length=request->actual;
	state->in_request->zero=false;
	state->in_request->short_not_ok=false;
	if((r=usb_ep_queue(state->function->endpoints[2],state->in_request))!=0){
		if(r!=ESHUTDOWN)log_error("queue CDC ACM IN transfer failed: %s",strerror(r));
		if((r=cdc_acm_queue_out(state))!=0&&r!=ESHUTDOWN)
			log_error("recover CDC ACM OUT transfer failed: %s",strerror(r));
	}
}

static void cdc_acm_line_coding_complete(usb_ep*ep,usb_request*request){
	cdc_acm_state*state=request?request->context:NULL;
	(void)ep;
	if(!state||request->status||request->actual!=sizeof(state->line_coding))return;
	if(state->line_coding[4]>2U||state->line_coding[5]>4U||state->line_coding[6]<5U||state->line_coding[6]>8U){
		static const uint8_t defaults[]={0x00,0xc2,0x01,0x00,0x00,0x00,0x08};
		memcpy(state->line_coding,defaults,sizeof(defaults));
	}
}

static int cdc_acm_disable(cdc_acm_state*state){
	int first=0,r;
	if(unlikely(!state))return EINVAL;
	state->configured=false;
	for(unsigned index=3U;index>0;index--)
		if((r=usb_ep_disable(state->function->endpoints[index-1U]))!=0&&!first)first=r;
	return first;
}

static void cdc_acm_prepare_endpoints(cdc_acm_state*state,usb_speed speed){
	uint16_t packet=speed>=USB_SPEED_SUPER?1024U:speed==USB_SPEED_HIGH?512U:64U;
	state->notification_descriptor=(usb_endpoint_descriptor){
		.bLength=sizeof(state->notification_descriptor),
		.bDescriptorType=USB_DT_ENDPOINT,
		.bEndpointAddress=state->function->endpoints[0]->address,
		.bmAttributes=USB_ENDPOINT_XFER_INT,
		.wMaxPacketSize=usb_cpu_to_le16(10),
		.bInterval=speed>=USB_SPEED_HIGH?9:10,
	};
	state->out_descriptor=(usb_endpoint_descriptor){
		.bLength=sizeof(state->out_descriptor),
		.bDescriptorType=USB_DT_ENDPOINT,
		.bEndpointAddress=state->function->endpoints[1]->address,
		.bmAttributes=USB_ENDPOINT_XFER_BULK,
		.wMaxPacketSize=usb_cpu_to_le16(packet),
		.bInterval=0,
	};
	state->in_descriptor=state->out_descriptor;
	state->in_descriptor.bEndpointAddress=state->function->endpoints[2]->address;
}

static int cdc_acm_set_configuration(usb_function*function,uint8_t configuration){
	cdc_acm_state*state=function?function->private:NULL;
	int r;
	if(unlikely(!state||configuration>1U))return EINVAL;
	if((r=cdc_acm_disable(state))!=0)return r;
	if(!configuration)return 0;
	cdc_acm_prepare_endpoints(state,function->gadget->speed);
	if((r=usb_ep_enable(function->endpoints[0],&state->notification_descriptor,NULL))!=0)return r;
	if((r=usb_ep_enable(function->endpoints[1],&state->out_descriptor,NULL))!=0)goto fail_notification;
	if((r=usb_ep_enable(function->endpoints[2],&state->in_descriptor,NULL))!=0)goto fail_out;
	state->configured=true;
	if((r=cdc_acm_queue_out(state))!=0)goto fail_all;
	return 0;
fail_all:
	state->configured=false;
	(void)usb_ep_disable(function->endpoints[2]);
fail_out:
	(void)usb_ep_disable(function->endpoints[1]);
fail_notification:
	(void)usb_ep_disable(function->endpoints[0]);
	return r;
}

static int cdc_acm_setup(usb_function*function,const usb_ctrlrequest*request){
	cdc_acm_state*state=function?function->private:NULL;
	uint16_t value,index,length;
	uint8_t control_interface;
	if(unlikely(!state||!request))return EINVAL;
	value=usb_get_le16(&request->wValue);
	index=usb_get_le16(&request->wIndex);
	length=usb_get_le16(&request->wLength);
	control_interface=usb_function_interface(function,0);
	if(index!=control_interface)return EINVAL;
	switch(request->bRequest){
		case USB_CDC_REQ_SET_LINE_CODING:
			if(request->bRequestType!=0x21||value||length!=sizeof(state->line_coding))return EINVAL;
			return usb_composite_ep0_queue(
				function,state->line_coding,sizeof(state->line_coding),
				cdc_acm_line_coding_complete,state
			);
		case USB_CDC_REQ_GET_LINE_CODING:
			if(request->bRequestType!=0xa1||value||length!=sizeof(state->line_coding))return EINVAL;
			return usb_composite_ep0_queue(function,state->line_coding,sizeof(state->line_coding),NULL,NULL);
		case USB_CDC_REQ_SET_CONTROL_LINE_STATE:
			if(request->bRequestType!=0x21||length)return EINVAL;
			state->control_line_state=value;
			return 0;
		case USB_CDC_REQ_SEND_BREAK:
			if(request->bRequestType!=0x21||length)return EINVAL;
			state->break_duration=value;
			return 0;
		default:return ENOTSUP;
	}
}

static int cdc_acm_set_interface(usb_function*function,uint8_t interface,uint8_t alternate){
	if(unlikely(!function))return EINVAL;
	if(interface<function->first_interface||interface>=function->first_interface+2U)return EINVAL;
	return alternate?EINVAL:0;
}

static int cdc_acm_describe(
	usb_function*function,usb_speed speed,bool other_speed,
	void*buffer,size_t capacity,size_t*length
){
	cdc_acm_descriptors descriptor;
	uint8_t control_interface,data_interface;
	uint16_t packet;
	if(unlikely(!function||!buffer||!length))return EINVAL;
	if(capacity<sizeof(descriptor))return ENOSPC;
	if(other_speed)speed=speed==USB_SPEED_HIGH?USB_SPEED_FULL:USB_SPEED_HIGH;
	packet=speed>=USB_SPEED_SUPER?1024U:speed==USB_SPEED_HIGH?512U:64U;
	control_interface=usb_function_interface(function,0);
	data_interface=usb_function_interface(function,1);
	memzero(&descriptor,sizeof(descriptor));
	descriptor.association.bLength=sizeof(descriptor.association);
	descriptor.association.bDescriptorType=USB_DT_INTERFACE_ASSOCIATION;
	descriptor.association.bFirstInterface=control_interface;
	descriptor.association.bInterfaceCount=2;
	descriptor.association.bFunctionClass=USB_CLASS_COMM;
	descriptor.association.bFunctionSubClass=0x02;
	descriptor.association.bFunctionProtocol=0x01;
	descriptor.control_interface.bLength=sizeof(descriptor.control_interface);
	descriptor.control_interface.bDescriptorType=USB_DT_INTERFACE;
	descriptor.control_interface.bInterfaceNumber=control_interface;
	descriptor.control_interface.bNumEndpoints=1;
	descriptor.control_interface.bInterfaceClass=USB_CLASS_COMM;
	descriptor.control_interface.bInterfaceSubClass=0x02;
	descriptor.control_interface.bInterfaceProtocol=0x01;
	descriptor.header.bFunctionLength=sizeof(descriptor.header);
	descriptor.header.bDescriptorType=USB_DT_CS_INTERFACE;
	descriptor.header.bDescriptorSubType=USB_CDC_HEADER_TYPE;
	descriptor.header.bcdCDC=usb_cpu_to_le16(0x0110);
	descriptor.call_management.bFunctionLength=sizeof(descriptor.call_management);
	descriptor.call_management.bDescriptorType=USB_DT_CS_INTERFACE;
	descriptor.call_management.bDescriptorSubType=USB_CDC_CALL_MANAGEMENT_TYPE;
	descriptor.call_management.bDataInterface=data_interface;
	descriptor.acm.bFunctionLength=sizeof(descriptor.acm);
	descriptor.acm.bDescriptorType=USB_DT_CS_INTERFACE;
	descriptor.acm.bDescriptorSubType=USB_CDC_ACM_TYPE;
	descriptor.acm.bmCapabilities=0x06;
	descriptor.function_union.bFunctionLength=sizeof(descriptor.function_union);
	descriptor.function_union.bDescriptorType=USB_DT_CS_INTERFACE;
	descriptor.function_union.bDescriptorSubType=USB_CDC_UNION_TYPE;
	descriptor.function_union.bMasterInterface0=control_interface;
	descriptor.function_union.bSlaveInterface0=data_interface;
	descriptor.notification.bLength=sizeof(descriptor.notification);
	descriptor.notification.bDescriptorType=USB_DT_ENDPOINT;
	descriptor.notification.bEndpointAddress=function->endpoints[0]->address;
	descriptor.notification.bmAttributes=USB_ENDPOINT_XFER_INT;
	descriptor.notification.wMaxPacketSize=usb_cpu_to_le16(10);
	descriptor.notification.bInterval=speed>=USB_SPEED_HIGH?9:10;
	descriptor.data_interface.bLength=sizeof(descriptor.data_interface);
	descriptor.data_interface.bDescriptorType=USB_DT_INTERFACE;
	descriptor.data_interface.bInterfaceNumber=data_interface;
	descriptor.data_interface.bNumEndpoints=2;
	descriptor.data_interface.bInterfaceClass=USB_CLASS_CDC_DATA;
	descriptor.bulk_out.bLength=sizeof(descriptor.bulk_out);
	descriptor.bulk_out.bDescriptorType=USB_DT_ENDPOINT;
	descriptor.bulk_out.bEndpointAddress=function->endpoints[1]->address;
	descriptor.bulk_out.bmAttributes=USB_ENDPOINT_XFER_BULK;
	descriptor.bulk_out.wMaxPacketSize=usb_cpu_to_le16(packet);
	descriptor.bulk_in=descriptor.bulk_out;
	descriptor.bulk_in.bEndpointAddress=function->endpoints[2]->address;
	memcpy(buffer,&descriptor,sizeof(descriptor));
	*length=sizeof(descriptor);
	return 0;
}

static int cdc_acm_bind(usb_function*function){
	static const uint8_t default_line_coding[]={0x00,0xc2,0x01,0x00,0x00,0x00,0x08};
	cdc_acm_state*state;
	int r=ENOMEM;
	if(unlikely(!function||function->endpoint_count!=3U))return EINVAL;
	if(unlikely(!(state=memalign(USB_DMA_ALIGN,sizeof(*state)))))return ENOMEM;
	memzero(state,sizeof(*state));
	state->function=function;
	memcpy(state->line_coding,default_line_coding,sizeof(default_line_coding));
	function->private=state;
	if(!(state->out_request=usb_ep_alloc_request(function->endpoints[1])))goto fail;
	if(!(state->in_request=usb_ep_alloc_request(function->endpoints[2])))goto fail;
	state->out_request->complete=cdc_acm_out_complete;
	state->out_request->context=state;
	state->in_request->complete=cdc_acm_in_complete;
	state->in_request->context=state;
	return 0;
fail:
	r=errno?:ENOMEM;
	if(state->in_request)usb_ep_free_request(function->endpoints[2],state->in_request);
	if(state->out_request)usb_ep_free_request(function->endpoints[1],state->out_request);
	function->private=NULL;
	free(state);
	return r;
}

static void cdc_acm_unbind(usb_function*function){
	cdc_acm_state*state=function?function->private:NULL;
	if(!state)return;
	(void)cdc_acm_disable(state);
	if(state->in_request)usb_ep_free_request(function->endpoints[2],state->in_request);
	if(state->out_request)usb_ep_free_request(function->endpoints[1],state->out_request);
	function->private=NULL;
	free(state);
}

static const usb_function_endpoint cdc_acm_endpoints[]={
	{.direction=USB_DIR_IN,.type=USB_ENDPOINT_XFER_INT},
	{.direction=USB_DIR_OUT,.type=USB_ENDPOINT_XFER_BULK},
	{.direction=USB_DIR_IN,.type=USB_ENDPOINT_XFER_BULK},
};

static const usb_function_driver cdc_acm_driver={
	.name="cdc-acm",
	.order=20,
	.interface_count=2,
	.has_iad=true,
	.endpoints=cdc_acm_endpoints,
	.endpoint_count=ARRAY_SIZE(cdc_acm_endpoints),
	.bind=cdc_acm_bind,
	.unbind=cdc_acm_unbind,
	.describe=cdc_acm_describe,
	.setup=cdc_acm_setup,
	.set_configuration=cdc_acm_set_configuration,
	.set_interface=cdc_acm_set_interface,
	.disconnect=NULL,
	.reset=NULL,
};

REGISTER_USB_FUNCTION(cdc_acm_function,&cdc_acm_driver);
