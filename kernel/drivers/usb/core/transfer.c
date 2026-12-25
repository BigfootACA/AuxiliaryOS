/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Synchronous USB URB and transfer helpers
 *
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<kernel/core/driver.h>
#include<kernel/usb/usb.h>
#include"usb-internal.h"

#ifdef CONFIG_FULL_SELFTEST
#define USB_TEST_EVENT_DRAIN_TIMEOUT 5000U
static struct{
	spinlock lock;
	wait_queue wait;
	usb_device*device;
	task*reader;
	usb_transfer_type type;
	uint8_t endpoint_address;
	bool in;
	size_t length;
	uint64_t deadline;
	unsigned timeout_ms;
	int result;
	usb_urb*urb;
	bool armed;
	bool claimed;
	bool staged;
	bool staged_checked;
	bool entered;
	bool done;
	bool unregistering;
	bool canceling;
	bool cancel_hold;
	bool cancel_holding;
	unsigned callbacks;
	unsigned readers;
	unsigned urb_refs;
}usb_test_gate={
	.lock=spinlock_initiator,
	.wait=wait_queue_initiator("usb-test-gate"),
};
static struct{
	spinlock lock;
	wait_queue wait;
	usb_test_event_fn callback;
	void*private;
	unsigned callbacks;
	unsigned callback_generation;
	bool unregistering;
}usb_test_events={
	.lock=spinlock_initiator,
	.wait=wait_queue_initiator("usb-test-events"),
};
static void usb_test_event_call(const char*event,usb_urb*urb);
static bool usb_test_gate_idle(void);
static void usb_test_gate_maybe_finish_unregister(void);
#endif

void usb_init_urb(usb_urb*urb){
	if(!urb)return;
	memzero(urb,sizeof(*urb));
	spinlock_init(&urb->state_lock);
	urb->idle_wait=wait_queue_initiator("usb-urb-idle");
}

usb_urb*usb_alloc_urb(void){
	usb_urb*urb;
	if(unlikely(!(urb=zalloc(sizeof(*urb)))))EPRET(ENOMEM);
	spinlock_init(&urb->state_lock);
	urb->idle_wait=wait_queue_initiator("usb-urb-idle");
	urb->allocated=true,urb->owner_count=1;
	return urb;
}

usb_urb*usb_alloc_iso_urb(unsigned packets){
	usb_urb*urb;
	size_t size;
	if(unlikely(!packets||packets>USB_MAX_ISO_PACKETS))
		return PSETERR(EINVAL);
	if((size_t)packets>(SIZE_MAX-sizeof(*urb))/sizeof(usb_iso_packet_descriptor))
		return PSETERR(EOVERFLOW);
	size=sizeof(*urb)+packets*sizeof(usb_iso_packet_descriptor);
	if(unlikely(!(urb=zalloc(size))))return PSETERR(ENOMEM);
	spinlock_init(&urb->state_lock);
	urb->idle_wait=wait_queue_initiator("usb-urb-idle");
	urb->allocated=true,urb->owner_count=1,urb->iso_capacity=packets;
	urb->iso_storage=(usb_iso_packet_descriptor*)(urb+1);
	urb->iso_frame_desc=urb->iso_storage;
	return urb;
}

usb_urb*usb_get_urb(usb_urb*urb){
	if(!urb)return NULL;
	spinlock_lock(&urb->state_lock);
	if(
		WARN_ON(
			!urb->allocated||!urb->owner_count||urb->free_pending||
			urb->owner_count==UINT_MAX
		)
	){
		spinlock_unlock(&urb->state_lock);
		return NULL;
	}
	urb->owner_count++;
	spinlock_unlock(&urb->state_lock);
	return urb;
}

void usb_free_urb(usb_urb*urb){
	bool release;
	if(!urb)return;
	spinlock_lock(&urb->state_lock);
	if(!urb->allocated||!urb->owner_count){
		spinlock_unlock(&urb->state_lock);
		return;
	}
	urb->owner_count--;
	if(urb->owner_count){
		spinlock_unlock(&urb->state_lock);
		return;
	}
	urb->allocated=false,urb->free_pending=true;
	release=!urb->use_count&&!urb->api_count;
	spinlock_unlock(&urb->state_lock);
	if(release)free(urb);
}

static void reset_filled_urb(usb_urb*urb){
	usb_iso_packet_descriptor*storage=urb->iso_storage;
	unsigned capacity=urb->iso_capacity;
	/* Fill operations do not change lifecycle state or URB-owned storage. */
	memzero(&urb->dev,offsetof(usb_urb,state_lock)-offsetof(usb_urb,dev));
	urb->iso_storage=storage,urb->iso_capacity=capacity;
	urb->timeout_ms=USB_DEFAULT_TIMEOUT_MS;
}

void usb_fill_control_urb(usb_urb*urb,usb_device*udev,const usb_ctrlrequest*setup,void*data,size_t len,usb_complete_fn complete,void*context){
	if(!urb)return;
	reset_filled_urb(urb);
	urb->dev=udev,urb->type=USB_TRANSFER_CONTROL;
	urb->transfer_buffer=data,urb->transfer_buffer_length=len;
	urb->complete=complete,urb->context=context;
	if(setup)memcpy(&urb->setup_packet,setup,sizeof(*setup));
}

void usb_fill_bulk_urb(usb_urb*urb,usb_device*udev,uint8_t endpoint,void*data,size_t len,usb_complete_fn complete,void*context){
	if(!urb)return;
	reset_filled_urb(urb);
	urb->dev=udev,urb->type=USB_TRANSFER_BULK,urb->endpoint_address=endpoint;
	urb->transfer_buffer=data,urb->transfer_buffer_length=len;
	urb->complete=complete,urb->context=context;
}

void usb_fill_int_urb(usb_urb*urb,usb_device*udev,uint8_t endpoint,void*data,size_t len,unsigned interval,usb_complete_fn complete,void*context){
	if(!urb)return;
	reset_filled_urb(urb);
	urb->dev=udev,urb->type=USB_TRANSFER_INTERRUPT;
	urb->endpoint_address=endpoint,urb->interval=interval;
	urb->transfer_buffer=data,urb->transfer_buffer_length=len;
	urb->complete=complete,urb->context=context;
}

