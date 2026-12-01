/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * xHCI DMA rings and device-context management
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
#include <kernel/core/log.h>
#include<kernel/soc/dma.h>
#include<kernel/usb/usb.h>
#include"xhci.h"

static void xhci_trace_device_failure(xhci_controller *xhci, const usb_device *udev,
				      const xhci_device *xdev, const char *stage,
				      int error, unsigned int speed_id,
				      unsigned int slot_id, bool address_context)
{
	const usb_device *root = udev;
	const xhci_port_protocol *protocol = NULL;
	const uint32_t zero[8] = { 0 };
	const uint32_t *control = zero, *slot = zero, *ep0 = zero;
	const xhci_ring *ring = xdev ? &xdev->endpoints[1].ring : NULL;
	int saved_errno = errno;

	if (!error || !xhci || !udev)
		goto out;
	dev_warn(xhci->dev, "xHCI device setup failed at %s: %s",
		 stage, strerror(error));
	if (!xhci_failure_trace_allowed(address_context ? XHCI_TRACE_ADDRESS :
						 XHCI_TRACE_ALLOC))
		goto out;
	while (root->parent)
		root = root->parent;
	if (xhci->port_protocols && root->port && root->port <= xhci->max_ports)
		protocol = &xhci->port_protocols[root->port - 1U];
	if (address_context) {
		if (xdev && xdev->input_context &&
		    (xhci->context_size == 32 || xhci->context_size == 64)) {
			control = xdev->input_context;
			slot = (const void *)((const uint8_t *)control + xhci->context_size);
			ep0 = (const void *)((const uint8_t *)slot + xhci->context_size);
		}
		log_debug("xHCI address failure stage=%s error=%d bus=%d parent=%u"
			 " port=%u speed=%u speed-id=%u slot=%u context=%u root-port=%u"
			 " protocol=%u.%u/%u/%u speeds=%u/%u/%u"
			 " input=%#" FMT_H64 " device=%#" FMT_H64 " ep0=%#" FMT_H64
			 " producer=%u cycle=%u add=%#x drop=%#x"
			 " slot-raw=%#x/%#x/%#x/%#x ep0-raw=%#x/%#x/%#x/%#x/%#x",
			 stage, error, xhci->hcd.bus.busnum,
			 udev->parent ? udev->parent->address : 0, udev->port,
			 udev->speed, speed_id, slot_id, xhci->context_size, root->port,
			 protocol ? protocol->major : 0, protocol ? protocol->minor : 0,
			 protocol ? protocol->psi_count : 0, protocol ? protocol->valid : 0,
			 protocol ? protocol->speed[1] : 0, protocol ? protocol->speed[2] : 0,
			 protocol ? protocol->speed[3] : 0,
			 xdev ? xdev->input_dma : 0, xdev ? xdev->device_dma : 0,
			 ring ? ring->dma : 0, ring ? ring->enqueue : 0,
			 ring ? ring->cycle : 0, control[1], control[0],
			 slot[0], slot[1], slot[2], slot[3],
			 ep0[0], ep0[1], ep0[2], ep0[3], ep0[4]);
	} else {
		log_debug("xHCI alloc failure stage=%s error=%d bus=%d parent=%u"
			 " port=%u speed=%u speed-id=%u slot=%u/%u root-port=%u"
			 " protocol=%u.%u/%u/%u speeds=%u/%u/%u"
			 " dma32=%u ac64=%u input=%#" FMT_H64
			 " device=%#" FMT_H64 " ep0=%#" FMT_H64,
			 stage, error, xhci->hcd.bus.busnum,
			 udev->parent ? udev->parent->address : 0, udev->port,
			 udev->speed, speed_id, slot_id, xhci->max_slots, root->port,
			 protocol ? protocol->major : 0, protocol ? protocol->minor : 0,
			 protocol ? protocol->psi_count : 0, protocol ? protocol->valid : 0,
			 protocol ? protocol->speed[1] : 0, protocol ? protocol->speed[2] : 0,
			 protocol ? protocol->speed[3] : 0, xhci->force_32bit_dma,
			 !!(xhci->hcc_params & BIT(0)),
			 xdev ? xdev->input_dma : 0, xdev ? xdev->device_dma : 0,
			 ring ? ring->dma : 0);
	}
out:
	errno = saved_errno;
}

