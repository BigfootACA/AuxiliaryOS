#define TAG "dwc3-gadget"
#include<kernel/core/initdata.h>
#include<kernel/ipc/kobject-bus.h>
#include"gadget-controller.h"
#include"../dwc3-qcom.h"
#include<kernel/soc/iommu.h>

static int dwc3_counter_namespace_prepare(void){
	return 0;
}

REGISTER_IPCBUS_NAMESPACE(usb_dwc3_gadget_counters,
	"/kernel/usb/dwc3/gadget", dwc3_counter_namespace_prepare);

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

/* The core is a flat Qualcomm node, or the child of a Qualcomm wrapper. */
bool dwc3_gadget_qcom_glue(device*dev){
	qcom_dwc3_node_kind kind;
	fdt tree;
	int parent;
	if(!dev||!(tree=of_node_get_fdt(&dev->of))||dev->of.node<0)return false;
	if(!qcom_dwc3_node_classify(tree,dev->of.node,&kind)&&kind==QCOM_DWC3_NODE_FLAT)return true;
	if((parent=fdt_parent_offset(tree,dev->of.node))<0)return false;
	return !qcom_dwc3_node_classify(tree,parent,&kind)&&kind==QCOM_DWC3_NODE_WRAPPER;
}

/* A wrapper's downstream core clock follows the link, as dwc3-msm does. */
void dwc3_gadget_core_clock(dwc3_gadget*g,unsigned state){
	int r=qcom_dwc3_legacy_core_clock_state(g->dev,(qcom_dwc3_core_state)state);
	if(r&&r!=ENODEV)
		dev_dbg(g->dev,"core clock for link state %u: %s",state,strerror(r));
}

struct dwc3_usb2_lpm_quirk{
	const char*compatible;
	bool disable;
};

static const struct dwc3_usb2_lpm_quirk dwc3_usb2_lpm_quirks[]={
	/*
	 * The qcom,dwc-usb3-msm wrapper is a downstream binding: its snps,dwc3
	 * child omits snps,usb2-gadget-lpm-disable, which mainline Qualcomm
	 * DTs set on their DWC3 nodes. Plain and mainline nodes stay governed
	 * by their device tree property.
	 */
	{"qcom,dwc-usb3-msm",true},
};

bool dwc3_gadget_usb2_lpm_quirk(device*dev){
	fdt tree;
	int parent;
	if(!dev||!(tree=of_node_get_fdt(&dev->of))||dev->of.node<0)return false;
	if((parent=fdt_parent_offset(tree,dev->of.node))<0)return false;
	for(size_t i=0;i<ARRAYLEN(dwc3_usb2_lpm_quirks);i++){
		const struct dwc3_usb2_lpm_quirk*quirk=&dwc3_usb2_lpm_quirks[i];
		if(!fdt_node_check_compatible(tree,parent,quirk->compatible))
			return quirk->disable;
	}
	return false;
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

static int dwc3_counters_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	dwc3_gadget*g=priv;
	uint64_t pages=0;
	unsigned depth[2]={0};
	(void)read;
	if(!g||!w)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&g->lock);
	for(unsigned i=2;i<g->num_eps;i++){
		dwc3_ep*ep=&g->eps[i];
		if(ep->type!=USB_ENDPOINT_XFER_BULK)continue;
		depth[ep->direction_in]+=ep->active!=NULL;
		for(dwc3_request*r=ep->pending_head;r;r=r->next)depth[ep->direction_in]++;
	}
	spinlock_unlock_irqrestore(&g->lock,flags);
	(void)ipcbus_write_map_begin(w);
	for(unsigned in=0;in<2;in++){
		ipcbus_write_key(w,in?"bulk_in_depth":"bulk_out_depth");
		(void)ipcbus_write_int(w,depth[in]);
		ipcbus_write_key(w,in?"bulk_in_completions":"bulk_out_completions");
		(void)ipcbus_write_int(w,__atomic_load_n(&g->bulk_completions[in],__ATOMIC_RELAXED));
		ipcbus_write_key(w,in?"bulk_in_map_failures":"bulk_out_map_failures");
		(void)ipcbus_write_int(w,__atomic_load_n(&g->bulk_map_failures[in],__ATOMIC_RELAXED));
		ipcbus_write_key(w,in?"bulk_in_bounces":"bulk_out_bounces");
		(void)ipcbus_write_int(w,__atomic_load_n(&g->bulk_bounces[in],__ATOMIC_RELAXED));
	}
	const iommu_domain*domain=g->dma_dev?iommu_device_domain(g->dma_dev):NULL;
	if(domain)dma_iommu_visit_iova(domain,g->dma_dev,NULL,NULL,&pages);
	ipcbus_write_key(w,"iova_bytes");
	(void)ipcbus_write_int(w,pages*PAGE_SIZE);
	ipcbus_write_key(w,"bounce_bytes");
	(void)ipcbus_write_int(w,__atomic_load_n(&g->bounce_bytes,__ATOMIC_RELAXED));
	ipcbus_write_key(w,"bounce_transfers");
	(void)ipcbus_write_int(w,__atomic_load_n(&g->bounce_transfers,__ATOMIC_RELAXED));
	ipcbus_write_key(w,"irq_count");
	(void)ipcbus_write_int(w,__atomic_load_n(&g->irq_count,__ATOMIC_RELAXED));
	ipcbus_write_key(w,"event_count");
	(void)ipcbus_write_int(w,__atomic_load_n(&g->event_count_total,__ATOMIC_RELAXED));
	ipcbus_write_key(w,"request_completions");
	(void)ipcbus_write_int(w,__atomic_load_n(&g->request_completion_count,__ATOMIC_RELAXED));
	(void)ipcbus_write_map_end(w);
	return 0;
}