int usb_fill_iso_urb(
	usb_urb*urb,usb_device*udev,uint8_t endpoint,void*data,size_t len,
	usb_iso_packet_descriptor*packets,unsigned packet_count,unsigned interval,
	unsigned start_frame,unsigned flags,usb_complete_fn complete,void*context
){
	usb_iso_packet_descriptor*descriptors;
	if(unlikely(!urb||!packet_count||packet_count>USB_MAX_ISO_PACKETS||(flags&~USB_ISO_ASAP)))RET(EINVAL);
	if(urb->iso_storage&&urb->iso_capacity>=packet_count){
		descriptors=urb->iso_storage;
		if(packets&&packets!=descriptors)memcpy(descriptors,packets,packet_count*sizeof(*descriptors));
	}else{
		if(!packets)RET(ENOSPC);
		descriptors=packets;
	}
	reset_filled_urb(urb);
	urb->dev=udev,urb->type=USB_TRANSFER_ISOCHRONOUS;
	urb->endpoint_address=endpoint,urb->interval=interval;
	urb->transfer_buffer=data,urb->transfer_buffer_length=len;
	urb->iso_frame_desc=descriptors,urb->number_of_packets=packet_count;
	urb->start_frame=start_frame,urb->transfer_flags=flags;
	urb->complete=complete,urb->context=context;
	return 0;
}

static int validate_control(usb_urb*urb){
	size_t expected=usb_get_le16(&urb->setup_packet.wLength);
	if(urb->endpoint_address||urb->endpoint)return EINVAL;
	if(expected!=urb->transfer_buffer_length)return EINVAL;
	if(expected&&!urb->transfer_buffer)return EINVAL;
	return 0;
}

static int iso_packet_limit(const usb_urb*urb,const usb_endpoint*endpoint,size_t*limit){
	uint16_t raw=usb_get_le16(&endpoint->desc.wMaxPacketSize);
	size_t packet=raw&0x7ffU;
	unsigned mult=(raw>>11)&3U;
	if(unlikely(!limit||!packet))return EPROTO;
	switch(urb->dev->speed){
		case USB_SPEED_FULL:
			if(unlikely(raw&~0x7ffU||packet>1023U))return EPROTO;
			*limit=packet;
			return 0;
		case USB_SPEED_HIGH:
			if(unlikely(raw&0xe000U||mult==3U||packet>1024U))return EPROTO;
			*limit=packet*((size_t)mult+1U);
			return 0;
		case USB_SPEED_SUPER:
		case USB_SPEED_SUPER_PLUS:{
			size_t maximum,interval;
			unsigned burst,ss_mult;
			if(unlikely(raw&~0x7ffU||packet>1024U||!endpoint->has_ss_companion||endpoint->ss_comp.bMaxBurst>15U))
				return EPROTO;
			burst=(unsigned)endpoint->ss_comp.bMaxBurst+1U;
			ss_mult=(endpoint->ss_comp.bmAttributes&3U)+1U;
			if(unlikely(ss_mult>3U))return EPROTO;
			maximum=packet*(size_t)burst*ss_mult;
			interval=usb_get_le16(&endpoint->ss_comp.wBytesPerInterval);
			if(unlikely(interval>maximum))return EPROTO;
			*limit=interval;
			return 0;
		}
		default:return EPROTO;
	}
}

static int validate_iso_urb(usb_urb*urb,usb_endpoint*endpoint){
	size_t previous=0,limit;
	int r;
	if(
		unlikely(
			!urb->number_of_packets||urb->number_of_packets>USB_MAX_ISO_PACKETS||
			!urb->iso_frame_desc||(urb->transfer_flags&~USB_ISO_ASAP)
		)
	)RET(EINVAL);
	if(!urb->interval)urb->interval=endpoint->desc.bInterval;
	if(unlikely(urb->interval<1U||urb->interval>16U))RET(EINVAL);
	if(unlikely((r=iso_packet_limit(urb,endpoint,&limit))!=0))return r;
	for(unsigned i=0;i<urb->number_of_packets;i++){
		usb_iso_packet_descriptor*packet=&urb->iso_frame_desc[i];
		if(
			packet->offset<previous||packet->length>limit||
			packet->offset>urb->transfer_buffer_length||
			packet->length>urb->transfer_buffer_length-packet->offset
		)
			RET(EMSGSIZE);
		previous=packet->offset+packet->length;
		packet->actual_length=0,packet->status=EINPROGRESS;
	}
	urb->error_count=0;
	return 0;
}

static int validate_data_urb(usb_urb*urb){
	usb_endpoint*endpoint;
	uint8_t type;
	bool in;
	if(!(urb->endpoint_address&USB_ENDPOINT_NUMBER_MASK))return EINVAL;
	if(urb->transfer_buffer_length&&!urb->transfer_buffer)return EINVAL;
	if(!(endpoint=usb_find_endpoint(urb->dev,urb->endpoint_address)))return ENOENT;
	if(urb->endpoint&&urb->endpoint!=endpoint)return EINVAL;
	type=usb_endpoint_type(endpoint);
	in=!!(urb->endpoint_address&USB_DIR_IN);
	if(urb->type==USB_TRANSFER_BULK&&type!=USB_ENDPOINT_XFER_BULK)return EINVAL;
	if(urb->type==USB_TRANSFER_INTERRUPT&&type!=USB_ENDPOINT_XFER_INT)return EINVAL;
	if(urb->type==USB_TRANSFER_ISOCHRONOUS&&type!=USB_ENDPOINT_XFER_ISOC)
		return EINVAL;
	urb->endpoint=endpoint;
	if(urb->type==USB_TRANSFER_BULK){
		if(endpoint->streams&&(!urb->stream_id||urb->stream_id>endpoint->streams))return EINVAL;
		if(!endpoint->streams&&urb->stream_id)return EINVAL;
	}else if(urb->stream_id)return EINVAL;
	if(urb->type==USB_TRANSFER_ISOCHRONOUS)return validate_iso_urb(urb,endpoint);
	if(urb->transfer_flags&~(USB_SHORT_NOT_OK|USB_ZERO_PACKET))return EINVAL;
	if((urb->transfer_flags&USB_SHORT_NOT_OK)&&!in)return EINVAL;
	if((urb->transfer_flags&USB_ZERO_PACKET)&&(urb->type!=USB_TRANSFER_BULK||in))return EINVAL;
	if(urb->type==USB_TRANSFER_INTERRUPT&&!urb->interval)
		urb->interval=endpoint->desc.bInterval?:1;
	return 0;
}

