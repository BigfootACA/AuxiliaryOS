/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Synchronous xHCI control, bulk, interrupt and isochronous transfers
 */

#include "xhci-transfer.h"

int xhci_submission_begin(xhci_controller*xhci){
	int r;
	if(!xhci)return EINVAL;
	if((r=mutex_lock_uninterruptible(&xhci->submission_lock))!=0)return r;
	if(!__atomic_load_n(&xhci->running,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&xhci->submissions_blocked,__ATOMIC_ACQUIRE)){
		mutex_unlock(&xhci->submission_lock);
		return ENODEV;
	}
	return 0;
}

void xhci_submission_end(xhci_controller*xhci){
	if(xhci)mutex_unlock(&xhci->submission_lock);
}

static void bounce_unmap_iso(
	xhci_controller*xhci,usb_urb*urb,
	xhci_bounce*bounce
){
	if(!bounce->cpu)return;
	dma_sync_single_for_cpu(xhci->dev,bounce->dma,bounce->length,bounce->direction);
	if(bounce->direction==DMA_FROM_DEVICE)for(unsigned i=0;i<urb->number_of_packets;i++){
		usb_iso_packet_descriptor*packet=&urb->iso_frame_desc[i];
		size_t count=MIN(packet->actual_length,packet->length);
		if(!count||packet->offset>=bounce->length)continue;
		count=MIN(count,bounce->length-packet->offset);
		memcpy((uint8_t*)urb->transfer_buffer+packet->offset,(uint8_t*)bounce->cpu+packet->offset,count);
	}
	dma_free_coherent(xhci->dev,bounce->length,bounce->cpu,bounce->dma);
	memzero(bounce,sizeof(*bounce));
}

static void bounce_quarantine(xhci_device*xdev,xhci_bounce*bounce){
	if(!bounce->cpu)return;
	WARN_ON(xdev->quarantine_cpu!=NULL);
	if(xdev->quarantine_cpu)return;
	xdev->quarantine_cpu=bounce->cpu;
	xdev->quarantine_dma=bounce->dma;
	xdev->quarantine_length=bounce->length;
	memzero(bounce,sizeof(*bounce));
}

static void iso_deadline_init(xhci_iso_deadline*deadline,const usb_urb*urb){
	deadline->timeout=urb->timeout_ms?:USB_DEFAULT_TIMEOUT_MS;
	deadline->timed=timer_is_initialized();
	deadline->expires=deadline->timed?
		timer_read_milliseconds()+deadline->timeout:0;
}

static unsigned iso_deadline_remaining(const xhci_iso_deadline*deadline){
	uint64_t now;
	uint64_t left;
	if(!deadline->timed)return deadline->timeout;
	now=timer_read_milliseconds();
	if(now>=deadline->expires)return 0;
	left=deadline->expires-now;
	return (unsigned)MIN(left,(uint64_t)UINT_MAX);
}

static unsigned xhci_iso_ist(const xhci_controller*xhci){
	uint32_t hcs2=mmio_read32(xhci->base+8U);
	unsigned ist=hcs2&7U;
	return hcs2&BIT(3)?ist*8U:ist;
}

static unsigned iso_current_uframe(const xhci_controller*xhci){
	return mmio_read32(xhci->runtime)&XHCI_MFINDEX_MASK;
}

static unsigned iso_target_frame(const usb_urb*urb,unsigned packet){
	uint64_t target=(uint64_t)urb->start_frame+(uint64_t)packet*urb->interval;
	if(urb->dev->speed<=USB_SPEED_FULL)return (unsigned)target&XHCI_ISO_FRAME_MASK;
	return (unsigned)(target>>3)&XHCI_ISO_FRAME_MASK;
}

static bool iso_frame_in_window(unsigned target,unsigned start,unsigned end){
	return ((target-start)&XHCI_ISO_FRAME_MASK)<=
		((end-start)&XHCI_ISO_FRAME_MASK);
}

static void iso_frame_window(xhci_controller*xhci,unsigned*start,unsigned*end){
	unsigned current=iso_current_uframe(xhci);
	unsigned first=(current+xhci_iso_ist(xhci)+1U+7U)&~7U;
	unsigned last=(current+XHCI_ISO_FRAME_WINDOW)&~7U;
	*start=(first>>3)&XHCI_ISO_FRAME_MASK;
	*end=(last>>3)&XHCI_ISO_FRAME_MASK;
}

