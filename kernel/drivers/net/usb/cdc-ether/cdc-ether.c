/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * USB CDC Ethernet host support, including QEMU usb-net.
 */

#define TAG "cdc-ether"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<net/if_arp.h>
#include<linux/if_ether.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/initdata.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/ethernet.h>
#include<kernel/usb/usb.h>
#include"cdc-ether-protocol.h"

#define CDC_ETHER_DEFAULT_SEGMENT_SIZE 1514U
#define CDC_ETHER_MAX_SEGMENT_SIZE     16384U
#define CDC_ETHER_STRING_SIZE          255U

typedef struct cdc_ether{
	usb_interface*control;
	usb_interface*data;
	usb_endpoint*bulk_in;
	usb_endpoint*bulk_out;
	usb_host_interface*data_alternate;
	net_device*netdev;
	task*rx_worker;
	usb_urb rx_urb;
	mutex tx_lock;
	uint8_t*rx_buffer;
	size_t max_segment_size;
	bool claimed;
	bool connected;
	bool admin_up;
	bool stopping;
}cdc_ether;

typedef struct cdc_descriptors{
	const usb_cdc_header_descriptor*header;
	const usb_cdc_union_descriptor*union_desc;
	const usb_cdc_ethernet_descriptor*ethernet;
}cdc_descriptors;

static cdc_ether*cdc_from_netdev(net_device*dev){
	cdc_ether**owner=dev?netdev_priv(dev):NULL;
	return owner?*owner:NULL;
}

static int cdc_hex_digit(uint16_t value){
	if(value>='0'&&value<='9')return value-'0';
	if(value>='a'&&value<='f')return value-'a'+10;
	if(value>='A'&&value<='F')return value-'A'+10;
	return -1;
}

static int cdc_read_string_descriptor(usb_device*udev,uint8_t index,uint8_t descriptor[CDC_ETHER_STRING_SIZE],size_t*length){
	uint8_t languages[4];
	uint16_t language;
	size_t actual;
	int r;
	if(unlikely(!udev||!index||!descriptor||!length))return EINVAL;
	r=usb_control_msg(
		udev,USB_DIR_IN|USB_TYPE_STANDARD|USB_RECIP_DEVICE,
		USB_REQ_GET_DESCRIPTOR,(uint16_t)USB_DT_STRING<<8,0,languages,sizeof(languages),&actual
	);
	if(r)return r;
	if(actual<sizeof(languages)||languages[0]<sizeof(languages)||languages[1]!=USB_DT_STRING)return EPROTO;
	language=usb_get_le16(languages+2);
	r=usb_control_msg(
		udev,USB_DIR_IN|USB_TYPE_STANDARD|USB_RECIP_DEVICE,
		USB_REQ_GET_DESCRIPTOR,(uint16_t)((uint16_t)USB_DT_STRING<<8|index),language,
		descriptor,CDC_ETHER_STRING_SIZE,&actual
	);
	if(r)return r;
	if(actual<2||descriptor[1]!=USB_DT_STRING||descriptor[0]<2||descriptor[0]>actual||(descriptor[0]&1))return EPROTO;
	*length=descriptor[0];
	return 0;
}

static int cdc_read_mac_address(usb_device*udev,uint8_t index,uint8_t address[ETH_ALEN]){
	uint8_t descriptor[CDC_ETHER_STRING_SIZE];
	size_t length;
	int high,low,r;
	if((r=cdc_read_string_descriptor(udev,index,descriptor,&length))!=0)return r;
	if(length!=2U+ETH_ALEN*4U)return EINVAL;
	for(unsigned i=0;i<ETH_ALEN;i++){
		high=cdc_hex_digit(usb_get_le16(descriptor+2U+i*4U));
		low=cdc_hex_digit(usb_get_le16(descriptor+4U+i*4U));
		if(high<0||low<0)return EINVAL;
		address[i]=(uint8_t)(high<<4|low);
	}
	return ethernet_address_valid(address)?0:EINVAL;
}

