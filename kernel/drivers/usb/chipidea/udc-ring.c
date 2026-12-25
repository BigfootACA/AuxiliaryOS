// SPDX-License-Identifier: LGPL-3.0-or-later
/* ChipIdea device queue-head and transfer-descriptor rings. */

#define TAG "chipidea-udc"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/soc/dma.h>
#include<kernel/usb/usb-gadget.h>
#include"udc.h"

static_assert(sizeof(ci_hw_td)==28,"ChipIdea dTD size mismatch");
static_assert(sizeof(ci_td_slot)==64,"ChipIdea dTD pool alignment mismatch");
static_assert(sizeof(ci_hw_qh)==64,"ChipIdea dQH size mismatch");

uint32_t ci_udc_read_reg(ci_gadget*g,size_t offset){
	return g->ci->read32(g->ci->io_context,g->ci->op+offset);
}

int ci_udc_write_reg(ci_gadget*g,size_t offset,uint32_t value){
	if(unlikely(!g||!g->ci||!g->ci->op||!g->ci->write32))RET(EINVAL);
	if(offset+sizeof(value)>g->ci->op_length)RET(ERANGE);
	g->ci->write32(g->ci->io_context,g->ci->op+offset,value);
	return 0;
}

unsigned ci_udc_qh_index(ci_gadget*g,unsigned number,bool direction_in){
	unsigned half=g?g->ep_count/2U:0U;
	if(!half||number>=half)return CI_UDC_MAX_ENDPOINTS;
	return number*2U+(direction_in?1U:0U);
}

unsigned ci_udc_prime_bit(unsigned number,bool direction_in){
	return number+(direction_in?16U:0U);
}

unsigned ci_udc_complete_bit(ci_gadget*g,unsigned physical){
	unsigned half=g?g->ep_count/2U:0U;
	if(half&&physical>=half)physical+=16U-half;
	return physical;
}

static unsigned ci_udc_bit(const ci_gadget_ep*ep){
	return ci_udc_prime_bit(ep->number,ep->direction_in);
}

ci_gadget_ep*ci_udc_ep_for_index(ci_gadget*g,unsigned index){
	if(unlikely(!g||index>=g->ep_count))return NULL;
	if(g->ep0&&(index==0U||index==g->ep_count/2U))return g->ep0;
	return g->eps[index].controller?&g->eps[index]:NULL;
}

ci_request*ci_request_from_usb(usb_request*request){
	return request?container_of(request,ci_request,request):NULL;
}

ci_gadget_ep*ci_gadget_ep_from_usb(usb_ep*ep){
	return ep?container_of(ep,ci_gadget_ep,ep):NULL;
}

static bool ci_dma_fits(dma_addr_t dma,size_t length){
	if(!length)return true;
	return dma<=CI_UDC_DMA_LIMIT&&length-1U<=CI_UDC_DMA_LIMIT-dma;
}

static int ci_request_bounce(ci_request*request){
	ci_gadget_ep*ep=request->ep;
	ci_gadget*g=ep->controller;
	size_t length=request->request.length;
	dma_addr_t dma;
	void*buffer;
	if(!length)return 0;
	buffer=dma_alloc_coherent(g->dma_dev,length,&dma);
	if(!buffer)return errno?:ENOMEM;
	if(!ci_dma_fits(dma,length)){
		dma_free_coherent(g->dma_dev,length,buffer,dma);
		RET(EOVERFLOW);
	}
	if(request->direction_in)
		memcpy(buffer,request->request.buf,length);
	request->bounce=buffer;
	request->bounce_dma=dma;
	request->bounce_length=length;
	request->dma=dma;
	return 0;
}

int ci_udc_map_request(ci_request*request){
	ci_gadget_ep*ep=request?request->ep:NULL;
	ci_gadget*g=ep?ep->controller:NULL;
	usb_request*req=request?&request->request:NULL;
	dma_direction direction;
	dma_addr_t dma;
	int r;
	if(unlikely(!g||!req||!req->length))return 0;
	direction=request->direction_in?DMA_TO_DEVICE:DMA_FROM_DEVICE;
	request->mapped_owned=false;
	if(req->dma_mapped){
		if(ci_dma_fits(req->dma,req->length)){
			dma_sync_single_for_device(g->dma_dev,req->dma,req->length,direction);
			request->dma=req->dma;
			request->mapped=true;
			return 0;
		}
		if((r=ci_request_bounce(request)))return r;
		request->mapped=true;
		return 0;
	}
	dma=dma_map_single(g->dma_dev,req->buf,req->length,direction);
	if(dma==UINT64_MAX)return errno?:EIO;
	if(!ci_dma_fits(dma,req->length)){
		dma_unmap_single(g->dma_dev,dma,req->length,direction);
		if((r=ci_request_bounce(request)))return r;
		request->mapped=true;
		return 0;
	}
	req->dma=dma;
	req->dma_mapped=true;
	request->dma=dma;
	request->mapped_owned=true;
	request->mapped=true;
	return 0;
}

