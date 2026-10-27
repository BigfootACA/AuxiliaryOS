#define TAG "ehci-hcd"
#include"ehci-hcd.h"

static int ehci_fill_qh(ehci_controller*ehci,ehci_transfer*transfer,usb_urb*urb,unsigned max_packet,ehci_device_state*state){
	usb_device*udev=urb->dev;
	uint32_t info1,info2=1U<<30;
	uint8_t endpoint=urb->type==USB_TRANSFER_CONTROL?0:
		urb->endpoint_address&USB_ENDPOINT_NUMBER_MASK;
	uint8_t hub=0,port=0;
	unsigned direction=!!(urb->endpoint_address&USB_DIR_IN);
	memzero(transfer->qh,sizeof(*transfer->qh));
	info1=(uint32_t)udev->address|((uint32_t)endpoint<<8)|
		((uint32_t)max_packet<<16)|EHCI_QH_TOGGLE_CONTROL|(4U<<28);
	if(udev->speed==USB_SPEED_HIGH)info1|=EHCI_QH_SPEED_HIGH;
	else if(udev->speed==USB_SPEED_FULL||udev->speed==USB_SPEED_LOW){
		if(ehci_tt_info(ehci,udev,&hub,&port)!=0)return errno;
		if(udev->speed==USB_SPEED_LOW)info1|=EHCI_QH_SPEED_LOW;
		if(urb->type==USB_TRANSFER_CONTROL)info1|=EHCI_QH_CONTROL_ENDPOINT;
		info2|=(uint32_t)hub<<16|(uint32_t)port<<23;
	}else RET(ENOTSUP);
	if(urb->type==USB_TRANSFER_INTERRUPT){
		if(udev->speed==USB_SPEED_HIGH){
			unsigned raw=usb_get_le16(&urb->endpoint->desc.wMaxPacketSize);
			unsigned mult=MIN(1U+((raw>>11)&3U),3U);
			unsigned interval=MIN(urb->endpoint->desc.bInterval?:1U,16U);
			unsigned smask=interval==1?0xffU:interval==2?0x55U:
				interval==3?0x11U:BIT(0);
			info2=(info2&~(3U<<30))|(mult<<30)|smask;
		}else info2|=BIT(0)|(0x1cU<<8);
	}
	transfer->qh->next=ehci_cpu_to_hc(ehci,transfer->periodic?ehci_periodic_end(ehci):EHCI_LINK_END);
	transfer->qh->info1=ehci_cpu_to_hc(ehci,info1);
	transfer->qh->info2=ehci_cpu_to_hc(ehci,info2);
	transfer->qh->qtd_next=ehci_cpu_to_hc(ehci,(uint32_t)ehci_qtd_dma(transfer,0));
	transfer->qh->alternate=ehci_cpu_to_hc(ehci,EHCI_LINK_END);
	if(urb->type!=USB_TRANSFER_CONTROL&&(state->toggle[direction]&BIT(endpoint)))
		transfer->qh->token=ehci_cpu_to_hc(ehci,EHCI_QTD_TOGGLE);
	return 0;
}

