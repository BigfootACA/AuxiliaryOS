/* SPDX-License-Identifier: GPL-2.0 */
/* Linux UHCI TD/QH construction and completion rules adapted to synchronous URBs. */

#define TAG "uhci-hcd"
#include"uhci-hcd.h"

static uint32_t uhci_desc_get(const uint32_t*value){
	return usb_get_le32(value);
}

static void uhci_desc_set(uint32_t*target,uint32_t value){
	*target=usb_cpu_to_le32(value);
}

static unsigned uhci_ep0_packet(usb_device*udev){
	unsigned packet=udev->descriptor.bMaxPacketSize0;
	if(packet==8U||packet==16U||packet==32U||packet==64U)return packet;
	return 8U;
}

static unsigned uhci_packet_count(size_t length,unsigned max_packet){
	if(!length)return 0;
	if(length>SIZE_MAX-(max_packet-1U))return 0;
	if((length+max_packet-1U)/max_packet>UINT_MAX)return 0;
	return (unsigned)((length+max_packet-1U)/max_packet);
}

dma_addr_t uhci_td_dma(const uhci_transfer*transfer,unsigned index){
	return transfer->dma+(dma_addr_t)((const uint8_t*)&transfer->tds[index]-(const uint8_t*)transfer->block);
}

static void uhci_fill_td(uhci_td*td,dma_addr_t next,uint32_t status,uint32_t token,dma_addr_t buffer){
	memzero(td,sizeof(*td));
	uhci_desc_set(&td->link,next?(uint32_t)next:UHCI_LINK_TERMINATE);
	uhci_desc_set(&td->status,status);
	uhci_desc_set(&td->token,token);
	uhci_desc_set(&td->buffer,(uint32_t)buffer);
}

static uint32_t uhci_td_status_base(usb_device*udev){
	uint32_t status=UHCI_TD_ACTIVE|UHCI_TD_ERROR_COUNT(3);
	if(udev->speed==USB_SPEED_LOW)status|=UHCI_TD_LOW_SPEED;
	return status;
}

static int uhci_alloc_block(uhci_controller*uhci,uhci_transfer*transfer,unsigned td_count,size_t extra){
	size_t td_offset=round_up(sizeof(uhci_qh),16U);
	size_t block_size;
	if(!td_count||(size_t)td_count>SIZE_MAX/sizeof(uhci_td))RET(EOVERFLOW);
	block_size=td_offset+(size_t)td_count*sizeof(uhci_td);
	if(block_size<td_offset||extra>SIZE_MAX-block_size)RET(EOVERFLOW);
	block_size+=extra;
	transfer->block=dma_alloc_coherent(uhci->dev,block_size,&transfer->dma);
	if(!transfer->block)RET(ENOMEM);
	if(!uhci_dma32(transfer->dma,block_size)){
		dma_free_coherent(uhci->dev,block_size,transfer->block,transfer->dma);
		memzero(transfer,sizeof(*transfer));
		RET(EOVERFLOW);
	}
	transfer->block_size=block_size;
	transfer->qh=transfer->block;
	transfer->tds=(uhci_td*)((uint8_t*)transfer->block+td_offset);
	transfer->td_count=td_count;
	transfer->lengths=zalloc((size_t)td_count*sizeof(*transfer->lengths));
	if(!transfer->lengths){
		dma_free_coherent(uhci->dev,block_size,transfer->block,transfer->dma);
		memzero(transfer,sizeof(*transfer));
		RET(ENOMEM);
	}
	return 0;
}

static uint32_t uhci_token(usb_urb*urb,unsigned pid,unsigned endpoint,unsigned toggle,size_t length){
	return pid|UHCI_TOKEN_DEVICE(urb->dev->address)|UHCI_TOKEN_ENDPOINT(endpoint)|
		(toggle?UHCI_TOKEN_TOGGLE:0)|UHCI_TOKEN_LENGTH(length);
}

