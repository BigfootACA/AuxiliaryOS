/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * RNDIS USB network data path ported from Linux drivers/net/usb/rndis_host.c
 * and drivers/net/usb/usbnet.c.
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
#include<net/if_arp.h>
#include<linux/if_ether.h>
#include<kernel/core/log.h>
#include<kernel/core/initdata.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/ethernet.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/usb/usb.h>
#include"rndis-host.h"

static rndis_host*rndis_from_netdev(net_device*dev){
	rndis_host**owner=dev?netdev_priv(dev):NULL;
	return owner?*owner:NULL;
}

static int rndis_find_union(usb_interface*control,const rndis_cdc_union_descriptor**result){
	usb_host_interface*alternate=control?control->cur_altsetting:NULL;
	unsigned index=0;
	if(unlikely(!alternate||!result))return EINVAL;
	*result=NULL;
	while(true){
		const uint8_t*raw;
		size_t length;
		raw=usb_find_extra_descriptor(alternate,USB_DT_CS_INTERFACE,index++,&length);
		if(!raw)break;
		if(length<3U)return EPROTO;
		if(raw[2]!=USB_CDC_UNION_TYPE)continue;
		if(length<sizeof(rndis_cdc_union_descriptor))return EPROTO;
		*result=(const void*)raw;
		return 0;
	}
	return ENOENT;
}

static int rndis_select_interfaces(rndis_host*host){
	const rndis_cdc_union_descriptor*union_desc;
	usb_device*udev=host->control->udev;
	usb_interface*control,*data;
	int r;
	r=rndis_find_union(host->control,&union_desc);
	if(r&&r!=ENOENT)return r;
	if(!r){
		control=usb_find_interface(udev,union_desc->bMasterInterface0);
		data=usb_find_interface(udev,union_desc->bSlaveInterface0);
		if(!control||!data){
			control=usb_find_interface(udev,0);
			data=usb_find_interface(udev,1);
		}
		if(!control||!data)return ENODEV;
		if(control!=host->control){
			if(data!=host->control)return EPROTO;
			data=control;
			control=host->control;
		}
	}else{
		control=usb_find_interface(udev,0);
		data=usb_find_interface(udev,1);
	}
	if(!control||!data||control!=host->control)return ENODEV;
	if(data!=control&&data->cur_altsetting->desc.bInterfaceClass!=USB_CLASS_CDC_DATA)return EPROTO;
	host->data=data;
	return 0;
}

