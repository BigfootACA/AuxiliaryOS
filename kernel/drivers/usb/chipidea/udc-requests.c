// SPDX-License-Identifier: LGPL-3.0-or-later
/* ChipIdea gadget endpoint request queue lifecycle. */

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

static size_t ci_request_td_capacity(const ci_gadget_ep*ep,const usb_request*request){
	size_t capacity=request->length?
		(request->length+4U*CI_UDC_PAGE_SIZE-1U)/(4U*CI_UDC_PAGE_SIZE):1U;
	if(ep->direction_in&&request->zero&&request->length&&
	   !(request->length%MAX(ep->ep.maxpacket,1U)))capacity++;
	return capacity;
}

static size_t ci_request_actual(ci_request*request){
	size_t completed=0;
	for(size_t i=0;i<request->td_count;i++){
		uint32_t token=request->tds[i].ptr->token;
		size_t remaining=(token&CI_TD_TOTAL_BYTES_MASK)>>16;
		remaining=MIN(remaining,request->tds[i].length);
		completed+=request->tds[i].length-remaining;
	}
	return MIN(completed,request->request.length);
}

static void ci_request_finish(ci_gadget*g,list_queue*completed){
	while(!list_queue_empty(completed)){
		list*item=list_queue_pop(completed);
		ci_request*request=container_of(item,ci_request,request.queue);
		usb_ep*ep=request->request.ep;
		int status=request->request.status;
		size_t actual=request->request.actual;
		uintn_t flags;
		ci_udc_unmap_request(request,!request->direction_in);
		flags=spinlock_lock_irqsave(&g->lock);
		ci_udc_free_tds(request);
		request->hardware_owned=false;
		spinlock_unlock_irqrestore(&g->lock,flags);
		if(request->control_data||request->control_status)
			ci_udc_control_request_done(g,request,status);
		usb_gadget_giveback_request(ep,&request->request,status,actual);
	}
}

static void ci_request_unlink(ci_request*request){
	ci_request*previous=NULL;
	ci_request*next=NULL;
	if(request->request.queue.prev)
		previous=container_of(request->request.queue.prev,ci_request,request.queue);
	if(request->request.queue.next)
		next=container_of(request->request.queue.next,ci_request,request.queue);
	if(previous&&previous->td_count){
		uint32_t link=next&&next->td_count?
			(uint32_t)next->tds[0].dma&CI_TD_ADDR_MASK:CI_TD_TERMINATE;
		previous->tds[previous->td_count-1].ptr->next=link;
	}
	if(next)next->hardware_owned=previous!=NULL;
	request->hardware_owned=false;
}

static void ci_request_chain(ci_request*request){
	ci_gadget_ep*ep=request->ep;
	ci_request*previous;
	ci_td_node*last;
	if(list_queue_empty(&ep->requests))return;
	previous=container_of(ep->requests.tail,ci_request,request.queue);
	if(!previous->td_count||!request->td_count)return;
	last=&previous->tds[previous->td_count-1];
	mem_barrier();
	last->ptr->next=(uint32_t)request->tds[0].dma&CI_TD_ADDR_MASK;
	// behind a request which waits to be started this one waits too
	request->hardware_owned=ep->active&&(previous==ep->active||previous->hardware_owned)&&
		!ci_request_failed(previous)&&ci_udc_extend(ep,last->dma,request->tds[0].dma);
}

static usb_request*ci_ep_alloc_request(usb_ep*ep){
	ci_request*request=calloc(1,sizeof(*request));
	(void)ep;
	if(unlikely(!request))return PSETERR(ENOMEM);
	request->dma=0;
	return &request->request;
}

static void ci_ep_free_request(usb_ep*ep,usb_request*usb_request){
	ci_request*request=ci_request_from_usb(usb_request);
	ci_gadget_ep*gadget_ep=ep?ci_gadget_ep_from_usb(ep):NULL;
	ci_gadget*g=gadget_ep?gadget_ep->controller:NULL;
	if(unlikely(!g))return;
	if(request->tds)ci_udc_free_tds(request);
	ci_udc_unmap_request(request,false);
	free(request);
}

