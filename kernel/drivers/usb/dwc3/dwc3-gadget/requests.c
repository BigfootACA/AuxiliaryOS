#define TAG "dwc3-gadget"
#include"gadget-controller.h"

static bool dwc3_endpoint_can_queue_locked(dwc3_ep*ep){
	dwc3_gadget*g=ep->gadget;
	return ep->configured && ep->hw_enabled && !ep->transfer_fault &&
		g->active && !g->stopping && g->running && g->connected &&
		!__atomic_load_n(&g->event_fault, __ATOMIC_ACQUIRE);
}

static int dwc3_ep_queue_op(usb_ep*usb_ep,usb_request*usb_request){
	dwc3_ep*ep=dwc3_ep_from_usb(usb_ep);
	dwc3_request*request=dwc3_request_from_usb(usb_request);
	dwc3_gadget*g=ep?ep->gadget:NULL;
	uintn_t flags;
	bool first;
	int r;
	if(unlikely(!g||!request||request->dep!=ep||ep->physical<=1U))RET(EINVAL);
	flags=spinlock_lock_irqsave(&g->lock);
	if(!dwc3_endpoint_can_queue_locked(ep))r=ESHUTDOWN;
	else if(ep->stream_capable&&request->request.stream_id>(ep->stream_bits==16U?UINT16_MAX:(1U<<ep->stream_bits)))r=EINVAL;
	else r=0;
	spinlock_unlock_irqrestore(&g->lock,flags);
	if(r)return r;
	if((r=dwc3_map_request(ep,request,ep->direction_in))!=0){
		if(ep->type==USB_ENDPOINT_XFER_BULK)
			__atomic_add_fetch(&g->bulk_map_failures[ep->direction_in],1,__ATOMIC_RELAXED);
		return r;
	}
	flags=spinlock_lock_irqsave(&g->lock);
	if(!dwc3_endpoint_can_queue_locked(ep)){
		r=ESHUTDOWN;
		goto fail;
	}
	first=!ep->active&&!ep->pending_head;
	dwc3_pending_append(ep,request);
	r = first ? dwc3_start_next_locked(ep) : 0;
	if (r) {
		dwc3_pending_remove(ep,request);
		goto fail;
	}
	spinlock_unlock_irqrestore(&g->lock,flags);
	return 0;
fail:
	spinlock_unlock_irqrestore(&g->lock,flags);
	dwc3_report_command_failure(g);
	dwc3_unmap_request(g,request);
	return r;
}

static int dwc3_ep_dequeue_op(usb_ep*usb_ep,usb_request*usb_request){
	dwc3_ep*ep=dwc3_ep_from_usb(usb_ep);
	dwc3_request*request=dwc3_request_from_usb(usb_request);
	dwc3_gadget*g=ep?ep->gadget:NULL;
	dwc3_request*done=NULL,*tail=NULL;
	uintn_t flags;
	int r=0;
	if(unlikely(!g||!request||request->dep!=ep))RET(EINVAL);
	flags=spinlock_lock_irqsave(&g->lock);
	if(ep->active==request){
		if((r=dwc3_end_transfer_locked(ep,true))!=0)goto out;
#ifdef CONFIG_SELFTEST
		if(ep->relay_owner==request){
			ep->relay_owner=NULL;
			ep->relay_complete=false;
		}
#endif
		ep->active=NULL;
		request->started=false;
		dwc3_complete_append(&done,&tail,request,ECONNRESET,dwc3_request_actual_locked(ep,request));
		dwc3_kick_pending_locked(ep,&done,&tail);
	}else{
		dwc3_request*at;
		for(at=ep->pending_head;at&&at!=request;at=at->next);
		if(!at){
			r=ENOENT;
			goto out;
		}
		dwc3_pending_remove(ep,request);
		dwc3_complete_append(&done,&tail,request,ECONNRESET,0);
	}
out:
	spinlock_unlock_irqrestore(&g->lock,flags);
	dwc3_finish_requests(g,done);
	return r;
}