void ci_udc_unmap_request(ci_request*request,bool copy_back){
	ci_gadget_ep*ep=request?request->ep:NULL;
	ci_gadget*g=ep?ep->controller:NULL;
	usb_request*req=request?&request->request:NULL;
	dma_direction direction;
	if(!g||!req)return;
	if(!request->mapped)return;
	direction=request->direction_in?DMA_TO_DEVICE:DMA_FROM_DEVICE;
	if(request->bounce){
		if(copy_back&&!request->direction_in&&request->bounce_length&&req->buf)
			memcpy(req->buf,request->bounce,MIN(request->bounce_length,req->length));
		dma_free_coherent(g->dma_dev,request->bounce_length,
			request->bounce,request->bounce_dma);
		request->bounce=NULL;
		request->bounce_length=0;
		request->bounce_dma=0;
		request->dma=0;
		request->mapped_owned=false;
		request->mapped=false;
		return;
	}
	if(req->dma_mapped&&req->length){
		if(request->mapped_owned){
			dma_unmap_single(g->dma_dev,req->dma,req->length,direction);
			req->dma=UINT64_MAX;
			req->dma_mapped=false;
		}else dma_sync_single_for_cpu(g->dma_dev,req->dma,req->length,direction);
	}
	request->mapped_owned=false;
	request->mapped=false;
	request->dma=0;
}

static int ci_td_alloc(ci_request*request,ci_td_node*node){
	ci_gadget*g=request->ep->controller;
	uint64_t available=~g->td_bitmap;
	unsigned index;
	if(!available)RET(ENOMEM);
	index=(unsigned)__builtin_ctzll(available);
	g->td_bitmap|=UINT64_C(1)<<index;
	node->index=index;
	node->ptr=&g->tds[index].td;
	node->dma=g->tds_dma+(dma_addr_t)index*sizeof(*g->tds);
	memzero(node->ptr,sizeof(*node->ptr));
	return 0;
}

void ci_udc_free_tds(ci_request*request){
	ci_gadget_ep*ep=request?request->ep:NULL;
	ci_gadget*g=ep?ep->controller:NULL;
	if(!g)return;
	for(size_t i=0;i<request->td_count;i++){
		ci_td_node*node=&request->tds[i];
		if(!node->ptr)continue;
		g->td_bitmap&=~(UINT64_C(1)<<node->index);
		memzero(node->ptr,sizeof(*node->ptr));
		node->ptr=NULL;
	}
	free(request->tds);
	request->tds=NULL;
	request->td_count=0;
}

static void ci_td_fill(
	ci_request*request,ci_td_node*node,size_t length,
	size_t offset,bool last,unsigned mult
){
	dma_addr_t base=request->dma+offset;
	uint32_t token=CI_TD_STATUS_ACTIVE|CI_TD_TOTAL_BYTES(length);
	node->length=length;
	if(last&&!request->request.no_interrupt)token|=CI_TD_IOC;
	if(mult)token|=CI_TD_MULTO(mult);
	node->ptr->token=token;
	if(length){
		node->ptr->page[0]=(uint32_t)base;
		for(size_t i=1;i<CI_UDC_TD_PAGES;i++)
			node->ptr->page[i]=(uint32_t)((base+(dma_addr_t)i*CI_UDC_PAGE_SIZE)&~0xfffULL);
	}
}