static bool dma_fits(xhci_controller*xhci,dma_addr_t dma,size_t size){
	if(!xhci->force_32bit_dma&&(xhci->hcc_params&BIT(0)))return true;
	return dma<=UINT32_MAX&&(!size||size-1<=UINT32_MAX-dma);
}

static int alloc_scratchpads(xhci_controller*xhci){
	unsigned count=xhci->scratchpad_count;
	if(!count)return 0;
	if(unlikely(count>1023))RET(EOVERFLOW);
	xhci->scratchpads=zalloc(sizeof(void*)*count);
	if(!xhci->scratchpads)RET(ENOMEM);
	xhci->scratchpad_array=dma_alloc_coherent(xhci->dev,sizeof(uint64_t)*count,&xhci->scratchpad_array_dma);
	if(!xhci->scratchpad_array)RET(ENOMEM);
	if(!dma_fits(xhci,xhci->scratchpad_array_dma,sizeof(uint64_t)*count))RET(EOVERFLOW);
	memzero(xhci->scratchpad_array,sizeof(uint64_t)*count);
	for(unsigned i=0;i<count;i++){
		dma_addr_t dma;
		void*page=dma_alloc_coherent(xhci->dev,xhci->page_size,&dma);
		if(!page)RET(ENOMEM);
		if(!dma_fits(xhci,dma,xhci->page_size)){
			dma_free_coherent(xhci->dev,xhci->page_size,page,dma);
			RET(EOVERFLOW);
		}
		xhci->scratchpads[i]=page;
		xhci->scratchpad_array[i]=dma;
	}
	dma_sync_single_for_device(xhci->dev,xhci->scratchpad_array_dma,sizeof(uint64_t)*count,DMA_TO_DEVICE);
	xhci->dcbaa[0]=xhci->scratchpad_array_dma;
	return 0;
}

int xhci_alloc_controller_memory(xhci_controller*xhci){
	int r;
	size_t dcbaa_size;
	if(unlikely(!xhci||!xhci->max_slots))RET(EINVAL);
	dcbaa_size=sizeof(uint64_t)*(xhci->max_slots+1U);
	xhci->dcbaa=dma_alloc_coherent(xhci->dev,dcbaa_size,&xhci->dcbaa_dma);
	if(!xhci->dcbaa)RET(ENOMEM);
	if(!dma_fits(xhci,xhci->dcbaa_dma,dcbaa_size)){
		r=EOVERFLOW;
		goto fail;
	}
	memzero(xhci->dcbaa,dcbaa_size);
	if((r=xhci_ring_alloc(xhci,&xhci->command_ring,true))!=0)goto fail;
	if((r=xhci_ring_alloc(xhci,&xhci->event_ring,false))!=0)goto fail;
	xhci->pending_event_capacity=xhci->event_ring.count;
	xhci->pending_events=zalloc(sizeof(*xhci->pending_events)*xhci->pending_event_capacity);
	if(!xhci->pending_events){
		r=ENOMEM;
		goto fail;
	}
	xhci->erst=dma_alloc_coherent(xhci->dev,sizeof(*xhci->erst),&xhci->erst_dma);
	if(!xhci->erst){
		r=ENOMEM;
		goto fail;
	}
	memzero(xhci->erst,sizeof(*xhci->erst));
	if(!dma_fits(xhci,xhci->erst_dma,sizeof(*xhci->erst))){
		r=EOVERFLOW;
		goto fail;
	}
	xhci->erst->address=xhci->event_ring.dma;
	xhci->erst->size=xhci->event_ring.count;
	if((r=alloc_scratchpads(xhci))!=0)goto fail;
	dma_sync_single_for_device(xhci->dev,xhci->erst_dma,sizeof(*xhci->erst),DMA_TO_DEVICE);
	dma_sync_single_for_device(xhci->dev,xhci->dcbaa_dma,dcbaa_size,DMA_TO_DEVICE);
	return 0;
fail:
	xhci_free_controller_memory(xhci);
	return r;
}

