/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "usb-cdc-ecm"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<stdlib.h>
#include<net/if_arp.h>
#include<linux/if_ether.h>
#include<kernel/core/log.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/ethernet.h>
#include<kernel/usb/usb-composite.h>

#define USB_DT_INTERFACE_ASSOCIATION 0x0b
#define USB_DT_CS_INTERFACE 0x24
#define USB_CDC_HEADER_TYPE 0x00
#define USB_CDC_UNION_TYPE 0x06
#define USB_CDC_ETHERNET_TYPE 0x0f
#define USB_CDC_REQ_SET_ETHERNET_PACKET_FILTER 0x43
#define USB_CDC_REQ_GET_ETHERNET_STATISTIC 0x44
#define USB_CDC_NOTIFY_NETWORK_CONNECTION 0x00
#define CDC_ECM_FRAME_SIZE 2048U

typedef struct ecm_association_descriptor{
	uint8_t bLength;
	uint8_t bDescriptorType;
	uint8_t bFirstInterface;
	uint8_t bInterfaceCount;
	uint8_t bFunctionClass;
	uint8_t bFunctionSubClass;
	uint8_t bFunctionProtocol;
	uint8_t iFunction;
}cdecl_attr_packed ecm_association_descriptor;

typedef struct ecm_header_descriptor{
	uint8_t bFunctionLength;
	uint8_t bDescriptorType;
	uint8_t bDescriptorSubType;
	uint16_t bcdCDC;
}cdecl_attr_packed ecm_header_descriptor;

typedef struct ecm_union_descriptor{
	uint8_t bFunctionLength;
	uint8_t bDescriptorType;
	uint8_t bDescriptorSubType;
	uint8_t bMasterInterface0;
	uint8_t bSlaveInterface0;
}cdecl_attr_packed ecm_union_descriptor;

typedef struct ecm_ethernet_descriptor{
	uint8_t bFunctionLength;
	uint8_t bDescriptorType;
	uint8_t bDescriptorSubType;
	uint8_t iMACAddress;
	uint32_t bmEthernetStatistics;
	uint16_t wMaxSegmentSize;
	uint16_t wNumberMCFilters;
	uint8_t bNumberPowerFilters;
}cdecl_attr_packed ecm_ethernet_descriptor;

typedef struct ecm_descriptors{
	ecm_association_descriptor association;
	usb_interface_descriptor control_interface;
	ecm_header_descriptor header;
	ecm_union_descriptor function_union;
	ecm_ethernet_descriptor ethernet;
	usb_endpoint_descriptor notification;
	usb_interface_descriptor data_idle;
	usb_interface_descriptor data_active;
	usb_endpoint_descriptor bulk_out;
	usb_endpoint_descriptor bulk_in;
}cdecl_attr_packed ecm_descriptors;

typedef struct cdc_ecm_state{
	usb_function*function;
	net_device*netdev;
	usb_request*notification_request;
	usb_request*out_request;
	usb_request*in_request;
	usb_endpoint_descriptor notification_descriptor;
	usb_endpoint_descriptor out_descriptor;
	usb_endpoint_descriptor in_descriptor;
	uint8_t notification[8] usb_dma_aligned;
	uint8_t out_buffer[CDC_ECM_FRAME_SIZE] usb_dma_aligned;
	uint8_t in_buffer[CDC_ECM_FRAME_SIZE] usb_dma_aligned;
	uint8_t statistic[4] usb_dma_aligned;
	uint16_t packet_filter usb_dma_aligned;
	bool configured;
	bool data_enabled;
	bool tx_busy;
}cdc_ecm_state;

static_assert(sizeof(ecm_descriptors)==79,"CDC ECM descriptor size mismatch");
USB_DMA_OWN_LINES(cdc_ecm_state,notification,out_buffer);
USB_DMA_OWN_LINES(cdc_ecm_state,out_buffer,in_buffer);
USB_DMA_OWN_LINES(cdc_ecm_state,in_buffer,statistic);
USB_DMA_OWN_LINES(cdc_ecm_state,statistic,packet_filter);

static cdc_ecm_state*cdc_ecm_from_netdev(net_device*dev){
	cdc_ecm_state**state=netdev_priv(dev);
	return state?*state:NULL;
}