int ci_udc_prepare_tds(ci_request*request,size_t max_tds){
	ci_gadget_ep*ep=request?request->ep:NULL;
	size_t length=request?request->request.length:0;
	size_t pages,offset=0,count=0;
	bool extra;
	if(unlikely(!ep||!request->tds||!max_tds))RET(EINVAL);
	extra=request->direction_in&&request->request.zero&&length&&
		!(length%ep->ep.maxpacket);
	pages=CI_UDC_TD_PAGES-(request->dma%CI_UDC_PAGE_SIZE?1U:0U);
	do{
		size_t amount;
		ci_td_node*node;
		unsigned mult=0;
		if(count>=max_tds)return EOVERFLOW;
		node=&request->tds[count];
		if(ci_td_alloc(request,node))return ENOMEM;
		amount=MIN(length-offset,pages*CI_UDC_PAGE_SIZE);
		if(ep->type==USB_ENDPOINT_XFER_ISOC&&request->direction_in){
			size_t packets=amount/MAX(ep->ep.maxpacket,1U);
			if(!amount||amount%MAX(ep->ep.maxpacket,1U))packets++;
			mult=(unsigned)MIN(packets,3U);
		}
		offset+=amount;
		count++;
		ci_td_fill(request,node,amount,offset-amount,!length||offset>=length,mult);
		request->td_count=count;
	}while(offset<length);
	if(extra){
		ci_td_node*node;
		if(count>=max_tds)return EOVERFLOW;
		node=&request->tds[count];
		if(ci_td_alloc(request,node))return ENOMEM;
		count++;
		ci_td_fill(request,node,0,length,true,0);
		request->td_count=count;
	}
	for(size_t i=0;i<count;i++)
		request->tds[i].ptr->next=i+1U<count?
			(uint32_t)request->tds[i+1].dma&CI_TD_ADDR_MASK:CI_TD_TERMINATE;
	request->request.actual=0;
	return 0;
}

static int ci_udc_wait(ci_gadget*g,size_t offset,uint32_t mask){
	for(unsigned i=0;i<CI_UDC_POLL_COUNT;i++){
		if(!(ci_udc_read_reg(g,offset)&mask))return 0;
		cpu_relax();
	}
	RET(ETIMEDOUT);
}

int ci_udc_prime(ci_gadget_ep*ep){
	ci_gadget*g=ep?ep->controller:NULL;
	uint32_t bit;
	int r;
	if(unlikely(!g||!g->active))RET(ESHUTDOWN);
	bit=BIT(ci_udc_bit(ep));
	mem_barrier();
	if((r=ci_udc_write_reg(g,CI_OP_ENDPTPRIME,bit)))return r;
	if((r=ci_udc_wait(g,CI_OP_ENDPTPRIME,bit)))return r;
	if(ep->number==0U&&!ep->direction_in&&
	   (ci_udc_read_reg(g,CI_OP_ENDPTSETUPSTAT)&BIT(0)))
		RET(EAGAIN);
	return 0;
}

/* an endpoint stops at such a dTD and never runs the rest of the request; an isochronous one loses packets and goes on */
static bool ci_td_failed(const ci_request*request,uint32_t token){
	uint32_t errors=CI_TD_STATUS_HALTED|CI_TD_STATUS_DT_ERR;
	if(request->ep->type!=USB_ENDPOINT_XFER_ISOC)errors|=CI_TD_STATUS_TR_ERR;
	return !(token&CI_TD_STATUS_ACTIVE)&&(token&errors);
}

bool ci_request_failed(const ci_request*request){
	mem_barrier();
	for(size_t i=0;i<request->td_count;i++)
		if(ci_td_failed(request,request->tds[i].ptr->token))return true;
	return false;
}

static ci_td_node*ci_udc_pending_td(ci_gadget_ep*ep){
	for(list*at=ep->requests.head;at;at=at->next){
		ci_request*request=container_of(at,ci_request,request.queue);
		if(ci_request_failed(request))return NULL;
		for(size_t i=0;i<request->td_count;i++)
			if(request->tds[i].ptr->token&CI_TD_STATUS_ACTIVE)return &request->tds[i];
	}
	return NULL;
}

/* after a flush the queue may hold finished dTDs, which wait for their interrupt and must not run again */
int ci_udc_start(ci_gadget_ep*ep){
	ci_gadget*g=ep?ep->controller:NULL;
	ci_td_node*node;
	int r;
	if(unlikely(!g||!ep))RET(EINVAL);
	if(ep->active)return 0;
	if(list_queue_empty(&ep->requests))return 0;
	ep->active=container_of(ep->requests.head,ci_request,request.queue);
	for(list*at=ep->requests.head;at;at=at->next)
		container_of(at,ci_request,request.queue)->hardware_owned=at!=ep->requests.head;
	if(!(node=ci_udc_pending_td(ep)))return 0;
	ep->qh->td.next=(uint32_t)(node->dma&CI_TD_ADDR_MASK);
	ep->qh->td.token&=~(CI_TD_STATUS_HALTED|CI_TD_STATUS_ACTIVE);
	mem_barrier();
	if((r=ci_udc_prime(ep))){
		(void)ci_udc_flush(ep);
		ep->active=NULL;
	}
	return r;
}