static int uhci_build_iso(uhci_controller*uhci,usb_urb*urb,uhci_bounce*bounce,uhci_transfer*transfer){
	unsigned exponent=urb->endpoint->desc.bInterval;
	unsigned endpoint=urb->endpoint_address&USB_ENDPOINT_NUMBER_MASK;
	unsigned pid=urb->endpoint_address&USB_DIR_IN?UHCI_TOKEN_IN:UHCI_TOKEN_OUT;
	uint32_t status=UHCI_TD_ACTIVE|UHCI_TD_ISOCHRONOUS;
	uint64_t span;
	if(urb->dev->speed!=USB_SPEED_FULL)RET(ENOTSUP);
	if(!exponent||exponent>16U)RET(EINVAL);
	transfer->interval=1U<<(exponent-1U);
	span=(uint64_t)(urb->number_of_packets-1U)*transfer->interval;
	if(span>=UHCI_NUM_FRAMES-16U)RET(EFBIG);
	transfer->phase=urb->transfer_flags&USB_ISO_ASAP?
		(uhci_frame_number(uhci)+10U)&(UHCI_NUM_FRAMES-1U):urb->start_frame&(UHCI_NUM_FRAMES-1U);
	if(!(urb->transfer_flags&USB_ISO_ASAP)){
		unsigned delta=(transfer->phase-uhci_frame_number(uhci))&(UHCI_NUM_FRAMES-1U);
		if(delta<2U||delta+span>=UHCI_NUM_FRAMES)RET(EXDEV);
	}
	CHKRET(uhci_alloc_block(uhci,transfer,urb->number_of_packets,0));
	transfer->periodic=true;
	transfer->isochronous=true;
	transfer->in=pid==UHCI_TOKEN_IN;
	transfer->data_count=urb->number_of_packets;
	urb->interval=transfer->interval;
	urb->start_frame=transfer->phase;
	for(unsigned index=0;index<transfer->td_count;index++){
		usb_iso_packet_descriptor*packet=&urb->iso_frame_desc[index];
		dma_addr_t buffer=packet->length?bounce->dma+packet->offset:0;
		uint32_t td_status=status;
		if(index+1U==transfer->td_count)td_status|=UHCI_TD_IOC;
		uhci_fill_td(&transfer->tds[index],0,td_status,uhci_token(urb,pid,endpoint,0,packet->length),buffer);
		transfer->lengths[index]=packet->length;
	}
	return 0;
}

static int uhci_build_control(uhci_controller*uhci,usb_urb*urb,uhci_bounce*bounce,uhci_transfer*transfer,unsigned max_packet){
	unsigned data_count=uhci_packet_count(urb->transfer_buffer_length,max_packet);
	unsigned pid=urb->transfer_buffer_length&&(urb->setup_packet.bRequestType&USB_DIR_IN)?UHCI_TOKEN_IN:UHCI_TOKEN_OUT;
	uint32_t status=uhci_td_status_base(urb->dev);
	size_t remaining=urb->transfer_buffer_length;
	dma_addr_t data=bounce->dma;
	unsigned index=0,toggle=1;
	if(urb->transfer_buffer_length&&!data_count)RET(EOVERFLOW);
	if(data_count>UINT_MAX-2U)RET(EOVERFLOW);
	CHKRET(uhci_alloc_block(uhci,transfer,data_count+2U,sizeof(urb->setup_packet)));
	transfer->control=true;
	transfer->in=pid==UHCI_TOKEN_IN;
	transfer->data_first=1U;
	transfer->data_count=data_count;
	transfer->status_index=data_count+1U;
	uhci_fill_td(
		&transfer->tds[index],uhci_td_dma(transfer,index+1U),status,
		uhci_token(urb,UHCI_TOKEN_SETUP,0,0,sizeof(urb->setup_packet)),
		transfer->dma+(dma_addr_t)((uint8_t*)&transfer->tds[transfer->td_count]-(uint8_t*)transfer->block)
	);
	index++;
	while(remaining){
		size_t length=MIN(remaining,(size_t)max_packet);
		uint32_t td_status=status;
		if(pid==UHCI_TOKEN_IN&&length<remaining)td_status|=UHCI_TD_SHORT_PACKET;
		uhci_fill_td(&transfer->tds[index],uhci_td_dma(transfer,index+1U),td_status,uhci_token(urb,pid,0,toggle,length),data);
		transfer->lengths[index]=length;
		data+=length;
		remaining-=length;
		toggle^=1U;
		index++;
	}
	pid=pid==UHCI_TOKEN_IN?UHCI_TOKEN_OUT:UHCI_TOKEN_IN;
	uhci_fill_td(&transfer->tds[index],0,status|UHCI_TD_IOC,uhci_token(urb,pid,0,1,0),0);
	memcpy((uint8_t*)transfer->block+transfer->block_size,&urb->setup_packet,sizeof(urb->setup_packet));
	return 0;
}

