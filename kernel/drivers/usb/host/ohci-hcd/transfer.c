#define TAG "ohci-hcd"
#include"ohci-hcd.h"

int ohci_alloc_iso_transfer(ohci_controller*ohci,usb_urb*urb,ohci_bounce*bounce,ohci_transfer*transfer,ohci_device_state*state){
	unsigned count=urb->number_of_packets;
	size_t td_offset=round_up(sizeof(ohci_ed),32U),block_size;
	unsigned max_packet=usb_get_le16(&urb->endpoint->desc.wMaxPacketSize)&0x7ffU;
	memzero(transfer,sizeof(*transfer));
	if(urb->dev->speed!=USB_SPEED_FULL)RET(ENOTSUP);
	if(!count||!max_packet||max_packet>1023U)RET(EINVAL);
	if((size_t)count>SIZE_MAX/sizeof(ohci_td)-1U)RET(EOVERFLOW);
	block_size=td_offset+(size_t)(count+1U)*sizeof(ohci_td);
	if(block_size<td_offset)RET(EOVERFLOW);
	CHKRET(ohci_prepare_iso_schedule(ohci,urb,transfer));
	transfer->block=dma_alloc_coherent(ohci->dev,block_size,&transfer->dma);
	if(!transfer->block)RET(ENOMEM);
	transfer->block_size=block_size;
	transfer->ed=transfer->block;
	transfer->tds=(ohci_td*)((uint8_t*)transfer->block+td_offset);
	transfer->lengths=zalloc(sizeof(size_t)*count);
	if(!transfer->lengths){
		errno=ENOMEM;
		goto fail;
	}
	if(!ohci_dma32(transfer->dma,block_size)){
		errno=EOVERFLOW;
		goto fail;
	}
	transfer->td_count=count;
	transfer->data_count=count;
	transfer->status_index=count-1U;
	transfer->in=!!(urb->endpoint_address&USB_DIR_IN);
	transfer->periodic=true;
	transfer->isochronous=true;
	for(unsigned i=0;i<count;i++){
		usb_iso_packet_descriptor*packet=&urb->iso_frame_desc[i];
		dma_addr_t data=packet->length?bounce->dma+packet->offset:0;
		uint16_t frame=(uint16_t)(urb->start_frame+i*urb->interval);
		ohci_fill_itd(ohci,&transfer->tds[i],data,packet->length,frame,ohci_td_dma(transfer,i+1U),i+1U==count);
		transfer->lengths[i]=packet->length;
	}
	memzero(&transfer->tds[count],sizeof(ohci_td));
	if(ohci_fill_ed(ohci,transfer,urb,max_packet,state)!=0)goto fail;
	return 0;
fail:
	free(transfer->lengths);
	transfer->lengths=NULL;
	if(transfer->block)dma_free_coherent(ohci->dev,block_size,transfer->block,transfer->dma);
	memzero(transfer,sizeof(*transfer));
	return errno?:EIO;
}

