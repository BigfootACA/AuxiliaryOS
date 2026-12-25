#define TAG "dwc3-gadget"
#include"gadget-controller.h"
#include<kernel/time/timer.h>
#include<kernel/core/boot.h>

static void dwc3_ep0_handle_setup_event(dwc3_gadget*g){
	usb_ctrlrequest control;
	dwc3_setup_result result={0};
	dwc3_request*done=NULL,*tail=NULL;
	uint8_t*response=g->setup_buffer+DWC3_SETUP_RESPONSE_OFFSET;
	unsigned generation;
	uintn_t flags;
	bool internal_response=false,protocol_halt,config_trace;
	int r;
	spinlock_lock(&g->gadget.state_lock);
	internal_response=g->gadget.delayed_status_pending;
	spinlock_unlock(&g->gadget.state_lock);
	if(internal_response)
		(void)usb_gadget_complete_delayed_status(&g->gadget,ECONNRESET);
	internal_response=false;
	flags=spinlock_lock_irqsave(&g->lock);
	g->eps[0].transfer_started=false;
	g->eps[0].resource_index=0;
	if(!g->active||g->stopping||g->ep0_state!=DWC3_EP0_SETUP){
		spinlock_unlock_irqrestore(&g->lock,flags);
		return;
	}
	mem_barrier();
	memcpy(&control,g->control,sizeof(control));
	if(g->setup_trace_count<12U){
		dev_debug(
			g->dev,
			"DWC3 EP0 setup %u: type %#x request %#x value %#x index %#x length %u TRB size %#x control %#x",
			g->setup_trace_count,
			control.bRequestType,control.bRequest,
			usb_get_le16(&control.wValue),usb_get_le16(&control.wIndex),
			usb_get_le16(&control.wLength),g->ep0_trbs[0].size,g->ep0_trbs[0].ctrl
		);
		g->setup_trace_count++;
	}
	g->setup_generation++;
	generation=g->setup_generation;
	g->pending_test_mode_valid=false;
	g->ep0_delayed_status=false;
	g->ep0_completing_delayed=false;
	g->ep0_host_length=usb_get_le16(&control.wLength);
	g->ep0_expect_in=(control.bRequestType&USB_DIR_IN)!=0;
	g->ep0_three_stage=g->ep0_host_length!=0;
	config_trace=boot_serial_ramoops_trace_enabled()&&
		control.bRequestType==(USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_DEVICE)&&
		control.bRequest==USB_REQ_SET_CONFIGURATION;
	protocol_halt=(control.bRequestType&USB_TYPE_MASK)==USB_TYPE_STANDARD&&
		(control.bRequestType&USB_RECIP_MASK)==USB_RECIP_ENDPOINT&&
		(control.bRequest==USB_REQ_CLEAR_FEATURE||control.bRequest==USB_REQ_SET_FEATURE)&&usb_get_le16(&control.wValue)==USB_ENDPOINT_HALT;
	r=0;
	if(g->ep0_request)r=dwc3_ep0_cancel_request_locked(g,ECONNRESET,&done,&tail);
	if(!r)r=dwc3_ep0_handle_special_locked(g,&control,&result);
	spinlock_unlock_irqrestore(&g->lock,flags);
	if(config_trace)dev_info(g->dev,"boot progress: USB SET_CONFIGURATION %u hardware stage returned %d",
		usb_get_le16(&control.wValue),r);
	dwc3_finish_requests(g,done);
	flags=spinlock_lock_irqsave(&g->lock);
	if(generation!=g->setup_generation||!g->active||g->stopping||!g->running||!g->connected||!g->bound){
		spinlock_unlock_irqrestore(&g->lock,flags);
		return;
	}
	g->ep0_state=g->ep0_three_stage?DWC3_EP0_DATA:DWC3_EP0_STATUS;
	if(!r&&result.dispatch&&protocol_halt){
		g->protocol_halt=true;
		g->protocol_halt_value=control.bRequest==USB_REQ_SET_FEATURE;
		g->protocol_halt_address=(uint8_t)usb_get_le16(&control.wIndex);
	}
	spinlock_unlock_irqrestore(&g->lock,flags);
	if(!r&&result.dispatch){
		r=usb_gadget_dispatch_setup(
			&g->gadget,
			&control,
			response,
			DWC3_SETUP_BUFFER_SIZE-DWC3_SETUP_RESPONSE_OFFSET,
			&result.response_length,
			&internal_response
		);
	}
	if(config_trace)dev_info(g->dev,"boot progress: USB SET_CONFIGURATION dispatch returned %d",r);
	if(g->setup_trace_count<=12U&&result.dispatch)
		dev_verbose(
			g->dev,
			"DWC3 EP0 setup result: status %d response %u internal %u",
			r,(unsigned)result.response_length,(unsigned)internal_response
		);
	if(result.dispatch)result.internal=internal_response;
	flags=spinlock_lock_irqsave(&g->lock);
	g->protocol_halt=false;
	if(generation!=g->setup_generation||!g->active||g->stopping||!g->running||!g->connected||!g->bound){
		spinlock_unlock_irqrestore(&g->lock,flags);
		return;
	}
	if(r==USB_GADGET_DELAYED_STATUS){
		if(g->ep0_three_stage)r=EINVAL;
		else{
			g->ep0_delayed_status=true;
			r=0;
		}
	}
	if(r){
		(void)dwc3_ep0_stall_and_restart_locked(g,&done,&tail);
		spinlock_unlock_irqrestore(&g->lock,flags);
		dwc3_finish_requests(g,done);
		return;
	}
	if(result.receive_sel){
		g->ep0_internal_length=6U;
		g->ep0_expect_in=false;
		r=dwc3_ep0_prepare_data_locked(g,NULL,true);
	}else if(result.internal&&g->ep0_three_stage){
		if(!g->ep0_expect_in)r=EINVAL;
		else{
			g->ep0_internal_length=result.response_length;
			r=dwc3_ep0_prepare_data_locked(g,NULL,true);
		}
	}
	if(r)(void)dwc3_ep0_stall_and_restart_locked(g,&done,&tail);
	spinlock_unlock_irqrestore(&g->lock,flags);
	dwc3_finish_requests(g,done);
}
static int dwc3_ep0_apply_sel_locked(dwc3_gadget*g){
	const uint8_t*timing=g->setup_buffer+DWC3_SETUP_RESPONSE_OFFSET;
	unsigned parameter=0;
	uint16_t u2pel=(uint16_t)timing[4]|((uint16_t)timing[5]<<8);
	uint32_t dctl=dwc3_readl(g,DWC3_DCTL);
	if(dctl&DWC3_DCTL_INITU2ENA)parameter=u2pel;
	if(dctl&DWC3_DCTL_INITU1ENA)parameter=timing[1];
	if(parameter>125U)parameter=0;
	return dwc3_generic_command_locked(g,DWC3_DGCMD_SET_PERIODIC_PAR,parameter);
}
static void dwc3_ep0_endpoint_event(dwc3_gadget*g,unsigned physical,unsigned event,unsigned status,unsigned parameters){
	dwc3_request*done=NULL,*tail=NULL;
	bool setup=false,complete_delayed=false,unknown=false;
	int delayed_status=0;
	uintn_t flags;
	int r=0,completion_status=0;
	flags=spinlock_lock_irqsave(&g->lock);
	if(!g->active||g->stopping||physical>1U){
		spinlock_unlock_irqrestore(&g->lock,flags);
		return;
	}
	switch(event){
		case DWC3_DEPEVT_XFERCOMPLETE:
			if(!g->eps[physical].transfer_started)break;
			if(g->ep0_state==DWC3_EP0_SETUP&&!(status&DWC3_DEPEVT_STATUS_BUSERR)&&
				(__atomic_load_n(&g->ep0_trbs[0].ctrl,__ATOMIC_ACQUIRE)&DWC3_TRB_CTRL_HWO)){
				if(g->stale_setup_count<8U){
					dev_debug(
						g->dev,
						"DWC3 stale SETUP TRB: ep %u status %#x",
						physical, status);
					g->stale_setup_count++;
				}
				break;
			}
			g->eps[physical].transfer_started=false;
			g->eps[physical].resource_index=0;
			if(g->ep0_state==DWC3_EP0_SETUP){
				if(physical||(status&DWC3_DEPEVT_STATUS_BUSERR))
					r=dwc3_ep0_stall_and_restart_locked(g,&done,&tail);
				else{
					setup=true;
					/* the host enumerates: no soft reconnect */
					dwc3_setup_watch_seen_locked(g);
				}
				break;
			}
			if(g->ep0_state==DWC3_EP0_DATA){
				unsigned trb_status=DWC3_TRB_SIZE_STATUS(g->ep0_trbs[0].size);
				if(physical!=(g->ep0_expect_in?1U:0U)){
					r=dwc3_ep0_stall_and_restart_locked(g,&done,&tail);
					break;
				}
				if(status&DWC3_DEPEVT_STATUS_BUSERR)completion_status=EIO;
				else if(trb_status==DWC3_TRBSTS_SETUP_PENDING){
					completion_status=ECONNRESET;
				}
				if(g->ep0_internal){
					if(g->ep0_internal_out&&!completion_status)
						completion_status=dwc3_ep0_apply_sel_locked(g);
					g->ep0_internal=false;
					g->ep0_internal_out=false;
				}else if(g->ep0_request){
					dwc3_request*request=g->ep0_request;
					size_t actual=dwc3_ep0_request_actual_locked(g,request);
					if(!completion_status&&request->direction_in&&actual<request->transfer_length)
						completion_status=EREMOTEIO;
					else if(!completion_status&&(status&DWC3_DEPEVT_STATUS_SHORT)&&request->request.short_not_ok&&actual<request->transfer_length)
						completion_status=EREMOTEIO;
					g->ep0_request=NULL;
					request->started=false;
					dwc3_complete_append(&done,&tail,request,completion_status,actual);
				}else completion_status=EPROTO;
				g->ep0_state=DWC3_EP0_STATUS;
				if(completion_status){
					if(trb_status==DWC3_TRBSTS_SETUP_PENDING){
						g->setup_generation++;
						r=dwc3_ep0_arm_setup_locked(g);
					}else (void)dwc3_ep0_stall_and_restart_locked(g,&done,&tail);
					break;
				}
			}else if(g->ep0_state==DWC3_EP0_STATUS){
				unsigned trb_status=DWC3_TRB_SIZE_STATUS(g->ep0_trbs[0].size);
				bool setup_pending=trb_status==DWC3_TRBSTS_SETUP_PENDING;
				if(physical!=(dwc3_ep0_status_direction(g)?1U:0U)){
					r=dwc3_ep0_stall_and_restart_locked(g,&done,&tail);
					break;
				}
				if(status&DWC3_DEPEVT_STATUS_BUSERR)completion_status=EIO;
				else if(setup_pending)completion_status=ECONNRESET;
				if(g->ep0_request){
					dwc3_request*request=g->ep0_request;
					g->ep0_request=NULL;
					request->started=false;
					dwc3_complete_append(&done,&tail,request,completion_status,0);
				}
				if(completion_status){
					g->pending_test_mode_valid=false;
					complete_delayed=g->ep0_completing_delayed;
					delayed_status=completion_status;
					g->ep0_delayed_status=false;
					g->ep0_completing_delayed=false;
					g->setup_generation++;
					if(setup_pending){
						r=dwc3_ep0_arm_setup_locked(g);
					}else r=dwc3_ep0_stall_and_restart_locked(g,&done,&tail);
					break;
				}
				if(g->pending_test_mode_valid){
					uint32_t dctl=dwc3_readl(g,DWC3_DCTL)&
						~DWC3_DCTL_TSTCTRL_MASK;
					dwc3_writel(g,DWC3_DCTL,dctl|DWC3_DCTL_TSTCTRL(g->pending_test_mode));
					g->pending_test_mode_valid=false;
				}
				complete_delayed=g->ep0_completing_delayed;
				g->ep0_delayed_status=false;
				g->ep0_completing_delayed=false;
				g->setup_generation++;
				r=dwc3_ep0_arm_setup_locked(g);
			}
			break;
		case DWC3_DEPEVT_XFERINPROGRESS:break;
		case DWC3_DEPEVT_XFERNOTREADY:
			if(g->ep0_state==DWC3_EP0_DATA&&(status&3U)==DWC3_DEPEVT_CTRL_DATA){
				if(physical!=(g->ep0_expect_in?1U:0U))
					r=dwc3_ep0_stall_and_restart_locked(g,&done,&tail);
			}else if(g->ep0_state==DWC3_EP0_STATUS&&(status&3U)==DWC3_DEPEVT_CTRL_STATUS){
				bool expected=dwc3_ep0_status_direction(g);
				if(physical!=(expected?1U:0U))
					r=dwc3_ep0_stall_and_restart_locked(g,&done,&tail);
				else{
					g->eps[physical].not_ready=true;
					if(!g->ep0_delayed_status||g->ep0_request)
						r=dwc3_ep0_start_status_locked(g);
				}
			}
			break;
		case DWC3_DEPEVT_EPCMDCMPLT:
			if(((parameters>>8)&0xfU)==DWC3_DEPCMD_ENDTRANSFER){
				g->eps[physical].transfer_started=false;
				g->eps[physical].resource_index=0;
			}
			break;
		case DWC3_DEPEVT_RXTXFIFOEVT:
		case DWC3_DEPEVT_STREAMEVT:break;
		default:unknown=true;break;
	}
	spinlock_unlock_irqrestore(&g->lock,flags);
	if(r&&!setup){
		dwc3_report_command_failure(g);
		if(dwc3_failure_log_allowed(g))
			dev_warn(g->dev,"EP0 event handling failed: %s",strerror(r));
	}
	if(unknown&&dwc3_failure_log_allowed(g))dev_warn(g->dev,"unknown EP0 event %u",event);
	dwc3_finish_requests(g,done);
	if(complete_delayed)(void)usb_gadget_complete_delayed_status(&g->gadget,delayed_status);
	if(setup)dwc3_ep0_handle_setup_event(g);
}
static void dwc3_move_stream_request_first_locked(dwc3_ep*ep,unsigned stream){
	dwc3_request*request,*previous=NULL;
	for(request=ep->pending_head;request;request=request->next){
		if(request->request.stream_id==stream)break;
		previous=request;
	}
	if(!request||!previous)return;
	previous->next=request->next;
	if(ep->pending_tail==request)ep->pending_tail=previous;
	request->next=ep->pending_head;
	ep->pending_head=request;
}
static void dwc3_normal_endpoint_event(dwc3_gadget*g,unsigned physical,unsigned event,unsigned status,unsigned parameters){
	dwc3_ep*ep;
	dwc3_request*done=NULL,*tail=NULL;
	uintn_t flags;
	bool fifo=false,unknown=false,keep_resource=false;
	int completion_status=0,r=0;
	flags=spinlock_lock_irqsave(&g->lock);
	if(!g->active||g->stopping||physical>=g->num_eps){
		spinlock_unlock_irqrestore(&g->lock,flags);
		return;
	}
	ep=&g->eps[physical];
	switch(event){
		case DWC3_DEPEVT_XFERCOMPLETE:
		case DWC3_DEPEVT_XFERINPROGRESS:
			if(!ep->active)break;
#ifdef CONFIG_SELFTEST
			if(ep->relay_owner==ep->active){
				if(!ep->relay_complete)break;
				ep->relay_owner=NULL;
				ep->relay_complete=false;
			}
#endif
			if ((status & DWC3_DEPEVT_STATUS_BUSERR) &&
			    dwc3_finite_transfer(ep->type, ep->stream_capable))
				ep->transfer_fault = true;
			if(event==DWC3_DEPEVT_XFERINPROGRESS&&ep->transfer_started){
				dwc3_request*req=ep->active;
				dwc3_trb*trb=&ep->trbs[req->first_trb];
				mem_barrier();
				keep_resource=ep->type==USB_ENDPOINT_XFER_BULK&&!ep->stream_capable&&
					(status&DWC3_DEPEVT_STATUS_IOC)&&!ep->transfer_fault&&
					req->total_trbs==1U&&req->data_trbs==1U&&
					!(status&(DWC3_DEPEVT_STATUS_SHORT|DWC3_DEPEVT_STATUS_BUSERR))&&
					!(trb->ctrl&DWC3_TRB_CTRL_HWO)&&!(trb->size&DWC3_TRB_SIZE_MASK);
				if(!keep_resource&&(r=dwc3_end_transfer_locked(ep,true))!=0)break;
			}
			if ((status & DWC3_DEPEVT_STATUS_BUSERR) || ep->transfer_fault)
				completion_status = EIO;
			else if(ep->type==USB_ENDPOINT_XFER_ISOC&&(status&DWC3_DEPEVT_STATUS_MISSED_ISOC))completion_status=EXDEV;
			{
				dwc3_request*request=ep->active;
				size_t actual=dwc3_request_actual_locked(ep,request);
				if (!completion_status && request->request.short_not_ok &&
				    actual < request->transfer_length &&
				    ((status & DWC3_DEPEVT_STATUS_SHORT) ||
				     dwc3_finite_transfer(ep->type, ep->stream_capable)))
					completion_status=EREMOTEIO;
				ep->active=NULL;
#ifdef CONFIG_SELFTEST
				if(ep->relay_owner==request){
					ep->relay_owner=NULL;
					ep->relay_complete=false;
				}
#endif
				if(keep_resource)
					ep->next_trb=(request->first_trb+1U)%DWC3_TRB_USABLE;
				else{
					ep->transfer_started=false;
					ep->resource_index=0;
				}
				request->started=false;
				dwc3_complete_append(&done,&tail,request,completion_status,actual);
			}
			if (ep->transfer_fault)
				r = dwc3_detach_endpoint_locked(ep, EIO, &done, &tail);
			else
				dwc3_kick_pending_locked(ep, &done, &tail);
			break;
		case DWC3_DEPEVT_XFERNOTREADY:
			ep->not_ready=true;
			ep->frame_number=parameters;
			if(ep->type==USB_ENDPOINT_XFER_ISOC)
					dwc3_kick_pending_locked(ep,&done,&tail);
			break;
		case DWC3_DEPEVT_STREAMEVT:
			if(ep->stream_capable&&(status==DWC3_DEPEVT_STREAM_FOUND||status==DWC3_DEPEVT_STREAM_NOTFOUND)){
				dwc3_move_stream_request_first_locked(ep,parameters);
				dwc3_kick_pending_locked(ep,&done,&tail);
			}
			break;
		case DWC3_DEPEVT_EPCMDCMPLT:
			if(((parameters>>8)&0xfU)==DWC3_DEPCMD_ENDTRANSFER){
				ep->transfer_started=false;
				ep->resource_index=0;
			}
			break;
		case DWC3_DEPEVT_RXTXFIFOEVT:
			fifo=true;break;
		default:unknown=true;break;
	}
	spinlock_unlock_irqrestore(&g->lock,flags);
	if(r){
		dwc3_report_command_failure(g);
		if(dwc3_failure_log_allowed(g))
			dev_warn(g->dev,"endpoint event failed on %s: %s",ep->name,strerror(r));
	}
	if(fifo&&dwc3_failure_log_allowed(g))dev_warn(g->dev,"FIFO event on %s",ep->name);
	if(unknown&&dwc3_failure_log_allowed(g))
		dev_warn(g->dev,"unknown endpoint event %u on %s",event,ep->name);
	dwc3_finish_requests(g,done);
}
void dwc3_process_event(dwc3_gadget*g,uint32_t raw){
	__atomic_add_fetch(&g->event_count_total,1,__ATOMIC_RELAXED);
	if(g->event_trace_count<24U){
		uint32_t dsts=dwc3_readl(g,DWC3_DSTS);
		dev_debug(
			g->dev,
			"DWC3 event raw %#x device %u endpoint %u event %u status %u parameter %#x DSTS %#x link %u USB%u speed %u",
			raw,raw&1U,(raw>>1)&0x1fU,(raw>>(raw&1U?8:6))&0xfU,
			(raw>>12)&0xfU,raw>>16,dsts,DWC3_DSTS_USBLNKST(dsts),
			DWC3_DSTS_CONNECTSPD(dsts)>=DWC3_DSTS_SUPERSPEED?3U:2U,
			DWC3_DSTS_CONNECTSPD(dsts)
		);
		g->event_trace_count++;
	}
	if(raw&1U){
		dwc3_device_event(g,(raw>>8)&0xfU,(raw>>16)&0x1ffU);
		return;
	}
	{
		unsigned physical=(raw>>1)&0x1fU;
		unsigned event=(raw>>6)&0xfU;
		unsigned status=(raw>>12)&0xfU;
		unsigned parameters=(raw>>16)&0xffffU;
		if(physical<=1U)dwc3_ep0_endpoint_event(g,physical,event,status,parameters);
		else dwc3_normal_endpoint_event(g,physical,event,status,parameters);
	}
}

