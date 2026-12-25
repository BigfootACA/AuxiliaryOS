/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * USB 2.0 and SuperSpeed hub class enumeration
 */

#define TAG "usb-hub"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include <kernel/core/boot-trace.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/usb/usb.h>
#include<kernel/task/handoff.h>
#include"../host/hcd-platform.h"

#define USB_MAX_HUB_PORTS 31
#define USB_MAX_SS_HUB_PORTS 15
#define USB_HUB_DESCRIPTOR_MIN 7
#define USB_HUB_POLL_INTERVAL_MS 250
#define USB_MAX_HUB_DEPTH 5
#define HUB_EXT_PORT_STATUS 2
#define USB_EXT_PORT_RX_SPEED_ID 0x0fU
#define USB_EXT_PORT_RX_LANES     (0x0fU<<8)

typedef struct usb_hub{
	usb_interface*interface;
	usb_device*children[USB_MAX_HUB_PORTS];
	wait_queue poll_wait;
	task*poll_task;
	unsigned ports;
	uint8_t descriptor_type;
	bool stopping;
	bool poll_ready;
}usb_hub;

static void hub_trace_port(usb_hub *hub, unsigned int port, const char *stage,
			   int error, size_t actual, bool status_valid,
			   uint16_t status, uint16_t change, usb_speed speed)
{
	usb_device *udev = hub->interface->udev;
	uintptr_t trace_base;
	size_t trace_size;
	int saved_errno = errno;

	if (error)
		log_warn("USB hub %u port %u failed at %s: %s",
			 udev->address, port, stage, strerror(error));
	/* Capture the initial scan; background retries must not flood the log. */
	if (__atomic_load_n(&hub->poll_ready, __ATOMIC_ACQUIRE))
		return;
	if (boot_trace_get_range(&trace_base, &trace_size))
		log_debug("USB hub trace bus=%d hub=%u port=%u stage=%s error=%d"
			 " actual=%zu valid=%u status=%#x initial-change=%#x speed=%u",
			 udev->bus->busnum, udev->address, port, stage, error,
			 actual, status_valid, status, change, speed);
	errno = saved_errno;
}

static int hub_control(
	usb_device*udev,uint8_t direction,uint8_t request,uint16_t value,
	uint16_t index,void*data,size_t length,size_t*actual
){
	return usb_control_msg(udev,direction|USB_TYPE_CLASS|USB_RECIP_DEVICE,request,value,index,data,length,actual);
}

static int hub_port_control(
	usb_device*udev,uint8_t direction,uint8_t request,uint16_t feature,
	unsigned port,void*data,size_t length,size_t*actual
){
	return usb_control_msg(udev,direction|USB_TYPE_CLASS|USB_RECIP_OTHER,request,feature,(uint16_t)port,data,length,actual);
}

static int hub_get_port_status(usb_hub*hub,unsigned port,uint16_t*status,uint16_t*change){
	uint8_t buffer[4];
	size_t actual=0;
	int r;
	if(
		(r=hub_port_control(
			hub->interface->udev,USB_DIR_IN,USB_REQ_GET_STATUS,0,
			port,buffer,sizeof(buffer),&actual
		))!=0
	){
		hub_trace_port(hub, port, "get-status-transfer", r, actual,
			       false, 0, 0, USB_SPEED_UNKNOWN);
		return r;
	}
	if (actual != sizeof(buffer)) {
		hub_trace_port(hub, port, "get-status-length", EPROTO, actual,
			       false, 0, 0, USB_SPEED_UNKNOWN);
		RET(EPROTO);
	}
	*status=usb_get_le16(buffer),*change=usb_get_le16(buffer+2);
	return 0;
}

static int hub_get_ext_port_status(usb_hub*hub,unsigned port,uint16_t*status,uint16_t*change,uint32_t*ext_status){
	uint8_t buffer[8];
	size_t actual=0;
	int r;
	if(
		(r=hub_port_control(
			hub->interface->udev,USB_DIR_IN,USB_REQ_GET_STATUS,
			HUB_EXT_PORT_STATUS,port,buffer,sizeof(buffer),&actual
		))!=0
	)return r;
	if(actual!=sizeof(buffer))RET(EPROTO);
	*status=usb_get_le16(buffer),*change=usb_get_le16(buffer+2);
	*ext_status=(uint32_t)usb_get_le16(buffer+4)|
		((uint32_t)usb_get_le16(buffer+6)<<16);
	return 0;
}

