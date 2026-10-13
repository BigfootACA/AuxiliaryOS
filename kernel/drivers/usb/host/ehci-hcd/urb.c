#define TAG "ehci-hcd"
#include"ehci-hcd.h"

static int ehci_iso_fill_itd(
	ehci_controller*ehci,usb_urb*urb,
	ehci_iso_transfer*transfer,ehci_bounce*bounce,unsigned index,
	unsigned target
){
	usb_iso_packet_descriptor*packet=&urb->iso_frame_desc[index];
	ehci_itd*itd=(ehci_itd*)((uint8_t*)transfer->block+
		(size_t)index*transfer->descriptor_size);
	dma_addr_t address=bounce->cpu?bounce->dma+packet->offset:0;
	dma_addr_t page=address&~(dma_addr_t)(PAGE_SIZE-1U),next_page=0;
	uint16_t raw=usb_get_le16(&urb->endpoint->desc.wMaxPacketSize);
	unsigned endpoint=urb->endpoint_address&USB_ENDPOINT_NUMBER_MASK;
	unsigned max_packet=raw&0x7ffU,mult=((raw>>11)&3U)+1U;
	uint32_t transaction;
	bool in=!!(urb->endpoint_address&USB_DIR_IN),cross=false;
	if(!max_packet||mult>3U||packet->length>0xfffU)RET(EINVAL);
	if(packet->length){
		dma_addr_t last=address+(dma_addr_t)packet->length-1U;
		cross=(last&~(dma_addr_t)(PAGE_SIZE-1U))!=page;
		if(cross)next_page=page+PAGE_SIZE;
	}
	itd->next=ehci_cpu_to_hc(ehci,EHCI_LINK_END);
	itd->buffer[0]=ehci_cpu_to_hc(ehci,(uint32_t)page|urb->dev->address|(endpoint<<8));
	itd->buffer_hi[0]=ehci_cpu_to_hc(ehci,(uint32_t)(page>>32));
	itd->buffer[1]=ehci_cpu_to_hc(ehci,(uint32_t)next_page|max_packet|(in?BIT(11):0));
	itd->buffer_hi[1]=ehci_cpu_to_hc(ehci,(uint32_t)(next_page>>32));
	itd->buffer[2]=ehci_cpu_to_hc(ehci,mult);
	transaction=EHCI_ITD_ACTIVE|EHCI_ITD_PAGE(0)|
		((uint32_t)packet->length<<16)|((uint32_t)address&(PAGE_SIZE-1U));
	if(index+1U==urb->number_of_packets)transaction|=EHCI_ITD_IOC;
	itd->transaction[target&7U]=ehci_cpu_to_hc(ehci,transaction);
	return 0;
}