static void dwc3_process_events(dwc3_gadget*g){
	unsigned count=g->event_count;
	if(g->event_overflow){
		if (g->event_overflow == g->expected_event_overflow)
			dev_verbose(g->dev, "expected event count overflow: %u", g->event_overflow);
		else
			dev_warn(g->dev, "event count overflow: %u", g->event_overflow);
		g->expected_event_overflow = 0;
		g->event_overflow=0;
	}
	while(count){
		uint32_t raw;
		mem_barrier();
		memcpy(&raw,g->event_cache+g->event_pos,sizeof(raw));
		g->event_pos=(g->event_pos+sizeof(raw))%DWC3_EVENT_BUFFER_SIZE;
		count-=sizeof(raw);
		dwc3_process_event(g,raw);
	}
	mem_barrier();
	g->event_count=0;
}

static void dwc3_mask_event_interrupt(dwc3_gadget*g){
	dwc3_writel(g,DWC3_GEVNTSIZ(0),DWC3_GEVNTSIZ_INTMASK|DWC3_GEVNTSIZ_SIZE(DWC3_EVENT_BUFFER_SIZE));
}

static void dwc3_unmask_event_interrupt(dwc3_gadget*g){
	dwc3_writel(g,DWC3_GEVNTSIZ(0),DWC3_GEVNTSIZ_SIZE(DWC3_EVENT_BUFFER_SIZE));
}