static void iso_set_start(usb_urb*urb,unsigned uframe){
	if(urb->dev->speed<=USB_SPEED_FULL)
		urb->start_frame=(uframe>>3)&XHCI_ISO_FRAME_MASK;
	else urb->start_frame=uframe&XHCI_MFINDEX_MASK;
}

static int iso_wait_for_start(
	xhci_controller*xhci,usb_urb*urb,
	const xhci_iso_deadline*deadline,unsigned lead
){
	unsigned target=urb->dev->speed<=USB_SPEED_FULL?
		(urb->start_frame&XHCI_ISO_FRAME_MASK)<<3:
		urb->start_frame&XHCI_MFINDEX_MASK;
	while(true){
		unsigned current=iso_current_uframe(xhci);
		unsigned distance=(target-current)&XHCI_MFINDEX_MASK;
		if(usb_urb_cancelled(urb))RET(ECANCELED);
		if(mmio_read32(xhci->op+4)&XHCI_STS_FATAL)RET(EIO);
		if(!iso_deadline_remaining(deadline))RET(ETIMEDOUT);
		if(distance>=BIT(13)){
			iso_set_start(urb,(current+lead+7U)&~7U);
			return 0;
		}
		if(distance<=lead)return 0;
		usb_hcd_wait_event(&xhci->hcd,1);
	}
}

static int iso_prepare_schedule(
	xhci_controller*xhci,xhci_endpoint*ep,
	usb_urb*urb,const xhci_iso_deadline*deadline
){
	unsigned interval_uframes;
	unsigned lead;
	unsigned current;
	unsigned start;
	unsigned end;
	unsigned target;
	if(ep->interval>=sizeof(interval_uframes)*CHAR_BIT)RET(EOVERFLOW);
	interval_uframes=1U<<ep->interval;
	urb->interval=urb->dev->speed<=USB_SPEED_FULL?
		MAX(interval_uframes>>3,1U):interval_uframes;
	lead=xhci_iso_ist(xhci)+XHCI_ISO_CFC_DELAY;
	current=iso_current_uframe(xhci);
	if(urb->transfer_flags&USB_ISO_ASAP){
		iso_set_start(urb,(current+lead+7U)&~7U);
		return 0;
	}
	if(!(xhci->hcc_params&XHCI_HCC_CFC))
		return iso_wait_for_start(xhci,urb,deadline,lead);
	iso_frame_window(xhci,&start,&end);
	target=iso_target_frame(urb,0);
	if(!iso_frame_in_window(target,start,end)||target==start){
		target=(start+1U)&XHCI_ISO_FRAME_MASK;
		if(urb->dev->speed<=USB_SPEED_FULL)urb->start_frame=target;
		else urb->start_frame=target<<3;
	}
	return 0;
}

static uint32_t iso_schedule_bits(
	xhci_controller*xhci,const usb_urb*urb,
	unsigned packet
){
	unsigned start;
	unsigned end;
	unsigned target;
	if((urb->transfer_flags&USB_ISO_ASAP)||!(xhci->hcc_params&XHCI_HCC_CFC))return XHCI_TRB_SIA;
	iso_frame_window(xhci,&start,&end);
	target=iso_target_frame(urb,packet);
	if(!iso_frame_in_window(target,start,end))return XHCI_TRB_SIA;
	return XHCI_TRB_FRAME_ID(target);
}

static unsigned iso_trbs_needed(
	const xhci_bounce*bounce,
	const usb_iso_packet_descriptor*packet
){
	unsigned count=xhci_trb_count(bounce->dma+packet->offset,packet->length);
	return count?:1U;
}

static void iso_burst_fields(
	const xhci_controller*xhci,
	const xhci_endpoint*ep,const usb_urb*urb,size_t length,
	unsigned*burst,unsigned*last_burst
){
	unsigned packets=(unsigned)((length+ep->max_packet-1U)/ep->max_packet);
	unsigned burst_size;
	if(!packets)packets=1;
	*burst=*last_burst=0;
	if(xhci->version<0x100U)return;
	if(urb->dev->speed>=USB_SPEED_SUPER){
		burst_size=(unsigned)ep->max_burst+1U;
		*burst=(packets+burst_size-1U)/burst_size-1U;
		*last_burst=(packets-1U)%burst_size;
	}else *last_burst=packets-1U;
}

