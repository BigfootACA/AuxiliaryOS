#define TAG "dwc3-gadget"
#include"gadget-controller.h"
#include<kernel/tty/serial.h>

const char*dwc3_dep_command_name(unsigned opcode){
	switch(opcode){
		case DWC3_DEPCMD_SETEPCONFIG:return"SetEpConfig";
		case DWC3_DEPCMD_SETTRANSFRESOURCE:return"SetTransferResource";
		case DWC3_DEPCMD_SETSTALL:return"SetStall";
		case DWC3_DEPCMD_CLEARSTALL:return"ClearStall";
		case DWC3_DEPCMD_STARTTRANSFER:return"StartTransfer";
		case DWC3_DEPCMD_UPDATETRANSFER:return"UpdateTransfer";
		case DWC3_DEPCMD_ENDTRANSFER:return"EndTransfer";
		case DWC3_DEPCMD_DEPSTARTCFG:return"StartConfig";
		default:return"Unknown";
	}
}

const char*dwc3_generic_command_name(unsigned opcode){
	switch(opcode){
		case DWC3_DGCMD_SET_PERIODIC_PAR:return"SetPeriodicParams";
		case DWC3_DGCMD_SELECTED_FIFO_FLUSH:return"FlushFifo";
		case DWC3_DGCMD_ALL_FIFO_FLUSH:return"FlushAllFifos";
		default:return"Unknown";
	}
}

bool dwc3_failure_log_allowed(dwc3_gadget*g){
	unsigned count=__atomic_add_fetch(&g->command_log_count,1,__ATOMIC_RELAXED);
	if(count<=DWC3_COMMAND_LOG_LIMIT||!(count%DWC3_COMMAND_LOG_INTERVAL))return true;
	__atomic_add_fetch(&g->command_log_suppressed,1,__ATOMIC_RELAXED);
	return false;
}

unsigned dwc3_failure_log_take_suppressed(dwc3_gadget*g){
	return __atomic_exchange_n(&g->command_log_suppressed,0,__ATOMIC_RELAXED);
}

static void dwc3_record_command_failure_locked(
	dwc3_gadget*g,dwc3_ep*ep,uint32_t command,
	uint32_t parameter0,uint32_t parameter1,uint32_t parameter2,
	uint32_t command_register,int status
){
	dwc3_command_failure*failure=&g->command_failure;
	failure->command=command;
	failure->parameter0=parameter0;
	failure->parameter1=parameter1;
	failure->parameter2=parameter2;
	failure->command_register=command_register;
	failure->dctl=dwc3_readl(g,DWC3_DCTL);
	failure->dsts=dwc3_readl(g,DWC3_DSTS);
	failure->gctl=dwc3_readl(g,DWC3_GCTL);
	failure->usb2phycfg=dwc3_readl(g,DWC3_GUSB2PHYCFG(0));
	failure->guctl=dwc3_readl(g,DWC3_GUCTL);
	failure->guctl1=dwc3_readl(g,DWC3_GUCTL1);
	failure->guctl2=dwc3_readl(g,DWC3_GUCTL2);
	failure->endpoint=ep?ep->physical:UINT8_MAX;
	failure->status=status;
	failure->valid=true;
	if(status==ETIMEDOUT&&!g->command_fault){
		g->command_fault=true;
		g->command_recovery_failed=false;
		if(g->event_worker)complete(&g->event_ready);
	}
}