static void finish_iso_urb(usb_urb*urb,int status){
	size_t actual=0;
	unsigned errors=0;
	if(status<0)status=status==INT_MIN?EIO:-status;
	for(unsigned i=0;i<urb->number_of_packets;i++){
		usb_iso_packet_descriptor*packet=&urb->iso_frame_desc[i];
		if(packet->status<0)
			packet->status=packet->status==INT_MIN?EIO:-packet->status;
		if(packet->status==EINPROGRESS)packet->status=status?:EIO;
		if(packet->actual_length>packet->length){
			packet->actual_length=0,packet->status=EOVERFLOW;
		}
		if(packet->actual_length<=SIZE_MAX-actual)
			actual+=packet->actual_length;
		else packet->actual_length=0,packet->status=EOVERFLOW;
		if(packet->status)errors++;
	}
	urb->actual_length=actual,urb->error_count=errors;
}

static int validate_urb(usb_urb*urb,usb_hcd*hcd){
	usb_device*udev;
	if(unlikely(!urb||!hcd||!(udev=urb->dev)||!udev->bus))return ENODEV;
	if(unlikely(!udev->registered&&!udev->enumerating))return ENODEV;
	if(urb->type==USB_TRANSFER_CONTROL)return validate_control(urb);
	if(urb->type!=USB_TRANSFER_BULK&&urb->type!=USB_TRANSFER_INTERRUPT&&urb->type!=USB_TRANSFER_ISOCHRONOUS)return EINVAL;
	if(!udev->registered)return ENODEV;
	return validate_data_urb(urb);
}

/* Poll a contended HCD lock so usb_kill_urb() cancellation is observed. */
static int usb_hcd_lock_io(usb_hcd*hcd,usb_urb*urb){
	for(;;){
		int r;
		if(usb_urb_cancelled(urb))return ECANCELED;
		r=mutex_lock_timeout(&hcd->io_lock,1);
		if(r!=ETIMEDOUT&&r!=EBUSY)return r;
	}
}

static void usb_urb_release_use(usb_urb*urb){
	bool release=false;
	spinlock_lock(&urb->state_lock);
	if(WARN_ON(!urb->use_count)){
		spinlock_unlock(&urb->state_lock);
		return;
	}
	urb->use_count--;
	if(!urb->use_count){
		wait_queue_wake_all(&urb->idle_wait);
		release=urb->free_pending&&!urb->api_count;
	}
	spinlock_unlock(&urb->state_lock);
	if(release)free(urb);
}

int usb_submit_urb(usb_urb*urb){
	usb_callback_guard callback_guard;
	usb_hcd*hcd=NULL;
	usb_device*udev=NULL;
	usb_urb**at;
	bool io_locked=false;
	int r;
	if(unlikely((r=usb_hcd_acquire_urb(urb,&hcd,&udev))!=0))RET(r);
	if(unlikely((r=validate_urb(urb,hcd))!=0))goto release;
	spinlock_lock(&urb->state_lock);
	if(unlikely(urb->free_pending||urb->reject)){
		r=urb->reject?EPERM:EINVAL;
		spinlock_unlock(&urb->state_lock);
		goto release;
	}
	if(unlikely(urb->submitted||urb->use_count==UINT_MAX)){
		r=urb->submitted?EBUSY:EOVERFLOW;
		spinlock_unlock(&urb->state_lock);
		goto release;
	}
	urb->submitted=true,urb->hcd=hcd,urb->use_count++;
	__atomic_store_n(&urb->cancel_requested,false,__ATOMIC_RELEASE);
	spinlock_unlock(&urb->state_lock);
	urb->actual_length=0,urb->status=0;
	if(!hcd->ops->parallel_urbs){
		if(unlikely((r=usb_hcd_lock_io(hcd,urb))!=0))goto complete;
		io_locked=true;
	}
	if(unlikely(__atomic_load_n(&hcd->stopping,__ATOMIC_ACQUIRE)||!hcd->started||!hcd->bus.registered))r=ENODEV;
	else if(unlikely(usb_urb_cancelled(urb)))r=ECANCELED;
	else{
		spinlock_lock(&hcd->state_lock);
		urb->active_next=hcd->active_urb;
		hcd->active_urb=urb;
		spinlock_unlock(&hcd->state_lock);
		if(unlikely(usb_urb_cancelled(urb)))r=ECANCELED;
		else r=hcd->ops->submit_urb(hcd,urb);
		spinlock_lock(&hcd->state_lock);
		for(at=&hcd->active_urb;*at&&*at!=urb;at=&(*at)->active_next);
		if(*at)*at=urb->active_next;
		urb->active_next=NULL;
		spinlock_unlock(&hcd->state_lock);
	}
	if(r<0)r=r==INT_MIN?EIO:-r;
	if(urb->type!=USB_TRANSFER_ISOCHRONOUS&&!r&&urb->actual_length>urb->transfer_buffer_length){
		urb->actual_length=0,r=EOVERFLOW;
	}
	if(
		urb->type!=USB_TRANSFER_ISOCHRONOUS&&!r&&
		(urb->transfer_flags&USB_SHORT_NOT_OK)&&urb->actual_length<urb->transfer_buffer_length
	)r=EREMOTEIO;
	urb->status=r;
	if(io_locked)mutex_unlock(&hcd->io_lock);
	complete:
	if(r<0)r=r==INT_MIN?EIO:-r;
	if(urb->type==USB_TRANSFER_ISOCHRONOUS)finish_iso_urb(urb,r);
	if(r)urb->status=r;
	spinlock_lock(&urb->state_lock);
	urb->submitted=false,urb->hcd=NULL;
	spinlock_unlock(&urb->state_lock);
	if(urb->complete){
		usb_callback_guard_enter(&callback_guard,hcd,udev);
		urb->complete(urb);
		usb_callback_guard_exit(&callback_guard);
	}
	usb_urb_release_use(urb);
	usb_hcd_release_urb(hcd,udev);
#ifdef CONFIG_FULL_SELFTEST
	/* The device no longer counts this submitter: a disconnect may run before the submitter goes on. */
	usb_test_event_call("usb_test_submit_done",NULL);
#endif
	return r;
	release:
	usb_hcd_release_urb(hcd,udev);
	return r;
}