static int iso_queue_td(
	xhci_controller*xhci,xhci_endpoint*ep,
	usb_urb*urb,xhci_bounce*bounce,xhci_iso_td*td,unsigned packet_index
){
	usb_iso_packet_descriptor*packet=&urb->iso_frame_desc[packet_index];
	dma_addr_t address=bounce->dma+packet->offset;
	dma_addr_t first_dma=0;
	size_t remaining=packet->length;
	size_t offset=0;
	unsigned count=iso_trbs_needed(bounce,packet);
	unsigned burst;
	unsigned last_burst;
	bool in=!!(urb->endpoint_address&USB_DIR_IN);
	if(count>XHCI_ISO_MAX_TRBS||!ep->max_packet)RET(EMSGSIZE);
	iso_burst_fields(xhci,ep,urb,packet->length,&burst,&last_burst);
	for(unsigned i=0;i<count;i++){
		dma_addr_t trb_dma;
		xhci_trb*queued;
		size_t chunk=remaining?xhci_trb_chunk(address+offset,remaining):0;
		size_t after=remaining-chunk;
		unsigned td_size=(unsigned)((after+ep->max_packet-1U)/ep->max_packet);
		uint32_t control;
		if(!i)control=XHCI_TRB_TYPE(XHCI_TRB_ISOCH)|
			iso_schedule_bits(xhci,urb,packet_index)|
			XHCI_TRB_TBC(burst)|XHCI_TRB_TLBPC(last_burst);
		else control=XHCI_TRB_TYPE(XHCI_TRB_NORMAL);
		if(in)control|=XHCI_TRB_ISP;
		if(i+1U<count)control|=XHCI_TRB_CHAIN;
		else control|=XHCI_TRB_IOC;
		if(i)queued=xhci_ring_enqueue(xhci,&ep->ring,address+offset,(uint32_t)chunk|(MIN(td_size,31U)<<17),control,&trb_dma);
		else queued=xhci_ring_enqueue_staged(
				xhci,&ep->ring,address+offset,(uint32_t)chunk|(MIN(td_size,31U)<<17),control,&trb_dma
			);
		if(!queued)RET(ENOSPC);
		if(!i)first_dma=trb_dma;
		td->trb_length[i]=chunk;
		offset+=chunk;
		remaining-=chunk;
	}
	if(remaining||first_dma<ep->ring.dma)RET(EPROTO);
	td->first=(unsigned)((first_dma-ep->ring.dma)/sizeof(xhci_trb));
	td->trbs=count;
	CHKRET(xhci_ring_publish(xhci,&ep->ring,first_dma));
	td->queued=true;
	return 0;
}

static int iso_queue_available(
	xhci_controller*xhci,xhci_endpoint*ep,
	usb_urb*urb,xhci_bounce*bounce,xhci_iso_td*tds,unsigned capacity,
	unsigned*next,unsigned*used,bool*added
){
	*added=false;
	while(*next<urb->number_of_packets){
		unsigned needed=iso_trbs_needed(bounce,&urb->iso_frame_desc[*next]);
		if(needed>capacity||needed>XHCI_ISO_MAX_TRBS)RET(EMSGSIZE);
		if(needed>capacity-*used)break;
		CHKRET(iso_queue_td(xhci,ep,urb,bounce,&tds[*next],*next));
		*used+=needed;
		(*next)++;
		*added=true;
	}
	return 0;
}

static int iso_queue_available_publish(
	xhci_controller*xhci,xhci_device*xdev,xhci_endpoint*ep,
	usb_urb*urb,xhci_bounce*bounce,xhci_iso_td*tds,unsigned capacity,
	unsigned*next,unsigned*used,bool*added
){
	int r=xhci_submission_begin(xhci);
	if(r)return r;
	r=iso_queue_available(xhci,ep,urb,bounce,tds,capacity,next,used,added);
	if(!r&&*added){
		mem_barrier();
		mmio_write32(xhci->doorbells+xdev->slot_id*4U,ep->dci);
	}
	xhci_submission_end(xhci);
	return r;
}