static int ci_ep_enable_op(
	usb_ep*ep,const usb_endpoint_descriptor*desc,
	const usb_ss_endpoint_comp_descriptor*comp_desc
){
	ci_gadget_ep*gadget_ep=ci_gadget_ep_from_usb(ep);
	uint16_t maxpacket;
	uint32_t cap;
	if(unlikely(!gadget_ep||!desc))RET(EINVAL);
	(void)comp_desc;
	maxpacket=usb_get_le16(&desc->wMaxPacketSize)&0x7ffU;
	gadget_ep->type=desc->bmAttributes&USB_ENDPOINT_XFERTYPE_MASK;
	gadget_ep->direction_in=!!(desc->bEndpointAddress&USB_DIR_IN);
	gadget_ep->number=desc->bEndpointAddress&USB_ENDPOINT_NUMBER_MASK;
	gadget_ep->ep.maxpacket=maxpacket;
	cap=CI_QH_ZLT;
	if(gadget_ep->type==USB_ENDPOINT_XFER_CONTROL)cap|=CI_QH_IOS;
	if(gadget_ep->type==USB_ENDPOINT_XFER_ISOC&&gadget_ep->direction_in)
		cap|=CI_QH_MULT(3U);
	cap|=CI_QH_MAX_PKT(maxpacket);
	gadget_ep->qh->cap=cap;
	gadget_ep->qh->td.next=CI_TD_TERMINATE;
	gadget_ep->qh->td.token=0;
	memzero(&gadget_ep->qh->setup,sizeof(gadget_ep->qh->setup));
	gadget_ep->configured=true;
	return ci_udc_ep_hw_enable(gadget_ep);
}

static int ci_ep_disable_op(usb_ep*ep){
	ci_gadget_ep*gadget_ep=ci_gadget_ep_from_usb(ep);
	int r;
	if(unlikely(!gadget_ep))RET(EINVAL);
	if((r=ci_udc_nuke(gadget_ep,ESHUTDOWN)))return r;
	(void)ci_udc_ep_hw_disable(gadget_ep);
	gadget_ep->configured=false;
	gadget_ep->qh->td.next=CI_TD_TERMINATE;
	return 0;
}

static int ci_ep_queue_op(usb_ep*ep,usb_request*usb_request){
	ci_gadget_ep*gadget_ep=ci_gadget_ep_from_usb(ep);
	ci_request*request=ci_request_from_usb(usb_request);
	ci_gadget*g=gadget_ep?gadget_ep->controller:NULL;
	size_t capacity;
	uintn_t flags;
	int r;
	if(unlikely(!g||!request||usb_request->ep!=ep||request->tds))RET(EINVAL);
	if(!gadget_ep->configured||!g->active)RET(ESHUTDOWN);
	capacity=ci_request_td_capacity(gadget_ep,usb_request);
	if(capacity>CI_UDC_TD_POOL_COUNT)RET(EMSGSIZE);
	request->ep=gadget_ep;
	request->direction_in=gadget_ep->direction_in;
	if(gadget_ep->control&&g->ep0_phase==CI_EP0_DELAYED)
		g->ep0_phase=usb_request->length?CI_EP0_DATA:CI_EP0_STATUS;
	request->control_data=gadget_ep->control&&g->ep0_phase==CI_EP0_DATA;
	request->control_status=gadget_ep->control&&g->ep0_phase==CI_EP0_STATUS;
	request->request.actual=0;
	request->hardware_owned=false;
	request->tds=calloc(capacity,sizeof(*request->tds));
	if(unlikely(!request->tds))RET(ENOMEM);
	request->td_capacity=capacity;
	if((r=ci_udc_map_request(request)))goto fail_unmap;
	flags=spinlock_lock_irqsave(&g->lock);
	if(!gadget_ep->configured||!g->active){
		r=ESHUTDOWN;
		goto fail_locked;
	}
	if((r=ci_udc_prepare_tds(request,capacity)))goto fail_locked;
	ci_request_chain(request);
	list_queue_push(&gadget_ep->requests,&request->request.queue);
	if(!gadget_ep->active&&(r=ci_udc_start(gadget_ep))){
		ci_request_unlink(request);
		list_queue_remove(&gadget_ep->requests,&request->request.queue);
		goto fail_locked;
	}
	spinlock_unlock_irqrestore(&g->lock,flags);
	return 0;
fail_locked:
	spinlock_unlock_irqrestore(&g->lock,flags);
	if(request->tds){
		flags=spinlock_lock_irqsave(&g->lock);
		ci_udc_free_tds(request);
		spinlock_unlock_irqrestore(&g->lock,flags);
	}
fail_unmap:
	if(request->tds){
		flags=spinlock_lock_irqsave(&g->lock);
		ci_udc_free_tds(request);
		spinlock_unlock_irqrestore(&g->lock,flags);
	}
	ci_udc_unmap_request(request,false);
	return r;
}