static void hub_clear_changes(usb_hub*hub,unsigned port,uint16_t change){
	static const struct{
		uint16_t status;
		uint16_t feature;
		bool superspeed;
	}features[]={
		{USB_PORT_STAT_C_CONNECTION,USB_PORT_FEAT_C_CONNECTION,false},
		{USB_PORT_STAT_C_ENABLE,USB_PORT_FEAT_C_ENABLE,false},
		{USB_PORT_STAT_C_SUSPEND,USB_PORT_FEAT_C_SUSPEND,false},
		{USB_PORT_STAT_C_OVERCURRENT,USB_PORT_FEAT_C_OVER_CURRENT,false},
		{USB_PORT_STAT_C_RESET,USB_PORT_FEAT_C_RESET,false},
		{USB_PORT_STAT_C_BH_RESET,USB_PORT_FEAT_C_BH_PORT_RESET,true},
		{USB_PORT_STAT_C_LINK_STATE,USB_PORT_FEAT_C_PORT_LINK_STATE,true},
		{USB_PORT_STAT_C_CONFIG_ERROR,USB_PORT_FEAT_C_PORT_CONFIG_ERROR,true},
	};
	for(unsigned i=0;i<ARRAY_SIZE(features);i++)
		if((change&features[i].status)&&(!features[i].superspeed||hub->descriptor_type==USB_DT_SS_HUB))
			(void)hub_port_control(hub->interface->udev,USB_DIR_OUT,USB_REQ_CLEAR_FEATURE,features[i].feature,port,NULL,0,NULL);
}

static int hub_reset_port(usb_hub*hub,unsigned port,uint16_t*port_status,uint32_t*ext_port_status){
	uint16_t status=0,change=0;
	uint32_t ext_status=0;
	int r;
	if(
		(r=hub_port_control(
			hub->interface->udev,USB_DIR_OUT,USB_REQ_SET_FEATURE,
			USB_PORT_FEAT_RESET,port,NULL,0,NULL
		))!=0
	)return r;
	for(unsigned elapsed=0;elapsed<=500;elapsed+=10){
		usb_hcd_delay_ms(10);
		if(hub->interface->udev->speed==USB_SPEED_SUPER_PLUS)
			r=hub_get_ext_port_status(hub,port,&status,&change,&ext_status);
		else r=hub_get_port_status(hub,port,&status,&change);
		if(r)return r;
		if(!(status&USB_PORT_STAT_CONNECTION))RET(ENODEV);
		if(!(status&USB_PORT_STAT_RESET)&&(status&USB_PORT_STAT_ENABLE))break;
		if(elapsed==500)RET(ETIMEDOUT);
	}
	hub_clear_changes(hub,port,change);
	*port_status=status;
	if(ext_port_status)*ext_port_status=ext_status;
	return 0;
}

static bool hub_ssp_speed_id_supported(const usb_device*udev,uint32_t ext_status){
	unsigned speed_id=ext_status&USB_EXT_PORT_RX_SPEED_ID;
	unsigned lanes=((ext_status&USB_EXT_PORT_RX_LANES)>>8)+1U;
	const uint8_t*attributes;
	if(!udev->ssp_cap||!udev->ssp_attr_count)return false;
	attributes=(const uint8_t*)udev->ssp_cap+USB_DT_USB_SSP_CAP_BASE_SIZE;
	for(unsigned i=0;i<udev->ssp_attr_count;i++){
		uint32_t attribute=usb_get_le32(attributes+i*sizeof(attribute));
		unsigned exponent=(attribute&USB_SSP_SUBLINK_SPEED_LSE)>>4;
		unsigned mantissa=(attribute&USB_SSP_SUBLINK_SPEED_LSM)>>16;
		unsigned type=(attribute&USB_SSP_SUBLINK_SPEED_ST)>>6;
		unsigned protocol=(attribute&USB_SSP_SUBLINK_SPEED_LP)>>14;
		if((attribute&USB_SSP_SUBLINK_SPEED_SSID)!=speed_id)continue;
		if(type==USB_SSP_SUBLINK_SPEED_ST_ASYM_RX||type==USB_SSP_SUBLINK_SPEED_ST_ASYM_TX)return false;
		if(protocol!=USB_SSP_SUBLINK_SPEED_LP_SSP)return false;
		for(;exponent<USB_SSP_SUBLINK_SPEED_LSE_GBPS;exponent++)mantissa/=1000U;
		return (mantissa>=10U&&(lanes==1U||lanes==2U))||(mantissa>=5U&&lanes==2U);
	}
	return false;
}