void dwc3_report_command_failure(dwc3_gadget*g){
	dwc3_command_failure failure;
	char line[256];
	uintn_t flags;
	int length;
	if(unlikely(!g))return;
	flags=spinlock_lock_irqsave(&g->lock);
	failure=g->command_failure;
	g->command_failure.valid=false;
	spinlock_unlock_irqrestore(&g->lock,flags);
	if(!failure.valid)return;
	if(!dwc3_failure_log_allowed(g))return;
	if(failure.endpoint==UINT8_MAX){
		length=snprintf(
			line,sizeof(line),
			"ERROR: dwc3 %s(%#x) failed %s DGCMD %#x parameter %#x DCTL %#x DSTS %#x GCTL %#x GUCTL %#x/%#x/%#x GUSB2PHYCFG %#x\n",
			dwc3_generic_command_name(failure.command&0xfU),failure.command&0xfU,strerror(failure.status),
			failure.command_register,failure.parameter0,failure.dctl,failure.dsts,failure.gctl,
			failure.guctl,failure.guctl1,failure.guctl2,failure.usb2phycfg
		);
		if(length>0)(void)ramoops_write_atomic(line,MIN((size_t)length,sizeof(line)-1U));
		dev_error(
			g->dev,
			"DWC3 %s(%#x) generic command failed: %s DGCMD %#x parameter %#x DCTL %#x DSTS %#x GCTL %#x GUCTL %#x/%#x/%#x GUSB2PHYCFG %#x",
			dwc3_generic_command_name(failure.command&0xfU),failure.command&0xfU,strerror(failure.status),
			failure.command_register,failure.parameter0,failure.dctl,failure.dsts,failure.gctl,
			failure.guctl,failure.guctl1,failure.guctl2,failure.usb2phycfg
		);
		return;
	}
	length=snprintf(
		line,sizeof(line),
		"ERROR: dwc3 %s(%#x) failed %s ep %u DEPCMD %#x params %#x/%#x/%#x DCTL %#x DSTS %#x GCTL %#x GUCTL %#x/%#x/%#x GUSB2PHYCFG %#x\n",
		dwc3_dep_command_name(failure.command&0xfU),failure.command&0xfU,strerror(failure.status),
		(unsigned)failure.endpoint,failure.command_register,failure.parameter0,failure.parameter1,failure.parameter2,
		failure.dctl,failure.dsts,failure.gctl,failure.guctl,failure.guctl1,failure.guctl2,
		failure.usb2phycfg
	);
	if(length>0)(void)ramoops_write_atomic(line,MIN((size_t)length,sizeof(line)-1U));
	dev_error(
		g->dev,
		"DWC3 %s(%#x) command failed: ep %u %s DEPCMD %#x params %#x/%#x/%#x DCTL %#x DSTS %#x GCTL %#x GUCTL %#x/%#x/%#x GUSB2PHYCFG %#x",
		dwc3_dep_command_name(failure.command&0xfU),failure.command&0xfU,(unsigned)failure.endpoint,
		strerror(failure.status),failure.command_register,failure.parameter0,failure.parameter1,
		failure.parameter2,failure.dctl,failure.dsts,failure.gctl,failure.guctl,failure.guctl1,
		failure.guctl2,failure.usb2phycfg
	);
}

void dwc3_report_command_recovery(dwc3_gadget*g,int status,unsigned suppressed){
	char line[160];
	int length;
	if(unlikely(!g))return;
	if(status)length=snprintf(
		line,sizeof(line),"ERROR: dwc3 command recovery failed: %s suppressed %u\n",
		strerror(status),suppressed
	);
	else length=snprintf(
		line,sizeof(line),"dwc3 command recovery succeeded suppressed %u\n",
		suppressed
	);
	if(length>0)(void)ramoops_write_atomic(line,MIN((size_t)length,sizeof(line)-1U));
}

int dwc3_dep_command_locked(dwc3_ep*ep,uint32_t command,uint32_t parameter0,uint32_t parameter1,uint32_t parameter2){
	dwc3_gadget*g=ep->gadget;
	uint32_t value,saved_phy=0;
	unsigned opcode=command&0xfU;
	int r=0;
	if(g->command_fault&&!g->command_recovering)RET(ESHUTDOWN);
	if(unlikely(!g->active&&opcode!=DWC3_DEPCMD_DEPSTARTCFG&&opcode!=DWC3_DEPCMD_SETEPCONFIG&&opcode!=DWC3_DEPCMD_SETTRANSFRESOURCE))RET(ESHUTDOWN);
	g->command_failure.valid=false;
	if((g->gadget.speed<=USB_SPEED_HIGH||opcode==DWC3_DEPCMD_ENDTRANSFER)&&dwc3_offset_valid(g,DWC3_GUSB2PHYCFG(0))){
		value=dwc3_readl(g,DWC3_GUSB2PHYCFG(0));
		saved_phy=value&(
			DWC3_GUSB2PHYCFG_SUSPHY|DWC3_GUSB2PHYCFG_ENBLSLPM
		);
		if(saved_phy)dwc3_writel(g,DWC3_GUSB2PHYCFG(0),value&~saved_phy);
	}
	if(opcode==DWC3_DEPCMD_STARTTRANSFER||opcode==DWC3_DEPCMD_UPDATETRANSFER)mem_barrier();
	if(opcode==DWC3_DEPCMD_UPDATETRANSFER&&ep->type==USB_ENDPOINT_XFER_BULK){
		dwc3_writel(g,DWC3_DEPCMD(ep->physical),command);
		goto out;
	}
	dwc3_writel(g,DWC3_DEPCMDPAR0(ep->physical),parameter0);
	dwc3_writel(g,DWC3_DEPCMDPAR1(ep->physical),parameter1);
	dwc3_writel(g,DWC3_DEPCMDPAR2(ep->physical),parameter2);
	dwc3_writel(g,DWC3_DEPCMD(ep->physical),command|DWC3_DEPCMD_CMDACT);
	if(opcode==DWC3_DEPCMD_ENDTRANSFER&&!(command&DWC3_DEPCMD_CMDIOC))goto out;
	for(unsigned i=0;i<DWC3_COMMAND_RETRIES;i++){
		value=dwc3_readl(g,DWC3_DEPCMD(ep->physical));
		if(!(value&DWC3_DEPCMD_CMDACT))goto complete;
		cpu_relax();
	}
	r=ETIMEDOUT;
	dwc3_record_command_failure_locked(g,ep,command,parameter0,parameter1,parameter2,value,r);
	goto out;
complete:
	switch(DWC3_DEPCMD_STATUS(value)){
		case 0:break;
		case 1:r=EINVAL;break;
		case 2:r=EAGAIN;break;
		default:r=EIO;break;
	}
	if(r)dwc3_record_command_failure_locked(g,ep,command,parameter0,parameter1,parameter2,value,r);
	if(!r&&opcode==DWC3_DEPCMD_STARTTRANSFER){
		ep->resource_index=DWC3_DEPCMD_GET_RSC_IDX(value);
	}
out:
	if (opcode == DWC3_DEPCMD_ENDTRANSFER)
		usleep(1000);
	if(saved_phy){
		value=dwc3_readl(g,DWC3_GUSB2PHYCFG(0));
		dwc3_writel(g,DWC3_GUSB2PHYCFG(0),value|saved_phy);
	}
	return r;
}