static int ehci_iso_fill_sitd(
	ehci_controller*ehci,usb_urb*urb,
	ehci_iso_transfer*transfer,ehci_bounce*bounce,unsigned index,
	uint8_t hub,uint8_t port
){
	usb_iso_packet_descriptor*packet=&urb->iso_frame_desc[index];
	ehci_sitd*sitd=(ehci_sitd*)((uint8_t*)transfer->block+
		(size_t)index*transfer->descriptor_size);
	dma_addr_t address=bounce->cpu?bounce->dma+packet->offset:0;
	dma_addr_t second=(address+(dma_addr_t)packet->length)&
		~(dma_addr_t)(PAGE_SIZE-1U);
	unsigned endpoint=urb->endpoint_address&USB_ENDPOINT_NUMBER_MASK;
	unsigned chunks=(unsigned)((packet->length+187U)/188U);
	unsigned transactions=MAX(1U,chunks);
	uint32_t ep=urb->dev->address|(endpoint<<8)|((uint32_t)hub<<16)|
		((uint32_t)port<<24),uframe,results,buffer1=(uint32_t)second;
	bool in=!!(urb->endpoint_address&USB_DIR_IN);
	if(packet->length>0x3ffU||transactions>6U)RET(EINVAL);
	if(in){
		unsigned bits=MIN(transactions+2U,8U);
		uint32_t cmask=(((1U<<bits)-1U)<<2)&0xffU;
		ep|=BIT(31);
		uframe=BIT(0)|(cmask<<8);
	}else{
		uframe=(1U<<transactions)-1U;
		buffer1|=chunks|(chunks>1U?BIT(3):0);
	}
	results=EHCI_SITD_ACTIVE|((uint32_t)packet->length<<16);
	if(index+1U==urb->number_of_packets)results|=EHCI_SITD_IOC;
	sitd->next=ehci_cpu_to_hc(ehci,EHCI_LINK_END);
	sitd->fullspeed_ep=ehci_cpu_to_hc(ehci,ep);
	sitd->uframe=ehci_cpu_to_hc(ehci,uframe);
	sitd->results=ehci_cpu_to_hc(ehci,results);
	sitd->buffer[0]=ehci_cpu_to_hc(ehci,(uint32_t)address);
	sitd->buffer_hi[0]=ehci_cpu_to_hc(ehci,(uint32_t)(address>>32));
	sitd->buffer[1]=ehci_cpu_to_hc(ehci,buffer1);
	sitd->buffer_hi[1]=ehci_cpu_to_hc(ehci,(uint32_t)(second>>32));
	sitd->backpointer=ehci_cpu_to_hc(ehci,EHCI_LINK_END);
	return 0;
}

static int ehci_iso_build(ehci_controller*ehci,usb_urb*urb,ehci_bounce*bounce,ehci_iso_transfer*transfer){
	int64_t first,due;
	unsigned period,lead;
	uint8_t hub=0,port=0;
	bool high_speed=urb->dev->speed==USB_SPEED_HIGH;
	int r;
	if(!high_speed&&urb->dev->speed!=USB_SPEED_FULL)RET(ENOTSUP);
	if(!urb->dev->address||urb->dev->address>127U)RET(EINVAL);
	if(!high_speed&&(r=ehci_tt_info(ehci,urb->dev,&hub,&port))!=0)return r;
	if((r=ehci_iso_alloc_transfer(ehci,urb,transfer,high_speed))!=0)return r;
	if((r=ehci_iso_timing(ehci,urb,transfer,&first,&period,&lead))!=0)
		goto fail;
	for(unsigned i=0;i<urb->number_of_packets;i++){
		unsigned target;
		due=first+(int64_t)((uint64_t)i*period);
		if(due<(int64_t)lead){
			urb->iso_frame_desc[i].actual_length=0;
			urb->iso_frame_desc[i].status=EXDEV;
			continue;
		}
		if((uint64_t)due>=EHCI_ISO_UFRAMES-EHCI_ISO_MISSED_GRACE){
			r=EFBIG;
			goto fail;
		}
		transfer->due[i]=(uint64_t)due;
		transfer->scheduled++;
		target=(transfer->base_uframe+(unsigned)due)&EHCI_ISO_UFRAME_MASK;
		r=high_speed?ehci_iso_fill_itd(ehci,urb,transfer,bounce,i,target):
			ehci_iso_fill_sitd(ehci,urb,transfer,bounce,i,hub,port);
		if(r)goto fail;
	}
	return 0;
fail:
	ehci_iso_free_transfer(ehci,transfer);
	return r;
}