int dwc3_counters_publish(dwc3_gadget*g){
	int r;
	if(!g)return EINVAL;
	if(g->counters_property)return 0;
	g->counters_property=NULL;
	g->counters_path[0]=0;
	if(!g->dev||kobject_bus_path(g->counters_path,sizeof(g->counters_path),
	   "/kernel/usb/dwc3/gadget",g->dev->id)){
		log_warn("DWC3 counter property has no instance path");
		g->counters_path[0]=0;
		return EINVAL;
	}
	r=ipcbus_kproperty_create_lazy(g->counters_path,"Counters",
		IPCBUS_PROP_READONLY,0444,NULL,dwc3_counters_read,g,
		&g->counters_property);
	if(r){
		g->counters_property=NULL;
		g->counters_path[0]=0;
		log_warn("DWC3 counter property unavailable: %s",strerror(r));
	}
	return r;
}

void dwc3_counters_destroy(dwc3_gadget*g){
	if(!g)return;
	ipcbus_kproperty_destroy(g->counters_property);
	g->counters_property=NULL;
	g->counters_path[0]=0;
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
	if(request->using_bounce){
		dma_sync_single_for_cpu(g->dma_dev,request->request.dma,request->request.length,direction);
		if(!request->direction_in&&request->request.actual)
			memcpy(request->request.buf,request->dma_bounce,request->request.actual);
		request->using_bounce=false;
		request->request.dma=UINT64_MAX;
		request->request.dma_mapped=false;
	}else if(request->mapped_owned){
		dma_unmap_single(g->dma_dev,request->request.dma,request->request.length,direction);
		request->request.dma=UINT64_MAX;
		request->request.dma_mapped=false;
	}else dma_sync_single_for_cpu(g->dma_dev,request->request.dma,request->request.length,direction);
	request->mapped_owned=false;
}

int dwc3_free_request_bounce(dwc3_gadget*g,dwc3_request*request){
	uintn_t flags;
	void*cpu;
	dma_addr_t dma;
	size_t size;
	int r;
	/* A failed DMA retirement must be retried before reusing the buffer. */
	flags=spinlock_lock_irqsave(&g->lock);
	if(!request->dma_bounce){
		spinlock_unlock_irqrestore(&g->lock,flags);
		return 0;
	}
	if(request->dma_retiring){
		spinlock_unlock_irqrestore(&g->lock,flags);
		return EBUSY;
	}
	request->dma_retiring=true;
	cpu=request->dma_bounce;
	dma=request->bounce_dma;
	size=request->bounce_size;
	spinlock_unlock_irqrestore(&g->lock,flags);
	r=dma_free_coherent_checked(g->dma_dev,size,cpu,dma);
	flags=spinlock_lock_irqsave(&g->lock);
	request->dma_retiring=false;
	request->retiring_bounce=r!=0;
	if(!r){
		if(!request->owns_buffer)
			__atomic_sub_fetch(&g->bounce_bytes,size,__ATOMIC_RELAXED);
		request->dma_bounce=NULL;
		request->bounce_dma=UINT64_MAX;
		request->bounce_size=0;
	}
	spinlock_unlock_irqrestore(&g->lock,flags);
	return r;
}

void dwc3_defer_request_dma(dwc3_gadget*g,dwc3_request*request){
	uintn_t flags=spinlock_lock_irqsave(&g->lock);
	if(request->dma_deferred){
		spinlock_unlock_irqrestore(&g->lock,flags);
		return;
	}
	request->dma_deferred=true;
	request->deferred_next=g->dma_deferred;
	g->dma_deferred=request;
	spinlock_unlock_irqrestore(&g->lock,flags);
}