int usb_cancel_urb(usb_urb*urb){
	usb_hcd*hcd;
	if(unlikely(!urb))RET(EINVAL);
	spinlock_lock(&urb->state_lock);
	if(!urb->submitted){
		spinlock_unlock(&urb->state_lock);
		RET(ENOENT);
	}
	__atomic_store_n(&urb->cancel_requested,true,__ATOMIC_RELEASE);
	hcd=urb->hcd;
	spinlock_unlock(&urb->state_lock);
#ifdef CONFIG_FULL_SELFTEST
	usb_test_event_call("usb_test_cancel",urb);
#endif
	if(hcd)usb_hcd_notify_event(hcd,false);
	return 0;
}

void usb_kill_urb(usb_urb*urb){
	usb_hcd*hcd=NULL;
	if(!urb)return;
	spinlock_lock(&urb->state_lock);
	if(WARN_ON(urb->reject==UINT_MAX||urb->api_count==UINT_MAX)){
		spinlock_unlock(&urb->state_lock);
		return;
	}
	urb->reject++,urb->api_count++;
	if(urb->submitted){
		__atomic_store_n(&urb->cancel_requested,true,__ATOMIC_RELEASE);
		hcd=urb->hcd;
		if(hcd)usb_hcd_notify_event(hcd,false);
	}
	spinlock_unlock(&urb->state_lock);
	for(;;){
		bool release=false;
		spinlock_lock(&urb->state_lock);
		if(!urb->use_count){
			if(WARN_ON(!urb->reject||!urb->api_count)){
				spinlock_unlock(&urb->state_lock);
				return;
			}
			urb->reject--,urb->api_count--;
			release=urb->free_pending&&!urb->api_count;
			spinlock_unlock(&urb->state_lock);
			if(release)free(urb);
			return;
		}
		(void)wait_queue_wait_guarded_uninterruptible(&urb->idle_wait,&urb->state_lock);
		spinlock_unlock(&urb->state_lock);
	}
}

void usb_poison_urb(usb_urb*urb){
	usb_hcd*hcd=NULL;
	if(unlikely(!urb))return;
	spinlock_lock(&urb->state_lock);
	if(WARN_ON(urb->reject==UINT_MAX||urb->api_count==UINT_MAX||urb->poison_count==UINT_MAX)){
		spinlock_unlock(&urb->state_lock);
		return;
	}
	urb->reject++,urb->api_count++,urb->poison_count++;
	__atomic_store_n(&urb->poisoned,true,__ATOMIC_RELEASE);
	if(urb->submitted){
		__atomic_store_n(&urb->cancel_requested,true,__ATOMIC_RELEASE);
		hcd=urb->hcd;
		if(hcd)usb_hcd_notify_event(hcd,false);
	}
	spinlock_unlock(&urb->state_lock);
	for(;;){
		bool release=false;
		spinlock_lock(&urb->state_lock);
		if(!urb->use_count){
			if(WARN_ON(!urb->api_count)){
				spinlock_unlock(&urb->state_lock);
				return;
			}
			urb->api_count--;
			release=urb->free_pending&&!urb->api_count;
			spinlock_unlock(&urb->state_lock);
			if(release)free(urb);
			return;
		}
		(void)wait_queue_wait_guarded_uninterruptible(&urb->idle_wait,&urb->state_lock);
		spinlock_unlock(&urb->state_lock);
	}
}

void usb_unpoison_urb(usb_urb*urb){
	if(unlikely(!urb))return;
	spinlock_lock(&urb->state_lock);
	if(urb->poison_count){
		if(WARN_ON(!urb->reject)){
			spinlock_unlock(&urb->state_lock);
			return;
		}
		urb->poison_count--,urb->reject--;
		__atomic_store_n(&urb->poisoned,urb->poison_count!=0,__ATOMIC_RELEASE);
	}
	spinlock_unlock(&urb->state_lock);
}

void usb_cancel_device_urbs(usb_device*udev){
	usb_hcd*hcd;
	usb_urb*urb;
	bool wake=false;
	if(!udev||!udev->bus||(hcd=udev->bus->hcd)==NULL)return;
	spinlock_lock(&hcd->state_lock);
	for(urb=hcd->active_urb;urb;urb=urb->active_next)
		if(urb->dev==udev)
			__atomic_store_n(&urb->cancel_requested,true,__ATOMIC_RELEASE),wake=true;
	spinlock_unlock(&hcd->state_lock);
#ifdef CONFIG_FULL_SELFTEST
	usb_test_event_call("usb_test_detach",NULL);
#endif
	if(wake)usb_hcd_notify_event(hcd,false);
}

bool usb_urb_cancelled(const usb_urb*urb){
	return urb&&__atomic_load_n(&urb->cancel_requested,__ATOMIC_ACQUIRE);
}

#ifdef CONFIG_FULL_SELFTEST
void usb_test_cancel_device_urbs(usb_device*udev){
	usb_cancel_device_urbs(udev);
}

static uint64_t usb_test_gate_deadline(unsigned timeout_ms){
	uint64_t now=timer_read_milliseconds();
	return timeout_ms>UINT64_MAX-now?UINT64_MAX:now+timeout_ms;
}

static void usb_test_event_call(const char*event,usb_urb*urb){
	usb_test_event_fn callback=NULL;
	void*private=NULL;
	spinlock_lock(&usb_test_events.lock);
	if(usb_test_events.callback&&!usb_test_events.unregistering)
		callback=usb_test_events.callback,private=usb_test_events.private;
	if(callback)usb_test_events.callbacks++,
		usb_test_events.callback_generation++;
	spinlock_unlock(&usb_test_events.lock);
	if(callback){
		callback(private,event,urb);
		spinlock_lock(&usb_test_events.lock);
		usb_test_events.callbacks--,
		usb_test_events.callback_generation++;
		spinlock_unlock(&usb_test_events.lock);
		wait_queue_wake_all(&usb_test_events.wait);
	}
}