static usb_speed hub_port_speed(usb_hub*hub,uint16_t status,uint32_t ext_status){
	usb_speed parent=hub->interface->udev->speed;
	if(parent==USB_SPEED_SUPER_PLUS)
		return hub_ssp_speed_id_supported(hub->interface->udev,ext_status)?USB_SPEED_SUPER_PLUS:USB_SPEED_SUPER;
	if(parent==USB_SPEED_SUPER)return USB_SPEED_SUPER;
	if(status&USB_PORT_STAT_LOW_SPEED)return USB_SPEED_LOW;
	if(status&USB_PORT_STAT_HIGH_SPEED)return USB_SPEED_HIGH;
	return USB_SPEED_FULL;
}

static int hub_enumerate_port(usb_hub*hub,unsigned port){
	usb_device*child=NULL;
	uint16_t status,change;
	uint32_t ext_status=0;
	usb_speed speed;
	int r;
	if((r=hub_get_port_status(hub,port,&status,&change))!=0)return r;
	hub_clear_changes(hub,port,change);
	if(!(status&USB_PORT_STAT_CONNECTION))return 0;
	r = hub_reset_port(hub, port, &status, &ext_status);
	if (r) {
		hub_trace_port(hub, port, "reset", r, 0, false, 0, 0,
			       USB_SPEED_UNKNOWN);
		return r;
	}
	speed = hub_port_speed(hub, status, ext_status);
	r = usb_enumerate_device(hub->interface->udev->bus->hcd,
				 hub->interface->udev, port, speed, &child);
	if (r) {
		hub_trace_port(hub, port, "child-enumerate", r, 0, true,
			       status, change, speed);
		return r;
	}
	hub->children[port-1U]=usb_get_device(child);
	if(hub->children[port-1U])return 0;
	r=errno?:EIO;
	(void)usb_unregister_device(child);
	return r;
}

static int hub_sync_port(usb_hub*hub,unsigned port){
	usb_device*child;
	uint16_t status,change;
	bool registered,replaced,usable;
	int r;
	if((r=hub_get_port_status(hub,port,&status,&change))!=0)return r;
	child=hub->children[port-1U];
	registered=usb_device_is_registered(child);
	replaced=!!(change&USB_PORT_STAT_C_CONNECTION);
	usable=(status&(USB_PORT_STAT_CONNECTION|USB_PORT_STAT_ENABLE))==
		(USB_PORT_STAT_CONNECTION|USB_PORT_STAT_ENABLE);
	if(child&&(!registered||!usable||replaced)){
		if(registered&&(r=usb_unregister_device(child))!=0)return r;
		hub->children[port-1U]=NULL;
		usb_put_device(child),child=NULL;
	}
	hub_clear_changes(hub,port,change);
	if(!(status&USB_PORT_STAT_CONNECTION)||child)return 0;
	return hub_enumerate_port(hub,port);
}

static int hub_poll_worker(void*arg){
	usb_hub*hub=arg;
	usb_hcd*hcd=hub->interface->udev->bus->hcd;
	while(!__atomic_load_n(&hub->stopping,__ATOMIC_ACQUIRE)){
		if(__atomic_load_n(&hub->poll_ready,__ATOMIC_ACQUIRE)&&usb_hcd_scan_trylock(hcd)==0){
			if(usb_device_is_registered(hub->interface->udev))
				for(unsigned port=1;port<=hub->ports;port++)
					(void)hub_sync_port(hub,port);
			usb_hcd_scan_unlock(hcd);
		}
		if(__atomic_load_n(&hub->stopping,__ATOMIC_ACQUIRE))break;
		/* Port URBs and the scan lock have both retired before freezing. */
		(void)sched_handoff_wait(&hub->poll_wait,NULL,NULL,USB_HUB_POLL_INTERVAL_MS);
	}
	return 0;
}

static int hub_start_poller(usb_hub*hub){
	int r;
	hub->poll_wait=(wait_queue)wait_queue_initiator("usb-hub-poll");
	__atomic_store_n(&hub->stopping,false,__ATOMIC_RELEASE);
	__atomic_store_n(&hub->poll_ready,false,__ATOMIC_RELEASE);
	hub->poll_task=task_create_kernel_ex("usb-hub-poll",hub_poll_worker,hub,TASK_PRIORITY_DEFAULT,false);
	if(unlikely(!hub->poll_task))return errno?:ENOMEM;
	if(unlikely((r=task_start(hub->poll_task))!=0)){
		task_free(hub->poll_task),hub->poll_task=NULL;
		return r;
	}
	return 0;
}