static int dwc3_ep_set_halt_op(usb_ep*usb_ep,bool value){
	dwc3_ep*ep=dwc3_ep_from_usb(usb_ep);
	dwc3_gadget*g=ep?ep->gadget:NULL;
	dwc3_request*done=NULL,*tail=NULL;
	uint32_t command;
	uintn_t flags;
	bool protocol;
	int r=0;
	if(unlikely(!g||!ep->configured))RET(EINVAL);
	if(ep->type==USB_ENDPOINT_XFER_ISOC)RET(EINVAL);
	flags=spinlock_lock_irqsave(&g->lock);
	protocol=g->protocol_halt&&g->protocol_halt_value==value&&g->protocol_halt_address==ep->ep.address;
	if(!g->active||!ep->hw_enabled){
		ep->ep.halted=value;
		goto out;
	}
	if(value){
		if(ep->active&&!protocol){
			r=EAGAIN;
			goto out;
		}
		if(!ep->active&&ep->transfer_started&&(r=dwc3_end_transfer_locked(ep,true))!=0)goto out;
		command=DWC3_DEPCMD_SETSTALL;
	}else{
		if(ep->transfer_started&&(r=dwc3_end_transfer_locked(ep,true))!=0)goto out;
		if(ep->active){
			dwc3_request*request=ep->active;
			ep->active=NULL;
			request->started=false;
			dwc3_complete_append(&done,&tail,request,EPIPE,dwc3_request_actual_locked(ep,request));
		}
		command=DWC3_DEPCMD_CLEARSTALL;
		if(ep->direction_in&&dwc3_classic(g)&&g->revision>=0x260aU&&g->gadget.speed>=USB_SPEED_SUPER)
			command|=DWC3_DEPCMD_CLEARPENDIN;
	}
	if(!(r=dwc3_dep_command_locked(ep,command,0,0,0))){
		ep->ep.halted=value;
		if(!value)dwc3_kick_pending_locked(ep,&done,&tail);
	}
out:
	spinlock_unlock_irqrestore(&g->lock,flags);
	dwc3_finish_requests(g,done);
	return r;
}

static int dwc3_ep_set_wedge_op(usb_ep*usb_ep){
	int r=dwc3_ep_set_halt_op(usb_ep,true);
	if(!r)usb_ep->wedged=true;
	return r;
}

static int dwc3_ep_fifo_status_op(usb_ep*usb_ep){
	if(unlikely(!usb_ep))RET(EINVAL);
	return ENOTSUP;
}

static void dwc3_ep_fifo_flush_op(usb_ep*usb_ep){
	dwc3_ep*ep=dwc3_ep_from_usb(usb_ep);
	dwc3_gadget*g=ep?ep->gadget:NULL;
	uintn_t flags;
	uint32_t parameter;
	if(!g||!g->active)return;
	parameter=DWC3_DGCMD_FIFO_NUMBER(ep->physical>>1);
	if(ep->direction_in)parameter|=DWC3_DGCMD_TX_FIFO;
	flags=spinlock_lock_irqsave(&g->lock);
	(void)dwc3_generic_command_locked(g,DWC3_DGCMD_SELECTED_FIFO_FLUSH,parameter);
	spinlock_unlock_irqrestore(&g->lock,flags);
}

static int dwc3_ep_alloc_buffer(usb_ep*ep,usb_request*req,size_t size){
	dwc3_ep*dep=dwc3_ep_from_usb(ep);
	dwc3_request*r=dwc3_request_from_usb(req);
	dwc3_gadget*g=dep->gadget;
	if(!size||!g->dma_dev||r->dep!=dep||req->queued||r->dma_bounce||req->buf)return EINVAL;
	r->dma_bounce=dma_alloc_coherent(g->dma_dev,size,&r->bounce_dma);
	if(!r->dma_bounce)return errno?:ENOMEM;
	r->owns_buffer=true;
	r->bounce_size=size;
	if(!dwc3_dma_fits(g,r->bounce_dma,size))return EOVERFLOW;
	req->buf=r->dma_bounce;
	req->dma=r->bounce_dma;
	req->dma_mapped=true;
	return 0;
}