int dwc3_generic_command_locked(dwc3_gadget*g,uint32_t command,uint32_t parameter){
	uint32_t value;
	if(g->command_fault&&!g->command_recovering)RET(ESHUTDOWN);
	g->command_failure.valid=false;
	dwc3_writel(g,DWC3_DGCMDPAR,parameter);
	dwc3_writel(g,DWC3_DGCMD,command|DWC3_DGCMD_CMDACT);
	for(unsigned i=0;i<DWC3_COMMAND_RETRIES;i++){
		value=dwc3_readl(g,DWC3_DGCMD);
		if(!(value&DWC3_DGCMD_CMDACT)){
			if(DWC3_DGCMD_STATUS(value)){
				dwc3_record_command_failure_locked(g,NULL,command,parameter,0,0,value,EIO);
				return EIO;
			}
			return 0;
		}
		cpu_relax();
	}
	dwc3_record_command_failure_locked(g,NULL,command,parameter,0,0,value,ETIMEDOUT);
	RET(ETIMEDOUT);
}

int dwc3_start_configuration_locked(dwc3_gadget*g,unsigned index){
	int r;
	if(index!=0U&&index!=2U)RET(EINVAL);
	for (unsigned int i = index; i < g->num_eps; i++) {
		if (g->eps[i].active || g->eps[i].transfer_started || g->eps[i].pending_head)
			return EBUSY;
		if (index && g->eps[i].transfer_fault)
			return EIO;
	}
	r=dwc3_dep_command_locked(&g->eps[0],DWC3_DEPCMD_DEPSTARTCFG|DWC3_DEPCMD_PARAM(index),0,0,0);
	if(r)return r;
	for(unsigned i=index;i<g->num_eps;i++){
		g->eps[i].resource_allocated=false;
		g->eps[i].resource_index=0;
		g->eps[i].transfer_started=false;
		if (!index) {
			g->eps[i].transfer_fault = false;
			g->eps[i].restart_pending = false;
		}
		if(index)g->eps[i].hw_enabled=false;
	}
	return 0;
}

void dwc3_init_trb_ring(dwc3_ep*ep){
	dwc3_trb*link;
	if(!ep->trbs)return;
	ep->next_trb=0;
	memzero(ep->trbs,sizeof(*ep->trbs)*DWC3_TRB_COUNT);
	link=&ep->trbs[DWC3_TRB_COUNT-1U];
	link->bpl=dwc3_dma_low(ep->trbs_dma);
	link->bph=dwc3_dma_high(ep->trbs_dma);
	link->ctrl=DWC3_TRBCTL_LINK|DWC3_TRB_CTRL_HWO;
}

int dwc3_set_transfer_resource_locked(dwc3_ep*ep){
	int r;
	if(ep->resource_allocated)return 0;
	r=dwc3_dep_command_locked(ep,DWC3_DEPCMD_SETTRANSFRESOURCE,DWC3_DEPXFERCFG_NUM_XFER_RES(1),0,0);
	if(!r)ep->resource_allocated=true;
	return r;
}

static unsigned dwc3_endpoint_interval(const dwc3_ep*ep,uint8_t type,uint8_t interval){
	if(!interval)return 1U;
	if(type==USB_ENDPOINT_XFER_INT&&ep->gadget->gadget.speed==USB_SPEED_FULL)
		return interval;
	return 1U<<MIN((unsigned)interval-1U,15U);
}

bool dwc3_finite_transfer(uint8_t type, bool streams)
{
	return !streams && (type == USB_ENDPOINT_XFER_BULK ||
			    type == USB_ENDPOINT_XFER_INT);
}