static bool dwc3_needs_event_moderation(const dwc3_gadget *g)
{
	/* STAR 9000961433: the event mask is ineffective on DWC_usb3 3.00a. */
	return dwc3_classic(g) && g->revision == 0x300aU &&
	       dwc3_offset_valid(g, DWC3_DEV_IMOD(0));
}

void dwc3_setup_event_moderation(dwc3_gadget *g)
{
	if (!dwc3_needs_event_moderation(g))
		return;
	dwc3_writel(g, DWC3_DEV_IMOD(0), DWC3_IMOD_INTERVAL);
	dwc3_writel(g, DWC3_GEVNTCOUNT(0), DWC3_GEVNTCOUNT_EHB);
}

static bool dwc3_capture_events_locked(dwc3_gadget *g)
{
	unsigned int count, amount;

	count = dwc3_readl(g, DWC3_GEVNTCOUNT(0)) & DWC3_GEVNTCOUNT_MASK;
	if (!count || __atomic_load_n(&g->event_fault, __ATOMIC_ACQUIRE))
		return false;
	dwc3_mask_event_interrupt(g);
	if (__atomic_exchange_n(&g->event_pending, true, __ATOMIC_ACQ_REL))
		return false;
	if (count > DWC3_EVENT_BUFFER_SIZE) {
		g->event_overflow = count;
		__atomic_store_n(&g->event_fault, true, __ATOMIC_RELEASE);
		return true;
	}
	mem_barrier();
	amount = MIN(count, DWC3_EVENT_BUFFER_SIZE - g->event_pos);
	memcpy(g->event_cache + g->event_pos, g->event_buffer + g->event_pos, amount);
	if (amount < count)
		memcpy(g->event_cache, g->event_buffer, count - amount);
	mem_barrier();
	g->event_count = count;
	dwc3_writel(g, DWC3_GEVNTCOUNT(0), count);
	return true;
}