static int cdc_parse_descriptors(usb_interface*control,cdc_descriptors*descriptors){
	usb_host_interface*alternate;
	unsigned index=0;
	if(unlikely(!control||!descriptors||!(alternate=control->cur_altsetting)))return EINVAL;
	memzero(descriptors,sizeof(*descriptors));
	while(true){
		const uint8_t*raw;
		size_t length;
		raw=usb_find_extra_descriptor(alternate,USB_DT_CS_INTERFACE,index++,&length);
		if(!raw)break;
		if(length<3)return EPROTO;
		switch(raw[2]){
			case USB_CDC_HEADER_TYPE:
				if(length<sizeof(*descriptors->header)||descriptors->header)return EPROTO;
				descriptors->header=(const void*)raw;
				break;
			case USB_CDC_UNION_TYPE:
				if(length<sizeof(*descriptors->union_desc)||descriptors->union_desc)return EPROTO;
				descriptors->union_desc=(const void*)raw;
				break;
			case USB_CDC_ETHERNET_TYPE:
				if(length<sizeof(*descriptors->ethernet)||descriptors->ethernet)return EPROTO;
				descriptors->ethernet=(const void*)raw;
				break;
		}
	}
	if(!descriptors->header||!descriptors->union_desc||!descriptors->ethernet)return ENODEV;
	if(descriptors->union_desc->bMasterInterface0!=control->number)return EPROTO;
	if(!descriptors->ethernet->iMACAddress)return EPROTO;
	return 0;
}

static int cdc_find_data_alternate(
	usb_interface*interface,usb_host_interface**selected,
	usb_endpoint**bulk_in,usb_endpoint**bulk_out
){
	if(unlikely(!interface||!selected||!bulk_in||!bulk_out))return EINVAL;
	for(unsigned alternate_index=0;alternate_index<interface->num_altsettings;alternate_index++){
		usb_host_interface*alternate=&interface->altsettings[alternate_index];
		usb_endpoint*input=NULL,*output=NULL;
		bool duplicate=false;
		if(alternate->desc.bInterfaceClass!=USB_CLASS_CDC_DATA)continue;
		for(unsigned endpoint_index=0;endpoint_index<alternate->num_endpoints;endpoint_index++){
			usb_endpoint*endpoint=&alternate->endpoints[endpoint_index];
			if(usb_endpoint_type(endpoint)!=USB_ENDPOINT_XFER_BULK)continue;
			if(usb_endpoint_dir_in(endpoint)){
				if(input)duplicate=true;
				else input=endpoint;
			}else{
				if(output)duplicate=true;
				else output=endpoint;
			}
		}
		if(!duplicate&&input&&output){
			*selected=alternate;
			*bulk_in=input;
			*bulk_out=output;
			return 0;
		}
	}
	return ENODEV;
}

static uint16_t cdc_packet_filter(uint32_t flags){
	uint16_t filter=USB_CDC_PACKET_TYPE_DIRECTED|USB_CDC_PACKET_TYPE_BROADCAST;
	if(flags&NETDEV_F_PROMISC)filter|=USB_CDC_PACKET_TYPE_PROMISCUOUS;
	if(flags&(NETDEV_F_MULTICAST|NETDEV_F_ALLMULTI))filter|=USB_CDC_PACKET_TYPE_ALL_MULTICAST;
	return filter;
}

static int cdc_set_packet_filter(cdc_ether*ether,uint16_t filter){
	int r;
	if(unlikely(!ether||!ether->control||!ether->control->udev))return ENODEV;
	r=usb_control_msg(
		ether->control->udev,USB_DIR_OUT|USB_TYPE_CLASS|USB_RECIP_INTERFACE,
		USB_CDC_SET_ETHERNET_PACKET_FILTER,filter,ether->control->number,NULL,0,NULL
	);
	return r;
}

