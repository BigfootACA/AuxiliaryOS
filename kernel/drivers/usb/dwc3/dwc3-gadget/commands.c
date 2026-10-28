#define TAG "dwc3-gadget"
#include"gadget-controller.h"

bool dwc3_offset_valid(const dwc3_gadget*g,unsigned offset){
	return g&&g->base&&offset<=g->length&&g->length-offset>=sizeof(uint32_t);
}

uint32_t dwc3_readl(const dwc3_gadget*g,unsigned offset){
	return mmio_read32(g->base+offset);
}

void dwc3_writel(dwc3_gadget*g,unsigned offset,uint32_t value){
	if(g->write_reg){g->write_reg(g,offset,value);return;}
	mmio_write32(g->base+offset,value);
}

bool dwc3_valid_id(uint32_t id){
	unsigned ip=(id&DWC3_GSNPSID_MASK)>>16;
	return ip==0x5533U||ip==0x3331U||ip==0x3332U||ip==0x3430U;
}

bool dwc3_classic(const dwc3_gadget*g){
	return ((g->snpsid&DWC3_GSNPSID_MASK)>>16)==0x5533U;
}

bool dwc3_revision_at_least(const dwc3_gadget*g,uint32_t revision){
	return !dwc3_classic(g)||g->revision>=revision;
}

bool dwc3_gadget_of_bool(device*dev,const char*name){
	fdt tree;
	int length;
	if(!dev||!(tree=of_node_get_fdt(&dev->of)))return false;
	return fdt_getprop(tree,dev->of.node,name,&length)!=NULL;
}

bool dwc3_dma_fits(const dwc3_gadget*g,dma_addr_t dma,size_t size){
	uint64_t end,limit;
	if(!size||dma==UINT64_MAX||dma>UINT64_MAX-(uint64_t)(size-1U))return false;
	end=dma+(uint64_t)(size-1U);
	if(!g->address_width||g->address_width>=64U)return true;
	limit=UINT64_C(1)<<g->address_width;
	return end<limit;
}

uint32_t dwc3_dma_low(dma_addr_t dma){
	return (uint32_t)dma;
}
uint32_t dwc3_dma_high(dma_addr_t dma){
	return (uint32_t)(dma>>32);
}

dwc3_ep*dwc3_ep_from_usb(usb_ep*ep){
	return (dwc3_ep*)ep;
}
dwc3_request*dwc3_request_from_usb(usb_request*request){
	return (dwc3_request*)request;
}
dwc3_gadget*dwc3_from_usb_gadget(usb_gadget*gadget){
	if(gadget)return (dwc3_gadget*)gadget->controller_data;
	return NULL;
}

void dwc3_pending_append(dwc3_ep*ep,dwc3_request*request){
	request->next=NULL;
	if(ep->pending_tail)ep->pending_tail->next=request;
	else ep->pending_head=request;
	ep->pending_tail=request;
}

void dwc3_pending_remove(dwc3_ep*ep,dwc3_request*request){
	dwc3_request*at,*previous=NULL;
	for(at=ep->pending_head;at;at=at->next){
		if(at==request){
			if(previous)previous->next=at->next;
			else ep->pending_head=at->next;
			if(ep->pending_tail==at)ep->pending_tail=previous;
			at->next=NULL;
			return;
		}
		previous=at;
	}
}

void dwc3_complete_append(dwc3_request**head,dwc3_request**tail,dwc3_request*request,int status,size_t actual){
	request->completion_status=status;
	request->request.actual=MIN(actual,request->request.length);
	request->complete_next=NULL;
	if(request->request.complete&&!request->request.completion_tracked)
		WARN_ON(!usb_gadget_begin_request_completion(&request->request));
	if(*tail)(*tail)->complete_next=request;else *head=request;
	*tail=request;
}

static dma_direction dwc3_request_dma_direction(const dwc3_request*request){
	if(request->direction_in)return DMA_TO_DEVICE;
	return DMA_FROM_DEVICE;
}

void dwc3_unmap_request(dwc3_gadget*g,dwc3_request*request){
	dma_direction direction;
	if(!request||!request->request.dma_mapped||!request->request.length)return;
	direction=dwc3_request_dma_direction(request);
	if(request->mapped_owned){
		dma_unmap_single(g->dma_dev,request->request.dma,request->request.length,direction);
		request->request.dma=UINT64_MAX;
		request->request.dma_mapped=false;
	}else dma_sync_single_for_cpu(g->dma_dev,request->request.dma,request->request.length,direction);
	request->mapped_owned=false;
}

void dwc3_finish_requests(dwc3_gadget*g,dwc3_request*head){
	while(head){
		dwc3_request*next=head->complete_next;
		usb_ep*ep=head->request.ep;
		dwc3_unmap_request(g,head);
		head->complete_next=NULL;
		head->started=false;
		usb_gadget_giveback_request(ep,&head->request,head->completion_status,head->request.actual);
		head=next;
	}
}

int dwc3_map_request(dwc3_ep*ep,dwc3_request*request,bool direction_in){
	dwc3_gadget*g=ep->gadget;
	dma_direction direction=direction_in?DMA_TO_DEVICE:DMA_FROM_DEVICE;
	request->direction_in=direction_in;
	request->mapped_owned=false;
	if(!request->request.length){
		request->request.dma=0;
		return 0;
	}
	if(request->request.dma_mapped){
		if(!dwc3_dma_fits(g,request->request.dma,request->request.length))
			RET(EOVERFLOW);
		dma_sync_single_for_device(g->dma_dev,request->request.dma,request->request.length,direction);
		return 0;
	}
	request->request.dma=dma_map_single(g->dma_dev,request->request.buf,request->request.length,direction);
	if (request->request.dma == UINT64_MAX) {
		int error = errno ?: EIO;

		dev_warn(g->dev, "DWC3 DMA map failed: ep %u direction %u length %"FMT_S" errno %d (%s)",
			 ep->physical, (unsigned int)direction, request->request.length,
			 error, strerror(error));
		RET(error);
	}
	if(!dwc3_dma_fits(g,request->request.dma,request->request.length)){
		dma_unmap_single(g->dma_dev,request->request.dma,request->request.length,direction);
		request->request.dma=UINT64_MAX;
		RET(EOVERFLOW);
	}
	request->request.dma_mapped=true;
	request->mapped_owned=true;
	return 0;
}