int ehci_alloc_transfer(ehci_controller*ehci,usb_urb*urb,ehci_bounce*bounce,ehci_transfer*transfer,ehci_device_state*state){
	unsigned data_count,max_packet,total,index=0,toggle=0;
	size_t qh_size=sizeof(ehci_qh),block_size;
	dma_addr_t data_dma=bounce->dma;
	size_t remaining=bounce->length;
	uint32_t token=EHCI_QTD_ACTIVE|(3U<<10);
	bool control=urb->type==USB_TRANSFER_CONTROL,zero_packet;
	bool in=control?!!(urb->setup_packet.bRequestType&USB_DIR_IN):
		!!(urb->endpoint_address&USB_DIR_IN);
	memzero(transfer,sizeof(*transfer));
	max_packet=control?ehci_ep0_packet(urb->dev):urb->endpoint->max_packet_size;
	if(!max_packet||max_packet>1024)RET(EINVAL);
	data_count=ehci_data_qtd_count(data_dma,remaining,max_packet);
	if(remaining&&!data_count)RET(EOVERFLOW);
	zero_packet=!control&&urb->type==USB_TRANSFER_BULK&&!in&&remaining&&
		(urb->transfer_flags&USB_ZERO_PACKET)&&remaining%max_packet==0;
	if(zero_packet)data_count++;
	total=control?data_count+2U:MAX(data_count,1U);
	if(total>UINT16_MAX||(size_t)total>SIZE_MAX/sizeof(ehci_qtd))RET(EOVERFLOW);
	block_size=qh_size+(size_t)total*sizeof(ehci_qtd)+(control?8U:0U);
	transfer->block=dma_alloc_coherent(ehci->dev,block_size,&transfer->dma);
	if(!transfer->block)RET(ENOMEM);
	transfer->block_size=block_size;
	transfer->qh=transfer->block;
	transfer->qtds=(ehci_qtd*)((uint8_t*)transfer->block+qh_size);
	transfer->lengths=zalloc(sizeof(size_t)*total);
	if(!transfer->lengths){
		errno=ENOMEM;
		goto fail;
	}
	if(!ehci_schedule_dma(ehci,transfer->dma,block_size)){
		errno=EOVERFLOW;
		goto fail;
	}
	transfer->qtd_count=total;
	transfer->control=control;
	transfer->in=in;
	transfer->periodic=urb->type==USB_TRANSFER_INTERRUPT;
	if(control){
		dma_addr_t setup_dma=transfer->dma+qh_size+
			(size_t)total*sizeof(ehci_qtd);
		memcpy((uint8_t*)transfer->block+(setup_dma-transfer->dma),&urb->setup_packet,sizeof(urb->setup_packet));
		ehci_fill_qtd(ehci,&transfer->qtds[index],setup_dma,sizeof(urb->setup_packet),token|(EHCI_QTD_PID_SETUP<<8));
		transfer->lengths[index]=0;
		index++;
		toggle=1;
	}
	transfer->data_first=index;
	transfer->data_count=data_count;
	if(!control){
		unsigned endpoint=urb->endpoint_address&USB_ENDPOINT_NUMBER_MASK;
		unsigned direction=!!(urb->endpoint_address&USB_DIR_IN);
		toggle=!!(state->toggle[direction]&BIT(endpoint));
	}
	while(remaining){
		size_t chunk=ehci_qtd_chunk(data_dma,remaining,max_packet);
		uint32_t value=token|((in?EHCI_QTD_PID_IN:EHCI_QTD_PID_OUT)<<8)|
			(toggle?EHCI_QTD_TOGGLE:0);
		ehci_fill_qtd(ehci,&transfer->qtds[index],data_dma,chunk,value);
		transfer->lengths[index]=chunk;
		if(((chunk+max_packet-1U)/max_packet)&1U)toggle^=1;
		data_dma+=chunk;
		remaining-=chunk;
		index++;
	}
	if(zero_packet){
		ehci_fill_qtd(
			ehci,&transfer->qtds[index],0,0,token|(EHCI_QTD_PID_OUT<<8)|(toggle?EHCI_QTD_TOGGLE:0)
		);
		transfer->lengths[index]=0;
		index++;
	}
	if(!control&&!data_count){
		uint8_t endpoint=urb->endpoint_address&USB_ENDPOINT_NUMBER_MASK;
		unsigned direction=!!(urb->endpoint_address&USB_DIR_IN);
		toggle=!!(state->toggle[direction]&BIT(endpoint));
		ehci_fill_qtd(
			ehci,&transfer->qtds[index],0,0,
			token|((in?EHCI_QTD_PID_IN:EHCI_QTD_PID_OUT)<<8)|(toggle?EHCI_QTD_TOGGLE:0)
		);
		index++;
	}
	if(control){
		transfer->status_index=index;
		ehci_fill_qtd(
			ehci,&transfer->qtds[index],0,0,
			token|EHCI_QTD_TOGGLE|((in?EHCI_QTD_PID_OUT:EHCI_QTD_PID_IN)<<8)|EHCI_QTD_IOC
		);
		index++;
	}else{
		transfer->status_index=index-1U;
		transfer->qtds[index-1U].token=ehci_cpu_to_hc(ehci,ehci_hc_to_cpu(ehci,transfer->qtds[index-1U].token)|EHCI_QTD_IOC);
	}
	for(unsigned i=0;i+1U<total;i++)transfer->qtds[i].next=
		ehci_cpu_to_hc(ehci,(uint32_t)ehci_qtd_dma(transfer,i+1U));
	if(control&&in&&data_count)for(unsigned i=transfer->data_first;i<transfer->data_first+data_count;i++)
		transfer->qtds[i].alternate=ehci_cpu_to_hc(ehci,(uint32_t)ehci_qtd_dma(transfer,transfer->status_index));
	if(ehci_fill_qh(ehci,transfer,urb,max_packet,state)!=0)goto fail;
	return 0;
fail:
	free(transfer->lengths);
	transfer->lengths=NULL;
	if(transfer->block)dma_free_coherent(ehci->dev,block_size,transfer->block,transfer->dma);
	memzero(transfer,sizeof(*transfer));
	return errno?:EIO;
}