static int cdc_ecm_queue_out(cdc_ecm_state*state){
	if(unlikely(!state||!state->configured||!state->data_enabled))return ESHUTDOWN;
	state->out_request->buf=state->out_buffer;
	state->out_request->length=sizeof(state->out_buffer);
	state->out_request->zero=false;
	state->out_request->short_not_ok=false;
	return usb_ep_queue(state->function->endpoints[1],state->out_request);
}

static void cdc_ecm_in_complete(usb_ep*ep,usb_request*request){
	cdc_ecm_state*state=request?request->context:NULL;
	(void)ep;
	if(!state)return;
	if(request->status&&request->status!=ESHUTDOWN&&request->status!=ECONNRESET)
		log_warn("CDC ECM IN transfer failed: %s",strerror(request->status));
	__atomic_store_n(&state->tx_busy,false,__ATOMIC_RELEASE);
	(void)netdev_tx_wake(state->netdev);
}

static void cdc_ecm_out_complete(usb_ep*ep,usb_request*request){
	cdc_ecm_state*state=request?request->context:NULL;
	int r;
	(void)ep;
	if(!state||!state->configured||!state->data_enabled)return;
	if(!request->status&&request->actual>=ETH_HLEN)
		(void)ethernet_receive(state->netdev,state->out_buffer,request->actual);
	else if(request->status&&request->status!=ESHUTDOWN&&request->status!=ECONNRESET)
		log_warn("CDC ECM OUT transfer failed: %s",strerror(request->status));
	if((r=cdc_ecm_queue_out(state))!=0&&r!=ESHUTDOWN)
		log_error("requeue CDC ECM OUT transfer failed: %s",strerror(r));
}

static void cdc_ecm_notification_complete(usb_ep*ep,usb_request*request){
	(void)ep;
	if(request&&request->status&&request->status!=ESHUTDOWN&&request->status!=ECONNRESET)
		log_warn("CDC ECM notification failed: %s",strerror(request->status));
}

static int cdc_ecm_notify_connection(cdc_ecm_state*state,bool connected){
	usb_request*request=state->notification_request;
	uint8_t*notification=state->notification;
	notification[0]=0xa1;
	notification[1]=USB_CDC_NOTIFY_NETWORK_CONNECTION;
	notification[2]=connected?1:0;
	notification[3]=0;
	notification[4]=usb_function_interface(state->function,0);
	notification[5]=0;
	notification[6]=0;
	notification[7]=0;
	request->buf=notification;
	request->length=sizeof(state->notification);
	request->zero=false;
	request->short_not_ok=false;
	return usb_ep_queue(state->function->endpoints[0],request);
}

static int cdc_ecm_net_open(net_device*dev){
	cdc_ecm_state*state=cdc_ecm_from_netdev(dev);
	return netdev_set_carrier(dev,state&&state->data_enabled);
}

static int cdc_ecm_net_stop(net_device*dev){
	return netdev_set_carrier(dev,false);
}

static int cdc_ecm_set_mtu(net_device*dev,uint32_t mtu){
	(void)dev;
	return mtu>=ETH_MIN_MTU&&mtu<=1500U?0:EINVAL;
}

