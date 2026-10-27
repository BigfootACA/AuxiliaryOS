/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * xHCI bulk-stream allocation and endpoint-context transitions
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
#include<kernel/soc/dma.h>
#include<kernel/usb/usb.h>
#include"xhci.h"

static uint8_t stream_endpoint_dci(const usb_endpoint*endpoint){
	uint8_t address=endpoint?endpoint->desc.bEndpointAddress:0;
	uint8_t number=address&USB_ENDPOINT_NUMBER_MASK;
	return number?(uint8_t)(number*2U+!!(address&USB_DIR_IN)):0;
}

static uint32_t*stream_input_context(xhci_controller*xhci,xhci_device*xdev,unsigned dci){
	return (uint32_t*)((uint8_t*)xdev->input_context+(dci+1U)*xhci->context_size);
}

static uint32_t*stream_device_context(xhci_controller*xhci,xhci_device*xdev,unsigned dci){
	return (uint32_t*)((uint8_t*)xdev->device_context+dci*xhci->context_size);
}

static unsigned stream_context_count(unsigned streams){
	unsigned contexts=1;
	while(contexts<streams&&contexts<=UINT_MAX/2U)contexts*=2U;
	return contexts>=streams?contexts:0;
}

static bool stream_dma_fits(xhci_controller*xhci,dma_addr_t dma,size_t size){
	if(!xhci->force_32bit_dma&&(xhci->hcc_params&BIT(0)))return true;
	return dma<=UINT32_MAX&&size&&size-1U<=UINT32_MAX-dma;
}

void xhci_free_stream_info(xhci_controller*xhci,xhci_stream_info*info){
	if(!xhci||!info)return;
	if(info->rings)for(unsigned i=1;i<info->stream_count;i++)xhci_ring_free(xhci,&info->rings[i]);
	free(info->rings);
	if(info->contexts_allocation)
		dma_free_coherent(
			xhci->dev,info->contexts_allocation_size,info->contexts_allocation,info->contexts_allocation_dma
		);
	free(info);
}

static xhci_stream_info*xhci_alloc_stream_info(xhci_controller*xhci,unsigned context_count,unsigned stream_count){
	xhci_stream_info*info;
	size_t allocation_size;
	size_t context_size;
	size_t offset;
	int r;
	if(unlikely(!xhci||context_count<2U||stream_count<2U||stream_count>context_count))return PSETERR(EINVAL);
	if((size_t)context_count>SIZE_MAX/sizeof(*info->contexts))return PSETERR(EOVERFLOW);
	if(unlikely(!(info=zalloc(sizeof(*info)))))return PSETERR(ENOMEM);
	info->context_count=context_count,info->stream_count=stream_count;
	info->rings=zalloc((size_t)stream_count*sizeof(*info->rings));
	if(!info->rings){
		r=ENOMEM;
		goto fail;
	}
	context_size=(size_t)context_count*sizeof(*info->contexts);
	if(context_size>PAGE_SIZE&&context_size>SIZE_MAX/2U){
		r=EOVERFLOW;
		goto fail;
	}
	allocation_size=context_size>PAGE_SIZE?context_size*2U:context_size;
	info->contexts_allocation=dma_alloc_coherent(xhci->dev,allocation_size,&info->contexts_allocation_dma);
	if(!info->contexts_allocation){
		r=ENOMEM;
		goto fail;
	}
	info->contexts_allocation_size=allocation_size;
	offset=(size_t)(-(uint64_t)info->contexts_allocation_dma)&(context_size-1U);
	if(offset>allocation_size-context_size){
		r=EOVERFLOW;
		goto fail;
	}
	info->contexts=(xhci_stream_context*)((uint8_t*)info->contexts_allocation+offset);
	info->contexts_dma=info->contexts_allocation_dma+offset;
	if(!stream_dma_fits(xhci,info->contexts_dma,context_size)){
		r=EOVERFLOW;
		goto fail;
	}
	memzero(info->contexts,context_size);
	for(unsigned i=1;i<stream_count;i++){
		if((r=xhci_ring_alloc(xhci,&info->rings[i],true))!=0)goto fail;
		info->contexts[i].stream_ring=info->rings[i].dma|XHCI_STREAM_CONTEXT_PRIMARY|info->rings[i].cycle;
	}
	dma_sync_single_for_device(xhci->dev,info->contexts_dma,context_size,DMA_TO_DEVICE);
	return info;
	fail:
	xhci_free_stream_info(xhci,info);
	return PSETERR(r);
}