void ehci_free_transfer(ehci_controller*ehci,ehci_transfer*transfer){
	if(!transfer)return;
	free(transfer->lengths);
	if(transfer->block)dma_free_coherent(ehci->dev,transfer->block_size,transfer->block,transfer->dma);
	memzero(transfer,sizeof(*transfer));
}

void ehci_quarantine_transfer(ehci_controller*ehci,ehci_transfer*transfer,ehci_bounce*bounce){
	if(!ehci||!transfer||!bounce)return;
	WARN_ON(ehci->quarantine_schedule||ehci->quarantine_buffer);
	free(transfer->lengths);
	transfer->lengths=NULL;
	ehci->quarantine_schedule=transfer->block;
	ehci->quarantine_schedule_dma=transfer->dma;
	ehci->quarantine_schedule_size=transfer->block_size;
	ehci->quarantine_buffer=bounce->cpu;
	ehci->quarantine_buffer_dma=bounce->dma;
	ehci->quarantine_buffer_size=bounce->length;
	memzero(transfer,sizeof(*transfer));
	memzero(bounce,sizeof(*bounce));
}

void ehci_quarantine_iso(ehci_controller*ehci,ehci_iso_transfer*transfer,ehci_bounce*bounce){
	if(!ehci||!transfer||!bounce)return;
	WARN_ON(ehci->quarantine_schedule||ehci->quarantine_buffer);
	free(transfer->due);
	transfer->due=NULL;
	ehci->quarantine_schedule=transfer->block;
	ehci->quarantine_schedule_dma=transfer->dma;
	ehci->quarantine_schedule_size=transfer->block_size;
	ehci->quarantine_buffer=bounce->cpu;
	ehci->quarantine_buffer_dma=bounce->dma;
	ehci->quarantine_buffer_size=bounce->length;
	memzero(transfer,sizeof(*transfer));
	memzero(bounce,sizeof(*bounce));
}

void ehci_free_quarantine(ehci_controller*ehci){
	if(!ehci)return;
	if(ehci->quarantine_buffer)
		dma_free_coherent(ehci->dev,ehci->quarantine_buffer_size,ehci->quarantine_buffer,ehci->quarantine_buffer_dma);
	if(ehci->quarantine_schedule)
		dma_free_coherent(ehci->dev,ehci->quarantine_schedule_size,ehci->quarantine_schedule,ehci->quarantine_schedule_dma);
	ehci->quarantine_buffer=NULL;
	ehci->quarantine_schedule=NULL;
	ehci->quarantine_buffer_dma=0;
	ehci->quarantine_schedule_dma=0;
	ehci->quarantine_buffer_size=0;
	ehci->quarantine_schedule_size=0;
}