static int uhci_build_common(uhci_controller*uhci,usb_urb*urb,uhci_bounce*bounce,uhci_transfer*transfer,uhci_device_state*state,unsigned max_packet){
	unsigned endpoint=urb->endpoint_address&USB_ENDPOINT_NUMBER_MASK;
	unsigned direction=!!(urb->endpoint_address&USB_DIR_IN);
	unsigned data_count=uhci_packet_count(urb->transfer_buffer_length,max_packet);
	unsigned pid=direction?UHCI_TOKEN_IN:UHCI_TOKEN_OUT;
	unsigned toggle=!!(state->toggle[direction]&BIT(endpoint));
	bool zero=urb->type==USB_TRANSFER_BULK&&!direction&&urb->transfer_buffer_length&&
		(urb->transfer_flags&USB_ZERO_PACKET)&&urb->transfer_buffer_length%max_packet==0;
	uint32_t status=uhci_td_status_base(urb->dev);
	size_t remaining=urb->transfer_buffer_length;
	dma_addr_t data=bounce->dma;
	unsigned index=0;
	if(urb->transfer_buffer_length&&!data_count)RET(EOVERFLOW);
	if(zero&&data_count==UINT_MAX)RET(EOVERFLOW);
	if(zero)data_count++;
	if(!data_count)data_count=1;
	CHKRET(uhci_alloc_block(uhci,transfer,data_count,0));
	transfer->in=direction;
	transfer->periodic=urb->type==USB_TRANSFER_INTERRUPT;
	transfer->data_count=data_count;
	transfer->status_index=data_count-1U;
	while(index<data_count){
		size_t length=MIN(remaining,(size_t)max_packet);
		uint32_t td_status=status;
		if(direction&&(index+1U<data_count||(urb->transfer_flags&USB_SHORT_NOT_OK)))td_status|=UHCI_TD_SHORT_PACKET;
		if(index+1U==data_count)td_status|=UHCI_TD_IOC;
		uhci_fill_td(
			&transfer->tds[index],index+1U<data_count?uhci_td_dma(transfer,index+1U):0,
			td_status,uhci_token(urb,pid,endpoint,toggle,length),length?data:0
		);
		transfer->lengths[index]=length;
		data+=length;
		remaining-=length;
		toggle^=1U;
		index++;
	}
	return 0;
}

int uhci_alloc_transfer(uhci_controller*uhci,usb_urb*urb,uhci_bounce*bounce,uhci_transfer*transfer,uhci_device_state*state){
	unsigned max_packet;
	int r;
	memzero(transfer,sizeof(*transfer));
	if(urb->type==USB_TRANSFER_ISOCHRONOUS)return uhci_build_iso(uhci,urb,bounce,transfer);
	if(urb->dev->speed!=USB_SPEED_LOW&&urb->dev->speed!=USB_SPEED_FULL)RET(ENOTSUP);
	if(urb->type==USB_TRANSFER_CONTROL)max_packet=uhci_ep0_packet(urb->dev);
	else{
		max_packet=urb->endpoint->max_packet_size;
		if(urb->type==USB_TRANSFER_BULK&&urb->dev->speed==USB_SPEED_LOW)RET(EINVAL);
	}
	if(!max_packet||max_packet>64U)RET(EINVAL);
	if(urb->type==USB_TRANSFER_CONTROL)r=uhci_build_control(uhci,urb,bounce,transfer,max_packet);
	else r=uhci_build_common(uhci,urb,bounce,transfer,state,max_packet);
	if(r)return r;
	uhci_desc_set(&transfer->qh->link,(uint32_t)uhci->terminal_dma|UHCI_LINK_QH);
	uhci_desc_set(&transfer->qh->element,(uint32_t)uhci_td_dma(transfer,0));
	return 0;
}

void uhci_free_transfer(uhci_controller*uhci,uhci_transfer*transfer){
	if(!transfer)return;
	free(transfer->lengths);
	if(transfer->block)dma_free_coherent(uhci->dev,transfer->block_size,transfer->block,transfer->dma);
	memzero(transfer,sizeof(*transfer));
}

static unsigned uhci_interrupt_interval(usb_urb*urb){
	unsigned requested=urb->interval?:1U;
	unsigned interval=1U;
	requested=MIN(requested,128U);
	while((interval<<1)<=requested)interval<<=1;
	urb->interval=interval;
	return interval;
}