static int iso_find_td(
	const xhci_endpoint*ep,const xhci_iso_td*tds,
	unsigned limit,dma_addr_t pointer,unsigned*position
){
	dma_addr_t offset;
	unsigned trb_index;
	pointer&=~0xfULL;
	if(pointer<ep->ring.dma)return -1;
	offset=pointer-ep->ring.dma;
	if(offset%sizeof(xhci_trb))return -1;
	trb_index=(unsigned)(offset/sizeof(xhci_trb));
	if(trb_index>=ep->ring.count)return -1;
	for(unsigned i=0;i<limit;i++){
		const xhci_iso_td*td=&tds[i];
		if(!td->queued||td->done)continue;
		for(unsigned n=0;n<td->trbs;n++)
			if((td->first+n)%ep->ring.count==trb_index){
				*position=n;
				return (int)i;
			}
	}
	return -1;
}

static size_t iso_event_actual(
	const xhci_iso_td*td,unsigned position,
	size_t residual,bool*invalid
){
	size_t actual=0;
	*invalid=false;
	for(unsigned i=0;i<position;i++)actual+=td->trb_length[i];
	if(residual>td->trb_length[position]){
		*invalid=true;
		return actual;
	}
	return actual+td->trb_length[position]-residual;
}

static int iso_packet_status(unsigned code,bool in,size_t residual,bool invalid){
	if(invalid)return EPROTO;
	switch(code){
		case XHCI_COMP_SUCCESS:
			return residual&&!in?EPROTO:0;
		case XHCI_COMP_SHORT_PACKET:return in?0:EPROTO;
		case XHCI_COMP_MISSED_SERVICE:return EXDEV;
		case XHCI_COMP_STALL:
		case XHCI_COMP_INCOMPATIBLE:
		case XHCI_COMP_USB_TRANSACTION:
		case XHCI_COMP_SPLIT_TRANSACTION:return EPROTO;
		case XHCI_COMP_BABBLE:
		case XHCI_COMP_ISOCH_OVERRUN:return EOVERFLOW;
		case XHCI_COMP_BANDWIDTH_OVERRUN:return ECOMM;
		case XHCI_COMP_DATA_BUFFER_ERROR:return EFAULT;
		case XHCI_COMP_STOPPED:
		case XHCI_COMP_STOPPED_INVALID:
		case XHCI_COMP_STOPPED_SHORT:return ECANCELED;
		default:{
			int r=usb_hcd_result_from_cc(code);
			return r?:EIO;
		}
	}
}

static bool iso_error_mid_td(
	unsigned code,const xhci_iso_td*td,
	unsigned position
){
	if(position+1U>=td->trbs)return false;
	return code==XHCI_COMP_BABBLE||code==XHCI_COMP_ISOCH_OVERRUN||
		code==XHCI_COMP_MISSED_SERVICE||
		code==XHCI_COMP_USB_TRANSACTION||
		code==XHCI_COMP_SPLIT_TRANSACTION;
}

static bool iso_process_event(
	usb_urb*urb,xhci_iso_td*td,unsigned packet,
	unsigned position,unsigned code,size_t residual
){
	usb_iso_packet_descriptor*frame=&urb->iso_frame_desc[packet];
	bool invalid;
	size_t actual=iso_event_actual(td,position,residual,&invalid);
	if(!td->error_mid_td){
		frame->actual_length=MIN(actual,frame->length);
		frame->status=iso_packet_status(code,!!(urb->endpoint_address&USB_DIR_IN),residual,invalid);
		if(iso_error_mid_td(code,td,position)){
			td->error_mid_td=true;
			return false;
		}
	}
	return !td->error_mid_td||position+1U>=td->trbs;
}

static void iso_complete_td(
	usb_urb*urb,xhci_iso_td*td,unsigned packet,
	int default_status,unsigned*used,unsigned*completed
){
	usb_iso_packet_descriptor*frame=&urb->iso_frame_desc[packet];
	if(td->done)return;
	if(frame->status==EINPROGRESS){
		frame->actual_length=0;
		frame->status=default_status;
	}
	td->done=true;
	WARN_ON(*used<td->trbs);
	if(*used>=td->trbs)*used-=td->trbs;
	(*completed)++;
}

static void iso_fail_pending(usb_urb*urb,int status){
	for(unsigned i=0;i<urb->number_of_packets;i++){
		usb_iso_packet_descriptor*frame=&urb->iso_frame_desc[i];
		if(frame->status==EINPROGRESS){
			frame->actual_length=0;
			frame->status=status;
		}
	}
}