/*
 * Learn whether a running endpoint goes on to a dTD linked behind its last one, and prime it when it
 * had stopped there. The controller clears the tripwire when the answer may be out of date.
 */
bool ci_udc_extend(ci_gadget_ep*ep,dma_addr_t last,dma_addr_t first){
	ci_gadget*g=ep->controller;
	uint32_t bit=BIT(ci_udc_bit(ep)),running=0;
	mem_barrier();
	if(ci_udc_read_reg(g,CI_OP_ENDPTPRIME)&bit)return true;
	for(unsigned i=0;i<CI_UDC_POLL_COUNT;i++){
		(void)ci_udc_write_reg(g,CI_OP_USBCMD,ci_udc_read_reg(g,CI_OP_USBCMD)|CI_USBCMD_ATDTW);
		running=ci_udc_read_reg(g,CI_OP_ENDPTSTAT)&bit;
		if(!running||(ci_udc_read_reg(g,CI_OP_USBCMD)&CI_USBCMD_ATDTW))break;
	}
	(void)ci_udc_write_reg(g,CI_OP_USBCMD,ci_udc_read_reg(g,CI_OP_USBCMD)&~CI_USBCMD_ATDTW);
	if(running)return true;
	// it stopped earlier on an error: the interrupt of that dTD starts the queue again
	if((ep->qh->curr&CI_TD_ADDR_MASK)!=((uint32_t)last&CI_TD_ADDR_MASK))return false;
	ep->qh->td.next=(uint32_t)first&CI_TD_ADDR_MASK;
	ep->qh->td.token&=~(CI_TD_STATUS_HALTED|CI_TD_STATUS_ACTIVE);
	if(!ci_udc_prime(ep))return true;
	(void)ci_udc_flush(ep);
	return false;
}

int ci_udc_flush(ci_gadget_ep*ep){
	ci_gadget*g=ep?ep->controller:NULL;
	uint32_t bit;
	int r;
	if(unlikely(!g||!ep->qh))RET(EINVAL);
	bit=BIT(ci_udc_bit(ep));
	for(unsigned attempt=0;attempt<100U;attempt++){
		if((r=ci_udc_write_reg(g,CI_OP_ENDPTFLUSH,bit)))return r;
		if((r=ci_udc_wait(g,CI_OP_ENDPTFLUSH,bit)))return r;
		if(!(ci_udc_read_reg(g,CI_OP_ENDPTSTAT)&bit))return 0;
		cpu_relax();
	}
	RET(ETIMEDOUT);
}

int ci_udc_set_halt(ci_gadget_ep*ep,bool value){
	ci_gadget*g=ep?ep->controller:NULL;
	uint32_t offset,mask,data;
	if(unlikely(!g||!ep))RET(EINVAL);
	offset=CI_OP_ENDPTCTRL+ep->number*sizeof(uint32_t);
	mask=ep->direction_in?CI_ENDPTCTRL_TXS:CI_ENDPTCTRL_RXS;
	data=value?mask:0;
	if(offset+sizeof(uint32_t)>g->ci->op_length)RET(ERANGE);
	data|=ci_udc_read_reg(g,offset)&~mask;
	return ci_udc_write_reg(g,offset,data);
}

int ci_udc_activate(ci_gadget*g,bool active){
	uint32_t address;
	int r;
	if(unlikely(!g||!g->initialized||!g->ci||!g->ci->op))RET(EINVAL);
	if(active){
		if(g->qh_dma>UINT32_MAX)RET(EOVERFLOW);
		address=(uint32_t)g->qh_dma;
	}else address=0;
	if((r=ci_udc_write_reg(g,CI_OP_ENDPTLISTADDR,address)))return r;
	g->active=active;
	return 0;
}