const usb_ep_ops dwc3_ep_ops={
	.enable=dwc3_ep_enable_op,
	.disable=dwc3_ep_disable_op,
	.alloc_request=dwc3_ep_alloc_request_op,
	.alloc_buffer=dwc3_ep_alloc_buffer,
	.free_request=dwc3_ep_free_request_op,
	.queue=dwc3_ep_queue_op,
	.dequeue=dwc3_ep_dequeue_op,
	.set_halt=dwc3_ep_set_halt_op,
	.set_wedge=dwc3_ep_set_wedge_op,
	.fifo_status=dwc3_ep_fifo_status_op,
	.fifo_flush=dwc3_ep_fifo_flush_op,
};

static void dwc3_ep0_clear_trbs_locked(dwc3_gadget*g){
	memzero(g->ep0_trbs,sizeof(*g->ep0_trbs)*2U);
}

static void dwc3_ep0_prepare_trb_locked(dwc3_gadget*g,unsigned index,dma_addr_t dma,size_t length,uint32_t type,bool chain){
	dwc3_trb*trb=&g->ep0_trbs[index];
	uint32_t control=type|DWC3_TRB_CTRL_ISP_IMI;
	trb->bpl=dwc3_dma_low(dma);
	trb->bph=dwc3_dma_high(dma);
	trb->size=(uint32_t)length&DWC3_TRB_SIZE_MASK;
	control|=chain?DWC3_TRB_CTRL_CHN:
		(DWC3_TRB_CTRL_IOC|DWC3_TRB_CTRL_LST);
	trb->ctrl=control;
	mem_barrier();
	trb->ctrl=control|DWC3_TRB_CTRL_HWO;
}

static int dwc3_ep0_start_transfer_locked(dwc3_gadget*g,bool direction_in){
	dwc3_ep*ep=&g->eps[direction_in?1U:0U];
	int r;
	if(ep->transfer_started)return EBUSY;
	r=dwc3_dep_command_locked(ep,DWC3_DEPCMD_STARTTRANSFER,dwc3_dma_high(g->ep0_trbs_dma),dwc3_dma_low(g->ep0_trbs_dma),0);
	if(!r)ep->transfer_started=true;
	return r;
}

int dwc3_ep0_arm_setup_locked(dwc3_gadget*g){
	dwc3_ep*out=&g->eps[0];
	int r;
	if(!g->active)return 0;
	if(g->ep0_request)RET(EBUSY);
	for(unsigned i=0;i<2U;i++)if(g->eps[i].transfer_started)
		if((r=dwc3_end_transfer_locked(&g->eps[i],true))!=0)return r;
	dwc3_ep0_clear_trbs_locked(g);
	dwc3_ep0_prepare_trb_locked(g,0,g->control_dma,sizeof(*g->control),DWC3_TRBCTL_CONTROL_SETUP,false);
	g->ep0_state=DWC3_EP0_SETUP;
	g->ep0_delayed_status=false;
	g->ep0_completing_delayed=false;
	g->ep0_internal=false;
	g->ep0_internal_out=false;
	g->pending_test_mode_valid=false;
	out->not_ready=false;
	g->eps[1].not_ready=false;
	r=dwc3_ep0_start_transfer_locked(g,false);
	if(r)g->ep0_state=DWC3_EP0_UNCONNECTED;
	return r;
}