void xhci_free_controller_memory(xhci_controller*xhci){
	size_t dcbaa_size;
	if(!xhci)return;
	if(xhci->scratchpads)for(unsigned i=0;i<xhci->scratchpad_count;i++)if(xhci->scratchpads[i])
		dma_free_coherent(xhci->dev,xhci->page_size,xhci->scratchpads[i],xhci->scratchpad_array[i]);
	free(xhci->scratchpads);
	xhci->scratchpads=NULL;
	if(xhci->scratchpad_array)
		dma_free_coherent(
			xhci->dev,sizeof(uint64_t)*xhci->scratchpad_count,xhci->scratchpad_array,xhci->scratchpad_array_dma
		);
	xhci->scratchpad_array=NULL;
	xhci->scratchpad_array_dma=0;
	if(xhci->erst)dma_free_coherent(xhci->dev,sizeof(*xhci->erst),xhci->erst,xhci->erst_dma);
	xhci->erst=NULL;
	xhci->erst_dma=0;
	free(xhci->pending_events);
	xhci->pending_events=NULL;
	xhci->pending_event_count=0;
	xhci->pending_event_capacity=0;
	xhci_ring_free(xhci,&xhci->event_ring);
	xhci_ring_free(xhci,&xhci->command_ring);
	if(xhci->dcbaa){
		dcbaa_size=sizeof(uint64_t)*(xhci->max_slots+1U);
		dma_free_coherent(xhci->dev,dcbaa_size,xhci->dcbaa,xhci->dcbaa_dma);
	}
	xhci->dcbaa=NULL;
	xhci->dcbaa_dma=0;
}

static uint8_t endpoint_dci(uint8_t address){
	uint8_t number=address&USB_ENDPOINT_NUMBER_MASK;
	return number?(uint8_t)(number*2U+!!(address&USB_DIR_IN)):1;
}

static uint16_t ep0_packet(const usb_device*udev){
	uint8_t value=udev->descriptor.bMaxPacketSize0;
	if(udev->speed==USB_SPEED_SUPER||udev->speed==USB_SPEED_SUPER_PLUS)
		return 512;
	if(value==8||value==16||value==32||value==64)return value;
	return udev->speed==USB_SPEED_HIGH?64:8;
}

static uint32_t*input_context(xhci_controller*xhci,xhci_device*xdev,unsigned dci){
	return (uint32_t*)((uint8_t*)xdev->input_context+(dci+1U)*xhci->context_size);
}

static uint32_t*device_context(xhci_controller*xhci,xhci_device*xdev,unsigned dci){
	return (uint32_t*)((uint8_t*)xdev->device_context+dci*xhci->context_size);
}

static void fill_slot_context(
	xhci_controller*xhci,xhci_device*xdev,uint32_t*slot,
	unsigned entries
){
	usb_device*udev=xdev->udev;
	usb_device*top=udev;
	usb_device*child;
	usb_device*parent;
	uint32_t route=0;
	unsigned shift=0;
	while(top->parent&&shift<20){
		route|=MIN(top->port,15U)<<shift;
		shift+=4;
		top=top->parent;
	}
	slot[0]=route|((uint32_t)xdev->speed_id<<20)|
		(MIN(entries,31U)<<27);
	slot[1]=(MIN(top->port,255U)<<16);
	if(udev->parent&&(udev->speed==USB_SPEED_LOW||udev->speed==USB_SPEED_FULL)){
		child=udev;
		while((parent=child->parent)){
			if(parent->speed==USB_SPEED_HIGH){
				xhci_device*tt=parent->hcd_data;
				if(tt)slot[2]=tt->slot_id|(MIN(child->port,255U)<<8);
				break;
			}
			child=parent;
		}
	}
	(void)xhci;
}