static int ehci_iso_retime_asap(ehci_controller*ehci,usb_urb*urb,ehci_iso_transfer*transfer){
	unsigned old_base=transfer->base_uframe;
	unsigned period=transfer->high_speed?urb->interval:urb->interval*8U;
	unsigned threshold=(ehci->hcc_params>>4)&0xfU;
	unsigned lead=MAX(threshold?threshold+1U:2U,16U);
	unsigned base,target,first;
	uint64_t last;
	if(!(urb->transfer_flags&USB_ISO_ASAP)||!transfer->scheduled)return 0;
	base=ehci_frame_index(ehci)&EHCI_ISO_UFRAME_MASK;
	target=(base+lead)&EHCI_ISO_UFRAME_MASK;
	if(!transfer->high_speed)target=(target+7U)&~7U;
	target&=EHCI_ISO_UFRAME_MASK;
	first=(target-base)&EHCI_ISO_UFRAME_MASK;
	if(first<lead)first+=EHCI_ISO_UFRAMES;
	last=(uint64_t)first+(uint64_t)(transfer->count-1U)*period;
	if(last>=EHCI_ISO_UFRAMES-EHCI_ISO_MISSED_GRACE)RET(EFBIG);
	for(unsigned i=0;i<transfer->count;i++)if(transfer->due[i]!=UINT64_MAX){
		uint64_t due=(uint64_t)first+(uint64_t)i*period;
		if(transfer->high_speed){
			ehci_itd*itd=(ehci_itd*)((uint8_t*)transfer->block+
				(size_t)i*transfer->descriptor_size);
			unsigned old_target=(old_base+(unsigned)transfer->due[i])&
				EHCI_ISO_UFRAME_MASK;
			unsigned new_target=(base+(unsigned)due)&EHCI_ISO_UFRAME_MASK;
			uint32_t transaction=itd->transaction[old_target&7U];
			itd->transaction[old_target&7U]=0;
			itd->transaction[new_target&7U]=transaction;
		}
		transfer->due[i]=due;
	}
	transfer->base_uframe=base;
	urb->start_frame=transfer->high_speed?target:target>>3;
	return 0;
}

static int ehci_iso_schedule_start(ehci_controller*ehci,usb_urb*urb,ehci_iso_transfer*transfer){
	uint32_t command,status;
	int r;
	if(!transfer->scheduled)return 0;
	if((r=ehci_iso_retime_asap(ehci,urb,transfer))!=0)return r;
	command=ehci_readl(ehci,EHCI_OP_COMMAND);
	status=ehci_readl(ehci,EHCI_OP_STATUS);
	if(command==UINT32_MAX||status==UINT32_MAX)RET(ENODEV);
	if((command&EHCI_CMD_PERIODIC_ENABLE)||(status&EHCI_STS_PERIODIC))RET(EBUSY);
	for(unsigned frame=0;frame<EHCI_PERIODIC_FRAMES;frame++)
		ehci->periodic[frame]=ehci_cpu_to_hc(ehci,ehci_periodic_end(ehci));
	for(unsigned i=0;i<transfer->count;i++)if(transfer->due[i]!=UINT64_MAX){
		unsigned target=(transfer->base_uframe+(unsigned)transfer->due[i])&
			EHCI_ISO_UFRAME_MASK;
		unsigned frame=target>>3;
		dma_addr_t dma=ehci_iso_descriptor_dma(transfer,i);
		uint32_t link=((uint32_t)dma&~0x1fU)|
			(transfer->high_speed?EHCI_LINK_ITD:EHCI_LINK_SITD);
		if(transfer->high_speed){
			ehci_itd*itd=(ehci_itd*)((uint8_t*)transfer->block+
				(size_t)i*transfer->descriptor_size);
			itd->next=ehci->periodic[frame];
		}else{
			ehci_sitd*sitd=(ehci_sitd*)((uint8_t*)transfer->block+
				(size_t)i*transfer->descriptor_size);
			sitd->next=ehci->periodic[frame];
		}
		ehci->periodic[frame]=ehci_cpu_to_hc(ehci,link);
	}
	dma_sync_single_for_device(ehci->dev,transfer->dma,transfer->block_size,DMA_BIDIRECTIONAL);
	dma_sync_single_for_device(ehci->dev,ehci->periodic_dma,PAGE_SIZE,DMA_TO_DEVICE);
	mem_barrier();
	transfer->linked=true;
	ehci_writel(ehci,EHCI_OP_COMMAND,command|EHCI_CMD_PERIODIC_ENABLE);
	return ehci_wait(ehci,EHCI_OP_STATUS,EHCI_STS_PERIODIC,EHCI_STS_PERIODIC,100);
}