int usb_test_event_register(usb_test_event_fn callback,void*private){
	int r=0;
	if(unlikely(!callback))RET(EINVAL);
	spinlock_lock(&usb_test_events.lock);
	if(usb_test_events.callback||usb_test_events.unregistering||
	   usb_test_events.callbacks)r=EBUSY;
	else usb_test_events.callback=callback,usb_test_events.private=private;
	spinlock_unlock(&usb_test_events.lock);
	return r;
}

static bool usb_test_event_drain(unsigned timeout_ms){
	uint64_t deadline=usb_test_gate_deadline(timeout_ms);
	while(true){
		bool idle,stable;
		unsigned generation;
		spinlock_lock(&usb_test_events.lock);
		generation=usb_test_events.callback_generation;
		idle=!usb_test_events.callbacks;
		spinlock_unlock(&usb_test_events.lock);
		if(idle){
			spinlock_lock(&usb_test_events.lock);
			stable=!usb_test_events.callbacks&&
				usb_test_events.callback_generation==generation;
			if(stable)
				usb_test_events.unregistering=false;
			spinlock_unlock(&usb_test_events.lock);
			if(stable)return true;
		}
		if(timer_read_milliseconds()>=deadline)return false;
		wait_queue_wait_timeout(&usb_test_events.wait,MIN(
			deadline-timer_read_milliseconds(),10
		));
	}
}

int usb_test_event_unregister(usb_test_event_fn callback){
	int r=0;
	spinlock_lock(&usb_test_events.lock);
	if(usb_test_events.callback&&usb_test_events.callback!=callback)r=ENOENT;
	else if(usb_test_events.callback)usb_test_events.callback=NULL,usb_test_events.private=NULL;
	if(!r)usb_test_events.unregistering=true;
	spinlock_unlock(&usb_test_events.lock);
	wait_queue_wake_all(&usb_test_events.wait);
	if(r)return r;
	r=usb_test_event_drain(USB_TEST_EVENT_DRAIN_TIMEOUT)?0:ETIMEDOUT;
	return r;
}

int usb_test_event_unregister_all(void){
	int r;
	spinlock_lock(&usb_test_events.lock);
	usb_test_events.callback=NULL;
	usb_test_events.private=NULL;
	usb_test_events.unregistering=true;
	spinlock_unlock(&usb_test_events.lock);
	wait_queue_wake_all(&usb_test_events.wait);
	r=usb_test_event_drain(USB_TEST_EVENT_DRAIN_TIMEOUT)?0:ETIMEDOUT;
	return r;
}

bool usb_test_event_idle(void){
	bool idle;
	spinlock_lock(&usb_test_events.lock);
	idle=!usb_test_events.callback&&!usb_test_events.unregistering&&
		!usb_test_events.callbacks;
	spinlock_unlock(&usb_test_events.lock);
	return idle;
}

bool usb_test_event_wait_unregistered(unsigned timeout_ms){
	return usb_test_event_drain(timeout_ms);
}

int usb_test_gate_arm(
	usb_device*device,task*reader,usb_transfer_type type,
	uint8_t endpoint_address,bool in,size_t length,unsigned timeout_ms
){
	int r=0;
	if(unlikely(!device||!endpoint_address||!length||!timeout_ms))RET(EINVAL);
	spinlock_lock(&usb_test_gate.lock);
	if(usb_test_gate.armed||usb_test_gate.claimed||usb_test_gate.unregistering||
	   usb_test_gate.readers||usb_test_gate.urb_refs||usb_test_gate.callbacks||
	   usb_test_gate.canceling)
		r=EBUSY;
	else{
		usb_test_gate.device=device;
		usb_test_gate.reader=reader;
		usb_test_gate.type=type;
		usb_test_gate.endpoint_address=endpoint_address;
		usb_test_gate.in=in;
		usb_test_gate.length=length;
		usb_test_gate.timeout_ms=timeout_ms;
		usb_test_gate.result=EINPROGRESS;
		usb_test_gate.urb=NULL;
		usb_test_gate.armed=true;
		usb_test_gate.claimed=false;
		usb_test_gate.staged=false;
		usb_test_gate.staged_checked=false;
		usb_test_gate.entered=false;
		usb_test_gate.done=false;
	}
	spinlock_unlock(&usb_test_gate.lock);
	if(!r)wait_queue_wake_all(&usb_test_gate.wait);
	return r;
}

bool usb_test_gate_wait_entered(unsigned timeout_ms){
	uint64_t deadline=usb_test_gate_deadline(timeout_ms);
	while(true){
		uint64_t now;
		bool entered;
		spinlock_lock(&usb_test_gate.lock);
		entered=usb_test_gate.entered;
		spinlock_unlock(&usb_test_gate.lock);
		if(entered)return true;
		now=timer_read_milliseconds();
		if(now>=deadline)return false;
		(void)wait_queue_wait_timeout(&usb_test_gate.wait,deadline-now);
	}
}

bool usb_test_gate_staged(void){
	bool staged;
	spinlock_lock(&usb_test_gate.lock);
	staged=usb_test_gate.staged_checked&&usb_test_gate.staged;
	spinlock_unlock(&usb_test_gate.lock);
	return staged;
}

int usb_test_gate_result(void){
	int result;
	spinlock_lock(&usb_test_gate.lock);
	result=usb_test_gate.done?usb_test_gate.result:EINPROGRESS;
	spinlock_unlock(&usb_test_gate.lock);
	return result;
}