int xhci_configure_hub(
	xhci_controller*xhci,xhci_device*xdev,
	unsigned ports,unsigned tt_think_time,bool multi_tt
){
	uint32_t*control;
	uint32_t*slot;
	uint32_t*out;
	unsigned command_type;
	int r;
	if(unlikely(!xhci||!xdev||!ports||ports>255U||tt_think_time>3))RET(EINVAL);
	memzero(xdev->input_context,PAGE_SIZE);
	control=xdev->input_context;
	control[1]=BIT(0);
	slot=input_context(xhci,xdev,0);
	out=device_context(xhci,xdev,0);
	dma_sync_single_for_cpu(xhci->dev,xdev->device_dma,PAGE_SIZE,DMA_FROM_DEVICE);
	memcpy(slot,out,xhci->context_size);
	slot[0]|=BIT(26);
	if(multi_tt)slot[0]|=BIT(25);else slot[0]&=~BIT(25);
	slot[1]=(slot[1]&~(0xffU<<24))|(ports<<24);
	slot[2]=(slot[2]&~(3U<<16))|(tt_think_time<<16);
	slot[3] = 0;
	dma_sync_single_for_device(xhci->dev,xdev->input_dma,PAGE_SIZE,DMA_TO_DEVICE);
	command_type=xhci->version>0x95?XHCI_TRB_CONFIGURE_ENDPOINT:XHCI_TRB_EVALUATE_CONTEXT;
	r=xhci_command(xhci,xdev->input_dma,0,XHCI_TRB_TYPE(command_type)|((uint32_t)xdev->slot_id<<24),NULL);
	return r;
}

static void fill_endpoint_context(
	uint32_t*ctx,xhci_endpoint*ep,dma_addr_t dequeue,
	unsigned interval
){
	unsigned average=ep->max_esit_payload?:ep->max_packet?:8;
	unsigned error_count=ep->type==1||ep->type==5?0:3U;
	ctx[0]=((uint32_t)MIN(ep->mult,3U)<<8)|(MIN(interval,255U)<<16);
	ctx[1]=(error_count<<1)|((uint32_t)ep->type<<3)|
		((uint32_t)ep->max_burst<<8)|((uint32_t)ep->max_packet<<16);
	ctx[2]=(uint32_t)dequeue;
	ctx[3]=(uint32_t)(dequeue>>32);
	ctx[4]=MIN(average,0xffffU)|((uint32_t)ep->max_esit_payload<<16);
}

static void build_address_context(xhci_controller*xhci,xhci_device*xdev){
	uint32_t*control=xdev->input_context;
	uint32_t*slot=input_context(xhci,xdev,0);
	uint32_t*ep0=input_context(xhci,xdev,1);
	xhci_endpoint*ep=&xdev->endpoints[1];
	memzero(xdev->input_context,PAGE_SIZE);
	control[1]=BIT(0)|BIT(1);
	fill_slot_context(xhci,xdev,slot,1);
	ep->dci=1;
	ep->type=4;
	ep->max_packet=ep0_packet(xdev->udev);
	/* The BSR probe already consumed descriptor TDs. Starting again at the
	 * ring base would replay DMA into their released bounce buffers. As in
	 * Linux xhci_copy_ep0_dequeue_into_input_ctx(), resume at the producer
	 * position after all serialized control requests have completed. */
	dma_addr_t dequeue=ep->ring.dma+(dma_addr_t)ep->ring.enqueue*sizeof(xhci_trb);
	fill_endpoint_context(ep0,ep,dequeue|ep->ring.cycle,0);
}