static int ehci_iso_schedule_stop(ehci_controller*ehci,ehci_iso_transfer*transfer){
	uint32_t command;
	int r;
	if(!transfer->linked)return 0;
	command=ehci_readl(ehci,EHCI_OP_COMMAND);
	if(command==UINT32_MAX)RET(ENODEV);
	ehci_writel(ehci,EHCI_OP_COMMAND,command&~EHCI_CMD_PERIODIC_ENABLE);
	if((r=ehci_wait(ehci,EHCI_OP_STATUS,EHCI_STS_PERIODIC,0,100))!=0)
		return r;
	for(unsigned frame=0;frame<EHCI_PERIODIC_FRAMES;frame++)
		ehci->periodic[frame]=ehci_cpu_to_hc(ehci,ehci_periodic_end(ehci));
	dma_sync_single_for_device(ehci->dev,ehci->periodic_dma,PAGE_SIZE,DMA_TO_DEVICE);
	transfer->linked=false;
	return 0;
}

static void ehci_iso_itd_result(usb_urb*urb,unsigned index,uint32_t value){
	usb_iso_packet_descriptor*packet=&urb->iso_frame_desc[index];
	size_t actual=EHCI_ITD_LENGTH(value);
	bool in=!!(urb->endpoint_address&USB_DIR_IN);
	if(value&EHCI_ITD_BUFFER_ERROR)
		packet->status=in?ENOSR:ECOMM;
	else if(value&EHCI_ITD_BABBLE){
		packet->status=EOVERFLOW;
		actual=0;
	}
	else if(value&EHCI_ITD_TRANSACTION_ERROR)packet->status=EPROTO;
	else packet->status=0;
	if(actual>packet->length){
		packet->actual_length=0;
		packet->status=EOVERFLOW;
	}
	else packet->actual_length=actual;
}

static void ehci_iso_sitd_result(usb_urb*urb,unsigned index,uint32_t value){
	usb_iso_packet_descriptor*packet=&urb->iso_frame_desc[index];
	size_t residual=EHCI_SITD_LENGTH(value);
	bool in=!!(urb->endpoint_address&USB_DIR_IN);
	if(value&EHCI_SITD_BUFFER_ERROR)packet->status=in?ENOSR:ECOMM;
	else if(value&EHCI_SITD_BABBLE)packet->status=EOVERFLOW;
	else if(value&(EHCI_SITD_ERROR|EHCI_SITD_TRANSACTION_ERROR|
		EHCI_SITD_MISSED_MICROFRAME))packet->status=EPROTO;
	else packet->status=0;
	if(packet->status||residual>packet->length)packet->actual_length=0;
	else packet->actual_length=packet->length-residual;
	if(residual>packet->length)packet->status=EPROTO;
}