static int xhci_lock_stream_endpoints(xhci_device*xdev,usb_endpoint**endpoints,unsigned endpoint_count,unsigned*locked_mask){
	unsigned requested=0;
	int r;
	*locked_mask=0;
	for(unsigned i=0;i<endpoint_count;i++){
		uint8_t dci=stream_endpoint_dci(endpoints[i]);
		if(dci<=1U||dci>=XHCI_MAX_ENDPOINT_CONTEXTS||requested&BIT(dci))RET(EINVAL);
		requested|=BIT(dci);
	}
	for(unsigned dci=2;dci<XHCI_MAX_ENDPOINT_CONTEXTS;dci++)if(requested&BIT(dci)){
		if((r=mutex_lock_uninterruptible(&xdev->endpoints[dci].transfer_lock))!=0)return r;
		*locked_mask|=BIT(dci);
	}
	return 0;
}

static void xhci_unlock_stream_endpoints(xhci_device*xdev,unsigned locked_mask){
	for(unsigned dci=XHCI_MAX_ENDPOINT_CONTEXTS;dci>2U;dci--)
		if(locked_mask&BIT(dci-1U))mutex_unlock(&xdev->endpoints[dci-1U].transfer_lock);
}

static int xhci_configure_stream_contexts(
	xhci_controller*xhci,xhci_device*xdev,usb_endpoint**endpoints,
	xhci_stream_info**infos,unsigned endpoint_count,bool enable
){
	uint32_t*control=xdev->input_context;
	uint32_t*slot;
	uint32_t*out_slot;
	int r;
	memzero(xdev->input_context,PAGE_SIZE);
	control[1]=BIT(0);
	dma_sync_single_for_cpu(xhci->dev,xdev->device_dma,PAGE_SIZE,DMA_FROM_DEVICE);
	slot=stream_input_context(xhci,xdev,0);
	out_slot=stream_device_context(xhci,xdev,0);
	memcpy(slot,out_slot,xhci->context_size);
	for(unsigned i=0;i<endpoint_count;i++){
		uint8_t dci=stream_endpoint_dci(endpoints[i]);
		xhci_endpoint*ep=&xdev->endpoints[dci];
		uint32_t*ctx=stream_input_context(xhci,xdev,dci);
		uint32_t*out=stream_device_context(xhci,xdev,dci);
		control[0]|=BIT(dci);
		control[1]|=BIT(dci);
		memcpy(ctx,out,xhci->context_size);
		ctx[0]&=~(XHCI_EP_MAX_STREAMS_MASK|XHCI_EP_LINEAR_STREAM_ARRAY);
		if(enable){
			unsigned max_primary=(unsigned)__builtin_ctz(infos[i]->context_count)-1U;
			ctx[0]|=XHCI_EP_MAX_STREAMS(max_primary)|XHCI_EP_LINEAR_STREAM_ARRAY;
			ctx[2]=(uint32_t)infos[i]->contexts_dma;
			ctx[3]=(uint32_t)(infos[i]->contexts_dma>>32);
		}else{
			ctx[2]=(uint32_t)ep->ring.dma|ep->ring.cycle;
			ctx[3]=(uint32_t)(ep->ring.dma>>32);
		}
	}
	dma_sync_single_for_device(xhci->dev,xdev->input_dma,PAGE_SIZE,DMA_TO_DEVICE);
	r=xhci_command(
		xhci,xdev->input_dma,0,XHCI_TRB_TYPE(XHCI_TRB_CONFIGURE_ENDPOINT)|((uint32_t)xdev->slot_id<<24),NULL
	);
	return r;
}