int dwc3_hw_enable_ep_locked(
	dwc3_ep*ep,
	const usb_endpoint_descriptor*desc,
	const usb_ss_endpoint_comp_descriptor*comp_desc,
	uint32_t action
){
	dwc3_gadget*g=ep->gadget;
	uint16_t packet=usb_get_le16(&desc->wMaxPacketSize)&0x7ffU;
	uint8_t type=desc->bmAttributes&USB_ENDPOINT_XFERTYPE_MASK;
	uint32_t parameter0,parameter1;
	unsigned stream_bits=0,interval_m1=0;
	int r;
	if (ep->transfer_fault)
		return EIO;
	if(unlikely(!packet||type>USB_ENDPOINT_XFER_INT))RET(EINVAL);
	if(comp_desc&&type==USB_ENDPOINT_XFER_BULK){
		stream_bits=comp_desc->bmAttributes&0x1fU;
		if(stream_bits>16U||(stream_bits&&type!=USB_ENDPOINT_XFER_BULK))
			RET(EINVAL);
	}
	parameter0=DWC3_DEPCFG_EP_TYPE(type)|DWC3_DEPCFG_MAX_PACKET(packet)|action;
	if(ep->direction_in)parameter0|=DWC3_DEPCFG_FIFO_NUMBER(ep->physical>>1);
	if(comp_desc)parameter0|=DWC3_DEPCFG_BURST_SIZE(comp_desc->bMaxBurst);
	parameter1=DWC3_DEPCFG_EP_NUMBER(ep->physical);
	if (ep->physical <= 1U || stream_bits)
		parameter1 |= DWC3_DEPCFG_XFER_COMPLETE_EN;
	if (ep->physical > 1U)
		parameter1 |= DWC3_DEPCFG_XFER_IN_PROGRESS_EN;
	if(ep->physical<=1U||type==USB_ENDPOINT_XFER_ISOC)
		parameter1|=DWC3_DEPCFG_XFER_NOT_READY_EN;
	if(desc->bInterval){
		interval_m1=MIN((unsigned)desc->bInterval-1U,13U);
		parameter1|=DWC3_DEPCFG_BINTERVAL_M1(interval_m1);
	}
	if(stream_bits)parameter1|=DWC3_DEPCFG_STREAM_CAPABLE|
		DWC3_DEPCFG_XFER_COMPLETE_EN|DWC3_DEPCFG_STREAM_EVENT_EN;
	if(comp_desc)ep->desired_burst=comp_desc->bMaxBurst;
	if((r=dwc3_resize_tx_fifo_locked(ep,desc))!=0)return r;
	if((r=dwc3_dep_command_locked(ep,DWC3_DEPCMD_SETEPCONFIG,parameter0,parameter1,0))!=0)return r;
	if((r=dwc3_set_transfer_resource_locked(ep))!=0)return r;
	dwc3_writel(g,DWC3_DALEPENA,dwc3_readl(g,DWC3_DALEPENA)|DWC3_DALEPENA_EP(ep->physical));
	ep->desired_packet=packet;
	ep->type=type;
	ep->desired_burst=comp_desc?comp_desc->bMaxBurst:0;
	if(type==USB_ENDPOINT_XFER_ISOC&&comp_desc)
		ep->desired_mult=(uint8_t)((comp_desc->bmAttributes&3U)+1U);
	else if(type==USB_ENDPOINT_XFER_ISOC||type==USB_ENDPOINT_XFER_INT)
		ep->desired_mult=(uint8_t)(((usb_get_le16(&desc->wMaxPacketSize)>>11)&
			3U)+1U);
	else ep->desired_mult=1U;
	ep->stream_bits=stream_bits;
	ep->stream_capable=stream_bits!=0;
	ep->interval=dwc3_endpoint_interval(ep,type,desc->bInterval);
	ep->hw_enabled=true;
	if(ep->physical>1U)dwc3_init_trb_ring(ep);
	return 0;
}

int dwc3_end_transfer_locked(dwc3_ep*ep,bool force){
	uint32_t command;
	int r;
	if(!ep->transfer_started)return 0;
	if(ep->resource_index==UINT_MAX)RET(EIO);
	/* Finish synchronously before callbacks can reuse the transfer resource. */
	command = DWC3_DEPCMD_ENDTRANSFER | DWC3_DEPCMD_PARAM(ep->resource_index);
	if(force)command|=DWC3_DEPCMD_HIPRI_FORCERM;
	r=dwc3_dep_command_locked(ep,command,0,0,0);
	if(!r){
		ep->transfer_started=false;
		ep->resource_index=0;
		if (dwc3_finite_transfer(ep->type, ep->stream_capable)) {
			ep->restart_pending = true;
			if (ep->gadget->event_worker)
				complete(&ep->gadget->event_ready);
		}
		return 0;
	}
	return r;
}