static int cdc_open(net_device*dev){
	cdc_ether*ether=cdc_from_netdev(dev);
	int r;
	if(unlikely(!ether||!__atomic_load_n(&ether->connected,__ATOMIC_ACQUIRE)))return ENODEV;
	if((r=cdc_set_packet_filter(ether,cdc_packet_filter(dev->flags)))!=0)return r;
	__atomic_store_n(&ether->admin_up,true,__ATOMIC_RELEASE);
	if((r=netdev_set_carrier(dev,true))!=0){
		__atomic_store_n(&ether->admin_up,false,__ATOMIC_RELEASE);
		return r;
	}
	return 0;
}

static int cdc_stop(net_device*dev){
	cdc_ether*ether=cdc_from_netdev(dev);
	if(unlikely(!ether))return EINVAL;
	__atomic_store_n(&ether->admin_up,false,__ATOMIC_RELEASE);
	(void)netdev_set_carrier(dev,false);
	if(__atomic_load_n(&ether->connected,__ATOMIC_ACQUIRE))(void)cdc_set_packet_filter(ether,0);
	return 0;
}

static int cdc_set_mtu(net_device*dev,uint32_t mtu){
	cdc_ether*ether=cdc_from_netdev(dev);
	if(unlikely(!ether))return EINVAL;
	if(mtu<ETH_MIN_MTU||mtu>ether->max_segment_size-ETH_HLEN)return EINVAL;
	return 0;
}

static int cdc_set_rx_mode(net_device*dev,uint32_t flags){
	cdc_ether*ether=cdc_from_netdev(dev);
	if(unlikely(!ether||!__atomic_load_n(&ether->connected,__ATOMIC_ACQUIRE)))return ENODEV;
	return cdc_set_packet_filter(ether,cdc_packet_filter(flags));
}

static int cdc_start_xmit(net_device*dev,const void*packet,size_t length){
	cdc_ether*ether=cdc_from_netdev(dev);
	usb_urb urb;
	int r;
	if(unlikely(!ether||!packet||length<ETH_HLEN||length>ether->max_segment_size))return EINVAL;
	if(unlikely(!__atomic_load_n(&ether->connected,__ATOMIC_ACQUIRE)||!__atomic_load_n(&ether->admin_up,__ATOMIC_ACQUIRE)))return ENETDOWN;
	if((r=mutex_lock(&ether->tx_lock))!=0)return r;
	if(!__atomic_load_n(&ether->connected,__ATOMIC_ACQUIRE)||!__atomic_load_n(&ether->admin_up,__ATOMIC_ACQUIRE)){
		r=ENETDOWN;
		goto done;
	}
	usb_init_urb(&urb);
	usb_fill_bulk_urb(
		&urb,ether->control->udev,ether->bulk_out->desc.bEndpointAddress,
		(void*)packet,length,NULL,NULL
	);
	urb.transfer_flags=USB_ZERO_PACKET;
	r=usb_submit_urb(&urb);
	if(!r&&urb.actual_length!=length)r=EIO;
	done:
	mutex_unlock(&ether->tx_lock);
	return r;
}

static const net_device_ops cdc_netdev_ops={
	.open=cdc_open,
	.stop=cdc_stop,
	.start_xmit=cdc_start_xmit,
	.set_mtu=cdc_set_mtu,
	.set_rx_mode=cdc_set_rx_mode,
};

static void cdc_connection_failed(cdc_ether*ether){
	if(!ether)return;
	__atomic_store_n(&ether->connected,false,__ATOMIC_RELEASE);
	__atomic_store_n(&ether->admin_up,false,__ATOMIC_RELEASE);
	if(ether->netdev)(void)netdev_set_carrier(ether->netdev,false);
}