int uhci_schedule(uhci_controller*uhci,uhci_transfer*transfer,usb_urb*urb,bool enable){
	if(unlikely(!uhci||!transfer||!urb||!uhci->frame_list))RET(EINVAL);
	if(enable){
		dma_sync_single_for_device(uhci->dev,transfer->dma,transfer->block_size,DMA_BIDIRECTIONAL);
		uhci_frame_list_clear(uhci);
		if(transfer->isochronous){
			for(unsigned index=0;index<transfer->td_count;index++){
				unsigned frame=(transfer->phase+index*transfer->interval)&(UHCI_NUM_FRAMES-1U);
				uhci->frame_list[frame]=usb_cpu_to_le32((uint32_t)uhci_td_dma(transfer,index));
			}
		}else{
			uint32_t link=usb_cpu_to_le32((uint32_t)transfer->dma|UHCI_LINK_QH);
			unsigned interval=transfer->periodic?uhci_interrupt_interval(urb):1U;
			unsigned phase=transfer->periodic?(uhci_frame_number(uhci)+1U)&(interval-1U):0;
			transfer->interval=interval;
			transfer->phase=phase;
			for(unsigned frame=phase;frame<UHCI_NUM_FRAMES;frame+=interval)uhci->frame_list[frame]=link;
		}
		dma_sync_single_for_device(uhci->dev,uhci->frame_dma,UHCI_NUM_FRAMES*sizeof(*uhci->frame_list),DMA_BIDIRECTIONAL);
		mem_barrier();
		transfer->linked=true;
		return 0;
	}
	if(!transfer->linked)return 0;
	uhci_frame_list_clear(uhci);
	mem_barrier();
	usb_hcd_delay_ms(2);
	transfer->linked=false;
	return 0;
}

static size_t uhci_td_actual(const uhci_td*td){
	uint32_t status=uhci_desc_get(&td->status);
	return (status+1U)&UHCI_TD_ACTUAL_MASK;
}

static int uhci_td_result(const uhci_td*td){
	uint32_t status=uhci_desc_get(&td->status)&UHCI_TD_ERROR_MASK;
	uint32_t token=uhci_desc_get(&td->token);
	bool out=(token&0xffU)!=UHCI_TOKEN_IN;
	if(!status)return 0;
	if(status&UHCI_TD_BITSTUFF)return EPROTO;
	if(status&UHCI_TD_CRC_TIMEOUT)return out?EPROTO:EILSEQ;
	if(status&UHCI_TD_BABBLE)return EOVERFLOW;
	if(status&UHCI_TD_BUFFER_ERROR)return ENOSR;
	if(status&UHCI_TD_STALLED)return EPIPE;
	return EIO;
}

static size_t uhci_transfer_actual(uhci_transfer*transfer,unsigned*short_index){
	size_t actual=0;
	if(short_index)*short_index=UINT_MAX;
	for(unsigned index=0;index<transfer->data_count;index++){
		unsigned td_index=transfer->data_first+index;
		uint32_t status=uhci_desc_get(&transfer->tds[td_index].status);
		size_t length;
		if(status&UHCI_TD_ACTIVE)break;
		length=uhci_td_actual(&transfer->tds[td_index]);
		if(length>transfer->lengths[td_index])length=0;
		actual+=length;
		if(length<transfer->lengths[td_index]){
			if(short_index)*short_index=td_index;
			break;
		}
	}
	return actual;
}

static bool uhci_transfer_has_error(uhci_transfer*transfer,int*result){
	for(unsigned index=0;index<transfer->td_count;index++){
		uint32_t status=uhci_desc_get(&transfer->tds[index].status);
		int r;
		if(status&UHCI_TD_ACTIVE)continue;
		if((r=uhci_td_result(&transfer->tds[index]))!=0){
			*result=r;
			return true;
		}
	}
	return false;
}

static int uhci_controller_result(uhci_controller*uhci){
	uint16_t status=uhci_readw(uhci,UHCI_REG_STATUS);
	if(status==UINT16_MAX)RET(ENODEV);
	if(status&(UHCI_STATUS_SYSTEM|UHCI_STATUS_PROCESS|UHCI_STATUS_HALTED)){
		uhci->running=false;
		RET(EIO);
	}
	return 0;
}

static int uhci_wait_iso(uhci_controller*uhci,uhci_transfer*transfer,usb_urb*urb){
	unsigned timeout=urb->timeout_ms?:USB_DEFAULT_TIMEOUT_MS;
	for(unsigned elapsed=0;elapsed<=timeout;elapsed++){
		bool complete=true;
		if(usb_urb_cancelled(urb))RET(ECANCELED);
		if(!uhci->running)RET(EIO);
		CHKRET(uhci_controller_result(uhci));
		dma_sync_single_for_cpu(uhci->dev,transfer->dma,transfer->block_size,DMA_BIDIRECTIONAL);
		for(unsigned index=0;index<transfer->td_count;index++)
			if(uhci_desc_get(&transfer->tds[index].status)&UHCI_TD_ACTIVE)complete=false;
		if(complete)return 0;
		if(elapsed==timeout)break;
		usb_hcd_wait_event(&uhci->hcd,1);
	}
	RET(ETIMEDOUT);
}