static size_t dwc3_data_trb_limit(const dwc3_ep*ep,const dwc3_request*request){
	size_t hint=request->request.max_segment;
	if(ep->stream_capable&&ep->direction_in&&hint&&hint<=DWC3_TRB_SIZE_MASK&&
	   ep->desired_packet&&!(hint%ep->desired_packet))return hint;
	return DWC3_TRB_SIZE_MASK;
}

int dwc3_prepare_request_trbs_locked(dwc3_ep*ep,dwc3_request*request,unsigned frame){
	dwc3_gadget*g=ep->gadget;
	size_t remaining=request->transfer_length,offset=0;
	size_t limit=dwc3_data_trb_limit(ep,request);
	unsigned data_count,total,index=0;
	bool needs_in_zlp,needs_out_short;
	bool extra=false;
	if(!remaining&&!request->direction_in){
		data_count=0;
		extra=true;
	}else if(!remaining)data_count=1;
	else{
		uint64_t value=(uint64_t)remaining/limit;
		if(remaining%limit)value++;
		if(value>DWC3_TRB_USABLE)RET(EMSGSIZE);
		data_count=(unsigned)value;
	}
	needs_in_zlp=remaining&&request->direction_in&&request->request.zero&&!(remaining%ep->desired_packet);
	needs_out_short=remaining&&!request->direction_in&&(remaining%ep->desired_packet);
	if(!extra&&ep->type!=USB_ENDPOINT_XFER_ISOC&&(needs_in_zlp||needs_out_short))
		extra=true;
	total=data_count+(extra?1U:0U);
	if(total>DWC3_TRB_USABLE)RET(EMSGSIZE);
	if(ep->transfer_started){
		if(total!=1U||ep->type!=USB_ENDPOINT_XFER_BULK||ep->stream_capable)RET(EINVAL);
		index=ep->next_trb;
	}else dwc3_init_trb_ring(ep);
	request->first_trb=index;
	for(unsigned i=0;i<data_count;i++){
		dwc3_trb*trb=&ep->trbs[index];
		size_t amount=MIN(remaining,limit);
		dma_addr_t dma=request->request.length?request->request.dma+offset:
			g->bounce_dma;
		uint32_t control;
		trb->size=0;
		if(ep->type==USB_ENDPOINT_XFER_ISOC){
			control=i?DWC3_TRBCTL_ISOCHRONOUS:
				DWC3_TRBCTL_ISOCHRONOUS_FIRST|
				DWC3_TRB_CTRL_SID_SOFN(frame);
			if(!i&&g->gadget.speed==USB_SPEED_HIGH){
				unsigned mult=2U;
				if(request->transfer_length<=2U*ep->desired_packet)mult--;
				if(request->transfer_length<=ep->desired_packet)mult--;
				trb->size|=DWC3_TRB_SIZE_PCM1(mult);
			}
		}else control=DWC3_TRBCTL_NORMAL;
		if(ep->stream_capable)control|=
			DWC3_TRB_CTRL_SID_SOFN(request->request.stream_id);
		if(!request->direction_in){
			if(!ep->stream_capable)control|=DWC3_TRB_CTRL_CSP;
			if(request->request.short_not_ok)control|=DWC3_TRB_CTRL_ISP_IMI;
		}
		if(ep->stream_capable&&g->mst_capable)control|=DWC3_TRB_CTRL_CSP;
		if(i+1U<data_count||extra)control|=DWC3_TRB_CTRL_CHN;
		else{
			control|=DWC3_TRB_CTRL_IOC;
			if(ep->stream_capable&&!g->mst_capable)control|=DWC3_TRB_CTRL_LST;
		}
		trb->bpl=dwc3_dma_low(dma);
		trb->bph=dwc3_dma_high(dma);
		trb->size|=(uint32_t)amount;
		trb->ctrl=control;
		mem_barrier();
		trb->ctrl=control|DWC3_TRB_CTRL_HWO;
		offset+=amount;
		remaining-=amount;
		index++;
	}
	if(extra){
		dwc3_trb*trb=&ep->trbs[index];
		size_t amount=0;
		if(!request->direction_in)
			amount=ep->desired_packet-(request->transfer_length%ep->desired_packet);
		trb->bpl=dwc3_dma_low(g->bounce_dma);
		trb->bph=dwc3_dma_high(g->bounce_dma);
		trb->size=(uint32_t)amount;
		trb->ctrl=DWC3_TRBCTL_NORMAL|DWC3_TRB_CTRL_IOC;
		if(ep->stream_capable&&!g->mst_capable)trb->ctrl|=DWC3_TRB_CTRL_LST;
		if(!request->direction_in&&!ep->stream_capable)trb->ctrl|=DWC3_TRB_CTRL_CSP;
		if(!request->direction_in&&request->request.short_not_ok)
			trb->ctrl|=DWC3_TRB_CTRL_ISP_IMI;
		if(ep->stream_capable&&g->mst_capable)trb->ctrl|=DWC3_TRB_CTRL_CSP;
		mem_barrier();
		trb->ctrl|=DWC3_TRB_CTRL_HWO;
	}
	request->data_trbs=data_count;
	request->total_trbs=total;
	return 0;
}