void usb_test_gate_release(int result){
	usb_urb*urb;
	spinlock_lock(&usb_test_gate.lock);
	if(usb_test_gate.claimed&&!usb_test_gate.done&&usb_test_gate.result==EINPROGRESS)
		usb_test_gate.result=result;
	if(usb_test_gate.claimed&&!usb_test_gate.done)
		usb_test_gate.done=true;
	urb=usb_test_gate.urb;
	if(urb)usb_test_gate.urb_refs++;
	spinlock_unlock(&usb_test_gate.lock);
	if(urb)usb_test_event_call("usb_test_gate_release",urb);
	spinlock_lock(&usb_test_gate.lock);
	if(urb&&usb_test_gate.urb_refs)usb_test_gate.urb_refs--;
	spinlock_unlock(&usb_test_gate.lock);
	usb_test_gate_maybe_finish_unregister();
	wait_queue_wake_all(&usb_test_gate.wait);
}

int usb_test_gate_cancel(void){
	int r=ENOENT;
	usb_urb*urb=NULL;
	spinlock_lock(&usb_test_gate.lock);
	if(usb_test_gate.claimed&&!usb_test_gate.done&&usb_test_gate.urb)
		urb=usb_test_gate.urb,usb_test_gate.urb_refs++;
	usb_test_gate.canceling=true;
	if(usb_test_gate.cancel_hold)usb_test_gate.cancel_holding=true;
	spinlock_unlock(&usb_test_gate.lock);
	wait_queue_wake_all(&usb_test_gate.wait);
	while(true){
		bool holding;
		spinlock_lock(&usb_test_gate.lock);
		holding=usb_test_gate.cancel_hold&&usb_test_gate.cancel_holding;
		spinlock_unlock(&usb_test_gate.lock);
		if(!holding)break;
		wait_queue_wait_timeout(&usb_test_gate.wait,10);
	}
	if(urb)r=usb_cancel_urb(urb);
	if(urb){
		spinlock_lock(&usb_test_gate.lock);
		if(usb_test_gate.urb_refs)usb_test_gate.urb_refs--;
		usb_test_gate.canceling=false;
		spinlock_unlock(&usb_test_gate.lock);
		usb_test_gate_maybe_finish_unregister();
		wait_queue_wake_all(&usb_test_gate.wait);
	} else {
		spinlock_lock(&usb_test_gate.lock);
		usb_test_gate.canceling=false;
		spinlock_unlock(&usb_test_gate.lock);
		usb_test_gate_maybe_finish_unregister();
		wait_queue_wake_all(&usb_test_gate.wait);
	}
	return r;
}

bool usb_test_gate_cancel_started(unsigned timeout_ms){
	uint64_t deadline=usb_test_gate_deadline(timeout_ms);
	while(true){
		bool started;
		spinlock_lock(&usb_test_gate.lock);
		started=usb_test_gate.canceling;
		spinlock_unlock(&usb_test_gate.lock);
		if(started)return true;
		if(timer_read_milliseconds()>=deadline)return false;
		wait_queue_wait_timeout(&usb_test_gate.wait,10);
	}
}

void usb_test_gate_cancel_hold(void){
	spinlock_lock(&usb_test_gate.lock);
	usb_test_gate.cancel_hold=true;
	spinlock_unlock(&usb_test_gate.lock);
}

void usb_test_gate_cancel_release(void){
	spinlock_lock(&usb_test_gate.lock);
	usb_test_gate.cancel_hold=false;
	usb_test_gate.cancel_holding=false;
	spinlock_unlock(&usb_test_gate.lock);
	wait_queue_wake_all(&usb_test_gate.wait);
}

void usb_test_gate_disarm(void){
	spinlock_lock(&usb_test_gate.lock);
	usb_test_gate.armed=false;
	usb_test_gate.staged=false;
	usb_test_gate.staged_checked=false;
	if(usb_test_gate.result==EINPROGRESS)
		usb_test_gate.result=ECANCELED;
	usb_test_gate.entered=false;
	usb_test_gate.done=true;
	spinlock_unlock(&usb_test_gate.lock);
	usb_test_event_call("usb_test_disarm",NULL);
	usb_test_gate_maybe_finish_unregister();
	wait_queue_wake_all(&usb_test_gate.wait);
}

bool usb_test_gate_disarmed(void){
	return usb_test_gate_idle();
}

int usb_test_gate_unregister(void){
	uint64_t deadline=usb_test_gate_deadline(1000);
	spinlock_lock(&usb_test_gate.lock);
	usb_test_gate.unregistering=true;
	usb_test_gate.armed=false;
	if(usb_test_gate.result==EINPROGRESS)
		usb_test_gate.result=ECANCELED;
	usb_test_gate.done=true;
	spinlock_unlock(&usb_test_gate.lock);
	wait_queue_wake_all(&usb_test_gate.wait);
	while(true){
		bool idle=usb_test_gate_idle();
		if(idle)break;
		if(timer_read_milliseconds()>=deadline){
			usb_test_gate_maybe_finish_unregister();
			return ETIMEDOUT;
		}
		wait_queue_wait_timeout(&usb_test_gate.wait,10);
	}
	usb_test_gate_maybe_finish_unregister();
	return 0;
}

static bool usb_test_gate_matches(usb_urb*urb,task*reader){
	return usb_test_gate.armed&&!usb_test_gate.claimed&&!usb_test_gate.unregistering&&
		urb->dev==usb_test_gate.device&&
		(!usb_test_gate.reader||reader==usb_test_gate.reader)&&
		urb->endpoint_address==usb_test_gate.endpoint_address&&
		!!(urb->endpoint_address&USB_DIR_IN)==usb_test_gate.in&&
		urb->type==usb_test_gate.type&&
		urb->transfer_buffer_length==usb_test_gate.length;
}

static bool usb_test_gate_idle(void){
	bool idle;
	spinlock_lock(&usb_test_gate.lock);
	idle=!usb_test_gate.armed&&!usb_test_gate.claimed&&
		!usb_test_gate.callbacks&&
		!usb_test_gate.readers&&!usb_test_gate.urb_refs&&
		!usb_test_gate.canceling;
	spinlock_unlock(&usb_test_gate.lock);
	return idle;
}