int xhci_alloc_streams(usb_hcd*hcd,usb_device*udev,usb_endpoint**endpoints,unsigned endpoint_count,unsigned requested){
	xhci_controller*xhci=hcd?hcd->data:NULL;
	xhci_device*xdev=udev?udev->hcd_data:NULL;
	xhci_stream_info*infos[USB_MAX_ENDPOINTS]={0};
	unsigned host_contexts;
	unsigned stream_count;
	unsigned context_count;
	unsigned locked=0;
	int r;
	if(unlikely(!xhci||!xdev||!endpoints||!endpoint_count||endpoint_count>USB_MAX_ENDPOINTS||!requested||requested>USB_MAX_STREAMS))ERET(EINVAL);
	host_contexts=XHCI_MAX_PRIMARY_STREAMS(xhci->hcc_params);
	if(host_contexts<4U)ERET(ENOTSUP);
	stream_count=requested+1U;
	for(unsigned i=0;i<endpoint_count;i++){
		unsigned maximum=usb_ss_max_streams(&endpoints[i]->ss_comp);
		if(!maximum)ERET(EINVAL);
		stream_count=MIN(stream_count,maximum+1U);
	}
	context_count=stream_context_count(stream_count);
	if(!context_count)ERET(EOVERFLOW);
	if(context_count>host_contexts)context_count=host_contexts,stream_count=host_contexts;
	if(stream_count<2U)ERET(ENOTSUP);
	if((r=xhci_lock_stream_endpoints(xdev,endpoints,endpoint_count,&locked))!=0)goto done;
	for(unsigned i=0;i<endpoint_count;i++){
		uint8_t dci=stream_endpoint_dci(endpoints[i]);
		xhci_endpoint*ep=&xdev->endpoints[dci];
		if(ep->stream_info||endpoints[i]->streams){
			r=EBUSY;
			goto done;
		}
		if((r=xhci_configure_endpoint(xhci,xdev,endpoints[i]))!=0)goto done;
		if((infos[i]=xhci_alloc_stream_info(xhci,context_count,stream_count))==NULL){
			r=errno?:ENOMEM;
			goto done;
		}
	}
	if((r=xhci_configure_stream_contexts(xhci,xdev,endpoints,infos,endpoint_count,true))!=0){
		/* A command timeout leaves the hardware context transition unknown. Keep
		 * every possible DMA target attached until controller teardown quiesces DMA. */
		if(!xhci->running)for(unsigned i=0;i<endpoint_count;i++){
			uint8_t dci=stream_endpoint_dci(endpoints[i]);
			xdev->endpoints[dci].stream_info=infos[i];
			infos[i]=NULL;
		}
		goto done;
	}
	for(unsigned i=0;i<endpoint_count;i++){
		uint8_t dci=stream_endpoint_dci(endpoints[i]);
		xdev->endpoints[dci].stream_info=infos[i];
		infos[i]=NULL;
	}
	r=0;
	done:
	for(unsigned i=0;i<endpoint_count&&i<USB_MAX_ENDPOINTS;i++)xhci_free_stream_info(xhci,infos[i]);
	if(locked)xhci_unlock_stream_endpoints(xdev,locked);
	return r?(r<0?r:-r):(int)stream_count-1;
}

int xhci_free_streams(usb_hcd*hcd,usb_device*udev,usb_endpoint**endpoints,unsigned endpoint_count){
	xhci_controller*xhci=hcd?hcd->data:NULL;
	xhci_device*xdev=udev?udev->hcd_data:NULL;
	xhci_stream_info*infos[USB_MAX_ENDPOINTS]={0};
	unsigned locked=0;
	int r;
	if(unlikely(!xhci||!xdev||!endpoints||!endpoint_count||endpoint_count>USB_MAX_ENDPOINTS))RET(EINVAL);
	if((r=xhci_lock_stream_endpoints(xdev,endpoints,endpoint_count,&locked))!=0)goto done;
	for(unsigned i=0;i<endpoint_count;i++){
		uint8_t dci=stream_endpoint_dci(endpoints[i]);
		xhci_endpoint*ep=&xdev->endpoints[dci];
		if(!ep->configured||ep->host_endpoint!=endpoints[i]||!ep->stream_info){
			r=EINVAL;
			goto done;
		}
		infos[i]=ep->stream_info;
	}
	if((r=xhci_configure_stream_contexts(xhci,xdev,endpoints,infos,endpoint_count,false))!=0)goto done;
	for(unsigned i=0;i<endpoint_count;i++){
		uint8_t dci=stream_endpoint_dci(endpoints[i]);
		xdev->endpoints[dci].stream_info=NULL;
		xhci_free_stream_info(xhci,infos[i]);
		infos[i]=NULL;
	}
	done:
	if(locked)xhci_unlock_stream_endpoints(xdev,locked);
	return r;
}