int ehci_schedule(ehci_controller*ehci,ehci_transfer*transfer,usb_urb*urb,bool enable){
	uint32_t command=ehci_readl(ehci,EHCI_OP_COMMAND);
	uint32_t command_bit=transfer->periodic?EHCI_CMD_PERIODIC_ENABLE:
		EHCI_CMD_ASYNC_ENABLE;
	uint32_t status_bit=transfer->periodic?EHCI_STS_PERIODIC:EHCI_STS_ASYNC;
	if(command==UINT32_MAX)RET(ENODEV);
	if(enable){
		if(transfer->periodic){
			unsigned step=1;
			if(urb->dev->speed==USB_SPEED_HIGH){
				unsigned interval=urb->endpoint->desc.bInterval?:1;
				if(interval>4)step=BIT(MIN(interval-4U,10U));
			}else{
				unsigned interval=urb->interval?:1;
				while((step<<1)<=interval&&step<512)step<<=1;
			}
			for(unsigned i=0;i<EHCI_PERIODIC_FRAMES;i++)
				ehci->periodic[i]=ehci_cpu_to_hc(ehci,i%step?ehci_periodic_end(ehci):ehci_qh_link(transfer->dma));
			dma_sync_single_for_device(ehci->dev,ehci->periodic_dma,PAGE_SIZE,DMA_TO_DEVICE);
		}else{
			transfer->qh->next=ehci_cpu_to_hc(ehci,ehci_qh_link(ehci->async_dma));
			ehci->async_head->next=ehci_cpu_to_hc(ehci,ehci_qh_link(transfer->dma));
			dma_sync_single_for_device(ehci->dev,ehci->async_dma,sizeof(*ehci->async_head),DMA_TO_DEVICE);
		}
		dma_sync_single_for_device(ehci->dev,transfer->dma,transfer->block_size,DMA_BIDIRECTIONAL);
		ehci_writel(ehci,EHCI_OP_COMMAND,command|command_bit);
		return ehci_wait(ehci,EHCI_OP_STATUS,status_bit,status_bit,100);
	}
	ehci_writel(ehci,EHCI_OP_COMMAND,command&~command_bit);
	CHKRET(ehci_wait(ehci,EHCI_OP_STATUS,status_bit,0,100));
	if(transfer->periodic){
		for(unsigned i=0;i<EHCI_PERIODIC_FRAMES;i++)
			ehci->periodic[i]=ehci_cpu_to_hc(ehci,ehci_periodic_end(ehci));
		dma_sync_single_for_device(ehci->dev,ehci->periodic_dma,PAGE_SIZE,DMA_TO_DEVICE);
	}else{
		ehci->async_head->next=ehci_cpu_to_hc(ehci,ehci_qh_link(ehci->async_dma));
		dma_sync_single_for_device(ehci->dev,ehci->async_dma,sizeof(*ehci->async_head),DMA_TO_DEVICE);
	}
	return 0;
}

static int ehci_qtd_result(uint32_t token){
	if(!(token&EHCI_QTD_HALTED))return 0;
	if(token&EHCI_QTD_BABBLE)return EOVERFLOW;
	if(token&EHCI_QTD_MISSED_MICROFRAME)return EPROTO;
	if(token&EHCI_QTD_DATA_BUFFER_ERROR)
		return ((token>>8)&3U)==EHCI_QTD_PID_IN?ENOSR:ECOMM;
	if(token&EHCI_QTD_TRANSACTION_ERROR)return EPROTO;
	if((token>>10)&3U)return EPIPE;
	return EIO;
}