size_t dwc3_ep0_request_actual_locked(dwc3_gadget*g,dwc3_request*request){
	size_t original=request->transfer_length;
	size_t residue;
	if(!request||!request->data_trbs)return 0;
	mem_barrier();
	residue=g->ep0_trbs[0].size&DWC3_TRB_SIZE_MASK;
	for(unsigned i=0;i<request->total_trbs&&i<2U;i++)
		g->ep0_trbs[i].ctrl&=~DWC3_TRB_CTRL_HWO;
	return original-MIN(original,residue);
}

int dwc3_ep0_prepare_data_locked(dwc3_gadget*g,dwc3_request*request,bool internal){
	bool direction_in=g->ep0_expect_in;
	dwc3_ep*physical=&g->eps[direction_in?1U:0U];
	dma_addr_t dma;
	size_t length;
	int r;
	if(internal){
		length=direction_in?g->ep0_internal_length:g->ep0_host_length;
		dma=g->setup_dma+DWC3_SETUP_RESPONSE_OFFSET;
	}else{
		if(!request)RET(EINVAL);
		if(!direction_in&&request->request.length<g->ep0_host_length)
			RET(EMSGSIZE);
		length=direction_in?MIN(request->request.length,g->ep0_host_length):
			g->ep0_host_length;
		request->transfer_length=length;
		dma=request->request.length?request->request.dma:g->bounce_dma;
	}
	if(length>DWC3_TRB_SIZE_MASK)RET(EMSGSIZE);
	if(physical->transfer_started)RET(EBUSY);
	r=dwc3_ep0_prepare_data_trbs_locked(
		g,request,internal,direction_in,length,dma
	);
	if(r)return r;
	r=dwc3_ep0_start_transfer_locked(g,direction_in);
	if(!r){
		g->ep0_state=DWC3_EP0_DATA;
		g->ep0_internal=internal;
		g->ep0_internal_out=internal&&!direction_in;
		if(request)request->started=true;
	}
	return r;
}

int dwc3_ep0_prepare_data_trbs_locked(
	dwc3_gadget*g,dwc3_request*request,bool internal,
	bool direction_in,size_t length,dma_addr_t dma
){
	size_t extra=0;
	bool zlp=direction_in&&length&&!(length%g->eps[0].desired_packet)&&
		(internal?length<g->ep0_host_length:request->request.zero);
	if(length&&!direction_in&&(length%g->eps[0].desired_packet))
		extra=g->eps[0].desired_packet-(length%g->eps[0].desired_packet);
	if(extra>DWC3_BOUNCE_SIZE)RET(EOVERFLOW);
	dwc3_ep0_clear_trbs_locked(g);
	dwc3_ep0_prepare_trb_locked(g,0,dma,length,DWC3_TRBCTL_CONTROL_DATA,extra||zlp);
	if(extra)dwc3_ep0_prepare_trb_locked(g,1,g->bounce_dma,extra,DWC3_TRBCTL_CONTROL_DATA,false);
	else if(zlp)dwc3_ep0_prepare_trb_locked(g,1,g->bounce_dma,0,DWC3_TRBCTL_CONTROL_DATA,false);
	if(request){
		request->transfer_length=length;
		request->data_trbs=1;
		request->total_trbs=extra||zlp?2U:1U;
		request->direction_in=direction_in;
	}
	return 0;
}

bool dwc3_ep0_status_direction(const dwc3_gadget*g){
	if(g->ep0_three_stage)return !g->ep0_expect_in;
	return true;
}

int dwc3_ep0_start_status_locked(dwc3_gadget*g){
	bool direction_in=dwc3_ep0_status_direction(g);
	dwc3_ep*physical=&g->eps[direction_in?1U:0U];
	uint32_t type=g->ep0_three_stage?DWC3_TRBCTL_CONTROL_STATUS3:
		DWC3_TRBCTL_CONTROL_STATUS2;
	if(physical->transfer_started)return 0;
	dwc3_ep0_clear_trbs_locked(g);
	dwc3_ep0_prepare_trb_locked(g,0,g->ep0_trbs_dma,0,type,false);
	g->eps[direction_in?1U:0U].not_ready=false;
	return dwc3_ep0_start_transfer_locked(g,direction_in);
}