static int ci_ep_dequeue_op(usb_ep*ep,usb_request*usb_request){
	ci_gadget_ep*gadget_ep=ci_gadget_ep_from_usb(ep);
	ci_request*request=ci_request_from_usb(usb_request);
	ci_gadget*g=gadget_ep?gadget_ep->controller:NULL;
	list_queue completed=list_queue_initiator;
	uintn_t flags;
	bool found=false;
	int r;
	if(unlikely(!g||!request||usb_request->ep!=ep))RET(EINVAL);
	flags=spinlock_lock_irqsave(&g->lock);
	for(list*at=gadget_ep->requests.head;at;at=at->next)
		if(at==&request->request.queue){found=true;break;}
	if(!found){
		r=ENOENT;
		goto out;
	}
	// the controller may already hold any dTD of the queue
	if((r=ci_udc_flush(gadget_ep)))goto out;
	request->request.actual=ci_request_actual(request);
	request->request.status=ECONNRESET;
	ci_request_unlink(request);
	list_queue_remove(&gadget_ep->requests,&request->request.queue);
	gadget_ep->active=NULL;
	// requests which ended before the flush leave first: a failed one would hold up the queue
	while(!list_queue_empty(&gadget_ep->requests)){
		ci_request*ended=container_of(gadget_ep->requests.head,ci_request,request.queue);
		if(!ci_request_done(ended,&ended->request.status,&ended->request.actual))break;
		list_queue_push(&completed,list_queue_pop(&gadget_ep->requests));
	}
	(void)ci_udc_start(gadget_ep);
	list_queue_push(&completed,&request->request.queue);
out:
	spinlock_unlock_irqrestore(&g->lock,flags);
	ci_request_finish(g,&completed);
	return r;
}

static int ci_ep_set_halt_op(usb_ep*ep,bool value){
	ci_gadget_ep*gadget_ep=ci_gadget_ep_from_usb(ep);
	ci_gadget*g=gadget_ep?gadget_ep->controller:NULL;
	uintn_t flags;
	int r=0;
	if(unlikely(!g||!gadget_ep->configured))RET(EINVAL);
	if(gadget_ep->type==USB_ENDPOINT_XFER_ISOC)RET(EINVAL);
	flags=spinlock_lock_irqsave(&g->lock);
	if(value&&gadget_ep->active)r=EAGAIN;
	else if(g->active)r=ci_udc_set_halt(gadget_ep,value);
	spinlock_unlock_irqrestore(&g->lock,flags);
	return r;
}

static int ci_ep_fifo_status_op(usb_ep*ep){
	(void)ep;
	return ENOTSUP;
}

static int ci_ep_set_wedge_op(usb_ep*ep){
	return ci_ep_set_halt_op(ep,true);
}

