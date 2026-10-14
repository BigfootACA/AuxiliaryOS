/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * xHCI supported-protocol capability and speed-ID handling
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/mm/mmio.h>
#include<kernel/usb/usb.h>
#include"../xhci.h"

#define XHCI_EXT_CAP_PROTOCOL 2U

static usb_speed xhci_rate_speed(uint64_t bitrate){
	if(!bitrate)return USB_SPEED_UNKNOWN;
	if(bitrate<=1500000ULL)return USB_SPEED_LOW;
	if(bitrate<=12000000ULL)return USB_SPEED_FULL;
	if(bitrate<=480000000ULL)return USB_SPEED_HIGH;
	if(bitrate<=5000000000ULL)return USB_SPEED_SUPER;
	return USB_SPEED_SUPER_PLUS;
}

static void xhci_default_protocol_speeds(xhci_port_protocol*protocol){
	if(protocol->major<=2){
		protocol->speed[1]=USB_SPEED_FULL;
		protocol->bitrate[1]=12000000ULL;
		protocol->speed[2]=USB_SPEED_LOW;
		protocol->bitrate[2]=1500000ULL;
		protocol->speed[3]=USB_SPEED_HIGH;
		protocol->bitrate[3]=480000000ULL;
	}else if(protocol->major==3){
		protocol->speed[4]=USB_SPEED_SUPER;
		protocol->bitrate[4]=5000000000ULL;
		protocol->speed[5]=USB_SPEED_SUPER_PLUS;
		protocol->bitrate[5]=10000000000ULL;
	}
}

int xhci_parse_protocols(xhci_controller*xhci){
	unsigned offset=((xhci->hcc_params>>16)&0xffffU)*4U;
	unsigned seen=0;
	if(!offset)return 0;
	while(offset&&seen++<256U){
		xhci_port_protocol protocol;
		uint32_t header;
		uint32_t ports;
		unsigned id;
		unsigned next;
		unsigned count;
		unsigned first;
		unsigned psi_count;
		if(offset>xhci->length-4U)RET(EPROTO);
		header=mmio_read32(xhci->base+offset);
		id=header&0xffU;
		next=((header>>8)&0xffU)*4U;
		if(id==XHCI_EXT_CAP_PROTOCOL){
			if(offset>xhci->length-16U)RET(EPROTO);
			memzero(&protocol,sizeof(protocol));
			protocol.major=(uint8_t)(header>>24);
			protocol.minor=(uint8_t)(header>>16);
			ports=mmio_read32(xhci->base+offset+8U);
			first=ports&0xffU;
			count=(ports>>8)&0xffU;
			psi_count=(ports>>28)&0xfU;
			if(!first||!count||first>xhci->max_ports||count>xhci->max_ports-first+1U)RET(EPROTO);
			if(psi_count>(xhci->length-offset-16U)/4U)RET(EPROTO);
			protocol.psi_count=(uint8_t)psi_count;
			protocol.valid=true;
			if(!psi_count)xhci_default_protocol_speeds(&protocol);
			for(unsigned i=0;i<psi_count;i++){
				uint32_t psi=mmio_read32(xhci->base+offset+16U+i*4U);
				unsigned speed_id=psi&0xfU;
				unsigned exponent=(psi>>4)&3U;
				uint64_t rate=(psi>>16)&0xffffU;
				for(unsigned n=0;n<exponent;n++)rate*=1000ULL;
				if(!speed_id)continue;
				if(rate>=protocol.bitrate[speed_id]){
					protocol.bitrate[speed_id]=rate;
					protocol.speed[speed_id]=xhci_rate_speed(rate);
				}
			}
			for(unsigned port=first-1U;port<first-1U+count;port++){
				if(xhci->port_protocols[port].valid)RET(EPROTO);
				xhci->port_protocols[port]=protocol;
			}
		}
		if(!next){
			offset=0;
			break;
		}
		if(next<4U||offset>xhci->length-next)RET(EPROTO);
		offset+=next;
	}
	if(offset&&seen>256U)RET(ELOOP);
	return 0;
}

usb_speed xhci_speed_from_id(const xhci_controller*xhci,unsigned port,unsigned speed_id){
	const xhci_port_protocol*protocol;
	if(!xhci||!port||port>xhci->max_ports||speed_id>=XHCI_MAX_SPEED_IDS)return USB_SPEED_UNKNOWN;
	protocol=&xhci->port_protocols[port-1U];
	if(protocol->valid)return protocol->speed[speed_id];
	switch(speed_id){
		case 1:return USB_SPEED_FULL;
		case 2:return USB_SPEED_LOW;
		case 3:return USB_SPEED_HIGH;
		case 4:return USB_SPEED_SUPER;
		case 5:return USB_SPEED_SUPER_PLUS;
		default:return USB_SPEED_UNKNOWN;
	}
}

uint8_t xhci_device_speed_id(xhci_controller*xhci,const usb_device*udev){
	const xhci_port_protocol*protocol;
	const usb_device*root;
	uint64_t best=UINT64_MAX;
	uint8_t selected=0;
	unsigned port;
	unsigned id;
	if(unlikely(!xhci||!udev||!xhci->port_protocols))return 0;
	for(root=udev;root->parent;root=root->parent);
	port=root->port;
	if(!port||port>xhci->max_ports)return 0;
	protocol=&xhci->port_protocols[port-1U];
	if(udev==root){
		id=XHCI_PORT_SPEED(mmio_read32(xhci->op+0x400U+(port-1U)*0x10U));
		if(xhci_speed_from_id(xhci,port,id)==udev->speed)return (uint8_t)id;
	}
	if(protocol->valid){
		for(id=1;id<XHCI_MAX_SPEED_IDS;id++)if(protocol->speed[id]==udev->speed){
			uint64_t rate=protocol->bitrate[id]?:UINT64_MAX-1U;
			if(rate<best){
				best=rate;
				selected=(uint8_t)id;
			}
		}
		/* Hubs can expose LS/FS devices behind a HS-only root port. */
		if (!selected && udev != root && protocol->major == 2) {
			if (udev->speed == USB_SPEED_LOW)
				selected = 2;
			else if (udev->speed == USB_SPEED_FULL)
				selected = 1;
			if (selected && protocol->speed[selected] != USB_SPEED_UNKNOWN)
				selected = 0;
		}
		return selected;
	}
	switch(udev->speed){
		case USB_SPEED_FULL:return 1;
		case USB_SPEED_LOW:return 2;
		case USB_SPEED_HIGH:return 3;
		case USB_SPEED_SUPER:return 4;
		case USB_SPEED_SUPER_PLUS:return 5;
		default:return 0;
	}
}