int dwc3_ep0_cancel_request_locked(dwc3_gadget*g,int status,dwc3_request**head,dwc3_request**tail){
	dwc3_request*request=g->ep0_request;
	size_t actual=0;
	int r;
	if(!request)return 0;
	if(request->started){
		dwc3_ep*physical=&g->eps[request->direction_in?1U:0U];
		if((r=dwc3_end_transfer_locked(physical,true))!=0)return r;
		actual=dwc3_ep0_request_actual_locked(g,request);
	}
	g->ep0_request=NULL;
	request->started=false;
	dwc3_complete_append(head,tail,request,status,actual);
	return 0;
}

int dwc3_ep0_stall_and_restart_locked(dwc3_gadget*g,dwc3_request**head,dwc3_request**tail){
	int r,first=0;
	for(unsigned i=0;i<2U;i++)if(g->eps[i].transfer_started&&(r=dwc3_end_transfer_locked(&g->eps[i],true))!=0&&!first)first=r;
	r=dwc3_ep0_cancel_request_locked(g,g->connected?ECONNRESET:ESHUTDOWN,head,tail);
	if(r&&!first)first=r;
	r=dwc3_dep_command_locked(&g->eps[0],DWC3_DEPCMD_SETSTALL,0,0,0);
	if(r&&!first)first=r;
	g->pending_test_mode_valid=false;
	g->ep0_delayed_status=false;
	g->ep0_completing_delayed=false;
	g->ep0_internal=false;
	g->ep0_internal_out=false;
	g->setup_generation++;
	if(!first&&(r=dwc3_ep0_arm_setup_locked(g))!=0)first=r;
	return first;
}

int dwc3_ep0_reset_locked(dwc3_gadget*g,bool preserve_setup,dwc3_request**head,dwc3_request**tail){
	if(preserve_setup&&!g->ep0_request)return 0;
	return dwc3_ep0_stall_and_restart_locked(g,head,tail);
}

static int dwc3_ep0_enable_op(
	usb_ep*ep,
	const usb_endpoint_descriptor*desc,
	const usb_ss_endpoint_comp_descriptor*comp_desc
){
	(void)ep;(void)desc;(void)comp_desc;
	RET(EINVAL);
}

static int dwc3_ep0_disable_op(usb_ep*ep){
	(void)ep;
	RET(EINVAL);
}

static int dwc3_ep0_queue_op(usb_ep*usb_ep,usb_request*usb_request){
	dwc3_ep*ep=dwc3_ep_from_usb(usb_ep);
	dwc3_request*request=dwc3_request_from_usb(usb_request);
	dwc3_gadget*g=ep?ep->gadget:NULL;
	unsigned generation;
	bool abort_delayed=false,data,status,direction_in;
	uintn_t flags;
	int r=0;
	if(unlikely(!g||!request||request->dep!=ep||ep->physical!=0U))RET(EINVAL);
	flags=spinlock_lock_irqsave(&g->lock);
	data=g->ep0_state==DWC3_EP0_DATA;
	status=!usb_request->length&&(g->ep0_delayed_status||
		(g->ep0_state==DWC3_EP0_STATUS&&!g->ep0_three_stage));
	direction_in=g->ep0_expect_in;
	generation=g->setup_generation;
	if(
		!g->active||g->stopping||!g->running||!g->connected||
		g->ep0_request||(!data&&!status)
	)r=data||status||g->ep0_delayed_status?EBUSY:ESHUTDOWN;
	spinlock_unlock_irqrestore(&g->lock,flags);
	if(r)return r;
	if(data&&(r=dwc3_map_request(&g->eps[direction_in?1U:0U],request,direction_in))!=0)return r;
	flags=spinlock_lock_irqsave(&g->lock);
	if(generation!=g->setup_generation||!g->active||g->stopping||g->ep0_request){
		r=ESHUTDOWN;
		goto fail;
	}
	g->ep0_request=request;
	request->transfer_length=0;
	request->data_trbs=0;
	request->total_trbs=0;
	request->started=false;
	if(data)r=dwc3_ep0_prepare_data_locked(g,request,false);
	else if(g->ep0_delayed_status){
		g->ep0_delayed_status=false;
		g->ep0_completing_delayed=true;
		if(g->ep0_state==DWC3_EP0_STATUS&&g->eps[dwc3_ep0_status_direction(g)?1U:0U].not_ready)
			r=dwc3_ep0_start_status_locked(g);
		if(r){
			g->ep0_completing_delayed=false;
			abort_delayed=true;
		}
	}
	if(r)g->ep0_request=NULL;
fail:
	spinlock_unlock_irqrestore(&g->lock,flags);
	if(r&&data)dwc3_unmap_request(g,request);
	if(abort_delayed)(void)usb_gadget_complete_delayed_status(&g->gadget,r);
	return r;
}