size_t ehci_transfer_actual(ehci_controller*ehci,ehci_transfer*transfer){
	size_t actual=0;
	for(unsigned i=0;i<transfer->data_count;i++){
		unsigned index=transfer->data_first+i;
		uint32_t token=ehci_hc_to_cpu(ehci,transfer->qtds[index].token);
		size_t residual=(token>>16)&0x7fffU;
		if(token&EHCI_QTD_ACTIVE)break;
		actual+=transfer->lengths[index]-MIN(residual,transfer->lengths[index]);
		if(residual)break;
	}
	return actual;
}

int ehci_wait_transfer(ehci_controller*ehci,ehci_transfer*transfer,usb_urb*urb){
	unsigned timeout=urb->timeout_ms?:USB_DEFAULT_TIMEOUT_MS;
	for(unsigned elapsed=0;elapsed<=timeout;elapsed++){
		bool short_packet=false;
		if(usb_urb_cancelled(urb))RET(ECANCELED);
		if(!ehci->running)RET(EIO);
		dma_sync_single_for_cpu(ehci->dev,transfer->dma,transfer->block_size,DMA_BIDIRECTIONAL);
		for(unsigned i=0;i<transfer->qtd_count;i++){
			uint32_t token=ehci_hc_to_cpu(ehci,transfer->qtds[i].token);
			int r;
			if(token&EHCI_QTD_ACTIVE)continue;
			if((r=ehci_qtd_result(token))!=0)return r;
			if(i>=transfer->data_first&&i<transfer->data_first+transfer->data_count&&transfer->in&&((token>>16)&0x7fffU))short_packet=true;
		}
		uint32_t last=ehci_hc_to_cpu(ehci,transfer->qtds[transfer->status_index].token);
		if(!(last&EHCI_QTD_ACTIVE)||(!transfer->control&&short_packet)){
			urb->actual_length=ehci_transfer_actual(ehci,transfer);
			return 0;
		}
		uint32_t status=ehci_readl(ehci,EHCI_OP_STATUS);
		if(status==UINT32_MAX)RET(ENODEV);
		if(status&EHCI_STS_FATAL){
			ehci->running=false;
			RET(EIO);
		}
		if(elapsed==timeout)break;
		usb_hcd_wait_event(&ehci->hcd,1);
	}
	urb->actual_length=ehci_transfer_actual(ehci,transfer);
	RET(ETIMEDOUT);
}

void ehci_update_toggle(ehci_controller*ehci,usb_urb*urb,ehci_transfer*transfer,ehci_device_state*state,int result){
	uint8_t endpoint,direction;
	uint16_t mask;
	(void)result;
	if(urb->type==USB_TRANSFER_CONTROL)return;
	endpoint=urb->endpoint_address&USB_ENDPOINT_NUMBER_MASK;
	direction=!!(urb->endpoint_address&USB_DIR_IN);
	mask=BIT(endpoint);
	if(ehci_hc_to_cpu(ehci,transfer->qh->token)&EHCI_QTD_TOGGLE)
		state->toggle[direction]|=mask;
	else state->toggle[direction]&=~mask;
}