int uhci_wait_transfer(uhci_controller*uhci,uhci_transfer*transfer,usb_urb*urb){
	unsigned timeout=urb->timeout_ms?:USB_DEFAULT_TIMEOUT_MS;
	bool status_restarted=false;
	if(transfer->isochronous)return uhci_wait_iso(uhci,transfer,urb);
	for(unsigned elapsed=0;elapsed<=timeout;elapsed++){
		unsigned short_index;
		uint32_t last_status;
		int r;
		if(usb_urb_cancelled(urb))RET(ECANCELED);
		if(!uhci->running)RET(EIO);
		CHKRET(uhci_controller_result(uhci));
		dma_sync_single_for_cpu(uhci->dev,transfer->dma,transfer->block_size,DMA_BIDIRECTIONAL);
		if(uhci_transfer_has_error(transfer,&r))return r;
		urb->actual_length=uhci_transfer_actual(transfer,&short_index);
		if(short_index!=UINT_MAX){
			if(!transfer->control)return urb->transfer_flags&USB_SHORT_NOT_OK?EREMOTEIO:0;
			if(!status_restarted){
				uhci_desc_set(&transfer->qh->element,(uint32_t)uhci_td_dma(transfer,transfer->status_index));
				dma_sync_single_for_device(uhci->dev,transfer->dma,sizeof(*transfer->qh),DMA_TO_DEVICE);
				status_restarted=true;
			}
		}
		last_status=uhci_desc_get(&transfer->tds[transfer->status_index].status);
		if(!(last_status&UHCI_TD_ACTIVE))return uhci_td_result(&transfer->tds[transfer->status_index]);
		if(elapsed==timeout)break;
		usb_hcd_wait_event(&uhci->hcd,1);
	}
	RET(ETIMEDOUT);
}

void uhci_collect_transfer(uhci_controller*uhci,uhci_transfer*transfer,usb_urb*urb){
	if(unlikely(!uhci||!transfer||!urb))return;
	dma_sync_single_for_cpu(uhci->dev,transfer->dma,transfer->block_size,DMA_BIDIRECTIONAL);
	if(transfer->isochronous){
		urb->actual_length=0;
		for(unsigned index=0;index<transfer->td_count;index++){
			usb_iso_packet_descriptor*packet=&urb->iso_frame_desc[index];
			uint32_t status=uhci_desc_get(&transfer->tds[index].status);
			int r=status&UHCI_TD_ACTIVE?EXDEV:uhci_td_result(&transfer->tds[index]);
			size_t actual=status&UHCI_TD_ACTIVE?0:uhci_td_actual(&transfer->tds[index]);
			if(actual>packet->length){
				actual=0;
				r=EOVERFLOW;
			}
			packet->actual_length=actual;
			packet->status=r;
			urb->actual_length+=actual;
		}
	}else urb->actual_length=uhci_transfer_actual(transfer,NULL);
}

void uhci_update_toggle(uhci_controller*uhci,usb_urb*urb,uhci_transfer*transfer,uhci_device_state*state,int result){
	unsigned endpoint,direction,next;
	uint16_t mask;
	(void)uhci;
	(void)result;
	if(urb->type==USB_TRANSFER_CONTROL||urb->type==USB_TRANSFER_ISOCHRONOUS)return;
	endpoint=urb->endpoint_address&USB_ENDPOINT_NUMBER_MASK;
	direction=!!(urb->endpoint_address&USB_DIR_IN);
	mask=BIT(endpoint);
	next=!!(state->toggle[direction]&mask);
	for(unsigned index=0;index<transfer->data_count;index++){
		uint32_t status=uhci_desc_get(&transfer->tds[index].status);
		if(status&UHCI_TD_ACTIVE)break;
		if(uhci_td_result(&transfer->tds[index]))break;
		next^=1U;
		if(uhci_td_actual(&transfer->tds[index])<transfer->lengths[index])break;
	}
	if(next)state->toggle[direction]|=mask;
	else state->toggle[direction]&=~mask;
}

void uhci_control_state(usb_urb*urb,uhci_device_state*state,int result){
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