int ohci_alloc_transfer(ohci_controller*ohci,usb_urb*urb,ohci_bounce*bounce,ohci_transfer*transfer,ohci_device_state*state){
	unsigned data_count,max_packet,actual_count,index=0,toggle=0;
	size_t td_offset=round_up(sizeof(ohci_ed),32U),block_size;
	dma_addr_t data_dma=bounce->dma;
	size_t remaining=bounce->length;
	bool control=urb->type==USB_TRANSFER_CONTROL,zero_packet;
	bool in=control?!!(urb->setup_packet.bRequestType&USB_DIR_IN):
		!!(urb->endpoint_address&USB_DIR_IN);
	memzero(transfer,sizeof(*transfer));
	max_packet=control?ohci_ep0_packet(urb->dev):urb->endpoint->max_packet_size;
	if(!max_packet||max_packet>1023)RET(EINVAL);
	data_count=ohci_data_td_count(data_dma,remaining,max_packet);
	if(remaining&&!data_count)RET(EOVERFLOW);
	zero_packet=!control&&urb->type==USB_TRANSFER_BULK&&!in&&remaining&&
		(urb->transfer_flags&USB_ZERO_PACKET)&&remaining%max_packet==0;
	if(zero_packet)data_count++;
	actual_count=control?data_count+2U:MAX(data_count,1U);
	if(actual_count>=UINT16_MAX||(size_t)actual_count>SIZE_MAX/sizeof(ohci_td))
		RET(EOVERFLOW);
	block_size=td_offset+(size_t)(actual_count+1U)*sizeof(ohci_td)+
		(control?8U:0U);
	transfer->block=dma_alloc_coherent(ohci->dev,block_size,&transfer->dma);
	if(!transfer->block)RET(ENOMEM);
	transfer->block_size=block_size;
	transfer->ed=transfer->block;
	transfer->tds=(ohci_td*)((uint8_t*)transfer->block+td_offset);
	transfer->lengths=zalloc(sizeof(size_t)*actual_count);
	if(!transfer->lengths){
		errno=ENOMEM;
		goto fail;
	}
	if(!ohci_dma32(transfer->dma,block_size)){
		errno=EOVERFLOW;
		goto fail;
	}
	transfer->td_count=actual_count;
	transfer->control=control;
	transfer->in=in;
	transfer->periodic=urb->type==USB_TRANSFER_INTERRUPT;
	if(control){
		dma_addr_t setup_dma=transfer->dma+td_offset+
			(size_t)(actual_count+1U)*sizeof(ohci_td);
		memcpy((uint8_t*)transfer->block+(setup_dma-transfer->dma),&urb->setup_packet,sizeof(urb->setup_packet));
		ohci_fill_td(
			ohci,&transfer->tds[index],setup_dma,sizeof(urb->setup_packet),
			OHCI_TD_DIRECTION_SETUP|OHCI_TD_TOGGLE_DATA0,ohci_td_dma(transfer,index+1U)
		);
		index++;
		toggle=1;
	}
	transfer->data_first=index;
	transfer->data_count=data_count;
	while(remaining){
		size_t chunk=ohci_td_chunk(data_dma,remaining,max_packet);
		uint32_t info=in?OHCI_TD_DIRECTION_IN:OHCI_TD_DIRECTION_OUT;
		// any other endpoint goes on where its last transfer ended, which the ED says
		if(control)info|=toggle?OHCI_TD_TOGGLE_DATA1:OHCI_TD_TOGGLE_DATA0;
		if(control||chunk==remaining)info|=OHCI_TD_ROUNDING;
		ohci_fill_td(ohci,&transfer->tds[index],data_dma,chunk,info,ohci_td_dma(transfer,index+1U));
		transfer->lengths[index]=chunk;
		if(((chunk+max_packet-1U)/max_packet)&1U)toggle^=1;
		data_dma+=chunk;
		remaining-=chunk;
		index++;
	}
	if(zero_packet){
		ohci_fill_td(
			ohci,&transfer->tds[index],0,0,OHCI_TD_DIRECTION_OUT,ohci_td_dma(transfer,index+1U)
		);
		transfer->lengths[index]=0;
		index++;
	}
	if(!control&&!data_count){
		ohci_fill_td(
			ohci,&transfer->tds[index],0,0,in?OHCI_TD_DIRECTION_IN:OHCI_TD_DIRECTION_OUT,ohci_td_dma(transfer,index+1U)
		);
		index++;
	}
	if(control){
		transfer->status_index=index;
		ohci_fill_td(
			ohci,&transfer->tds[index],0,0,
			(in?OHCI_TD_DIRECTION_OUT:OHCI_TD_DIRECTION_IN)|OHCI_TD_TOGGLE_DATA1,ohci_td_dma(transfer,index+1U)
		);
		index++;
	}else transfer->status_index=index-1U;
	memzero(&transfer->tds[actual_count],sizeof(ohci_td));
	if(ohci_fill_ed(ohci,transfer,urb,max_packet,state)!=0)goto fail;
	return 0;
fail:
	free(transfer->lengths);
	transfer->lengths=NULL;
	if(transfer->block)dma_free_coherent(ohci->dev,block_size,transfer->block,transfer->dma);
	memzero(transfer,sizeof(*transfer));
	return errno?:EIO;
}

void ohci_free_transfer(ohci_controller*ohci,ohci_transfer*transfer){
	if(!transfer)return;
	free(transfer->lengths);
	if(transfer->block)dma_free_coherent(ohci->dev,transfer->block_size,transfer->block,transfer->dma);
	memzero(transfer,sizeof(*transfer));
}