int dwc3_retry_deferred_dma(dwc3_gadget*g){
	dwc3_request*request,*next;
	uintn_t flags;
	int r=0,ret=0;
	if(unlikely(!g))RET(EINVAL);
	flags=spinlock_lock_irqsave(&g->lock);
	request=g->dma_deferred;
	g->dma_deferred=NULL;
	spinlock_unlock_irqrestore(&g->lock,flags);
	while(request){
		next=request->deferred_next;
		request->deferred_next=NULL;
		r=dwc3_free_request_bounce(g,request);
		if(r){
			flags=spinlock_lock_irqsave(&g->lock);
			request->dma_deferred=false;
			spinlock_unlock_irqrestore(&g->lock,flags);
			dwc3_defer_request_dma(g,request);
			if(!ret)ret=r;
		}else{
			flags=spinlock_lock_irqsave(&g->lock);
			request->dma_deferred=false;
			spinlock_unlock_irqrestore(&g->lock,flags);
			free(request);
		}
		request=next;
	}
	return ret;
}

static int dwc3_map_request_bounce(dwc3_gadget*g,dwc3_request*request,dma_direction direction){
	size_t length=request->request.length;
	int r;
	uintn_t flags=spinlock_lock_irqsave(&g->lock);
	bool retiring=request->retiring_bounce||request->dma_retiring||request->dma_deferred;
	size_t bounce_size=request->bounce_size;
	spinlock_unlock_irqrestore(&g->lock,flags);
	if(retiring||length>bounce_size){
		if(length>SIZE_MAX-(PAGE_SIZE-1))RET(EOVERFLOW);
		if((r=dwc3_free_request_bounce(g,request)))RET(r);
		errno=0;
		request->dma_bounce=dma_alloc_coherent(g->dma_dev,length,&request->bounce_dma);
		if(!request->dma_bounce)RET(errno?:ENOMEM);
		request->bounce_size=round_up(length,PAGE_SIZE);
		__atomic_add_fetch(&g->bounce_bytes,request->bounce_size,__ATOMIC_RELAXED);
		if(!dwc3_dma_fits(g,request->bounce_dma,length)){
			(void)dwc3_free_request_bounce(g,request);
			RET(EOVERFLOW);
		}
	}
	if(request->direction_in)memcpy(request->dma_bounce,request->request.buf,length);
	dma_sync_single_for_device(g->dma_dev,request->bounce_dma,length,direction);
	request->request.dma=request->bounce_dma;
	request->request.dma_mapped=true;
	request->using_bounce=true;
	__atomic_add_fetch(&g->bounce_transfers,1,__ATOMIC_RELAXED);
	if(request->dep->physical>1U&&request->dep->type==USB_ENDPOINT_XFER_BULK)
		__atomic_add_fetch(&g->bulk_bounces[request->direction_in],1,__ATOMIC_RELAXED);
	return 0;
}

void dwc3_finish_requests(dwc3_gadget*g,dwc3_request*head){
	while(head){
		dwc3_request*next=head->complete_next;
		usb_ep*ep=head->request.ep;
		__atomic_add_fetch(&g->request_completion_count,1,__ATOMIC_RELAXED);
		if(head->dep&&head->dep->physical>1U&&head->dep->type==USB_ENDPOINT_XFER_BULK)
			__atomic_add_fetch(&g->bulk_completions[head->dep->direction_in],1,__ATOMIC_RELAXED);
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
	uintn_t flags=spinlock_lock_irqsave(&g->lock);
	bool deferred = request->dma_deferred || request->dma_retiring;
	spinlock_unlock_irqrestore(&g->lock,flags);
	request->direction_in=direction_in;
	request->mapped_owned=false;
	if(deferred)RET(EBUSY);
	if(request->owns_buffer&&
	   (request->request.buf!=request->dma_bounce||request->request.dma!=request->bounce_dma||
	    !request->request.dma_mapped||request->request.length>request->bounce_size))RET(EINVAL);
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
	if(request->dma_bounce&&request->bounce_source==(uintptr_t)request->request.buf){
		if(__atomic_load_n(&g->dma_dev->dma_stopped,__ATOMIC_ACQUIRE))RET(ESHUTDOWN);
		return dwc3_map_request_bounce(g,request,direction);
	}
	request->request.dma=dma_map_single(g->dma_dev,request->request.buf,request->request.length,direction);
	if (request->request.dma == UINT64_MAX) {
		int error = errno ?: EIO;

		if((error==EBUSY||error==ENOSPC)&&
			iommu_device_is_attached(g->dma_dev)&&!iommu_device_dma_direct(g->dma_dev)){
			request->bounce_source=error==EBUSY?(uintptr_t)request->request.buf:0;
			error=dwc3_map_request_bounce(g,request,direction);
			if(!error)return 0;
		}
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