int xhci_alloc_device(xhci_controller*xhci,usb_device*udev){
	xhci_device*xdev;
	xhci_trb completion;
	uint8_t slot;
	uint8_t speed_id;
	int r;
	const char *stage = "context-memory";
	if(unlikely(!xhci||!udev||udev->hcd_data))RET(EINVAL);
	speed_id = xhci_device_speed_id(xhci, udev);
	if (!speed_id) {
		xhci_trace_device_failure(xhci, udev, NULL, "speed-id", EPROTO,
					  0, 0, false);
		RET(EPROTO);
	}
	r=xhci_command(xhci,0,0,XHCI_TRB_TYPE(XHCI_TRB_ENABLE_SLOT),&completion);
	if (r) {
		xhci_trace_device_failure(xhci, udev, NULL, "enable-slot", r,
					  speed_id, 0, false);
		return r;
	}
	slot=XHCI_TRB_SLOT(completion.control);
	if (!slot) {
		xhci_trace_device_failure(xhci, udev, NULL, "slot-zero", EPROTO,
					  speed_id, slot, false);
		RET(EPROTO);
	}
	if(slot>xhci->max_slots){
		xhci_trace_device_failure(xhci, udev, NULL, "slot-range", EPROTO,
					  speed_id, slot, false);
		(void)xhci_command(xhci,0,0,XHCI_TRB_TYPE(XHCI_TRB_DISABLE_SLOT)|((uint32_t)slot<<24),NULL);
		RET(EPROTO);
	}
	xdev=zalloc(sizeof(*xdev));
	if(unlikely(!xdev)){
		xhci_trace_device_failure(xhci, udev, NULL, "device-memory", ENOMEM,
					  speed_id, slot, false);
		r=ENOMEM;
		goto disable;
	}
	xdev->udev=udev;
	xdev->slot_id=slot;
	xdev->speed_id=speed_id;
	for(unsigned i=1;i<XHCI_MAX_ENDPOINT_CONTEXTS;i++)
		mutex_init(&xdev->endpoints[i].transfer_lock,xhci->hcd.bus.name);
	xdev->input_context=dma_alloc_coherent(xhci->dev,PAGE_SIZE,&xdev->input_dma);
	xdev->device_context=dma_alloc_coherent(xhci->dev,PAGE_SIZE,&xdev->device_dma);
	if(!xdev->input_context||!xdev->device_context){
		stage = xdev->input_context ? "device-memory" : "input-memory";
		r=ENOMEM;
		goto fail;
	}
	memzero(xdev->input_context,PAGE_SIZE);
	memzero(xdev->device_context,PAGE_SIZE);
	if(!dma_fits(xhci,xdev->input_dma,PAGE_SIZE)||!dma_fits(xhci,xdev->device_dma,PAGE_SIZE)){
		stage = dma_fits(xhci, xdev->input_dma, PAGE_SIZE) ?
			"device-dma-range" : "input-dma-range";
		r=EOVERFLOW;
		goto fail;
	}
	stage = "ep0-ring";
	if((r=xhci_ring_alloc(xhci,&xdev->endpoints[1].ring,true))!=0)goto fail;
	xhci->dcbaa[slot]=xdev->device_dma;
	dma_sync_single_for_device(xhci->dev,xhci->dcbaa_dma,sizeof(uint64_t)*(xhci->max_slots+1U),DMA_TO_DEVICE);
	udev->hcd_data=xdev;
	return 0;
fail:
	xhci_trace_device_failure(xhci, udev, xdev, stage, r, speed_id, slot, false);
	if(xdev){
		xhci_ring_free(xhci,&xdev->endpoints[1].ring);
		if(xdev->device_context)dma_free_coherent(xhci->dev,PAGE_SIZE,xdev->device_context,xdev->device_dma);
		if(xdev->input_context)dma_free_coherent(xhci->dev,PAGE_SIZE,xdev->input_context,xdev->input_dma);
		free(xdev);
	}
disable:
	(void)xhci_command(xhci,0,0,XHCI_TRB_TYPE(XHCI_TRB_DISABLE_SLOT)|((uint32_t)slot<<24),NULL);
	return r;
}