static bool dwc3_worker_recover(dwc3_gadget*g){
	dwc3_request*done=NULL,*tail=NULL;
	unsigned suppressed;
	uintn_t flags;
	int r;
	if(!__atomic_load_n(&g->command_fault,__ATOMIC_ACQUIRE))return false;
	if(__atomic_load_n(&g->command_recovery_failed,__ATOMIC_ACQUIRE))return false;
	flags=spinlock_lock_irqsave(&g->lock);
	r=dwc3_recover_command_engine_locked(g,&done,&tail);
	spinlock_unlock_irqrestore(&g->lock,flags);
	dwc3_report_command_failure(g);
	dwc3_finish_requests(g,done);
	suppressed=dwc3_failure_log_take_suppressed(g);
	dwc3_report_command_recovery(g,r,suppressed);
	if(r){
		if(dwc3_failure_log_allowed(g))
			dev_error(g->dev,"DWC3 command recovery failed: %s",strerror(r));
		return false;
	}
	__atomic_store_n(&g->command_log_count,0,__ATOMIC_RELAXED);
	if(suppressed)dev_warn(g->dev,"DWC3 suppressed %u repeated failure messages",suppressed);
	usb_gadget_udc_reset(&g->gadget);
	return true;
}

#define DWC3_SS_TRAINING_POLL_MS 1000U
#define DWC3_SS_TRAINING_LIMIT_MS 3000U