static int cdc_ecm_xmit(net_device*dev,const void*packet,size_t length){
	cdc_ecm_state*state=cdc_ecm_from_netdev(dev);
	bool expected=false;
	int r;
	if(unlikely(!state||!packet||length>sizeof(state->in_buffer)))return EMSGSIZE;
	if(!state->configured||!state->data_enabled)return ENETDOWN;
	if(!__atomic_compare_exchange_n(&state->tx_busy,&expected,true,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return EAGAIN;
	memcpy(state->in_buffer,packet,length);
	state->in_request->buf=state->in_buffer;
	state->in_request->length=length;
	state->in_request->zero=true;
	state->in_request->short_not_ok=false;
	if((r=usb_ep_queue(state->function->endpoints[2],state->in_request))!=0){
		__atomic_store_n(&state->tx_busy,false,__ATOMIC_RELEASE);
		return r==ENOMEM||r==EBUSY?EAGAIN:r;
	}
	return 0;
}

static const net_device_ops cdc_ecm_net_ops={
	.open=cdc_ecm_net_open,
	.stop=cdc_ecm_net_stop,
	.start_xmit=cdc_ecm_xmit,
	.start_xmit_protocol=NULL,
	.set_mtu=cdc_ecm_set_mtu,
	.set_mac_address=NULL,
	.set_rx_mode=NULL,
};

static int cdc_ecm_disable_data(cdc_ecm_state*state){
	int first=0,r;
	if(!state)return EINVAL;
	state->data_enabled=false;
	(void)netdev_set_carrier(state->netdev,false);
	if((r=usb_ep_disable(state->function->endpoints[2]))!=0)first=r;
	if((r=usb_ep_disable(state->function->endpoints[1]))!=0&&!first)first=r;
	__atomic_store_n(&state->tx_busy,false,__ATOMIC_RELEASE);
	return first;
}

static int cdc_ecm_disable(cdc_ecm_state*state){
	int first,r;
	if(unlikely(!state))return EINVAL;
	state->configured=false;
	first=cdc_ecm_disable_data(state);
	if((r=usb_ep_disable(state->function->endpoints[0]))!=0&&!first)first=r;
	return first;
}

static void cdc_ecm_prepare_endpoints(cdc_ecm_state*state,usb_speed speed){
	uint16_t packet=speed>=USB_SPEED_SUPER?1024U:speed==USB_SPEED_HIGH?512U:64U;
	state->notification_descriptor=(usb_endpoint_descriptor){
		.bLength=sizeof(state->notification_descriptor),
		.bDescriptorType=USB_DT_ENDPOINT,
		.bEndpointAddress=state->function->endpoints[0]->address,
		.bmAttributes=USB_ENDPOINT_XFER_INT,
		.wMaxPacketSize=usb_cpu_to_le16(16),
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

static int cdc_ecm_enable_data(cdc_ecm_state*state){
	int r;
	if(state->data_enabled)return 0;
	if((r=usb_ep_enable(state->function->endpoints[1],&state->out_descriptor,NULL))!=0)return r;
	if((r=usb_ep_enable(state->function->endpoints[2],&state->in_descriptor,NULL))!=0){
		(void)usb_ep_disable(state->function->endpoints[1]);
		return r;
	}
	state->data_enabled=true;
	if((r=cdc_ecm_queue_out(state))!=0){
		(void)cdc_ecm_disable_data(state);
		return r;
	}
	(void)netdev_set_carrier(state->netdev,true);
	if((r=cdc_ecm_notify_connection(state,true))!=0&&r!=ESHUTDOWN)
		log_warn("queue CDC ECM connection notification failed: %s",strerror(r));
	return 0;
}

static int cdc_ecm_set_configuration(usb_function*function,uint8_t configuration){
	cdc_ecm_state*state=function?function->private:NULL;
	int r;
	if(unlikely(!state||configuration>1U))return EINVAL;
	if((r=cdc_ecm_disable(state))!=0)return r;
	if(!configuration)return 0;
	cdc_ecm_prepare_endpoints(state,function->gadget->speed);
	if((r=usb_ep_enable(function->endpoints[0],&state->notification_descriptor,NULL))!=0)return r;
	state->configured=true;
	return 0;
}

static int cdc_ecm_set_interface(usb_function*function,uint8_t interface,uint8_t alternate){
	cdc_ecm_state*state=function?function->private:NULL;
	uint8_t control=usb_function_interface(function,0);
	uint8_t data=usb_function_interface(function,1);
	if(unlikely(!state||!state->configured))return ESHUTDOWN;
	if(interface==control)return alternate?EINVAL:0;
	if(interface!=data||alternate>1U)return EINVAL;
	if(!alternate)return cdc_ecm_disable_data(state);
	return cdc_ecm_enable_data(state);
}

static int cdc_ecm_setup(usb_function*function,const usb_ctrlrequest*request){
	cdc_ecm_state*state=function?function->private:NULL;
	uint16_t value,index,length;
	if(unlikely(!state||!request))return EINVAL;
	value=usb_get_le16(&request->wValue);
	index=usb_get_le16(&request->wIndex);
	length=usb_get_le16(&request->wLength);
	if(index!=usb_function_interface(function,0))return EINVAL;
	switch(request->bRequest){
		case USB_CDC_REQ_SET_ETHERNET_PACKET_FILTER:
			if(request->bRequestType!=0x21||length)return EINVAL;
			state->packet_filter=value;
			return 0;
		case USB_CDC_REQ_GET_ETHERNET_STATISTIC:
			if(request->bRequestType!=0xa1||length!=4U)return EINVAL;
			memzero(state->statistic,sizeof(state->statistic));
			return usb_composite_ep0_queue(function,state->statistic,sizeof(state->statistic),NULL,NULL);
		default:return ENOTSUP;
	}
}

static int cdc_ecm_describe(
	usb_function*function,usb_speed speed,bool other_speed,
	void*buffer,size_t capacity,size_t*length
){
	ecm_descriptors descriptor;
	uint8_t control,data;
	uint16_t packet;
	if(unlikely(!function||!buffer||!length))return EINVAL;
	if(capacity<sizeof(descriptor))return ENOSPC;
	if(other_speed)speed=speed==USB_SPEED_HIGH?USB_SPEED_FULL:USB_SPEED_HIGH;
	packet=speed>=USB_SPEED_SUPER?1024U:speed==USB_SPEED_HIGH?512U:64U;
	control=usb_function_interface(function,0);
	data=usb_function_interface(function,1);
	memzero(&descriptor,sizeof(descriptor));
	descriptor.association.bLength=sizeof(descriptor.association);
	descriptor.association.bDescriptorType=USB_DT_INTERFACE_ASSOCIATION;
	descriptor.association.bFirstInterface=control;
	descriptor.association.bInterfaceCount=2;
	descriptor.association.bFunctionClass=USB_CLASS_COMM;
	descriptor.association.bFunctionSubClass=0x06;
	descriptor.association.bFunctionProtocol=0;
	descriptor.control_interface.bLength=sizeof(descriptor.control_interface);
	descriptor.control_interface.bDescriptorType=USB_DT_INTERFACE;
	descriptor.control_interface.bInterfaceNumber=control;
	descriptor.control_interface.bNumEndpoints=1;
	descriptor.control_interface.bInterfaceClass=USB_CLASS_COMM;
	descriptor.control_interface.bInterfaceSubClass=0x06;
	descriptor.header.bFunctionLength=sizeof(descriptor.header);
	descriptor.header.bDescriptorType=USB_DT_CS_INTERFACE;
	descriptor.header.bDescriptorSubType=USB_CDC_HEADER_TYPE;
	descriptor.header.bcdCDC=usb_cpu_to_le16(0x0110);
	descriptor.function_union.bFunctionLength=sizeof(descriptor.function_union);
	descriptor.function_union.bDescriptorType=USB_DT_CS_INTERFACE;
	descriptor.function_union.bDescriptorSubType=USB_CDC_UNION_TYPE;
	descriptor.function_union.bMasterInterface0=control;
	descriptor.function_union.bSlaveInterface0=data;
	descriptor.ethernet.bFunctionLength=sizeof(descriptor.ethernet);
	descriptor.ethernet.bDescriptorType=USB_DT_CS_INTERFACE;
	descriptor.ethernet.bDescriptorSubType=USB_CDC_ETHERNET_TYPE;
	descriptor.ethernet.iMACAddress=5;
	descriptor.ethernet.wMaxSegmentSize=usb_cpu_to_le16(1514);
	descriptor.notification.bLength=sizeof(descriptor.notification);
	descriptor.notification.bDescriptorType=USB_DT_ENDPOINT;
	descriptor.notification.bEndpointAddress=function->endpoints[0]->address;
	descriptor.notification.bmAttributes=USB_ENDPOINT_XFER_INT;
	descriptor.notification.wMaxPacketSize=usb_cpu_to_le16(16);
	descriptor.notification.bInterval=speed>=USB_SPEED_HIGH?9:10;
	descriptor.data_idle.bLength=sizeof(descriptor.data_idle);
	descriptor.data_idle.bDescriptorType=USB_DT_INTERFACE;
	descriptor.data_idle.bInterfaceNumber=data;
	descriptor.data_idle.bAlternateSetting=0;
	descriptor.data_idle.bNumEndpoints=0;
	descriptor.data_idle.bInterfaceClass=USB_CLASS_CDC_DATA;
	descriptor.data_active=descriptor.data_idle;
	descriptor.data_active.bAlternateSetting=1;
	descriptor.data_active.bNumEndpoints=2;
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

static int cdc_ecm_bind(usb_function*function){
	static const uint8_t mac[]={0x02,0x00,0x00,0x00,0x00,0x01};
	cdc_ecm_state*state;
	net_device*netdev;
	int r=ENOMEM;
	if(unlikely(!function||function->endpoint_count!=3U))return EINVAL;
	if(unlikely(!(state=memalign(USB_DMA_ALIGN,sizeof(*state)))))return ENOMEM;
	memzero(state,sizeof(*state));
	state->function=function;
	function->private=state;
	if(!(state->notification_request=usb_ep_alloc_request(function->endpoints[0])))goto fail;
	if(!(state->out_request=usb_ep_alloc_request(function->endpoints[1])))goto fail;
	if(!(state->in_request=usb_ep_alloc_request(function->endpoints[2])))goto fail;
	state->notification_request->complete=cdc_ecm_notification_complete;
	state->notification_request->context=state;
	state->out_request->complete=cdc_ecm_out_complete;
	state->out_request->context=state;
	state->in_request->complete=cdc_ecm_in_complete;
	state->in_request->context=state;
	if(unlikely(!(netdev=netdev_alloc(sizeof(cdc_ecm_state*),"ecm%d",&cdc_ecm_net_ops))))goto fail;
	*(cdc_ecm_state**)netdev_priv(netdev)=state;
	netdev->type=ARPHRD_ETHER;
	netdev->usb=true;
	netdev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	netdev->mtu=1500;
	if((r=netdev_set_address(netdev,mac,sizeof(mac)))!=0)goto fail_netdev;
	if((r=netdev_register(netdev))!=0)goto fail_netdev;
	state->netdev=netdev;
	return 0;
fail_netdev:
	netdev_put(netdev);
fail:
	r=errno?:r;
	if(state->in_request)usb_ep_free_request(function->endpoints[2],state->in_request);
	if(state->out_request)usb_ep_free_request(function->endpoints[1],state->out_request);
	if(state->notification_request)usb_ep_free_request(function->endpoints[0],state->notification_request);
	function->private=NULL;
	free(state);
	return r?:ENOMEM;
}

static void cdc_ecm_unbind(usb_function*function){
	cdc_ecm_state*state=function?function->private:NULL;
	int r;
	if(!state)return;
	(void)cdc_ecm_disable(state);
	if(state->netdev){
		if(state->netdev->registered&&(r=netdev_unregister(state->netdev))!=0){
			log_error("unregister CDC ECM network device failed: %s",strerror(r));
			return;
		}
		netdev_put(state->netdev);
	}
	if(state->in_request)usb_ep_free_request(function->endpoints[2],state->in_request);
	if(state->out_request)usb_ep_free_request(function->endpoints[1],state->out_request);
	if(state->notification_request)usb_ep_free_request(function->endpoints[0],state->notification_request);
	function->private=NULL;
	free(state);
}

static const usb_function_endpoint cdc_ecm_endpoints[]={
	{.direction=USB_DIR_IN,.type=USB_ENDPOINT_XFER_INT},
	{.direction=USB_DIR_OUT,.type=USB_ENDPOINT_XFER_BULK},
	{.direction=USB_DIR_IN,.type=USB_ENDPOINT_XFER_BULK},
};

static const usb_function_driver cdc_ecm_driver={
	.name="cdc-ecm",
	.order=30,
	.interface_count=2,
	.has_iad=true,
	.endpoints=cdc_ecm_endpoints,
	.endpoint_count=ARRAY_SIZE(cdc_ecm_endpoints),
	.bind=cdc_ecm_bind,
	.unbind=cdc_ecm_unbind,
	.describe=cdc_ecm_describe,
	.setup=cdc_ecm_setup,
	.set_configuration=cdc_ecm_set_configuration,
	.set_interface=cdc_ecm_set_interface,
	.disconnect=NULL,
	.reset=NULL,
};

REGISTER_USB_FUNCTION(cdc_ecm_function,&cdc_ecm_driver);