int dwc3_start_request_locked(dwc3_ep*ep,dwc3_request*request){
	uint32_t command=DWC3_DEPCMD_STARTTRANSFER;
	unsigned frame=0;
	int r;
	if(ep->type==USB_ENDPOINT_XFER_ISOC){
		if(!ep->not_ready)return 0;
		frame=(ep->frame_number+MAX((unsigned)ep->interval,1U))&0x3fffU;
		if(ep->interval>1U)frame&=~((unsigned)ep->interval-1U);
		command|=DWC3_DEPCMD_PARAM(frame);
	}else if(ep->stream_capable)
		command|=DWC3_DEPCMD_PARAM(request->request.stream_id);
	request->transfer_length=request->request.length;
	if(ep->transfer_started){
		/* Keep the live ring for ordinary single-TRB bulk transfers. */
		if(!request->transfer_length||request->transfer_length>DWC3_TRB_SIZE_MASK||
		   (!ep->direction_in&&request->transfer_length%ep->desired_packet)||
		   (ep->direction_in&&request->request.zero&&!(request->transfer_length%ep->desired_packet)))
			return dwc3_end_transfer_locked(ep,true);
		command=DWC3_DEPCMD_UPDATETRANSFER|DWC3_DEPCMD_PARAM(ep->resource_index);
	}
	if((r=dwc3_prepare_request_trbs_locked(ep,request,frame))!=0)return r;
	for(unsigned retry=0;;retry++){
		r=dwc3_dep_command_locked(ep,command,dwc3_dma_high(ep->trbs_dma),dwc3_dma_low(ep->trbs_dma),0);
		if(r!=EAGAIN||ep->type!=USB_ENDPOINT_XFER_ISOC||retry>=3U)break;
		frame=(frame+MAX((unsigned)ep->interval,1U))&0x3fffU;
		command=(command&0xffffU)|DWC3_DEPCMD_PARAM(frame);
		dwc3_prepare_request_trbs_locked(ep,request,frame);
	}
	if(r){
		for(unsigned i=0;i<request->total_trbs;i++)ep->trbs[request->first_trb+i].ctrl&=
			~DWC3_TRB_CTRL_HWO;
		request->data_trbs=request->total_trbs=0;
		return r;
	}
	dwc3_pending_remove(ep,request);
	ep->active=request;
	request->started=true;
	ep->transfer_started=true;
	ep->not_ready=false;
	return 0;
}

int dwc3_start_next_locked(dwc3_ep*ep){
	if (ep->active || !ep->pending_head || ep->ep.halted || !ep->hw_enabled ||
	    ep->transfer_fault || ep->restart_pending ||
	    ep->gadget->link_state == DWC3_LINK_STATE_U3 ||
	    __atomic_load_n(&ep->gadget->event_fault, __ATOMIC_ACQUIRE))
		return 0;
	return dwc3_start_request_locked(ep,ep->pending_head);
}

size_t dwc3_request_actual_locked(dwc3_ep*ep,dwc3_request*request){
	size_t remaining=request->transfer_length,actual=0;
	size_t limit=dwc3_data_trb_limit(ep,request);
	mem_barrier();
	for(unsigned i=0;i<request->data_trbs;i++){
		size_t original=MIN(remaining,limit);
		dwc3_trb*trb=&ep->trbs[request->first_trb+i];
		size_t residue=trb->size&DWC3_TRB_SIZE_MASK;
		actual+=original-MIN(original,residue);
		remaining-=original;
		trb->ctrl&=~DWC3_TRB_CTRL_HWO;
	}
	for(unsigned i=request->data_trbs;i<request->total_trbs;i++)
		ep->trbs[request->first_trb+i].ctrl&=~DWC3_TRB_CTRL_HWO;
	return MIN(actual,request->request.length);
}

int dwc3_detach_endpoint_locked(dwc3_ep*ep,int status,dwc3_request**head,dwc3_request**tail){
	dwc3_request*request,*next;
	int r=0;
	if(ep->transfer_started&&(r=dwc3_end_transfer_locked(ep,true))!=0)goto pending;
	if((request=ep->active)){
		size_t actual=dwc3_request_actual_locked(ep,request);
#ifdef CONFIG_SELFTEST
		if(ep->relay_owner==request){
			ep->relay_owner=NULL;
			ep->relay_complete=false;
		}
#endif
		ep->active=NULL;
		request->started=false;
		dwc3_complete_append(head,tail,request,status,actual);
	}
pending:
	for(request=ep->pending_head;request;request=next){
		next=request->next;
		request->next=NULL;
		dwc3_complete_append(head,tail,request,status,0);
	}
	ep->pending_head=ep->pending_tail=NULL;
	if(!r){
		ep->transfer_started=false;
		ep->resource_index=0;
	}
	ep->not_ready=false;
	return r;
}