static void usb_test_gate_maybe_finish_unregister(void){
	bool clear;
	if(!usb_test_gate_idle())return;
	spinlock_lock(&usb_test_gate.lock);
	clear=usb_test_gate.unregistering&&!usb_test_gate.armed&&
		!usb_test_gate.claimed&&!usb_test_gate.callbacks&&
		!usb_test_gate.readers&&!usb_test_gate.urb_refs&&
		!usb_test_gate.canceling;
	if(clear)usb_test_gate.unregistering=false;
	spinlock_unlock(&usb_test_gate.lock);
	if(clear)wait_queue_wake_all(&usb_test_gate.wait);
}

static int usb_test_gate_wait(usb_urb*urb){
	int result=EINPROGRESS;
	uint64_t deadline;
	spinlock_lock(&usb_test_gate.lock);
	deadline=usb_test_gate.deadline;
	spinlock_unlock(&usb_test_gate.lock);
	while(true){
		uint64_t now;
		bool armed;
		now=timer_read_milliseconds();
		if(now>=deadline){
			result=ETIMEDOUT;
			break;
		}
		/* Poll instead of blocking behind a concurrent usb_test_gate_cancel(). */
		if(spinlock_trylock(&usb_test_gate.lock)==0){
			result=usb_test_gate.result;
			armed=usb_test_gate.armed;
			spinlock_unlock(&usb_test_gate.lock);
			if(result!=EINPROGRESS)break;
			if(!armed){
				result=0;
				break;
			}
			if(usb_urb_cancelled(urb)){
				result=ECANCELED;
				break;
			}
		}
		now=timer_read_milliseconds();
		if(now>=deadline)continue;
		/* usb_cancel_device_urbs() wakes the HCD queue, not this private
		 * test queue, so re-check the URB cancellation flag periodically. */
		(void)wait_queue_wait_timeout(&usb_test_gate.wait,
			MIN(deadline-now,10));
	}
	spinlock_lock(&usb_test_gate.lock);
	if(usb_test_gate.result!=EINPROGRESS)result=usb_test_gate.result;
	usb_test_gate.result=result;
	usb_test_gate.done=true;
	spinlock_unlock(&usb_test_gate.lock);
	usb_test_event_call("usb_test_gate_done",urb);
	while(true){
		bool ready;
		spinlock_lock(&usb_test_gate.lock);
		ready=!usb_test_gate.canceling&&usb_test_gate.urb_refs==1;
		if(ready){
			usb_test_gate.claimed=false;
			usb_test_gate.urb=NULL;
			usb_test_gate.urb_refs--;
			usb_test_gate.readers--;
		}
		spinlock_unlock(&usb_test_gate.lock);
		if(ready)break;
		wait_queue_wait_timeout(&usb_test_gate.wait,10);
	}
	usb_test_gate_maybe_finish_unregister();
	wait_queue_wake_all(&usb_test_gate.wait);
	return result;
}

int usb_test_gate_enter(usb_urb*urb,bool staged){
	bool claimed=false;
	bool unregistering;
	task*reader;
	if(!urb)return 0;
	reader=task_current();
	spinlock_lock(&usb_test_gate.lock);
	unregistering=usb_test_gate.unregistering;
	if(unregistering)
		usb_test_gate.callbacks++;
	else if(usb_test_gate_matches(urb,reader)){
		usb_test_gate.urb=urb;
		usb_test_gate.claimed=true;
		usb_test_gate.urb_refs++;
		usb_test_gate.readers++;
		usb_test_gate.staged=staged;
		usb_test_gate.staged_checked=true;
		usb_test_gate.entered=true;
		usb_test_gate.deadline=usb_test_gate_deadline(usb_test_gate.timeout_ms);
		claimed=true;
	}
	spinlock_unlock(&usb_test_gate.lock);
	if(unregistering){
		usb_test_event_call("usb_test_gate_unregistered",urb);
		spinlock_lock(&usb_test_gate.lock);
		usb_test_gate.callbacks--;
		spinlock_unlock(&usb_test_gate.lock);
		usb_test_gate_maybe_finish_unregister();
		wait_queue_wake_all(&usb_test_gate.wait);
		return 0;
	}
	if(!claimed)return 0;
	usb_test_event_call("usb_test_gate_entered",urb);
	wait_queue_wake_all(&usb_test_gate.wait);
	return usb_test_gate_wait(urb);
}
#endif

int usb_control_msg(usb_device*udev,uint8_t request_type,uint8_t request,uint16_t value,uint16_t index,void*data,size_t len,size_t*actual){
	usb_ctrlrequest setup;
	usb_urb urb;
	int r;
	if(actual)*actual=0;
	if(unlikely(len>UINT16_MAX))RET(EMSGSIZE);
	memzero(&setup,sizeof(setup));
	setup.bRequestType=request_type,setup.bRequest=request;
	setup.wValue=usb_cpu_to_le16(value),setup.wIndex=usb_cpu_to_le16(index);
	setup.wLength=usb_cpu_to_le16((uint16_t)len);
	usb_init_urb(&urb);
	usb_fill_control_urb(&urb,udev,&setup,data,len,NULL,NULL);
	r=usb_submit_urb(&urb);
	if(actual)*actual=urb.actual_length;
	return r;
}

int usb_bulk_msg(usb_device*udev,uint8_t endpoint,void*data,size_t len,size_t*actual){
	usb_urb urb;
	int r;
	if(actual)*actual=0;
	usb_init_urb(&urb);
	usb_fill_bulk_urb(&urb,udev,endpoint,data,len,NULL,NULL);
	r=usb_submit_urb(&urb);
	if(actual)*actual=urb.actual_length;
	return r;
}

int usb_interrupt_msg(usb_device*udev,uint8_t endpoint,void*data,size_t len,unsigned interval,size_t*actual){
	usb_urb urb;
	int r;
	if(actual)*actual=0;
	usb_init_urb(&urb);
	usb_fill_int_urb(&urb,udev,endpoint,data,len,interval,NULL,NULL);
	r=usb_submit_urb(&urb);
	if(actual)*actual=urb.actual_length;
	return r;
}