static void xhci_free_device_memory(xhci_controller*xhci,xhci_device*xdev){
	if(!xhci||!xdev)return;
	if(xhci->dcbaa&&xdev->slot_id<=xhci->max_slots){
		xhci->dcbaa[xdev->slot_id]=0;
		dma_sync_single_for_device(xhci->dev,xhci->dcbaa_dma,sizeof(uint64_t)*(xhci->max_slots+1U),DMA_TO_DEVICE);
	}
	for(unsigned i=1;i<XHCI_MAX_ENDPOINT_CONTEXTS;i++)
		xhci_clear_endpoint_state(xhci,&xdev->endpoints[i]);
	if(xdev->quarantine_cpu)
		dma_free_coherent(xhci->dev,xdev->quarantine_length,xdev->quarantine_cpu,xdev->quarantine_dma);
	if(xdev->device_context)dma_free_coherent(xhci->dev,PAGE_SIZE,xdev->device_context,xdev->device_dma);
	if(xdev->input_context)dma_free_coherent(xhci->dev,PAGE_SIZE,xdev->input_context,xdev->input_dma);
	free(xdev);
}

void xhci_free_usb_device(xhci_controller*xhci,usb_device*udev){
	xhci_device*xdev;
	bool safe;
	int r=0;
	if(!xhci||!udev||!(xdev=udev->hcd_data))return;
	udev->hcd_data=NULL;
	safe=xhci->dma_quiesced;
	if(!safe&&xhci->running){
		r=xhci_command(
			xhci,0,0,XHCI_TRB_TYPE(XHCI_TRB_DISABLE_SLOT)|((uint32_t)xdev->slot_id<<24),NULL
		);
		safe=r==0;
	}
	if(!safe){
		xdev->quarantined=true;
		xdev->quarantine_next=xhci->quarantined_devices;
		xhci->quarantined_devices=xdev;
		return;
	}
	if(!xhci->dma_quiesced&&xhci_discard_slot_events(xhci,xdev->slot_id)!=0)xhci->running=false;
	xhci_free_device_memory(xhci,xdev);
}

void xhci_free_quarantined_devices(xhci_controller*xhci){
	xhci_device*xdev;
	if(!xhci)return;
	while((xdev=xhci->quarantined_devices)){
		xhci->quarantined_devices=xdev->quarantine_next;
		xdev->quarantine_next=NULL;
		xdev->quarantined=false;
		xhci_free_device_memory(xhci,xdev);
	}
}

int xhci_address_device(xhci_controller*xhci,xhci_device*xdev,bool bsr){
	int r;
	if(unlikely(!xhci||!xdev))RET(EINVAL);
	build_address_context(xhci,xdev);
	dma_sync_single_for_device(xhci->dev,xdev->input_dma,PAGE_SIZE,DMA_TO_DEVICE);
	r=xhci_command(
		xhci,xdev->input_dma,0,
		XHCI_TRB_TYPE(XHCI_TRB_ADDRESS_DEVICE)|(bsr?BIT(9):0)|((uint32_t)xdev->slot_id<<24),NULL
	);
	if (r)
		xhci_trace_device_failure(xhci, xdev->udev, xdev,
					  bsr ? "address-bsr" : "address", r,
					  xdev->speed_id, xdev->slot_id, true);
	if(!r)xdev->endpoints[1].configured=true;
	return r;
}

static unsigned endpoint_interval(
	const xhci_controller*xhci,
	const usb_device*udev,const usb_endpoint*endpoint
){
	unsigned value=endpoint->desc.bInterval;
	unsigned interval;
	uint8_t type=usb_endpoint_type(endpoint);
	if(type!=USB_ENDPOINT_XFER_INT&&type!=USB_ENDPOINT_XFER_ISOC)return 0;
	if(!value)value=1;
	if(udev->speed>=USB_SPEED_HIGH||(udev->speed==USB_SPEED_FULL&&type==USB_ENDPOINT_XFER_ISOC)){
		unsigned exponent=MIN(value-1U,15U);
		interval=udev->speed==USB_SPEED_FULL?exponent+3U:exponent;
	}else{
		value=MIN(value*8U,1024U);
		interval=value>1?(unsigned)(31-__builtin_clz(value)):0;
	}
	if(xhci->max_endpoint_interval==6U&&udev->speed<USB_SPEED_HIGH)
		return interval;
	return MIN(interval,(unsigned)xhci->max_endpoint_interval);
}