static void iso_note_missed(usb_urb*urb,xhci_iso_td*tds,unsigned limit){
	for(unsigned i=0;i<limit;i++){
		usb_iso_packet_descriptor*frame=&urb->iso_frame_desc[i];
		if(!tds[i].queued||tds[i].done||frame->status!=EINPROGRESS)continue;
		frame->actual_length=0;
		frame->status=EXDEV;
		tds[i].error_mid_td=true;
		return;
	}
}

int xhci_submit_isochronous(xhci_controller*xhci,xhci_device*xdev,usb_urb*urb){
	xhci_endpoint*ep;
	xhci_iso_td*tds=NULL;
	xhci_bounce bounce;
	xhci_iso_deadline deadline;
	unsigned next=0;
	unsigned used=0;
	unsigned completed=0;
	unsigned capacity;
	unsigned dci;
	bool added;
	bool dma_safe=true;
	bool in=!!(urb->endpoint_address&USB_DIR_IN);
	int r;
	CHKRET(xhci_configure_endpoint(xhci,xdev,urb->endpoint));
	dci=(urb->endpoint_address&USB_ENDPOINT_NUMBER_MASK)*2U+in;
	ep=&xdev->endpoints[dci];
	iso_deadline_init(&deadline,urb);
	CHKRET(iso_prepare_schedule(xhci,ep,urb,&deadline));
	if(usb_urb_cancelled(urb))RET(ECANCELED);
	if((r=xhci_bounce_map(xhci,urb,in,&bounce))!=0)return r;
	tds=zalloc(sizeof(*tds)*urb->number_of_packets);
	if(!tds){
		r=ENOMEM;
		goto done;
	}
	capacity=ep->ring.count-1U;
	if(!capacity){
		r=ENOSPC;
		goto done;
	}
	r=iso_queue_available_publish(xhci,xdev,ep,urb,&bounce,tds,capacity,
		&next,&used,&added);
	if(r!=0)goto abort;
	if(!added){
		r=ENOSPC;
		goto abort;
	}
	while(completed<urb->number_of_packets){
		xhci_trb event={0};
		dma_addr_t pointer;
		unsigned wait_ms=iso_deadline_remaining(&deadline);
		unsigned position;
		unsigned code;
		int packet;
		bool seen;
		bool terminal;
		if(!wait_ms){
			r=ETIMEDOUT;
			goto abort;
		}
		r=xhci_wait_transfer(xhci,xdev->slot_id,ep->dci,0,
			&ep->ring,0,0,&event,urb,wait_ms);
		seen=XHCI_TRB_GET_TYPE(event.control)==XHCI_TRB_TRANSFER_EVENT;
		if(!seen)goto abort;
		code=XHCI_TRB_CC(event.status);
		pointer=(dma_addr_t)event.parameter_lo|((dma_addr_t)event.parameter_hi<<32);
		if(!pointer){
			if(code==XHCI_COMP_MISSED_SERVICE){
				iso_note_missed(urb,tds,next);
				continue;
			}
			r=r?:EPROTO;
			goto abort;
		}
		packet=iso_find_td(ep,tds,next,pointer,&position);
		if(packet<0)continue;
		for(unsigned i=0;i<(unsigned)packet;i++)
			if(tds[i].queued&&!tds[i].done)
				iso_complete_td(urb,&tds[i],i,EXDEV,&used,&completed);
		terminal=iso_process_event(urb,&tds[packet],(unsigned)packet,position,code,event.status&0xffffffU);
		if(terminal)iso_complete_td(urb,&tds[packet],(unsigned)packet,EPROTO,&used,&completed);
		if(code==XHCI_COMP_STALL||code==XHCI_COMP_INCOMPATIBLE){
			iso_fail_pending(urb,EPROTO);
			if(xhci_reset_endpoint(xhci,xdev,urb->endpoint_address)!=0)
				dma_safe=xhci_recover_transfer(xhci,xdev,(uint8_t)dci,0,false);
			r=dma_safe?0:EIO;
			goto done;
		}
		if(!terminal)continue;
		r=iso_queue_available_publish(xhci,xdev,ep,urb,&bounce,tds,capacity,
			&next,&used,&added);
		if(r!=0)goto abort;
	}
	r=0;
	goto done;
abort:
	if(!r)r=EIO;
	iso_fail_pending(urb,r);
	dma_safe=xhci_recover_transfer(xhci,xdev,(uint8_t)dci,0,false);
done:
	if(dma_safe)bounce_unmap_iso(xhci,urb,&bounce);
	else bounce_quarantine(xdev,&bounce);
	free(tds);
	return r;
}