int dwc3_detach_all_locked(dwc3_gadget*g,int status,dwc3_request**head,dwc3_request**tail){
	int first=dwc3_ep0_cancel_request_locked(g,status,head,tail),r;
	for(unsigned i=0;i<g->num_eps;i++)if(
		(r=dwc3_detach_endpoint_locked(&g->eps[i],status,head,tail))!=0&&
		!first)first=r;
	return first;
}

int dwc3_detach_non_ep0_locked(dwc3_gadget*g,int status,dwc3_request**head,dwc3_request**tail){
	int first=0,r;
	for(unsigned i=2;i<g->num_eps;i++)if(
		(r=dwc3_detach_endpoint_locked(&g->eps[i],status,head,tail))!=0&&!first
	)first=r;
	return first;
}

void dwc3_force_detach_all_locked(dwc3_gadget*g,dwc3_request**head,dwc3_request**tail){
	dwc3_request*request;
	if(g->ep0_request){
		request=g->ep0_request;
		g->ep0_request=NULL;
		request->started=false;
		dwc3_complete_append(head,tail,request,ESHUTDOWN,dwc3_ep0_request_actual_locked(g,request));
	}
	for(unsigned i=0;i<g->num_eps;i++){
		dwc3_ep*ep=&g->eps[i];
		if(ep->active){
			request=ep->active;
#ifdef CONFIG_SELFTEST
		if(ep->relay_owner==request){
				ep->relay_owner=NULL;
				ep->relay_complete=false;
			}
#endif
			ep->active=NULL;
			request->started=false;
			dwc3_complete_append(head,tail,request,ESHUTDOWN,dwc3_request_actual_locked(ep,request));
		}
		for(request=ep->pending_head;request;request=request->next){
			request->started=false;
			dwc3_complete_append(head,tail,request,ESHUTDOWN,0);
		}
		ep->pending_head=ep->pending_tail=NULL;
		ep->transfer_started=false;
		ep->resource_index=0;
		ep->not_ready=false;
	}
}

void dwc3_kick_pending_locked(dwc3_ep*ep,dwc3_request**head,dwc3_request**tail){
	while(!ep->active&&ep->pending_head){
		dwc3_request*request=ep->pending_head;
		int r=dwc3_start_next_locked(ep);
		if(!r)return;
		dwc3_pending_remove(ep,request);
		dwc3_complete_append(head,tail,request,r,0);
	}
}

int dwc3_validate_endpoint_config(
	dwc3_ep*ep,
	const usb_endpoint_descriptor*desc,
	const usb_ss_endpoint_comp_descriptor*comp_desc
){
	uint16_t packet,raw_packet;
	uint8_t address,type;
	unsigned stream_bits=0;
	if(unlikely(!ep||!desc))RET(EINVAL);
	address=desc->bEndpointAddress;
	type=desc->bmAttributes&USB_ENDPOINT_XFERTYPE_MASK;
	raw_packet=usb_get_le16(&desc->wMaxPacketSize);
	packet=raw_packet&0x7ffU;
	if(address!=((ep->physical>>1)|(ep->direction_in?USB_DIR_IN:0))||type==USB_ENDPOINT_XFER_CONTROL||!packet||packet>1024U)RET(EINVAL);
	if(comp_desc){
		if(comp_desc->bMaxBurst>15U)RET(EINVAL);
		stream_bits=type==USB_ENDPOINT_XFER_BULK?
			(comp_desc->bmAttributes&0x1fU):0;
		if(stream_bits>16U||(stream_bits&&type!=USB_ENDPOINT_XFER_BULK))
			RET(EINVAL);
		if(type==USB_ENDPOINT_XFER_ISOC&&((comp_desc->bmAttributes&3U)+1U)>3U)RET(EINVAL);
	}
	if((type==USB_ENDPOINT_XFER_ISOC||type==USB_ENDPOINT_XFER_INT)&&((raw_packet>>11)&3U)>2U)RET(EINVAL);
	return 0;
}