static void hub_release(usb_hub*hub){
	if(!hub)return;
	if(hub->poll_task){
		int r;
		__atomic_store_n(&hub->stopping,true,__ATOMIC_RELEASE);
		(void)wait_queue_wake_all(&hub->poll_wait);
		r=task_join(hub->poll_task,NULL);
		assert(r==0);
		hub->poll_task=NULL;
	}
	for(unsigned port=hub->ports;port>0;port--){
		usb_device*child=hub->children[port-1U];
		if(!child)continue;
		hub->children[port-1U]=NULL;
		if(usb_device_is_registered(child))(void)usb_unregister_device(child);
		usb_put_device(child);
	}
	free(hub);
}

static int hub_probe(usb_interface*interface,const usb_device_id*id){
	uint8_t descriptor[USB_HUB_DESCRIPTOR_MIN];
	usb_device*udev;
	usb_hub*hub;
	size_t actual=0;
	unsigned depth=0,max_ports;
	int first_error=0,r;
	(void)id;
	if(unlikely(!interface||!(udev=interface->udev)))RET(EINVAL);
	/* What is behind a hub is enumerated from its probe, so a chain without end uses up the stack. */
	for(usb_device*parent=udev->parent;parent;parent=parent->parent)depth++;
	if(depth>USB_MAX_HUB_DEPTH)RET(E2BIG);
	if(unlikely(!(hub=zalloc(sizeof(*hub)))))RET(ENOMEM);
	hub->interface=interface;
	hub->descriptor_type=udev->speed>=USB_SPEED_SUPER?
		USB_DT_SS_HUB:USB_DT_HUB;
	max_ports=hub->descriptor_type==USB_DT_SS_HUB?
		USB_MAX_SS_HUB_PORTS:USB_MAX_HUB_PORTS;
	r=hub_control(udev,USB_DIR_IN,USB_REQ_GET_DESCRIPTOR,(uint16_t)hub->descriptor_type<<8,0,descriptor,sizeof(descriptor),&actual);
	if(r)goto fail;
	if(
		actual!=sizeof(descriptor)||descriptor[0]<sizeof(descriptor)||
		descriptor[1]!=hub->descriptor_type||!descriptor[2]||descriptor[2]>max_ports
	){
		r=EPROTO;
		goto fail;
	}
	hub->ports=descriptor[2];
	if(
		(r=usb_configure_hub(
			udev,hub->ports,(usb_get_le16(descriptor+3)>>5)&3U,
			interface->cur_altsetting->desc.bInterfaceProtocol==2
		))!=0
	)goto fail;
	if(
		hub->descriptor_type==USB_DT_SS_HUB&&
		(r=hub_control(udev,USB_DIR_OUT,USB_REQ_SET_HUB_DEPTH,(uint16_t)depth,0,NULL,0,NULL))!=0
	)goto fail;
	usb_set_intfdata(interface,hub);
	for(unsigned port=1;port<=hub->ports;port++){
		r=hub_port_control(udev,USB_DIR_OUT,USB_REQ_SET_FEATURE,USB_PORT_FEAT_POWER,port,NULL,0,NULL);
		if (r) {
			hub_trace_port(hub, port, "power", r, 0, false, 0, 0,
				       USB_SPEED_UNKNOWN);
			if (!first_error)
				first_error = r;
		}
	}
	usb_hcd_delay_ms(MAX(20U,(unsigned)descriptor[5]*2U));
	if((r=hub_start_poller(hub))!=0)goto fail;
	for(unsigned port=1;port<=hub->ports;port++){
		r=hub_enumerate_port(hub,port);
		if(r&&r!=ENODEV&&!first_error)first_error=r;
	}
	__atomic_store_n(&hub->poll_ready,true,__ATOMIC_RELEASE);
	(void)wait_queue_wake_all(&hub->poll_wait);
	if(first_error){
		device*dev=interface->udev->bus->hcd->dev;
		if(dev)dev_warn(dev,"hub %s had downstream enumeration errors: %s",udev->name,strerror(first_error));
		else log_warn("hub %s had downstream enumeration errors: %s",udev->name,strerror(first_error));
	}
	return 0;
fail:
	usb_set_intfdata(interface,NULL);
	hub_release(hub);
	return r;
}

static void hub_disconnect(usb_interface*interface){
	usb_hub*hub=usb_get_intfdata(interface);
	usb_set_intfdata(interface,NULL);
	hub_release(hub);
}

static const usb_device_id hub_ids[]={
	{.match_flags=USB_DEVICE_ID_MATCH_INT_CLASS,.bInterfaceClass=USB_CLASS_HUB},
	{},
};

static usb_driver hub_driver={
	.name="hub",
	.id_table=hub_ids,
	.probe=hub_probe,
	.disconnect=hub_disconnect,
};

static void usb_hub_init(void){
	int r=usb_register_driver(&hub_driver);
	if(r&&r!=EEXIST)log_warn("register USB hub driver failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(usb_hub_init);