static uint8_t endpoint_type(const usb_endpoint*endpoint){
	uint8_t type=usb_endpoint_type(endpoint);
	if(type==USB_ENDPOINT_XFER_CONTROL)return 4;
	if(type==USB_ENDPOINT_XFER_ISOC)return usb_endpoint_dir_in(endpoint)?5:1;
	if(type==USB_ENDPOINT_XFER_BULK)return usb_endpoint_dir_in(endpoint)?6:2;
	if(type==USB_ENDPOINT_XFER_INT)return usb_endpoint_dir_in(endpoint)?7:3;
	return 0;
}

int xhci_configure_endpoint(
	xhci_controller*xhci,xhci_device*xdev,
	usb_endpoint*endpoint
){
	xhci_endpoint*ep;
	uint32_t*control;
	uint32_t*slot;
	uint32_t*ctx;
	uint32_t*out_slot;
	unsigned entries;
	uint8_t dci;
	uint8_t type;
	int r;
	if(unlikely(!xhci||!xdev||!endpoint))RET(EINVAL);
	dci=endpoint_dci(endpoint->desc.bEndpointAddress);
	type=endpoint_type(endpoint);
	if(dci<=1||dci>=XHCI_MAX_ENDPOINT_CONTEXTS||!type)RET(EINVAL);
	ep=&xdev->endpoints[dci];
	if(ep->configured&&ep->address==endpoint->desc.bEndpointAddress)return 0;
	if(ep->configured)RET(EPROTO);
	if(!ep->ring.trbs&&(r=xhci_ring_alloc(xhci,&ep->ring,true))!=0)return r;
	ep->dci=dci;
	ep->address=endpoint->desc.bEndpointAddress;
	ep->host_endpoint=endpoint;
	ep->type=type;
	ep->max_packet=endpoint->max_packet_size;
	ep->max_burst=0;
	ep->mult=0;
	ep->max_esit_payload=0;
	if(
		xdev->udev->speed==USB_SPEED_HIGH&&
		(usb_endpoint_type(endpoint)==USB_ENDPOINT_XFER_INT||usb_endpoint_type(endpoint)==USB_ENDPOINT_XFER_ISOC)
	){
		ep->max_burst=(usb_get_le16(&endpoint->desc.wMaxPacketSize)>>11)&3U;
		ep->max_esit_payload=(uint16_t)(ep->max_packet*(ep->max_burst+1U));
	}else if(
		xdev->udev->speed<USB_SPEED_HIGH&&
		(usb_endpoint_type(endpoint)==USB_ENDPOINT_XFER_INT||usb_endpoint_type(endpoint)==USB_ENDPOINT_XFER_ISOC)
	)
		ep->max_esit_payload=ep->max_packet;
	else if(xdev->udev->speed>=USB_SPEED_SUPER&&endpoint->has_ss_companion){
		ep->max_burst=endpoint->ss_comp.bMaxBurst;
		if(usb_endpoint_type(endpoint)==USB_ENDPOINT_XFER_ISOC)
			ep->mult=endpoint->ss_comp.bmAttributes&3U;
		ep->max_esit_payload=usb_get_le16(&endpoint->ss_comp.wBytesPerInterval);
	}
	memzero(xdev->input_context,PAGE_SIZE);
	control=xdev->input_context;
	control[1]=BIT(0)|BIT(dci);
	slot=input_context(xhci,xdev,0);
	out_slot=device_context(xhci,xdev,0);
	dma_sync_single_for_cpu(xhci->dev,xdev->device_dma,PAGE_SIZE,DMA_FROM_DEVICE);
	memcpy(slot,out_slot,xhci->context_size);
	entries=MAX((slot[0]>>27)&0x1fU,(unsigned)dci);
	slot[0]=(slot[0]&~(0x1fU<<27))|(entries<<27);
	ctx=input_context(xhci,xdev,dci);
	ep->interval=(uint8_t)endpoint_interval(xhci,xdev->udev,endpoint);
	fill_endpoint_context(ctx,ep,ep->ring.dma|ep->ring.cycle,ep->interval);
	dma_sync_single_for_device(xhci->dev,xdev->input_dma,PAGE_SIZE,DMA_TO_DEVICE);
	r=xhci_command(
		xhci,xdev->input_dma,0,XHCI_TRB_TYPE(XHCI_TRB_CONFIGURE_ENDPOINT)|((uint32_t)xdev->slot_id<<24),NULL
	);
	if(!r)ep->configured=true;
	return r;
}