static int rndis_find_data_alternate(
	rndis_host*host,usb_host_interface**selected,usb_endpoint**bulk_in,usb_endpoint**bulk_out
){
	usb_interface*interface=host->data;
	if(unlikely(!interface||!selected||!bulk_in||!bulk_out))return EINVAL;
	for(unsigned alternate_index=0;alternate_index<interface->num_altsettings;alternate_index++){
		usb_host_interface*alternate=&interface->altsettings[alternate_index];
		usb_endpoint*input=NULL,*output=NULL;
		bool duplicate=false;
		if(interface!=host->control&&alternate->desc.bInterfaceClass!=USB_CLASS_CDC_DATA)continue;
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

static usb_endpoint*rndis_find_status_endpoint(usb_interface*control){
	usb_host_interface*alternate=control?control->cur_altsetting:NULL;
	if(!alternate)return NULL;
	for(unsigned i=0;i<alternate->num_endpoints;i++){
		usb_endpoint*endpoint=&alternate->endpoints[i];
		if(
			usb_endpoint_type(endpoint)==USB_ENDPOINT_XFER_INT&&usb_endpoint_dir_in(endpoint)&&
			endpoint->max_packet_size>=8U&&endpoint->desc.bInterval
		)return endpoint;
	}
	return NULL;
}

static int rndis_open(net_device*dev){
	rndis_host*host=rndis_from_netdev(dev);
	int r;
	if(unlikely(!host||!__atomic_load_n(&host->connected,__ATOMIC_ACQUIRE)))return ENODEV;
	if((r=rndis_host_set_filter(host,RNDIS_DEFAULT_FILTER))!=0)return r;
	__atomic_store_n(&host->admin_up,true,__ATOMIC_RELEASE);
	if((r=netdev_set_carrier(dev,true))!=0)
		__atomic_store_n(&host->admin_up,false,__ATOMIC_RELEASE);
	return r;
}

static int rndis_stop(net_device*dev){
	rndis_host*host=rndis_from_netdev(dev);
	if(unlikely(!host))return EINVAL;
	__atomic_store_n(&host->admin_up,false,__ATOMIC_RELEASE);
	(void)netdev_set_carrier(dev,false);
	if(__atomic_load_n(&host->connected,__ATOMIC_ACQUIRE))return rndis_host_set_filter(host,0);
	return 0;
}

static int rndis_set_mtu(net_device*dev,uint32_t mtu){
	(void)dev;
	(void)mtu;
	return ENOTSUP;
}

static int rndis_start_xmit(net_device*dev,const void*packet,size_t length){
	rndis_host*host=rndis_from_netdev(dev);
	rndis_data_header*header;
	usb_urb urb;
	uint8_t*buffer;
	size_t total;
	int r;
	if(unlikely(!host||!packet||length<ETH_HLEN||length>host->max_segment_size))return EINVAL;
	if(unlikely(!__atomic_load_n(&host->connected,__ATOMIC_ACQUIRE)||!__atomic_load_n(&host->admin_up,__ATOMIC_ACQUIRE)))return ENETDOWN;
	if(length>SIZE_MAX-sizeof(*header))return EMSGSIZE;
	total=sizeof(*header)+length;
	if((r=mutex_lock(&host->tx_lock))!=0)return r;
	if(
		!__atomic_load_n(&host->connected,__ATOMIC_ACQUIRE)||
		!__atomic_load_n(&host->admin_up,__ATOMIC_ACQUIRE)
	){
		r=ENETDOWN;
		goto done;
	}
	if(unlikely(!(buffer=malloc(total)))){
		r=ENOMEM;
		goto done;
	}
	header=(void*)buffer;
	memzero(header,sizeof(*header));
	header->msg_type=usb_cpu_to_le32(RNDIS_MSG_PACKET);
	header->msg_len=usb_cpu_to_le32((uint32_t)total);
	header->data_offset=usb_cpu_to_le32(sizeof(*header)-8U);
	header->data_len=usb_cpu_to_le32((uint32_t)length);
	memcpy(buffer+sizeof(*header),packet,length);
	usb_init_urb(&urb);
	usb_fill_bulk_urb(
		&urb,host->control->udev,host->bulk_out->desc.bEndpointAddress,
		buffer,total,NULL,NULL
	);
	urb.transfer_flags=0;
	r=usb_submit_urb(&urb);
	if(!r&&urb.actual_length!=total)r=EIO;
	free(buffer);
	done:
	mutex_unlock(&host->tx_lock);
	return r;
}

static const net_device_ops rndis_netdev_ops={
	.open=rndis_open,
	.stop=rndis_stop,
	.start_xmit=rndis_start_xmit,
	.set_mtu=rndis_set_mtu,
};

static int rndis_receive(rndis_host*host,size_t length){
	size_t offset=0;
	while(length-offset>=sizeof(rndis_data_header)){
		rndis_data_header*header=(void*)(host->rx_buffer+offset);
		uint32_t message_length=usb_get_le32(&header->msg_len);
		uint32_t data_offset=usb_get_le32(&header->data_offset);
		uint32_t data_length=usb_get_le32(&header->data_len);
		uint8_t*packet;
		if(
			usb_get_le32(&header->msg_type)!=RNDIS_MSG_PACKET||
			message_length<sizeof(*header)||message_length>length-offset||
			data_offset>message_length-8U||data_length>message_length-8U-data_offset||
			data_length<ETH_HLEN||data_length>host->max_segment_size
		)return EPROTO;
		packet=host->rx_buffer+offset+8U+data_offset;
		if((host->driver_flags&RNDIS_HOST_ZTE_FIXUP)&&data_length>=ETH_ALEN)
			memcpy(packet,host->netdev->dev_addr,ETH_ALEN);
		if(__atomic_load_n(&host->admin_up,__ATOMIC_ACQUIRE))
			(void)ethernet_receive(host->netdev,packet,data_length);
		offset+=message_length;
	}
	return 0;
}

static void rndis_connection_failed(rndis_host*host){
	if(!host)return;
	__atomic_store_n(&host->connected,false,__ATOMIC_RELEASE);
	__atomic_store_n(&host->admin_up,false,__ATOMIC_RELEASE);
	if(host->netdev)(void)netdev_set_carrier(host->netdev,false);
}

static int rndis_rx_worker(void*argument){
	rndis_host*host=argument;
	int r=0;
	while(!__atomic_load_n(&host->stopping,__ATOMIC_ACQUIRE)){
		usb_fill_bulk_urb(
			&host->rx_urb,host->control->udev,host->bulk_in->desc.bEndpointAddress,
			host->rx_buffer,host->rx_buffer_size,NULL,NULL
		);
		host->rx_urb.timeout_ms=USB_NO_TIMEOUT;
		r=usb_submit_urb(&host->rx_urb);
		if(__atomic_load_n(&host->stopping,__ATOMIC_ACQUIRE))break;
		if(!r){
			if(host->rx_urb.actual_length&&(r=rndis_receive(host,host->rx_urb.actual_length))!=0){
				uintn_t stat_flags=spinlock_lock_irqsave(&host->netdev->lock);
				host->netdev->stats.rx_errors++;
				spinlock_unlock_irqrestore(&host->netdev->lock,stat_flags);
			}
			continue;
		}
		if(r==EPIPE){
			r=usb_clear_halt(host->control->udev,host->bulk_in->desc.bEndpointAddress);
			if(!r)continue;
		}
		if(r!=ECANCELED&&r!=ENODEV&&r!=ESHUTDOWN&&r!=EPERM)
			log_warn("%s: RNDIS receive failed: %s",host->control->udev->name,strerror(r));
		break;
	}
	rndis_connection_failed(host);
	return r==ECANCELED||r==ENODEV||r==ESHUTDOWN||r==EPERM?0:r;
}

static int rndis_status_worker(void*argument){
	rndis_host*host=argument;
	int r=0;
	while(!__atomic_load_n(&host->stopping,__ATOMIC_ACQUIRE)){
		usb_fill_int_urb(
			&host->status_urb,host->control->udev,host->status->desc.bEndpointAddress,
			host->status_buffer,sizeof(host->status_buffer),host->status->desc.bInterval,NULL,NULL
		);
		host->status_urb.timeout_ms=USB_NO_TIMEOUT;
		r=usb_submit_urb(&host->status_urb);
		if(__atomic_load_n(&host->stopping,__ATOMIC_ACQUIRE))break;
		if(!r||r==ETIMEDOUT||r==EAGAIN)continue;
		if(r==EPIPE){
			r=usb_clear_halt(host->control->udev,host->status->desc.bEndpointAddress);
			if(!r)continue;
		}
		if(r!=ECANCELED&&r!=ENODEV&&r!=ESHUTDOWN&&r!=EPERM)
			log_warn("%s: RNDIS status receive failed: %s",host->control->udev->name,strerror(r));
		break;
	}
	return r==ECANCELED||r==ENODEV||r==ESHUTDOWN||r==EPERM?0:r;
}

static int rndis_stop_rx_worker(rndis_host*host){
	int r=0;
	if(!host)return EINVAL;
	__atomic_store_n(&host->stopping,true,__ATOMIC_RELEASE);
	if(!host->rx_worker)return 0;
	// a cancel would miss a transfer the worker submits right after it, which never ends
	usb_poison_urb(&host->rx_urb);
	do{
		r=task_join(host->rx_worker,NULL);
	}while(r==EINTR);
	if(!r)host->rx_worker=NULL;
	return r;
}

static int rndis_stop_status_worker(rndis_host*host){
	int r=0;
	if(!host||!host->status_worker)return 0;
	usb_poison_urb(&host->status_urb);
	do{
		r=task_join(host->status_worker,NULL);
	}while(r==EINTR);
	if(!r)host->status_worker=NULL;
	return r;
}

static void rndis_release_claim(rndis_host*host){
	if(!host||!host->claimed||!host->data)return;
	if(host->data->claim_owner==host)(void)usb_release_interface_claim(host->data,host);
	host->claimed=false;
}

static int rndis_usb_probe(usb_interface*control,const usb_device_id*id){
	rndis_host*host=NULL;
	net_device*netdev=NULL;
	usb_device*udev;
	unsigned max_packet;
	bool initialized=false;
	int cleanup,r;
	if(unlikely(!control||!(udev=control->udev)||!id))return EINVAL;
	if(unlikely(!(host=zalloc(sizeof(*host)))))return ENOMEM;
	host->control=control;
	host->driver_flags=(uint32_t)id->driver_info;
	mutex_init(&host->control_lock,"rndis-control");
	mutex_init(&host->tx_lock,"rndis-tx");
	usb_init_urb(&host->rx_urb);
	usb_init_urb(&host->status_urb);
	if((r=rndis_select_interfaces(host))!=0)goto fail;
	if((r=rndis_find_data_alternate(host,&host->data_alternate,&host->bulk_in,&host->bulk_out))!=0)goto fail;
	if(host->data!=control){
		if((r=usb_claim_interface(host->data,host))!=0)goto fail;
		host->claimed=true;
	}
	if(host->data->cur_altsetting!=host->data_alternate){
		r=usb_set_interface_in_probe(host->data,host->data_alternate->desc.bAlternateSetting,control);
		if(r)goto fail;
	}
	host->status=rndis_find_status_endpoint(control);
	if(!host->status){
		r=ENODEV;
		goto fail;
	}
	max_packet=host->bulk_out->max_packet_size;
	if(!max_packet||(max_packet&(max_packet-1U))){
		r=EPROTO;
		goto fail;
	}
	host->max_segment_size=ETH_HLEN+NETDEV_DEFAULT_MTU;
	host->rx_buffer_size=(host->max_segment_size+sizeof(rndis_data_header)+max_packet)&~(max_packet-1U);
	if(host->rx_buffer_size>RNDIS_MAX_TRANSFER_SIZE)host->rx_buffer_size=RNDIS_MAX_TRANSFER_SIZE;
	if(unlikely(!(netdev=netdev_alloc(sizeof(rndis_host*),"eth%d",&rndis_netdev_ops)))){
		r=errno?:ENOMEM;
		goto fail;
	}
	*(rndis_host**)netdev_priv(netdev)=host;
	netdev->parent=udev->bus->hcd->dev;
	netdev->type=ARPHRD_ETHER;
	netdev->usb=true;
	netdev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	netdev->mtu=(uint32_t)host->max_segment_size-ETH_HLEN;
	host->netdev=netdev;
	if((r=rndis_host_initialize(host))!=0)goto fail;
	initialized=true;
	if(unlikely(!(host->rx_buffer=malloc(host->rx_buffer_size)))){
		r=ENOMEM;
		goto fail;
	}
	if((r=netdev_register(netdev))!=0)goto fail;
	host->netdev=netdev;
	__atomic_store_n(&host->connected,true,__ATOMIC_RELEASE);
	host->rx_worker=task_create_kernel_ex("rndis-host-rx",rndis_rx_worker,host,TASK_PRIORITY_DEFAULT,false);
	if(!host->rx_worker){
		r=errno?:ENOMEM;
		goto fail;
	}
	if((r=task_start(host->rx_worker))!=0){
		task_free(host->rx_worker);
		host->rx_worker=NULL;
		goto fail;
	}
	if(!(host->driver_flags&RNDIS_HOST_POLL_STATUS)){
		host->status_worker=task_create_kernel_ex("rndis-host-status",rndis_status_worker,host,TASK_PRIORITY_DEFAULT,false);
		if(!host->status_worker){
			r=errno?:ENOMEM;
			goto fail;
		}
		if((r=task_start(host->status_worker))!=0){
			task_free(host->status_worker);
			host->status_worker=NULL;
			goto fail;
		}
	}
	if((r=netdev_set_up(netdev,true))!=0)goto fail;
	usb_set_intfdata(control,host);
	usb_set_intfdata(host->data,host);
	log_info("%s: RNDIS Ethernet %s at %02x:%02x:%02x:%02x:%02x:%02x",udev->name,netdev->name,
		netdev->dev_addr[0],netdev->dev_addr[1],netdev->dev_addr[2],netdev->dev_addr[3],netdev->dev_addr[4],netdev->dev_addr[5]);
	return 0;
fail:
	if(host)__atomic_store_n(&host->connected,false,__ATOMIC_RELEASE);
	if(netdev&&netdev->registered){
		cleanup=netdev_unregister(netdev);
		if(cleanup)log_warn("%s: failed to unregister rejected RNDIS device: %s",udev->name,strerror(cleanup));
	}
	if(host){
		(void)rndis_stop_rx_worker(host);
		(void)rndis_stop_status_worker(host);
		if(initialized)(void)rndis_host_halt(host);
		if(host->data&&host->data_alternate&&host->data_alternate->desc.bAlternateSetting&&usb_find_altsetting(host->data,0))
			(void)usb_set_interface_in_probe(host->data,0,control);
		rndis_release_claim(host);
		free(host->rx_buffer);
	}
	if(netdev)netdev_put(netdev);
	free(host);
	return r;
}

static void rndis_usb_disconnect(usb_interface*control){
	rndis_host*host=usb_get_intfdata(control);
	int r;
	if(!host)return;
	usb_set_intfdata(control,NULL);
	if(host->data)usb_set_intfdata(host->data,NULL);
	__atomic_store_n(&host->connected,false,__ATOMIC_RELEASE);
	__atomic_store_n(&host->admin_up,false,__ATOMIC_RELEASE);
	if((r=rndis_stop_rx_worker(host))!=0)
		log_warn("%s: failed to stop RNDIS receive worker: %s",control->udev->name,strerror(r));
	if((r=rndis_stop_status_worker(host))!=0)
		log_warn("%s: failed to stop RNDIS status worker: %s",control->udev->name,strerror(r));
	(void)rndis_host_halt(host);
	if(host->netdev&&host->netdev->registered&&(r=netdev_unregister(host->netdev))!=0)
		log_warn("%s: failed to unregister RNDIS device: %s",control->udev->name,strerror(r));
	if(host->data&&host->data_alternate&&host->data_alternate->desc.bAlternateSetting&&usb_find_altsetting(host->data,0))
		(void)usb_set_interface_in_probe(host->data,0,control);
	rndis_release_claim(host);
	if(host->netdev)netdev_put(host->netdev);
	free(host->rx_buffer);
	free(host);
}

static const usb_device_id rndis_usb_ids[]={
	{USB_DEVICE_AND_INTERFACE_INFO(0x1630,0x0042,USB_CLASS_COMM,USB_CDC_SUBCLASS_ACM,USB_CDC_PROTOCOL_VENDOR),.driver_info=RNDIS_HOST_POLL_STATUS},
	{USB_VENDOR_AND_INTERFACE_INFO(0x238b,USB_CLASS_COMM,USB_CDC_SUBCLASS_ACM,USB_CDC_PROTOCOL_VENDOR)},
	{USB_VENDOR_AND_INTERFACE_INFO(0x19d2,USB_CLASS_WIRELESS_CONTROLLER,1,3),.driver_info=RNDIS_HOST_ZTE_FIXUP},
	{USB_VENDOR_AND_INTERFACE_INFO(0x19d2,USB_CLASS_COMM,USB_CDC_SUBCLASS_ACM,USB_CDC_PROTOCOL_VENDOR),.driver_info=RNDIS_HOST_ZTE_FIXUP},
	{USB_INTERFACE_INFO(USB_CLASS_COMM,USB_CDC_SUBCLASS_ACM,USB_CDC_PROTOCOL_VENDOR)},
	{USB_INTERFACE_INFO(USB_CLASS_MISC,1,1),.driver_info=RNDIS_HOST_POLL_STATUS},
	{USB_INTERFACE_INFO(USB_CLASS_WIRELESS_CONTROLLER,1,3)},
	{USB_INTERFACE_INFO(USB_CLASS_MISC,4,1)},
	{},
};

static usb_driver rndis_usb_driver={
	.name="rndis_host",
	.id_table=rndis_usb_ids,
	.probe=rndis_usb_probe,
	.disconnect=rndis_usb_disconnect,
};

static void rndis_usb_init(void){
	int r=usb_register_driver(&rndis_usb_driver);
	if(r&&r!=EEXIST)log_warn("register RNDIS host driver failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(rndis_usb_init);