void ohci_quarantine_transfer(ohci_controller*ohci,ohci_transfer*transfer,ohci_bounce*bounce){
	if(!ohci||!transfer||!bounce)return;
	WARN_ON(ohci->quarantine_schedule||ohci->quarantine_buffer);
	free(transfer->lengths);
	transfer->lengths=NULL;
	ohci->quarantine_schedule=transfer->block;
	ohci->quarantine_schedule_dma=transfer->dma;
	ohci->quarantine_schedule_size=transfer->block_size;
	ohci->quarantine_buffer=bounce->cpu;
	ohci->quarantine_buffer_dma=bounce->dma;
	ohci->quarantine_buffer_size=bounce->length;
	memzero(transfer,sizeof(*transfer));
	memzero(bounce,sizeof(*bounce));
}

void ohci_free_quarantine(ohci_controller*ohci){
	if(!ohci)return;
	if(ohci->quarantine_buffer)
		dma_free_coherent(ohci->dev,ohci->quarantine_buffer_size,ohci->quarantine_buffer,ohci->quarantine_buffer_dma);
	if(ohci->quarantine_schedule)
		dma_free_coherent(ohci->dev,ohci->quarantine_schedule_size,ohci->quarantine_schedule,ohci->quarantine_schedule_dma);
	ohci->quarantine_buffer=NULL;
	ohci->quarantine_schedule=NULL;
	ohci->quarantine_buffer_dma=0;
	ohci->quarantine_schedule_dma=0;
	ohci->quarantine_buffer_size=0;
	ohci->quarantine_schedule_size=0;
}

int ohci_schedule(ohci_controller*ohci,ohci_transfer*transfer,usb_urb*urb,bool enable){
	uint32_t control=ohci_readl(ohci,OHCI_REG_CONTROL),bit;
	if(control==UINT32_MAX)RET(ENODEV);
	if(transfer->isochronous)bit=OHCI_CONTROL_PERIODIC_ENABLE|
		OHCI_CONTROL_ISO_ENABLE;
	else if(transfer->periodic)bit=OHCI_CONTROL_PERIODIC_ENABLE;
	else if(transfer->control)bit=OHCI_CONTROL_CONTROL_ENABLE;
	else bit=OHCI_CONTROL_BULK_ENABLE;
	if(enable){
		dma_sync_single_for_device(ohci->dev,transfer->dma,transfer->block_size,DMA_BIDIRECTIONAL);
		if(transfer->periodic){
			unsigned step=transfer->periodic_step,phase=transfer->periodic_phase;
			if(!step){
				unsigned interval=urb->interval?:1;
				step=1;
				while((step<<1)<=interval&&step<OHCI_PERIODIC_SLOTS)step<<=1;
			}
			for(unsigned i=0;i<OHCI_PERIODIC_SLOTS;i++)
				ohci->hcca->interrupt_table[i]=ohci_cpu_to_hc(ohci,i%step==phase?(uint32_t)transfer->dma:0);
			dma_sync_single_for_device(ohci->dev,ohci->hcca_dma,sizeof(*ohci->hcca),DMA_BIDIRECTIONAL);
		}else if(transfer->control){
			ohci_writel(ohci,OHCI_REG_CONTROL_CURRENT,0);
			ohci_writel(ohci,OHCI_REG_CONTROL_HEAD,(uint32_t)transfer->dma);
		}else{
			ohci_writel(ohci,OHCI_REG_BULK_CURRENT,0);
			ohci_writel(ohci,OHCI_REG_BULK_HEAD,(uint32_t)transfer->dma);
		}
		ohci_writel(ohci,OHCI_REG_CONTROL,control|bit);
		if(transfer->control)
			ohci_writel(ohci,OHCI_REG_COMMAND,OHCI_COMMAND_CONTROL_FILLED);
		else if(!transfer->periodic)
			ohci_writel(ohci,OHCI_REG_COMMAND,OHCI_COMMAND_BULK_FILLED);
		return 0;
	}
	dma_sync_single_for_cpu(ohci->dev,transfer->dma,transfer->block_size,DMA_BIDIRECTIONAL);
	transfer->ed->info=ohci_cpu_to_hc(ohci,ohci_hc_to_cpu(ohci,transfer->ed->info)|OHCI_ED_SKIP);
	dma_sync_single_for_device(ohci->dev,transfer->dma,sizeof(*transfer->ed),DMA_TO_DEVICE);
	ohci_writel(ohci,OHCI_REG_CONTROL,control&~bit);
	CHKRET(ohci_wait(ohci,OHCI_REG_CONTROL,bit,0,10));
	usb_hcd_delay_ms(2);
	if(transfer->periodic)ohci_periodic_clear(ohci);
	else if(transfer->control)ohci_writel(ohci,OHCI_REG_CONTROL_HEAD,0);
	else ohci_writel(ohci,OHCI_REG_BULK_HEAD,0);
	ohci_writel(ohci,OHCI_REG_DONE_HEAD,0);
	ohci->hcca->done_head=0;
	dma_sync_single_for_device(ohci->dev,ohci->hcca_dma,sizeof(*ohci->hcca),DMA_BIDIRECTIONAL);
	return 0;
}