ci_gadget_ep*ci_udc_ep_init(
	ci_gadget*g,unsigned number,bool direction_in,uint8_t type,uint16_t maxpacket
){
	unsigned index;
	ci_gadget_ep*ep;
	uint32_t cap=CI_QH_ZLT;
	if(unlikely(!g||!g->initialized||number>15U||maxpacket>1024U))return PSETERR(EINVAL);
	index=ci_udc_qh_index(g,number,direction_in);
	if(index>=g->ep_count)return PSETERR(ERANGE);
	ep=&g->eps[number+(direction_in?g->ep_count/2U:0U)];
	memzero(ep,sizeof(*ep));
	ep->controller=g;
	ep->number=number;
	ep->direction_in=direction_in;
	ep->type=type;
	ep->qh=&g->qh[index];
	ep->qh_dma=g->qh_dma+(dma_addr_t)index*sizeof(*ep->qh);
	ep->requests=list_queue_initiator;
	ep->ep.name=ep->name;
	ep->ep.ops=&ci_udc_ep_ops;
	ep->ep.address=(uint8_t)(number|(direction_in?USB_DIR_IN:0));
	ep->ep.maxpacket=maxpacket;
	ep->ep.maxpacket_limit=1024U;
	if(type==USB_ENDPOINT_XFER_CONTROL)cap|=CI_QH_IOS;
	if(type==USB_ENDPOINT_XFER_ISOC&&direction_in)cap|=CI_QH_MULT(3U);
	cap|=CI_QH_MAX_PKT(maxpacket);
	ep->qh->cap=cap;
	ep->qh->td.next=CI_TD_TERMINATE;
	if(type==USB_ENDPOINT_XFER_CONTROL){
		ep->ep.caps.type_control=true;
	}else{
		ep->ep.caps.type_iso=true;
		ep->ep.caps.type_bulk=true;
		ep->ep.caps.type_int=true;
	}
	if(direction_in)ep->ep.caps.dir_in=true;
	else ep->ep.caps.dir_out=true;
	snprintf(ep->name,sizeof(ep->name),"ep%u%s",number,direction_in?"in":"out");
	return ep;
}

void ci_udc_ep_set_dir(ci_gadget_ep*ep,bool direction_in){
	ci_gadget*g;
	unsigned index;
	if(!ep||!ep->control||!(g=ep->controller))return;
	index=ci_udc_qh_index(g,ep->number,direction_in);
	if(index>=g->ep_count)return;
	ep->direction_in=direction_in;
	ep->qh=&g->qh[index];
	ep->qh_dma=g->qh_dma+(dma_addr_t)index*sizeof(*ep->qh);
}

ci_gadget_ep*ci_udc_ep_init_control(ci_gadget*g,uint16_t maxpacket){
	ci_gadget_ep*ep;
	ci_hw_qh*qh;
	uint32_t cap=CI_QH_ZLT|CI_QH_IOS|CI_QH_MAX_PKT(maxpacket);
	if(!g||!g->initialized||g->ep_count<2U)return PSETERR(EINVAL);
	ep=ci_udc_ep_init(g,0,false,USB_ENDPOINT_XFER_CONTROL,maxpacket);
	if(!ep)return NULL;
	ep->control=true;
	ep->ep.address=0;
	ep->ep.caps.dir_in=true;
	ep->ep.caps.dir_out=true;
	qh=&g->qh[ci_udc_qh_index(g,0,true)];
	qh->cap=cap;
	qh->td.next=CI_TD_TERMINATE;
	qh->td.token=0;
	memzero(&qh->setup,sizeof(qh->setup));
	g->ep0=ep;
	return ep;
}

int ci_udc_ep_hw_enable(ci_gadget_ep*ep){
	ci_gadget*g=ep?ep->controller:NULL;
	uint32_t offset,mask,data;
	if(unlikely(!g||!ep||!g->ci))RET(EINVAL);
	offset=CI_OP_ENDPTCTRL+ep->number*sizeof(uint32_t);
	if(offset+sizeof(uint32_t)>g->ci->op_length)RET(ERANGE);
	if(ep->direction_in){
		mask=CI_ENDPTCTRL_TXT|CI_ENDPTCTRL_TXS|CI_ENDPTCTRL_TXR|CI_ENDPTCTRL_TXE;
		data=CI_ENDPTCTRL_TXT&((uint32_t)ep->type<<18);
		data|=CI_ENDPTCTRL_TXR|CI_ENDPTCTRL_TXE;
	}else{
		mask=CI_ENDPTCTRL_RXT|CI_ENDPTCTRL_RXS|CI_ENDPTCTRL_RXR|CI_ENDPTCTRL_RXE;
		data=CI_ENDPTCTRL_RXT&((uint32_t)ep->type<<2);
		data|=CI_ENDPTCTRL_RXR|CI_ENDPTCTRL_RXE;
	}
	data|=ci_udc_read_reg(g,offset)&~mask;
	return ci_udc_write_reg(g,offset,data);
}