void dwc3_cache_endpoint_config(
	dwc3_ep*ep,
	const usb_endpoint_descriptor*desc,
	const usb_ss_endpoint_comp_descriptor*comp_desc
){
	ep->desired_packet=usb_get_le16(&desc->wMaxPacketSize)&0x7ffU;
	ep->type=desc->bmAttributes&USB_ENDPOINT_XFERTYPE_MASK;
	ep->desired_burst=comp_desc?comp_desc->bMaxBurst:0;
	if(ep->type==USB_ENDPOINT_XFER_ISOC&&comp_desc)
		ep->desired_mult=(uint8_t)((comp_desc->bmAttributes&3U)+1U);
	else if(ep->type==USB_ENDPOINT_XFER_ISOC||ep->type==USB_ENDPOINT_XFER_INT)
		ep->desired_mult=(uint8_t)(((usb_get_le16(&desc->wMaxPacketSize)>>11)&
			3U)+1U);
	else ep->desired_mult=1U;
	ep->stream_bits=comp_desc&&ep->type==USB_ENDPOINT_XFER_BULK?
		(comp_desc->bmAttributes&0x1fU):0;
	ep->stream_capable=ep->stream_bits!=0;
	ep->interval=dwc3_endpoint_interval(ep,ep->type,desc->bInterval);
}

int dwc3_ep_enable_op(
	usb_ep*usb_ep,
	const usb_endpoint_descriptor*desc,
	const usb_ss_endpoint_comp_descriptor*comp_desc
){
	dwc3_ep*ep=dwc3_ep_from_usb(usb_ep);
	dwc3_gadget*g=ep?ep->gadget:NULL;
	uintn_t flags;
	int r=0;
	if(unlikely(!g||ep->physical<=1U))RET(EINVAL);
	if((r=dwc3_validate_endpoint_config(ep,desc,comp_desc))!=0)return r;
	flags=spinlock_lock_irqsave(&g->lock);
	if(ep->configured)r=EALREADY;
	else if(g->destroying)r=ENODEV;
	else if(g->active&&(r=dwc3_hw_enable_ep_locked(ep,desc,comp_desc,DWC3_DEPCFG_ACTION_INIT))!=0);
	else dwc3_cache_endpoint_config(ep,desc,comp_desc);
	if(!r)ep->configured=true;
	spinlock_unlock_irqrestore(&g->lock,flags);
	return r;
}

int dwc3_ep_disable_op(usb_ep*usb_ep){
	dwc3_ep*ep=dwc3_ep_from_usb(usb_ep);
	dwc3_gadget*g=ep?ep->gadget:NULL;
	dwc3_request*done=NULL,*tail=NULL;
	uintn_t flags;
	int r=0;
	if(unlikely(!g||ep->physical<=1U))RET(EINVAL);
	flags=spinlock_lock_irqsave(&g->lock);
	if(!ep->configured)goto out;
	if(ep->active&&(r=dwc3_end_transfer_locked(ep,true))!=0)goto out;
	if((r=dwc3_detach_endpoint_locked(ep,ESHUTDOWN,&done,&tail))!=0)
		goto out;
	if(ep->hw_enabled){
		dwc3_writel(g,DWC3_DALEPENA,dwc3_readl(g,DWC3_DALEPENA)&~DWC3_DALEPENA_EP(ep->physical));
		ep->hw_enabled=false;
	}
	ep->configured=false;
	ep->resource_allocated=false;
	ep->stream_capable=false;
	ep->stream_bits=0;
out:
	spinlock_unlock_irqrestore(&g->lock,flags);
	dwc3_finish_requests(g,done);
	return r;
}

usb_request*dwc3_ep_alloc_request_op(usb_ep*usb_ep){
	dwc3_ep*ep=dwc3_ep_from_usb(usb_ep);
	dwc3_request*request;
	if(unlikely(!ep||!ep->gadget))return PSETERR(EINVAL);
	if(unlikely(!(request=zalloc(sizeof(*request)))))return PSETERR(ENOMEM);
	request->dep=ep;
	request->request.dma=UINT64_MAX;
	return &request->request;
}

void dwc3_ep_free_request_op(usb_ep*usb_ep,usb_request*usb_request){
	dwc3_request*request=dwc3_request_from_usb(usb_request);
	dwc3_gadget*g;
	int r,deferred;
	if(!usb_ep||!request||request->dep!=dwc3_ep_from_usb(usb_ep)||usb_request->queued)return;
	g=request->dep->gadget;
	{
		uintn_t flags=spinlock_lock_irqsave(&g->lock);
		bool deferred = request->dma_deferred || request->dma_retiring;
		spinlock_unlock_irqrestore(&g->lock,flags);
		if(deferred)return;
	}
	deferred=dwc3_retry_deferred_dma(g);
	if((r=dwc3_free_request_bounce(g,request))){
		dwc3_defer_request_dma(g,request);
		dev_warn(g->dev,"DWC3 request DMA retirement failed: %s",strerror(r));
		return;
	}
	free(request);
	if(deferred)dev_warn(g->dev,"DWC3 deferred DMA retirement failed: %s",strerror(deferred));
}