static unsigned ehci_iso_collect(
	ehci_controller*ehci,usb_urb*urb,ehci_iso_transfer*transfer,uint64_t progress,bool mark_missed
){
	unsigned done=0;
	dma_sync_single_for_cpu(ehci->dev,transfer->dma,transfer->block_size,DMA_BIDIRECTIONAL);
	for(unsigned i=0;i<transfer->count;i++){
		usb_iso_packet_descriptor*packet=&urb->iso_frame_desc[i];
		uint32_t value;
		if(packet->status!=EINPROGRESS){
			done++;
			continue;
		}
		if(transfer->due[i]==UINT64_MAX){
			packet->actual_length=0;
			packet->status=EXDEV;
			done++;
			continue;
		}
		if(transfer->high_speed){
			ehci_itd*itd=(ehci_itd*)((uint8_t*)transfer->block+
				(size_t)i*transfer->descriptor_size);
			unsigned target=(transfer->base_uframe+
				(unsigned)transfer->due[i])&EHCI_ISO_UFRAME_MASK;
			value=ehci_hc_to_cpu(ehci,itd->transaction[target&7U]);
			if(!(value&EHCI_ITD_ACTIVE)||value&(EHCI_ITD_BUFFER_ERROR|EHCI_ITD_BABBLE|EHCI_ITD_TRANSACTION_ERROR)){
				ehci_iso_itd_result(urb,i,value);
				done++;
			}
		}else{
			ehci_sitd*sitd=(ehci_sitd*)((uint8_t*)transfer->block+
				(size_t)i*transfer->descriptor_size);
			value=ehci_hc_to_cpu(ehci,sitd->results);
			if(
				!(value&EHCI_SITD_ACTIVE)||value&(EHCI_SITD_ERROR|EHCI_SITD_BUFFER_ERROR|EHCI_SITD_BABBLE|
				EHCI_SITD_TRANSACTION_ERROR|EHCI_SITD_MISSED_MICROFRAME)
			){
				ehci_iso_sitd_result(urb,i,value);
				done++;
			}
		}
		if(packet->status==EINPROGRESS&&mark_missed&&progress>transfer->due[i]+EHCI_ISO_MISSED_GRACE){
			packet->actual_length=0;
			packet->status=EXDEV;
			done++;
		}
	}
	return done;
}

static void ehci_iso_fail_pending(usb_urb*urb,int status){
	if(!status)status=EIO;
	for(unsigned i=0;i<urb->number_of_packets;i++)if(urb->iso_frame_desc[i].status==EINPROGRESS){
		urb->iso_frame_desc[i].actual_length=0;
		urb->iso_frame_desc[i].status=status;
	}
}

static void ehci_iso_discard_in(usb_urb*urb,int status){
	if(!status)status=EIO;
	for(unsigned i=0;i<urb->number_of_packets;i++){
		usb_iso_packet_descriptor*packet=&urb->iso_frame_desc[i];
		if(!packet->actual_length)continue;
		packet->actual_length=0;
		if(!packet->status)packet->status=status;
	}
}

static int ehci_iso_wait(ehci_controller*ehci,usb_urb*urb,ehci_iso_transfer*transfer){
	unsigned timeout=urb->timeout_ms?:USB_DEFAULT_TIMEOUT_MS;
	unsigned last=transfer->base_uframe;
	uint64_t progress=0;
	for(unsigned elapsed=0;elapsed<=timeout;elapsed++){
		unsigned now=ehci_frame_index(ehci)&
			EHCI_ISO_UFRAME_MASK;
		progress+=(now-last)&EHCI_ISO_UFRAME_MASK;
		last=now;
		if(!ehci->running)RET(EIO);
		if(ehci_iso_collect(ehci,urb,transfer,progress,true)==transfer->count)
			return 0;
		if(usb_urb_cancelled(urb))RET(ECANCELED);
		uint32_t status=ehci_readl(ehci,EHCI_OP_STATUS);
		if(status==UINT32_MAX)RET(ENODEV);
		if(status&EHCI_STS_FATAL){
			ehci->running=false;
			RET(EIO);
		}
		if(elapsed==timeout)break;
		usb_hcd_wait_event(&ehci->hcd,1);
	}
	RET(ETIMEDOUT);
}