int ci_udc_ep_hw_disable(ci_gadget_ep*ep){
	ci_gadget*g=ep?ep->controller:NULL;
	uint32_t offset,mask,data;
	if(unlikely(!g||!ep||!g->ci))RET(EINVAL);
	offset=CI_OP_ENDPTCTRL+ep->number*sizeof(uint32_t);
	if(offset+sizeof(uint32_t)>g->ci->op_length)RET(ERANGE);
	mask=ep->direction_in?CI_ENDPTCTRL_TXE:CI_ENDPTCTRL_RXE;
	data=ci_udc_read_reg(g,offset)&~mask;
	return ci_udc_write_reg(g,offset,data);
}

bool ci_udc_ep_idle(ci_gadget_ep*ep,int*pending){
	unsigned count=0;
	bool idle;
	if(!ep)return true;
	for(list*at=ep->requests.head;at;at=at->next)count++;
	idle=!ep->active&&!count;
	if(pending)*pending=(int)count;
	return idle;
}

int ci_udc_init(ci_gadget*g,ci_hdrc*ci,device*dma_dev,unsigned ep_count){
	size_t qh_size,td_size;
	int r;
	if(unlikely(!g||!ci||!ep_count||ep_count>CI_UDC_MAX_ENDPOINTS))RET(EINVAL);
	memzero(g,sizeof(*g));
	g->ci=ci;
	g->dma_dev=dma_dev?:ci->dev;
	g->ep_count=ep_count;
	spinlock_init(&g->lock);
	qh_size=(size_t)ep_count*sizeof(*g->qh);
	td_size=CI_UDC_TD_POOL_COUNT*sizeof(*g->tds);
	if(!(g->qh=dma_alloc_coherent(g->dma_dev,qh_size,&g->qh_dma)))return errno?:ENOMEM;
	if(!(g->tds=dma_alloc_coherent(g->dma_dev,td_size,&g->tds_dma))){
		r=errno?:ENOMEM;
		if(!dma_free_coherent_checked(g->dma_dev,qh_size,g->qh,g->qh_dma)){
			g->qh=NULL;
			g->qh_dma=0;
		}
		return r;
	}
	for(unsigned i=0;i<ep_count;i++)g->qh[i].td.next=CI_TD_TERMINATE;
	g->initialized=true;
	ci->gadget=g;
	return 0;
}

int ci_udc_destroy(ci_gadget*g){
	size_t qh_size,td_size;
	int r;
	if(unlikely(!g||!g->initialized))RET(EINVAL);
	for(unsigned i=0;i<g->ep_count;i++)
		if(!list_queue_empty(&g->eps[i].requests))RET(EBUSY);
	g->active=false;
	qh_size=(size_t)g->ep_count*sizeof(*g->qh);
	td_size=CI_UDC_TD_POOL_COUNT*sizeof(*g->tds);
	if(g->tds){
		if((r=dma_free_coherent_checked(g->dma_dev,td_size,g->tds,g->tds_dma)))return r;
		g->tds=NULL;
		g->tds_dma=0;
	}
	if(g->qh){
		if((r=dma_free_coherent_checked(g->dma_dev,qh_size,g->qh,g->qh_dma)))return r;
		g->qh=NULL;
		g->qh_dma=0;
	}
	if(g->ci&&g->ci->gadget==g)g->ci->gadget=NULL;
	g->initialized=false;
	g->ep_count=0;
	return 0;
}

bool ci_request_done(ci_request*request,int*status,size_t*actual){
	size_t completed=0;
	int result=0;
	if(unlikely(!request||!request->td_count))return false;
	bool isoc=request->ep->type==USB_ENDPOINT_XFER_ISOC;
	mem_barrier();
	for(size_t i=0;i<request->td_count;i++){
		uint32_t token=request->tds[i].ptr->token;
		size_t remaining=(token&CI_TD_TOTAL_BYTES_MASK)>>16;
		if(token&CI_TD_STATUS_ACTIVE)return false;
		remaining=MIN(remaining,request->tds[i].length);
		completed+=request->tds[i].length-remaining;
		if(token&CI_TD_STATUS_HALTED)result=EPIPE;
		else if((token&CI_TD_STATUS_DT_ERR)&&!result)result=EPROTO;
		else if((token&CI_TD_STATUS_TR_ERR)&&!isoc&&!result)result=EILSEQ;
		else if(remaining&&request->direction_in&&!isoc&&!result)result=EPROTO;
		if(ci_td_failed(request,token))break;
	}
	if(!result&&completed<request->request.length&&request->request.short_not_ok)
		result=EREMOTEIO;
	if(status)*status=result;
	if(actual)*actual=MIN(completed,request->request.length);
	return true;
}
