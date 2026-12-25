/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "usb-cdc-ncm"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<stdlib.h>
#include<stdio.h>
#include<net/if_arp.h>
#include<linux/if_ether.h>
#include<kernel/core/log.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/net/netdevice.h>
#include<kernel/usb/usb-composite.h>
#include"ncm.h"

#define USB_CDC_REQ_GET_NTB_PARAMETERS 0x80
#define USB_CDC_REQ_GET_NTB_FORMAT 0x83
#define USB_CDC_REQ_SET_NTB_FORMAT 0x84
#define USB_CDC_REQ_GET_NTB_INPUT_SIZE 0x85
#define USB_CDC_REQ_SET_NTB_INPUT_SIZE 0x86
#define USB_CDC_REQ_GET_MAX_DATAGRAM_SIZE 0x87
#define USB_CDC_REQ_SET_MAX_DATAGRAM_SIZE 0x88
#define USB_CDC_REQ_GET_CRC_MODE 0x89
#define USB_CDC_REQ_SET_CRC_MODE 0x8a
#define USB_CDC_REQ_SET_ETHERNET_PACKET_FILTER 0x43
#define USB_CDC_NOTIFY_NETWORK_CONNECTION 0x00
#define NCM_CONTROL_INPUT_SIZE 1U
#define NCM_CONTROL_DATAGRAM_SIZE 2U

static cdc_ncm_state*cdc_ncm_from_netdev(net_device*dev){
	cdc_ncm_state**state=netdev_priv(dev);
	return state?*state:NULL;
}

static int cdc_ncm_queue_out(cdc_ncm_state*state){
	if(unlikely(!state||!state->configured||!state->data_enabled))return ESHUTDOWN;
	state->out_request->buf=state->out_buffer;
	state->out_request->length=sizeof(state->out_buffer);
	state->out_request->zero=false;
	state->out_request->short_not_ok=false;
	return usb_ep_queue(state->function->endpoints[1],state->out_request);
}

static void cdc_ncm_in_complete(usb_ep*ep,usb_request*request){
	cdc_ncm_state*state=request?request->context:NULL;
	(void)ep;
	if(!state)return;
	if(request->status&&request->status!=ESHUTDOWN&&request->status!=ECONNRESET)
		log_warn("CDC NCM IN transfer failed: %s",strerror(request->status));
	__atomic_store_n(&state->tx_busy,false,__ATOMIC_RELEASE);
	(void)netdev_tx_wake(state->netdev);
}

static void cdc_ncm_out_complete(usb_ep*ep,usb_request*request){
	cdc_ncm_state*state=request?request->context:NULL;
	int r;
	(void)ep;
	if(!state||!state->configured||!state->data_enabled)return;
	if(!request->status&&request->actual){
		r=cdc_ncm_receive_ntb(state,state->out_buffer,request->actual);
		if(r&&r!=ENETDOWN&&r!=ENOPROTOOPT)
			log_warn("CDC NCM NTB rejected: %s",strerror(r));
	}else if(request->status&&request->status!=ESHUTDOWN&&request->status!=ECONNRESET)
		log_warn("CDC NCM OUT transfer failed: %s",strerror(request->status));
	if((r=cdc_ncm_queue_out(state))!=0&&r!=ESHUTDOWN)
		log_error("requeue CDC NCM OUT transfer failed: %s",strerror(r));
}

static void cdc_ncm_notification_complete(usb_ep*ep,usb_request*request){
	(void)ep;
	if(request&&request->status&&request->status!=ESHUTDOWN&&request->status!=ECONNRESET)
		log_warn("CDC NCM notification failed: %s",strerror(request->status));
}

static void cdc_ncm_control_complete(usb_ep*ep,usb_request*request){
	cdc_ncm_state*state=request?request->context:NULL;
	uint32_t input_size;
	uint16_t datagram_size;
	(void)ep;
	if(!state||request->status)return;
	if(state->control_request==NCM_CONTROL_INPUT_SIZE&&request->actual==4U){
		input_size=usb_get_le32(state->control_buffer);
		if(input_size>=2048U&&input_size<=CDC_NCM_NTB_SIZE)
			__atomic_store_n(&state->ntb_input_size,input_size,__ATOMIC_RELEASE);
	}else if(state->control_request==NCM_CONTROL_DATAGRAM_SIZE&&request->actual==2U){
		datagram_size=usb_get_le16(state->control_buffer);
		if(datagram_size>=ETH_HLEN&&datagram_size<=CDC_NCM_MAX_FRAME)state->max_datagram_size=datagram_size;
	}
	state->control_request=0;
}