static void dwc3_check_ss_training(dwc3_gadget *g)
{
	uintn_t flags = spinlock_lock_irqsave(&g->lock);
	uint64_t now;
	unsigned int link;
	int r = 0;

	if (!g->active || !g->running || g->connected || g->activating ||
	    g->stopping || g->ss_fallback || g->gadget.max_speed < USB_SPEED_SUPER ||
	    (g->vbus_reported && !g->vbus_active))
		goto clear;
	link = DWC3_DSTS_USBLNKST(dwc3_readl(g, DWC3_DSTS));
	if (link == DWC3_LINK_STATE_U0)
		goto clear;
	now = timer_read_milliseconds();
	if (!g->ss_training_started) {
		if (link == DWC3_LINK_STATE_POLLING || link == DWC3_LINK_STATE_COMPLIANCE ||
		    link == DWC3_LINK_STATE_SS_INACTIVE ||
		    (link == DWC3_LINK_STATE_RX_DET && g->vbus_active))
			g->ss_training_started = now;
		goto out;
	}
	if (now - g->ss_training_started < DWC3_SS_TRAINING_LIMIT_MS)
		goto out;

	r = dwc3_run_stop_locked(g, false);
	if (!r) {
		g->ss_fallback = true;
		dwc3_program_dcfg_locked(g);
		r = dwc3_run_stop_locked(g, true);
	}
clear:
	g->ss_training_started = 0;
out:
	spinlock_unlock_irqrestore(&g->lock, flags);
	if (r)
		dev_error(g->dev, "USB high-speed fallback failed: %s", strerror(r));
}