int ehci_submit_iso(ehci_controller*ehci,usb_urb*urb){
	ehci_iso_transfer transfer;
	ehci_bounce bounce;
	bool in=!!(urb->endpoint_address&USB_DIR_IN),dma_safe=true;
	int r,stop_r=0;
	memzero(&transfer,sizeof(transfer));
	memzero(&bounce,sizeof(bounce));
	if((r=ehci_iso_bounce_map(ehci,urb,in,&bounce))!=0)return r;
	if((r=ehci_iso_build(ehci,urb,&bounce,&transfer))!=0)goto done;
	if(transfer.scheduled){
		r=ehci_iso_schedule_start(ehci,urb,&transfer);
		if(!r)r=ehci_iso_wait(ehci,urb,&transfer);
		stop_r=ehci_iso_schedule_stop(ehci,&transfer);
		if(stop_r){
			ehci->running=false;
			dma_safe=false;
			if(!r)r=stop_r;
		}
	}
	if(!dma_safe){
		ehci_iso_fail_pending(urb,r);
		if(in)ehci_iso_discard_in(urb,r);
		ehci_quarantine_iso(ehci,&transfer,&bounce);
		return r;
	}
	if(r){
		if(transfer.scheduled)
			(void)ehci_iso_collect(ehci,urb,&transfer,0,false);
		ehci_iso_fail_pending(urb,r);
	}
	ehci_iso_free_transfer(ehci,&transfer);
done:
	ehci_iso_bounce_unmap(ehci,urb,&bounce,in);
	return r;
}

static int ehci_submit_urb(usb_hcd*hcd,usb_urb*urb){
	ehci_controller*ehci=hcd?hcd->data:NULL;
	ehci_device_state*state;
	ehci_bounce bounce;
	ehci_transfer transfer;
	bool in,dma_safe=true;
	int r,stop_r;
	if(unlikely(!ehci||!urb||!ehci->running))RET(ENODEV);
	if(urb->type==USB_TRANSFER_ISOCHRONOUS)return ehci_submit_iso(ehci,urb);
	if(urb->type!=USB_TRANSFER_CONTROL&&urb->type!=USB_TRANSFER_BULK&&urb->type!=USB_TRANSFER_INTERRUPT)RET(ENOTSUP);
	if(unlikely(!(state=ehci_device_state_get(urb->dev,true))))RET(ENOMEM);
	in=urb->type==USB_TRANSFER_CONTROL?
		!!(urb->setup_packet.bRequestType&USB_DIR_IN):
		!!(urb->endpoint_address&USB_DIR_IN);
	if((r=ehci_bounce_map(ehci,urb,in,&bounce))!=0)return r;
	if((r=ehci_alloc_transfer(ehci,urb,&bounce,&transfer,state))!=0)goto done;
	if((r=ehci_schedule(ehci,&transfer,urb,true))==0)
		r=ehci_wait_transfer(ehci,&transfer,urb);
	stop_r=ehci_schedule(ehci,&transfer,urb,false);
	if(stop_r){
		ehci->running=false;
		dma_safe=false;
		if(!r)r=stop_r;
	}
	if(!dma_safe){
		urb->actual_length=0;
		ehci_quarantine_transfer(ehci,&transfer,&bounce);
		return r;
	}
	dma_sync_single_for_cpu(ehci->dev,transfer.dma,transfer.block_size,DMA_BIDIRECTIONAL);
	urb->actual_length=ehci_transfer_actual(ehci,&transfer);
	ehci_update_toggle(ehci,urb,&transfer,state,r);
	if(urb->type==USB_TRANSFER_CONTROL)ehci_control_state(urb,state,r);
	ehci_free_transfer(ehci,&transfer);
done:
	if(dma_safe)ehci_bounce_unmap(ehci,urb,&bounce,in,true);
	return r;
}

static int ehci_hcd_scan_ports(usb_hcd*hcd){
	ehci_controller*ehci=hcd?hcd->data:NULL;
	return ehci_scan_ports(ehci);
}

const usb_hcd_ops ehci_ops={
	.start=ehci_start,
	.stop=ehci_stop,
	.submit_urb=ehci_submit_urb,
	.reset_device=ehci_reset_device,
	.scan_ports=ehci_hcd_scan_ports,
	.free_device=ehci_free_device,
};