static int cdc_rx_worker(void*argument){
	cdc_ether*ether=argument;
	int r=0;
	while(!__atomic_load_n(&ether->stopping,__ATOMIC_ACQUIRE)){
		usb_fill_bulk_urb(
			&ether->rx_urb,ether->control->udev,ether->bulk_in->desc.bEndpointAddress,
			ether->rx_buffer,ether->max_segment_size,NULL,NULL
		);
		ether->rx_urb.timeout_ms=USB_NO_TIMEOUT;
		r=usb_submit_urb(&ether->rx_urb);
		if(__atomic_load_n(&ether->stopping,__ATOMIC_ACQUIRE))break;
		if(!r){
			if(
				ether->rx_urb.actual_length>=ETH_HLEN&&
				ether->rx_urb.actual_length<=ether->max_segment_size&&
				__atomic_load_n(&ether->admin_up,__ATOMIC_ACQUIRE)
			)
				(void)ethernet_receive(ether->netdev,ether->rx_buffer,ether->rx_urb.actual_length);
			continue;
		}
		if(r==EPIPE){
			r=usb_clear_halt(ether->control->udev,ether->bulk_in->desc.bEndpointAddress);
			if(!r)continue;
		}
		if(r!=ECANCELED&&r!=ENODEV&&r!=ESHUTDOWN&&r!=EPERM)
			log_warn("%s: CDC Ethernet receive failed: %s",ether->control->udev->name,strerror(r));
		break;
	}
	cdc_connection_failed(ether);
	return r==ECANCELED||r==ENODEV||r==ESHUTDOWN||r==EPERM?0:r;
}

static int cdc_stop_rx_worker(cdc_ether*ether){
	int r=0;
	if(!ether)return EINVAL;
	__atomic_store_n(&ether->stopping,true,__ATOMIC_RELEASE);
	if(!ether->rx_worker)return 0;
	// a cancel would miss a transfer the worker submits right after it, which never ends
	usb_poison_urb(&ether->rx_urb);
	do{
		r=task_join(ether->rx_worker,NULL);
	}while(r==EINTR);
	if(!r)ether->rx_worker=NULL;
	return r;
}

static void cdc_release_claim(cdc_ether*ether){
	if(!ether||!ether->claimed||!ether->data)return;
	if(ether->data->claim_owner==ether)(void)usb_release_interface_claim(ether->data,ether);
	ether->claimed=false;
}