static int dwc3_event_worker(void *argument)
{
	dwc3_gadget *g = argument;

	for (;;) {
		int r;

		do {
			r = wait_for_completion_handoff_timeout(&g->event_ready,
								DWC3_SS_TRAINING_POLL_MS);
		} while (r == EINTR);
		if (__atomic_load_n(&g->event_stopping, __ATOMIC_ACQUIRE))
			break;
		if (r == ETIMEDOUT) {
			dwc3_check_ss_training(g);
			continue;
		}
		if (r)
			return r;
		for (;;) {
			dwc3_request *done = NULL, *tail = NULL;
			bool captured = false, ready;
			uintn_t flags;

			if (dwc3_worker_recover(g))
				continue;
			flags = spinlock_lock_irqsave(&g->event_lock);
			ready = __atomic_load_n(&g->event_pending, __ATOMIC_ACQUIRE);
			spinlock_unlock_irqrestore(&g->event_lock, flags);
			if (ready)
				dwc3_process_events(g);
			if (dwc3_worker_recover(g))
				continue;
			if (__atomic_load_n(&g->event_stopping, __ATOMIC_ACQUIRE))
				return 0;
			/* In the order of a restart, which empties the event buffer under both. */
			flags = spinlock_lock_irqsave(&g->lock);
			spinlock_lock(&g->event_lock);
			if (!ready && __atomic_load_n(&g->event_pending, __ATOMIC_ACQUIRE)) {
				spinlock_unlock(&g->event_lock);
				spinlock_unlock_irqrestore(&g->lock, flags);
				continue;
			}
			__atomic_store_n(&g->event_pending, false, __ATOMIC_RELEASE);
			/* Drain events that arrived while processing the captured batch. */
			if (!g->stopping)
				captured = dwc3_capture_events_locked(g);
			if (!captured && !__atomic_load_n(&g->event_fault, __ATOMIC_ACQUIRE)) {
				for (unsigned int i = 2; i < g->num_eps; i++) {
					dwc3_ep *ep = &g->eps[i];

					if (!ep->restart_pending)
						continue;
					ep->restart_pending = false;
					if (g->active && g->running && g->connected &&
					    !g->stopping)
						dwc3_kick_pending_locked(ep, &done, &tail);
				}
				if (!g->stopping &&
				    !__atomic_load_n(&g->event_stopping, __ATOMIC_ACQUIRE)) {
					dwc3_unmask_event_interrupt(g);
					if (ready && dwc3_needs_event_moderation(g)) {
						dwc3_writel(g, DWC3_GEVNTCOUNT(0), DWC3_GEVNTCOUNT_EHB);
						dwc3_writel(g, DWC3_DEV_IMOD(0), DWC3_IMOD_INTERVAL);
					}
					/* A pending event may not produce another IRQ edge. */
					captured = dwc3_capture_events_locked(g);
				}
			}
			spinlock_unlock(&g->event_lock);
			spinlock_unlock_irqrestore(&g->lock, flags);
			dwc3_finish_requests(g, done);
			if (!captured)
				break;
		}
	}
	return 0;
}