int xhci_update_ep0(xhci_controller*xhci,xhci_device*xdev){
	xhci_endpoint*ep;
	uint32_t*control;
	uint32_t*ctx;
	uint32_t*out;
	uint16_t packet;
	int r;
	if(unlikely(!xhci||!xdev))RET(EINVAL);
	ep=&xdev->endpoints[1];
	packet=ep0_packet(xdev->udev);
	if(packet==ep->max_packet)return 0;
	memzero(xdev->input_context,PAGE_SIZE);
	control=xdev->input_context;
	control[1]=BIT(1);
	ctx=input_context(xhci,xdev,1);
	out=device_context(xhci,xdev,1);
	dma_sync_single_for_cpu(xhci->dev,xdev->device_dma,PAGE_SIZE,DMA_FROM_DEVICE);
	memcpy(ctx,out,xhci->context_size);
	ctx[1]=(ctx[1]&0xffffU)|((uint32_t)packet<<16);
	dma_sync_single_for_device(xhci->dev,xdev->input_dma,PAGE_SIZE,DMA_TO_DEVICE);
	r=xhci_command(
		xhci,xdev->input_dma,0,XHCI_TRB_TYPE(XHCI_TRB_EVALUATE_CONTEXT)|((uint32_t)xdev->slot_id<<24),NULL
	);
	if(!r)ep->max_packet=packet;
	return r;
}

int xhci_drop_endpoints(xhci_controller*xhci,xhci_device*xdev){
	uint32_t drop=0;
	uint32_t*control;
	uint32_t*slot;
	uint32_t*out;
	unsigned highest=1;
	int r;
	if(unlikely(!xhci||!xdev))RET(EINVAL);
	for(unsigned i=2;i<XHCI_MAX_ENDPOINT_CONTEXTS;i++)
		if(xdev->endpoints[i].configured)drop|=BIT(i);
	if(!drop)return 0;
	memzero(xdev->input_context,PAGE_SIZE);
	control=xdev->input_context;
	control[0]=drop;
	control[1]=BIT(0);
	slot=input_context(xhci,xdev,0);
	out=device_context(xhci,xdev,0);
	dma_sync_single_for_cpu(xhci->dev,xdev->device_dma,PAGE_SIZE,DMA_FROM_DEVICE);
	memcpy(slot,out,xhci->context_size);
	slot[0]=(slot[0]&~(0x1fU<<27))|(highest<<27);
	dma_sync_single_for_device(xhci->dev,xdev->input_dma,PAGE_SIZE,DMA_TO_DEVICE);
	r=xhci_command(
		xhci,xdev->input_dma,0,XHCI_TRB_TYPE(XHCI_TRB_CONFIGURE_ENDPOINT)|((uint32_t)xdev->slot_id<<24),NULL
	);
	if(!r)for(unsigned i=2;i<XHCI_MAX_ENDPOINT_CONTEXTS;i++){
		xhci_endpoint*ep=&xdev->endpoints[i];
		if(!ep->configured)continue;
		xhci_clear_endpoint_state(xhci,ep);
	}
	return r;
}