static int cdc_ncm_notify_connection(cdc_ncm_state*state,bool connected){
	usb_request*request=state->notification_request;
	uint8_t*notification=state->notification;
	/* Alternate changes can repeat before the host consumes this notice. */
	if(request->queued)return 0;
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

static int cdc_ncm_net_open(net_device*dev){
	cdc_ncm_state*state=cdc_ncm_from_netdev(dev);
	return netdev_set_carrier(dev,state&&state->data_enabled);
}

static int cdc_ncm_net_stop(net_device*dev){
	return netdev_set_carrier(dev,false);
}

static int cdc_ncm_set_mtu(net_device*dev,uint32_t mtu){
	(void)dev;
	return mtu>=ETH_MIN_MTU&&mtu<=1500U?0:EINVAL;
}

static int cdc_ncm_xmit(net_device*dev,const void*packet,size_t length){
	cdc_ncm_state*state=cdc_ncm_from_netdev(dev);
	bool expected=false;
	size_t ntb_length;
	int r;
	if(unlikely(!state||!packet))return EINVAL;
	if(!state->configured||!state->data_enabled)return ENETDOWN;
	if(!__atomic_compare_exchange_n(&state->tx_busy,&expected,true,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return EAGAIN;
	if((r=cdc_ncm_build_ntb(state,packet,length,&ntb_length))!=0)goto fail;
	state->in_request->buf=state->in_buffer;
	state->in_request->length=ntb_length;
	state->in_request->zero=true;
	state->in_request->short_not_ok=false;
	if((r=usb_ep_queue(state->function->endpoints[2],state->in_request))!=0)goto fail;
	return 0;
fail:
	__atomic_store_n(&state->tx_busy,false,__ATOMIC_RELEASE);
	return r==ENOMEM||r==EBUSY?EAGAIN:r;
}

static const net_device_ops cdc_ncm_net_ops={
	.open=cdc_ncm_net_open,
	.stop=cdc_ncm_net_stop,
	.start_xmit=cdc_ncm_xmit,
	.start_xmit_protocol=NULL,
	.set_mtu=cdc_ncm_set_mtu,
	.set_mac_address=NULL,
	.set_rx_mode=NULL,
};

static int cdc_ncm_disable_data(cdc_ncm_state*state){
	int first=0,r;
	if(!state)return EINVAL;
	state->data_enabled=false;
	(void)netdev_set_carrier(state->netdev,false);
	if((r=usb_ep_disable(state->function->endpoints[2]))!=0)first=r;
	if((r=usb_ep_disable(state->function->endpoints[1]))!=0&&!first)first=r;
	__atomic_store_n(&state->tx_busy,false,__ATOMIC_RELEASE);
	return first;
}

static int cdc_ncm_disable(cdc_ncm_state*state){
	int first,r;
	if(unlikely(!state))return EINVAL;
	state->configured=false;
	first=cdc_ncm_disable_data(state);
	if((r=usb_ep_disable(state->function->endpoints[0]))!=0&&!first)first=r;
	return first;
}

static void cdc_ncm_prepare_endpoints(cdc_ncm_state*state,usb_speed speed){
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

static int cdc_ncm_enable_data(cdc_ncm_state*state){
	int r;
	if(state->data_enabled)return 0;
	if((r=usb_ep_enable(state->function->endpoints[1],&state->out_descriptor,NULL))!=0)return r;
	if((r=usb_ep_enable(state->function->endpoints[2],&state->in_descriptor,NULL))!=0){
		(void)usb_ep_disable(state->function->endpoints[1]);
		return r;
	}
	state->data_enabled=true;
	if((r=cdc_ncm_queue_out(state))!=0){
		(void)cdc_ncm_disable_data(state);
		return r;
	}
	(void)netdev_set_carrier(state->netdev,true);
	if((r=cdc_ncm_notify_connection(state,true))!=0&&r!=ESHUTDOWN)
		log_warn("queue CDC NCM connection notification failed: %s",strerror(r));
	return 0;
}

static int cdc_ncm_set_configuration(usb_function*function,uint8_t configuration){
	cdc_ncm_state*state=function?function->private:NULL;
	int r;
	if(unlikely(!state||configuration>1U))return EINVAL;
	if((r=cdc_ncm_disable(state))!=0)return r;
	if(!configuration)return 0;
	cdc_ncm_prepare_endpoints(state,function->gadget->speed);
	if((r=usb_ep_enable(function->endpoints[0],&state->notification_descriptor,NULL))!=0)return r;
	state->configured=true;
	return 0;
}

static int cdc_ncm_set_interface(usb_function*function,uint8_t interface,uint8_t alternate){
	cdc_ncm_state*state=function?function->private:NULL;
	uint8_t control=usb_function_interface(function,0);
	uint8_t data=usb_function_interface(function,1);
	if(unlikely(!state||!state->configured))return ESHUTDOWN;
	if(interface==control)return alternate?EINVAL:0;
	if(interface!=data||alternate>1U)return EINVAL;
	if(!alternate)return cdc_ncm_disable_data(state);
	return cdc_ncm_enable_data(state);
}

static int cdc_ncm_get_control(
	cdc_ncm_state*state,const void*source,size_t source_length,uint16_t requested
){
	size_t length=MIN(source_length,(size_t)requested);
	return usb_composite_ep0_queue(state->function,(void*)source,length,NULL,NULL);
}

static int cdc_ncm_setup(usb_function*function,const usb_ctrlrequest*request){
	cdc_ncm_state*state=function?function->private:NULL;
	uint16_t value,index,length,control16;
	uint32_t control32;
	if(unlikely(!state||!request))return EINVAL;
	value=usb_get_le16(&request->wValue);
	index=usb_get_le16(&request->wIndex);
	length=usb_get_le16(&request->wLength);
	if(index!=usb_function_interface(function,0))return EINVAL;
	switch(request->bRequest){
		case USB_CDC_REQ_GET_NTB_PARAMETERS:
			if(request->bRequestType!=0xa1||value)return EINVAL;
			return cdc_ncm_get_control(state,&state->parameters,sizeof(state->parameters),length);
		case USB_CDC_REQ_GET_NTB_FORMAT:
			if(request->bRequestType!=0xa1||value||length!=2U)return EINVAL;
			control16=0;
			memcpy(state->control_buffer,&control16,sizeof(control16));
			return cdc_ncm_get_control(state,state->control_buffer,sizeof(control16),length);
		case USB_CDC_REQ_SET_NTB_FORMAT:
			return request->bRequestType==0x21&&!value&&!length?0:EINVAL;
		case USB_CDC_REQ_GET_NTB_INPUT_SIZE:
			if(request->bRequestType!=0xa1||value||length!=4U)return EINVAL;
			control32=usb_cpu_to_le32(__atomic_load_n(&state->ntb_input_size,__ATOMIC_ACQUIRE));
			memcpy(state->control_buffer,&control32,sizeof(control32));
			return cdc_ncm_get_control(state,state->control_buffer,sizeof(control32),length);
		case USB_CDC_REQ_SET_NTB_INPUT_SIZE:
			if(request->bRequestType!=0x21||value||length!=4U)return EINVAL;
			state->control_request=NCM_CONTROL_INPUT_SIZE;
			return usb_composite_ep0_queue(
				function,state->control_buffer,4U,
				cdc_ncm_control_complete,state
			);
		case USB_CDC_REQ_GET_MAX_DATAGRAM_SIZE:
			if(request->bRequestType!=0xa1||value||length!=2U)return EINVAL;
			control16=usb_cpu_to_le16(state->max_datagram_size);
			memcpy(state->control_buffer,&control16,sizeof(control16));
			return cdc_ncm_get_control(state,state->control_buffer,sizeof(control16),length);
		case USB_CDC_REQ_SET_MAX_DATAGRAM_SIZE:
			if(request->bRequestType!=0x21||value||length!=2U)return EINVAL;
			state->control_request=NCM_CONTROL_DATAGRAM_SIZE;
			return usb_composite_ep0_queue(
				function,state->control_buffer,2U,
				cdc_ncm_control_complete,state
			);
		case USB_CDC_REQ_GET_CRC_MODE:
			if(request->bRequestType!=0xa1||value||length!=2U)return EINVAL;
			control16=0;
			memcpy(state->control_buffer,&control16,sizeof(control16));
			return cdc_ncm_get_control(state,state->control_buffer,sizeof(control16),length);
		case USB_CDC_REQ_SET_CRC_MODE:
			return request->bRequestType==0x21&&!value&&!length?0:EINVAL;
		case USB_CDC_REQ_SET_ETHERNET_PACKET_FILTER:
			if(request->bRequestType!=0x21||length)return EINVAL;
			state->packet_filter=value;
			return 0;
		default:return ENOTSUP;
	}
}

static int cdc_ncm_bind(usb_function*function){
	static const uint8_t mac[]={0x02,0x00,0x00,0x00,0x00,0x03};
	uint8_t host[sizeof(mac)];
	cdc_ncm_state*state;
	net_device*netdev;
	int r=ENOMEM;
	if(unlikely(!function||function->endpoint_count!=3U))return EINVAL;
	if(unlikely(!(state=memalign(USB_DMA_ALIGN,sizeof(*state)))))return ENOMEM;
	memzero(state,sizeof(*state));
	state->function=function;
	if(hwrng_read_random(host,sizeof(host),true))memcpy(host,mac,sizeof(host));
	host[0]=(host[0]&0xfeU)|0x02U;
	if(!memcmp(host,mac,sizeof(host)))host[5]^=1U;
	for(unsigned i=0;i<sizeof(host);i++)
		snprintf(state->host_mac+i*2,sizeof(state->host_mac)-i*2,"%02X",host[i]);
	state->ntb_input_size=CDC_NCM_NTB_SIZE;
	state->max_datagram_size=CDC_NCM_MAX_FRAME;
	state->parameters=(ncm_ntb_parameters){
		.wLength=usb_cpu_to_le16(sizeof(state->parameters)),
		.bmNtbFormatsSupported=usb_cpu_to_le16(1),
		.dwNtbInMaxSize=usb_cpu_to_le32(CDC_NCM_NTB_SIZE),
		.wNdpInDivisor=usb_cpu_to_le16(4),
		.wNdpInPayloadRemainder=0,
		.wNdpInAlignment=usb_cpu_to_le16(4),
		.wReserved=0,
		.dwNtbOutMaxSize=usb_cpu_to_le32(CDC_NCM_NTB_SIZE),
		.wNdpOutDivisor=usb_cpu_to_le16(4),
		.wNdpOutPayloadRemainder=0,
		.wNdpOutAlignment=usb_cpu_to_le16(4),
		.wNtbOutMaxDatagrams=usb_cpu_to_le16(1),
	};
	function->private=state;
	if(!(state->notification_request=usb_ep_alloc_request(function->endpoints[0])))goto fail;
	if(!(state->out_request=usb_ep_alloc_request(function->endpoints[1])))goto fail;
	if(!(state->in_request=usb_ep_alloc_request(function->endpoints[2])))goto fail;
	state->notification_request->complete=cdc_ncm_notification_complete;
	state->notification_request->context=state;
	state->out_request->complete=cdc_ncm_out_complete;
	state->out_request->context=state;
	state->in_request->complete=cdc_ncm_in_complete;
	state->in_request->context=state;
	if(unlikely(!(netdev=netdev_alloc(sizeof(cdc_ncm_state*),"ncm%d",&cdc_ncm_net_ops))))goto fail;
	*(cdc_ncm_state**)netdev_priv(netdev)=state;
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

static void cdc_ncm_unbind(usb_function*function){
	cdc_ncm_state*state=function?function->private:NULL;
	int r;
	if(!state)return;
	(void)cdc_ncm_disable(state);
	if(state->netdev){
		if(state->netdev->registered&&(r=netdev_unregister(state->netdev))!=0){
			log_error("unregister CDC NCM network device failed: %s",strerror(r));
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

static const usb_function_endpoint cdc_ncm_endpoints[]={
	{.direction=USB_DIR_IN,.type=USB_ENDPOINT_XFER_INT},
	{.direction=USB_DIR_OUT,.type=USB_ENDPOINT_XFER_BULK},
	{.direction=USB_DIR_IN,.type=USB_ENDPOINT_XFER_BULK},
};

static const usb_os_descriptor cdc_ncm_os_descriptor={
	.compatible_id="WINNCM",
};

static const char*cdc_ncm_get_string(usb_function*function,uint8_t index){
	cdc_ncm_state*state=function->private;
	return state&&index==CDC_NCM_MAC_STRING?state->host_mac:NULL;
}

static const usb_function_driver cdc_ncm_driver={
	.name="cdc-ncm",
	.order=40,
	.interface_count=2,
	.has_iad=true,
	.endpoints=cdc_ncm_endpoints,
	.endpoint_count=ARRAY_SIZE(cdc_ncm_endpoints),
	.os=&cdc_ncm_os_descriptor,
	.bind=cdc_ncm_bind,
	.unbind=cdc_ncm_unbind,
	.describe=cdc_ncm_describe,
	.setup=cdc_ncm_setup,
	.set_configuration=cdc_ncm_set_configuration,
	.set_interface=cdc_ncm_set_interface,
	.get_string=cdc_ncm_get_string,
	.disconnect=NULL,
	.reset=NULL,
};

REGISTER_USB_FUNCTION(cdc_ncm_function,&cdc_ncm_driver);