static int ohci_td_result(unsigned code){
	switch(code){
		case 0:return 0;
		case 1:return EILSEQ;
		case 2:return EPROTO;
		case 3:return EILSEQ;
		case 4:return EPIPE;
		case 5:return ETIMEDOUT;
		case 6:
		case 7:return EPROTO;
		case 8:return EOVERFLOW;
		case 9:return EREMOTEIO;
		case 12:return ECOMM;
		case 13:return ENOSR;
		default:return EIO;
	}
}

static bool ohci_iso_update(ohci_controller*ohci,ohci_transfer*transfer,usb_urb*urb){
	bool complete=true;
	for(unsigned i=0;i<transfer->td_count;i++){
		usb_iso_packet_descriptor*packet=&urb->iso_frame_desc[i];
		uint32_t info=ohci_hc_to_cpu(ohci,transfer->tds[i].info);
		unsigned td_code=info>>28,code;
		uint16_t psw;
		size_t actual=0;
		int status;
		if(packet->status!=EINPROGRESS)continue;
		if(td_code==15U){
			complete=false;
			continue;
		}
		if(td_code){
			packet->status=ohci_td_result(td_code);
			continue;
		}
		psw=ohci_hc16_to_cpu(ohci,*ohci_psw(ohci,&transfer->tds[i],0));
		code=OHCI_ITD_PSW_CC(psw);
		if(code==9U&&transfer->in)code=0;
		status=code>=14U?EXDEV:ohci_td_result(code);
		if(transfer->in)actual=OHCI_ITD_PSW_LENGTH(psw);
		else actual=packet->length;
		if(actual>packet->length){
			actual=0;
			status=EOVERFLOW;
		}
		packet->actual_length=actual;
		packet->status=status;
	}
	return complete;
}

static int ohci_wait_iso_transfer(ohci_controller*ohci,ohci_transfer*transfer,usb_urb*urb){
	unsigned timeout=urb->timeout_ms?:USB_DEFAULT_TIMEOUT_MS;
	for(unsigned elapsed=0;elapsed<=timeout;elapsed++){
		uint32_t status;
		if(usb_urb_cancelled(urb))RET(ECANCELED);
		if(!ohci->running)RET(EIO);
		status=ohci_readl(ohci,OHCI_REG_INTERRUPT_STATUS);
		if(status==UINT32_MAX)RET(ENODEV);
		if(status&OHCI_INTERRUPT_FATAL){
			ohci->running=false;
			RET(EIO);
		}
		dma_sync_single_for_cpu(ohci->dev,transfer->dma,transfer->block_size,DMA_BIDIRECTIONAL);
		if(ohci_iso_update(ohci,transfer,urb))return 0;
		if(elapsed==timeout)break;
		usb_hcd_wait_event(&ohci->hcd,1);
	}
	dma_sync_single_for_cpu(ohci->dev,transfer->dma,transfer->block_size,DMA_BIDIRECTIONAL);
	ohci_iso_update(ohci,transfer,urb);
	RET(ETIMEDOUT);
}

static size_t ohci_td_actual(ohci_controller*ohci,ohci_td*td,size_t length){
	uint32_t cbp,be;
	if(!length)return 0;
	cbp=ohci_hc_to_cpu(ohci,td->cbp);
	if(!cbp)return length;
	be=ohci_hc_to_cpu(ohci,td->be);
	if(cbp<=be&&(size_t)(be-cbp+1U)<=length)return length-(be-cbp+1U);
	return 0;
}

static size_t ohci_transfer_actual(ohci_controller*ohci,ohci_transfer*transfer){
	size_t actual=0;
	for(unsigned i=0;i<transfer->data_count;i++){
		unsigned index=transfer->data_first+i;
		uint32_t info=ohci_hc_to_cpu(ohci,transfer->tds[index].info);
		if((info>>28)==15U)break;
		actual+=ohci_td_actual(ohci,&transfer->tds[index],transfer->lengths[index]);
		if((info>>28)==9U)break;
	}
	return actual;
}