static int dwc3_ep0_dequeue_op(usb_ep*usb_ep,usb_request*usb_request){
	dwc3_ep*ep=dwc3_ep_from_usb(usb_ep);
	dwc3_request*request=dwc3_request_from_usb(usb_request);
	dwc3_gadget*g=ep?ep->gadget:NULL;
	dwc3_request*done=NULL,*tail=NULL;
	uintn_t flags;
	bool cancelled=false;
	int r=0;
	if(unlikely(!g||!request||request->dep!=ep))RET(EINVAL);
	flags=spinlock_lock_irqsave(&g->lock);
	if(g->ep0_request!=request)r=ENOENT;
	else{
		cancelled=true;
		r=dwc3_ep0_cancel_request_locked(g,ECONNRESET,&done,&tail);
		g->setup_generation++;
		if(!r&&g->active&&g->running)r=dwc3_ep0_arm_setup_locked(g);
	}
	spinlock_unlock_irqrestore(&g->lock,flags);
	dwc3_finish_requests(g,done);
	if(cancelled)(void)usb_gadget_complete_delayed_status(&g->gadget,ECONNRESET);
	return r;
}

static int dwc3_ep0_set_halt_op(usb_ep*usb_ep,bool value){
	dwc3_ep*ep=dwc3_ep_from_usb(usb_ep);
	dwc3_gadget*g=ep?ep->gadget:NULL;
	dwc3_request*done=NULL,*tail=NULL;
	uintn_t flags;
	int r=0;
	if(unlikely(!g))RET(EINVAL);
	flags=spinlock_lock_irqsave(&g->lock);
	if(value)r=dwc3_ep0_stall_and_restart_locked(g,&done,&tail);
	spinlock_unlock_irqrestore(&g->lock,flags);
	dwc3_finish_requests(g,done);
	if(value)(void)usb_gadget_complete_delayed_status(&g->gadget,EPIPE);
	return r;
}

static int dwc3_ep0_set_wedge_op(usb_ep*usb_ep){
	return dwc3_ep0_set_halt_op(usb_ep,true);
}

const usb_ep_ops dwc3_ep0_ops={
	.enable=dwc3_ep0_enable_op,
	.disable=dwc3_ep0_disable_op,
	.alloc_request=dwc3_ep_alloc_request_op,
	.free_request=dwc3_ep_free_request_op,
	.queue=dwc3_ep0_queue_op,
	.dequeue=dwc3_ep0_dequeue_op,
	.set_halt=dwc3_ep0_set_halt_op,
	.set_wedge=dwc3_ep0_set_wedge_op,
	.fifo_status=dwc3_ep_fifo_status_op,
	.fifo_flush=dwc3_ep_fifo_flush_op,
};