void ehci_control_state(usb_urb*urb,ehci_device_state*state,int result){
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

dma_addr_t ehci_iso_descriptor_dma(const ehci_iso_transfer*transfer,unsigned index){
	return transfer->dma+(dma_addr_t)index*transfer->descriptor_size;
}

void ehci_iso_free_transfer(ehci_controller*ehci,ehci_iso_transfer*transfer){
	if(!transfer)return;
	free(transfer->due);
	if(transfer->block)dma_free_coherent(ehci->dev,transfer->block_size,transfer->block,transfer->dma);
	memzero(transfer,sizeof(*transfer));
}

int ehci_iso_alloc_transfer(ehci_controller*ehci,usb_urb*urb,ehci_iso_transfer*transfer,bool high_speed){
	size_t object_size=high_speed?sizeof(ehci_itd):sizeof(ehci_sitd);
	size_t size=high_speed?128U:64U;
	memzero(transfer,sizeof(*transfer));
	if(object_size>size)RET(EOVERFLOW);
	if((size_t)urb->number_of_packets>SIZE_MAX/size||
	   (size_t)urb->number_of_packets>SIZE_MAX/sizeof(*transfer->due))RET(EOVERFLOW);
	transfer->block_size=size*urb->number_of_packets;
	transfer->block=dma_alloc_coherent(ehci->dev,transfer->block_size,&transfer->dma);
	if(!transfer->block)RET(ENOMEM);
	transfer->due=zalloc(sizeof(*transfer->due)*urb->number_of_packets);
	if(!transfer->due){
		dma_free_coherent(ehci->dev,transfer->block_size,transfer->block,transfer->dma);
		memzero(transfer,sizeof(*transfer));
		RET(ENOMEM);
	}
	if(!ehci_schedule_dma(ehci,transfer->dma,transfer->block_size)){
		ehci_iso_free_transfer(ehci,transfer);
		RET(EOVERFLOW);
	}
	if((transfer->dma&(PAGE_SIZE-1U))||(size&0x1fU)){
		ehci_iso_free_transfer(ehci,transfer);
		RET(EPROTO);
	}
	memzero(transfer->block,transfer->block_size);
	transfer->descriptor_size=size;
	transfer->count=urb->number_of_packets;
	transfer->high_speed=high_speed;
	for(unsigned i=0;i<transfer->count;i++)transfer->due[i]=UINT64_MAX;
	return 0;
}

int ehci_iso_timing(ehci_controller*ehci,usb_urb*urb,ehci_iso_transfer*transfer,int64_t*first,unsigned*period,unsigned*lead){
	unsigned exponent=urb->endpoint->desc.bInterval;
	unsigned target,delta,threshold;
	uint64_t spacing;
	int64_t last;
	bool high_speed=urb->dev->speed==USB_SPEED_HIGH;
	if(!exponent||exponent>16U)RET(EINVAL);
	spacing=UINT64_C(1)<<(exponent-1U);
	if(!high_speed)spacing*=8U;
	if(spacing>UINT_MAX)RET(EOVERFLOW);
	*period=(unsigned)spacing;
	urb->interval=high_speed?*period:*period/8U;
	transfer->base_uframe=ehci_frame_index(ehci)&
		EHCI_ISO_UFRAME_MASK;
	threshold=(ehci->hcc_params>>4)&0xfU;
	*lead=MAX(threshold?threshold+1U:2U,16U);
	if(!high_speed)*lead=MAX(*lead,8U);
	if(urb->transfer_flags&USB_ISO_ASAP){
		target=(transfer->base_uframe+*lead)&EHCI_ISO_UFRAME_MASK;
		if(!high_speed)target=(target+7U)&~7U;
		target&=EHCI_ISO_UFRAME_MASK;
		delta=(target-transfer->base_uframe)&EHCI_ISO_UFRAME_MASK;
		if(delta<*lead)delta+=EHCI_ISO_UFRAMES;
		*first=(int64_t)delta;
		urb->start_frame=high_speed?target:target>>3;
	}else{
		target=high_speed?urb->start_frame&EHCI_ISO_UFRAME_MASK:
			(urb->start_frame&(EHCI_PERIODIC_FRAMES-1U))<<3;
		delta=(target-transfer->base_uframe)&EHCI_ISO_UFRAME_MASK;
		*first=delta>=EHCI_ISO_HALF_WINDOW?
			(int64_t)delta-EHCI_ISO_UFRAMES:(int64_t)delta;
	}
	last=*first+(int64_t)((uint64_t)(urb->number_of_packets-1U)*spacing);
	if(last>=(int64_t)(EHCI_ISO_UFRAMES-EHCI_ISO_MISSED_GRACE))RET(EFBIG);
	return 0;
}