static void ci_ep_fifo_flush_op(usb_ep*ep){
	ci_gadget_ep*gadget_ep=ci_gadget_ep_from_usb(ep);
	ci_gadget*g=gadget_ep?gadget_ep->controller:NULL;
	uintn_t flags;
	if(!g||!gadget_ep->configured)return;
	flags=spinlock_lock_irqsave(&g->lock);
	(void)ci_udc_flush(gadget_ep);
	spinlock_unlock_irqrestore(&g->lock,flags);
}

const usb_ep_ops ci_udc_ep_ops={
	.enable=ci_ep_enable_op,
	.disable=ci_ep_disable_op,
	.alloc_request=ci_ep_alloc_request,
	.free_request=ci_ep_free_request,
	.queue=ci_ep_queue_op,
	.dequeue=ci_ep_dequeue_op,
	.set_halt=ci_ep_set_halt_op,
	.set_wedge=ci_ep_set_wedge_op,
	.fifo_status=ci_ep_fifo_status_op,
	.fifo_flush=ci_ep_fifo_flush_op,
};

int ci_udc_complete_next(ci_gadget_ep*ep,int status){
	ci_gadget*g=ep?ep->controller:NULL;
	ci_request*request;
	list_queue completed=list_queue_initiator;
	int result=0,flush_error=0,request_status;
	size_t actual;
	uintn_t flags;
	if(unlikely(!g))RET(EINVAL);
	flags=spinlock_lock_irqsave(&g->lock);
	for(;;){
		request=ep->active;
		if(!request){
			result=completed.count?0:ENOENT;
			break;
		}
		if(!ci_request_done(request,&request_status,&actual)){
			result=completed.count?0:EAGAIN;
			break;
		}
		// nothing behind a failed dTD has run, and its request has to be let go of
		bool stopped=ci_request_failed(request);
		// a controller which does not let go may still read the dTDs: ci_udc_nuke() ends the request
		if(stopped&&(flush_error=ci_udc_flush(ep))){
			result=flush_error;
			break;
		}
		list_queue_pop(&ep->requests);
		ep->active=NULL;
		request->request.status=status?status:request_status;
		request->request.actual=actual;
		request->hardware_owned=false;
		list_queue_push(&completed,&request->request.queue);
		if(list_queue_empty(&ep->requests)){
			result=0;
			break;
		}
		ci_request*next=container_of(ep->requests.head,ci_request,request.queue);
		if(next->hardware_owned&&!stopped){
			ep->active=next;
			continue;
		}
		(void)ci_udc_start(ep);
	}
	spinlock_unlock_irqrestore(&g->lock,flags);
	if(flush_error)log_warn("%s does not stop after a failed transfer: %s",ep->name,strerror(flush_error));
	ci_request_finish(g,&completed);
	return result;
}

int ci_udc_nuke(ci_gadget_ep*ep,int status){
	ci_gadget*g=ep?ep->controller:NULL;
	list_queue completed=list_queue_initiator;
	ci_request*active;
	uintn_t flags;
	int r;
	if(unlikely(!g))RET(EINVAL);
	flags=spinlock_lock_irqsave(&g->lock);
	active=ep->active;
	if(active&&(r=ci_udc_flush(ep))){
		spinlock_unlock_irqrestore(&g->lock,flags);
		return r;
	}
	if(active){
		active->request.actual=ci_request_actual(active);
		active->request.status=status;
	}
	while(!list_queue_empty(&ep->requests)){
		ci_request*request=container_of(list_queue_pop(&ep->requests),
			ci_request,request.queue);
		if(request!=active){
			request->request.actual=0;
			request->request.status=status;
		}
		request->hardware_owned=false;
		list_queue_push(&completed,&request->request.queue);
	}
	ep->active=NULL;
	ep->qh->td.next=CI_TD_TERMINATE;
	spinlock_unlock_irqrestore(&g->lock,flags);
	ci_request_finish(g,&completed);
	return 0;
}