void ohci_collect_transfer(ohci_controller*ohci,ohci_transfer*transfer,usb_urb*urb){
	if(unlikely(!ohci||!transfer||!urb))return;
	dma_sync_single_for_cpu(ohci->dev,transfer->dma,transfer->block_size,DMA_BIDIRECTIONAL);
	if(transfer->isochronous)(void)ohci_iso_update(ohci,transfer,urb);
	else urb->actual_length=ohci_transfer_actual(ohci,transfer);
}

int ohci_wait_transfer(ohci_controller*ohci,ohci_transfer*transfer,usb_urb*urb){
	unsigned timeout=urb->timeout_ms?:USB_DEFAULT_TIMEOUT_MS;
	if(transfer->isochronous)return ohci_wait_iso_transfer(ohci,transfer,urb);
	for(unsigned elapsed=0;elapsed<=timeout;elapsed++){
		bool short_packet=false;
		uint32_t status;
		if(usb_urb_cancelled(urb))RET(ECANCELED);
		if(!ohci->running)RET(EIO);
		status=ohci_readl(ohci,OHCI_REG_INTERRUPT_STATUS);
		if(status==UINT32_MAX)RET(ENODEV);
		if(status&OHCI_INTERRUPT_FATAL){
			ohci->running=false;
			RET(EIO);
		}
		dma_sync_single_for_cpu(ohci->dev,transfer->dma,transfer->block_size,DMA_BIDIRECTIONAL);
		for(unsigned i=0;i<transfer->td_count;i++){
			uint32_t info=ohci_hc_to_cpu(ohci,transfer->tds[i].info);
			unsigned code=info>>28;
			int r;
			if(code==15U)continue;
			if(code==9U&&transfer->in&&i>=transfer->data_first&&i<transfer->data_first+transfer->data_count){
				short_packet=true;continue;
			}
			if((r=ohci_td_result(code))!=0)return r;
		}
		unsigned last=ohci_hc_to_cpu(ohci,transfer->tds[transfer->status_index].info)>>28;
		if(last!=15U||(!transfer->control&&short_packet)){
			urb->actual_length=ohci_transfer_actual(ohci,transfer);
			return 0;
		}
		if(elapsed==timeout)break;
		usb_hcd_wait_event(&ohci->hcd,1);
	}
	urb->actual_length=ohci_transfer_actual(ohci,transfer);
	RET(ETIMEDOUT);
}

void ohci_update_toggle(ohci_controller*ohci,usb_urb*urb,ohci_transfer*transfer,ohci_device_state*state,int result){
	uint8_t endpoint,direction;
	uint16_t mask;
	(void)result;
	if(urb->type==USB_TRANSFER_CONTROL||urb->type==USB_TRANSFER_ISOCHRONOUS)return;
	endpoint=urb->endpoint_address&USB_ENDPOINT_NUMBER_MASK;
	direction=!!(urb->endpoint_address&USB_DIR_IN);
	mask=BIT(endpoint);
	if(ohci_hc_to_cpu(ohci,transfer->ed->head)&OHCI_ED_CARRY)
		state->toggle[direction]|=mask;
	else state->toggle[direction]&=~mask;
}

void ohci_control_state(usb_urb*urb,ohci_device_state*state,int result){
	usb_ctrlrequest*setup=&urb->setup_packet;
	uint16_t value,index;
	if(result||(setup->bRequestType&USB_TYPE_MASK)!=USB_TYPE_STANDARD)return;
	value=usb_get_le16(&setup->wValue);
	index=usb_get_le16(&setup->wIndex);
	if(setup->bRequest==USB_REQ_SET_CONFIGURATION||setup->bRequest==USB_REQ_SET_INTERFACE)memzero(state,sizeof(*state));
	else if(setup->bRequest==USB_REQ_CLEAR_FEATURE&&(setup->bRequestType&USB_RECIP_MASK)==USB_RECIP_ENDPOINT&&value==USB_ENDPOINT_HALT){
		unsigned endpoint=index&USB_ENDPOINT_NUMBER_MASK;
		unsigned direction=!!(index&USB_DIR_IN);
		state->toggle[direction]&=~BIT(endpoint);
	}
}