static int cdc_usb_probe(usb_interface*control,const usb_device_id*id){
	cdc_descriptors descriptors;
	cdc_ether*ether=NULL;
	net_device*netdev=NULL;
	usb_device*udev;
	uint8_t mac[ETH_ALEN];
	uint16_t max_segment;
	int cleanup,r;
	(void)id;
	if(unlikely(!control||!(udev=control->udev)))return EINVAL;
	if((r=cdc_parse_descriptors(control,&descriptors))!=0)return r;
	if(unlikely(!(ether=zalloc(sizeof(*ether)))))return ENOMEM;
	mutex_init(&ether->tx_lock,"cdc-ether-tx");
	usb_init_urb(&ether->rx_urb);
	ether->control=control;
	ether->data=usb_find_interface(udev,descriptors.union_desc->bSlaveInterface0);
	if(!ether->data||ether->data==control){
		r=ENODEV;
		goto fail;
	}
	if((r=cdc_find_data_alternate(ether->data,&ether->data_alternate,&ether->bulk_in,&ether->bulk_out))!=0)goto fail;
	if((r=usb_claim_interface(ether->data,ether))!=0)goto fail;
	ether->claimed=true;
	if(ether->data->cur_altsetting!=ether->data_alternate){
		r=usb_set_interface_in_probe(ether->data,ether->data_alternate->desc.bAlternateSetting,control);
		if(r)goto fail;
	}
	max_segment=usb_get_le16(&descriptors.ethernet->wMaxSegmentSize);
	if(!max_segment)max_segment=CDC_ETHER_DEFAULT_SEGMENT_SIZE;
	if(max_segment<ETH_HLEN+ETH_MIN_MTU||max_segment>CDC_ETHER_MAX_SEGMENT_SIZE){
		r=EMSGSIZE;
		goto fail;
	}
	ether->max_segment_size=max_segment;
	if((r=cdc_read_mac_address(udev,descriptors.ethernet->iMACAddress,mac))!=0)goto fail;
	if(unlikely(!(ether->rx_buffer=malloc(ether->max_segment_size)))){
		r=ENOMEM;
		goto fail;
	}
	if(unlikely(!(netdev=netdev_alloc(sizeof(cdc_ether*),"eth%d",&cdc_netdev_ops)))){
		r=errno?:ENOMEM;
		goto fail;
	}
	*(cdc_ether**)netdev_priv(netdev)=ether;
	netdev->type=ARPHRD_ETHER;
	netdev->usb=true;
	netdev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	netdev->mtu=(uint32_t)ether->max_segment_size-ETH_HLEN;
	if((r=netdev_set_address(netdev,mac,sizeof(mac)))!=0)goto fail;
	if((r=netdev_register(netdev))!=0)goto fail;
	ether->netdev=netdev;
	__atomic_store_n(&ether->connected,true,__ATOMIC_RELEASE);
	ether->rx_worker=task_create_kernel_ex("cdc-ether-rx",cdc_rx_worker,ether,TASK_PRIORITY_DEFAULT,false);
	if(!ether->rx_worker){
		r=errno?:ENOMEM;
		goto fail;
	}
	if((r=task_start(ether->rx_worker))!=0){
		task_free(ether->rx_worker);
		ether->rx_worker=NULL;
		goto fail;
	}
	if((r=netdev_set_up(netdev,true))!=0)goto fail;
	usb_set_intfdata(control,ether);
	usb_set_intfdata(ether->data,ether);
	log_info(
		"%s: CDC Ethernet %s at %02x:%02x:%02x:%02x:%02x:%02x",
		udev->name,netdev->name,mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]
	);
	return 0;
	fail:
	if(netdev&&netdev->registered){
		cleanup=netdev_unregister(netdev);
		if(cleanup)log_warn("%s: failed to unregister rejected CDC Ethernet device: %s",udev->name,strerror(cleanup));
	}
	if(ether){
		(void)cdc_stop_rx_worker(ether);
		if(
			ether->claimed&&ether->data&&ether->data_alternate&&ether->data_alternate->desc.bAlternateSetting&&
			usb_find_altsetting(ether->data,0)
		)
			(void)usb_set_interface_in_probe(ether->data,0,control);
		cdc_release_claim(ether);
		free(ether->rx_buffer);
	}
	if(netdev)netdev_put(netdev);
	free(ether);
	return r;
}

static void cdc_usb_disconnect(usb_interface*control){
	cdc_ether*ether=usb_get_intfdata(control);
	int r;
	if(!ether)return;
	usb_set_intfdata(control,NULL);
	if(ether->data)usb_set_intfdata(ether->data,NULL);
	__atomic_store_n(&ether->connected,false,__ATOMIC_RELEASE);
	__atomic_store_n(&ether->admin_up,false,__ATOMIC_RELEASE);
	if((r=cdc_stop_rx_worker(ether))!=0)
		log_warn("%s: failed to stop CDC Ethernet receive worker: %s",control->udev->name,strerror(r));
	if(ether->netdev&&ether->netdev->registered&&(r=netdev_unregister(ether->netdev))!=0)
		log_warn("%s: failed to unregister CDC Ethernet device: %s",control->udev->name,strerror(r));
	cdc_release_claim(ether);
	if(ether->netdev)netdev_put(ether->netdev);
	free(ether->rx_buffer);
	free(ether);
}

static const usb_device_id cdc_usb_ids[]={
	{USB_INTERFACE_INFO(USB_CLASS_COMM,USB_CDC_SUBCLASS_ETHERNET,USB_CDC_PROTOCOL_NONE)},
	{},
};

static usb_driver cdc_usb_driver={
	.name="cdc-ether",
	.id_table=cdc_usb_ids,
	.probe=cdc_usb_probe,
	.disconnect=cdc_usb_disconnect,
};

static void cdc_usb_init(void){
	int r=usb_register_driver(&cdc_usb_driver);
	if(r&&r!=EEXIST)log_warn("register CDC Ethernet driver failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(cdc_usb_init);