int dwc3_start_event_worker(dwc3_gadget*g){
	task*worker;
	int r;
	if(unlikely(!g))return EINVAL;
	if(g->event_worker)return 0;
	completion_reinit(&g->event_ready);
	__atomic_store_n(&g->event_stopping,false,__ATOMIC_RELEASE);
	worker=task_create_kernel_ex("dwc3-event",dwc3_event_worker,g,TASK_PRIORITY_HIGHEST,false);
	if(!worker)return errno?:ENOMEM;
	g->event_worker=worker;
	if((r=task_start(worker))!=0){
		g->event_worker=NULL;
		task_free(worker);
		return r;
	}
	complete(&g->event_ready);
	return 0;
}

int dwc3_stop_event_worker(dwc3_gadget*g){
	task*worker;
	int r;
	if(unlikely(!g))return EINVAL;
	worker=g->event_worker;
	if(!worker)return 0;
	__atomic_store_n(&g->event_stopping,true,__ATOMIC_RELEASE);
	complete_all(&g->event_ready);
	do{
		r=task_join(worker,NULL);
	}while(r==EINTR);
	if(r)return r;
	g->event_worker=NULL;
	__atomic_store_n(&g->event_pending,false,__ATOMIC_RELEASE);
	return 0;
}

bool dwc3_irq_handler(unsigned int irq, void *arg)
{
	dwc3_gadget *g = arg;
	uintn_t flags;
	bool captured;

	(void)irq;
	if (!g || !g->event_buffer || !g->event_cache)
		return false;
	__atomic_add_fetch(&g->irq_count,1,__ATOMIC_RELAXED);
	flags = spinlock_lock_irqsave(&g->event_lock);
	captured = dwc3_capture_events_locked(g);
	spinlock_unlock_irqrestore(&g->event_lock, flags);
	if (captured)
		complete(&g->event_ready);
	return true;
}