int usb_reset_device(usb_device*udev){
	usb_hcd*hcd=NULL;
	bool prepared[USB_MAX_INTERFACES]={0};
	bool reset_owned=false;
	task*owner=task_current();
	int r=0;
	if(unlikely((r=usb_hcd_acquire_device(udev,&hcd))!=0))return r;
	if(unlikely(!hcd->ops||!hcd->ops->reset_device)){
		r=ENOTSUP;
		goto release;
	}
	spinlock_lock(&usb_lock);
	if(udev->reset_owner)r=udev->reset_owner==owner?EDEADLK:EBUSY;
	else udev->reset_owner=owner,reset_owned=true;
	spinlock_unlock(&usb_lock);
	if(r)goto release;
	for(unsigned i=0;i<udev->num_interfaces;i++){
		usb_driver*driver=udev->interfaces[i].driver;
		if(driver&&driver->reset_prepare){
			prepared[i]=true;
			if((r=driver->reset_prepare(&udev->interfaces[i]))!=0)break;
		}
	}
	if(!r){
		if((r=mutex_lock(&hcd->io_lock))==0){
			if(unlikely(!udev->registered||!udev->bus->registered||!hcd->started))r=ENODEV;
			else{
				r=hcd->ops->reset_device(hcd,udev);
				if(r<0)r=-r;
			}
			mutex_unlock(&hcd->io_lock);
		}
	}
	for(unsigned i=0;i<udev->num_interfaces;i++){
		usb_driver*driver=udev->interfaces[i].driver;
		int complete;
		if(!prepared[i]||!driver||!driver->reset_complete)continue;
		complete=driver->reset_complete(&udev->interfaces[i],r);
		if(!r&&complete)r=complete<0?-complete:complete;
	}
	spinlock_lock(&usb_lock);
	if(reset_owned&&udev->reset_owner==owner)udev->reset_owner=NULL;
	spinlock_unlock(&usb_lock);
	release:
	usb_hcd_release_device(hcd,udev);
	return r;
}

static int validate_stream_endpoints(usb_interface*interface,usb_endpoint**endpoints,unsigned endpoint_count,bool allocated){
	usb_host_interface*alt;
	if(unlikely(!interface||!endpoints||!endpoint_count||!(alt=interface->cur_altsetting)))return EINVAL;
	for(unsigned i=0;i<endpoint_count;i++){
		usb_endpoint*endpoint=endpoints[i];
		bool found=false;
		if(!endpoint||usb_endpoint_type(endpoint)!=USB_ENDPOINT_XFER_BULK||endpoint->interface!=interface)return EINVAL;
		for(unsigned n=0;n<alt->num_endpoints;n++)if(endpoint==&alt->endpoints[n]){
			found=true;
			break;
		}
		if(!found||!!endpoint->streams!=allocated)return EINVAL;
		for(unsigned n=0;n<i;n++)if(endpoints[n]==endpoint)return EINVAL;
	}
	return 0;
}

int usb_alloc_streams(usb_interface*interface,usb_endpoint**endpoints,unsigned endpoint_count,unsigned stream_count){
	usb_device*udev=interface?interface->udev:NULL;
	usb_hcd*hcd=NULL;
	bool owns_configuration=false;
	int r;
	if(unlikely(!udev||udev->speed<USB_SPEED_SUPER||!stream_count))ERET(EINVAL);
	if(unlikely((r=validate_stream_endpoints(interface,endpoints,endpoint_count,false))!=0))return -r;
	if(!udev->configuring||udev->configuration_owner!=task_current()){
		if(unlikely((r=usb_device_begin_configuration(udev,interface->probing?interface:NULL))!=0))return -r;
		owns_configuration=true;
	}
	if(unlikely((r=usb_hcd_acquire_device(udev,&hcd))!=0)){
		r=-r;
		goto done;
	}
	if(unlikely(!hcd->ops||!hcd->ops->alloc_streams||!hcd->ops->free_streams))r=-SETERR(ENOTSUP);
	else r=hcd->ops->alloc_streams(hcd,udev,endpoints,endpoint_count,stream_count);
	if(!r)r=-SETERR(EPROTO);
	if(r>0)for(unsigned i=0;i<endpoint_count;i++)endpoints[i]->streams=(unsigned)r;
	usb_hcd_release_device(hcd,udev);
	done:
	if(owns_configuration)usb_device_end_configuration(udev);
	return r;
}

int usb_free_streams(usb_interface*interface,usb_endpoint**endpoints,unsigned endpoint_count){
	usb_device*udev=interface?interface->udev:NULL;
	usb_hcd*hcd=NULL;
	bool owns_configuration=false;
	int r;
	if(unlikely(!udev||udev->speed<USB_SPEED_SUPER))RET(EINVAL);
	if(unlikely((r=validate_stream_endpoints(interface,endpoints,endpoint_count,true))!=0))return r;
	if(!udev->configuring||udev->configuration_owner!=task_current()){
		if(unlikely((r=usb_device_begin_configuration(udev,interface->probing?interface:NULL))!=0))return r;
		owns_configuration=true;
	}
	if(unlikely((r=usb_hcd_acquire_device(udev,&hcd))!=0))goto done;
	if(unlikely(!hcd->ops||!hcd->ops->free_streams))r=ENOTSUP;
	else r=hcd->ops->free_streams(hcd,udev,endpoints,endpoint_count);
	if(!r)for(unsigned i=0;i<endpoint_count;i++)endpoints[i]->streams=0;
	usb_hcd_release_device(hcd,udev);
	done:
	if(owns_configuration)usb_device_end_configuration(udev);
	return r;
}

int usb_configure_hub(usb_device*udev,unsigned ports,unsigned tt_think_time,bool multi_tt){
	usb_hcd*hcd=NULL;
	int r;
	if(unlikely(!udev||!ports||ports>31||tt_think_time>3))RET(EINVAL);
	if(unlikely((r=usb_hcd_acquire_device(udev,&hcd))!=0))return r;
	if(!hcd->ops||!hcd->ops->configure_hub){
		r=0;
		goto release;
	}
	if(unlikely((r=mutex_lock(&hcd->io_lock))!=0))goto release;
	if(unlikely(!udev->registered||!hcd->started))r=ENODEV;
	else{
		r=hcd->ops->configure_hub(hcd,udev,ports,tt_think_time,multi_tt);
		if(r<0)r=-r;
	}
	mutex_unlock(&hcd->io_lock);
	release:
	usb_hcd_release_device(hcd,udev);
	return r;
}
