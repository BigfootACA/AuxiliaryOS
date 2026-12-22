/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Generic USB device-controller and gadget-driver framework
 */

#define TAG "usb-gadget"
#include"gadget-framework.h"
#include<platform.h>
#include<kernel/ipc/ipcbus.h>

mutex gadget_registry_lock=mutex_initiator("usb-gadget-registry");
usb_gadget*udcs;
usb_gadget_driver*gadget_drivers;

static bool endpoint_type_supported(const usb_ep*ep,uint8_t type){
	switch(type){
		case USB_ENDPOINT_XFER_CONTROL:return ep->caps.type_control;
		case USB_ENDPOINT_XFER_ISOC:return ep->caps.type_iso;
		case USB_ENDPOINT_XFER_BULK:return ep->caps.type_bulk;
		case USB_ENDPOINT_XFER_INT:return ep->caps.type_int;
		default:return false;
	}
}

static bool endpoint_direction_supported(const usb_ep*ep,uint8_t address){
	if(address&USB_DIR_IN)return ep->caps.dir_in;
	return ep->caps.dir_out;
}

int usb_ep_enable(usb_ep*ep,const usb_endpoint_descriptor*desc,const usb_ss_endpoint_comp_descriptor*comp_desc){
	uint16_t interval,packet,raw;
	uint8_t address,type;
	unsigned attributes,transactions;
	int r;
	if(
		unlikely(
			!ep||!desc||!ep->ops||!ep->ops->enable||desc->bLength<sizeof(*desc)||
			desc->bDescriptorType!=USB_DT_ENDPOINT
		)
	)RET(EINVAL);
	address=desc->bEndpointAddress;
	type=desc->bmAttributes&USB_ENDPOINT_XFERTYPE_MASK;
	raw=usb_get_le16(&desc->wMaxPacketSize);
	packet=raw&0x7ffU;
	transactions=(raw>>11)&3U;
	if(
		unlikely(
			!(address&USB_ENDPOINT_NUMBER_MASK)||
			(address&~(USB_DIR_IN|USB_ENDPOINT_NUMBER_MASK))||!packet||
			(desc->bmAttributes&0xc0U)||(type!=USB_ENDPOINT_XFER_ISOC&&(desc->bmAttributes&~USB_ENDPOINT_XFERTYPE_MASK))||
			(type==USB_ENDPOINT_XFER_ISOC&&((desc->bmAttributes>>4)&3U)==3U)||
			type==USB_ENDPOINT_XFER_CONTROL||(raw&0xe000U)||transactions>2U||
			(transactions&&type!=USB_ENDPOINT_XFER_ISOC&&type!=USB_ENDPOINT_XFER_INT)||!endpoint_type_supported(ep,type)||
			!endpoint_direction_supported(ep,address)||(ep->maxpacket_limit&&packet>ep->maxpacket_limit)
		)
	)RET(EINVAL);
	if(comp_desc){
		attributes=comp_desc->bmAttributes;
		interval=usb_get_le16(&comp_desc->wBytesPerInterval);
		if(
			comp_desc->bLength<sizeof(*comp_desc)||comp_desc->bDescriptorType!=USB_DT_SS_ENDPOINT_COMP||
			comp_desc->bMaxBurst>15U||transactions
		)RET(EINVAL);
		if(type==USB_ENDPOINT_XFER_BULK){
			if((attributes&~0x1fU)||(attributes&0x1fU)>ep->max_streams||interval)RET(EINVAL);
		}else if(type==USB_ENDPOINT_XFER_ISOC){
			if(
				(attributes&~3U)||(attributes&3U)>2U||!interval||
				interval>packet*(comp_desc->bMaxBurst+1U)*((attributes&3U)+1U)
			)RET(EINVAL);
		}else if(attributes||!interval||interval>packet*(comp_desc->bMaxBurst+1U))RET(EINVAL);
	}
	if(ep->enabled)RET(EALREADY);
	if((r=ep->ops->enable(ep,desc,comp_desc))!=0)return r;
	ep->desc=desc;
	ep->comp_desc=comp_desc;
	ep->address=address;
	ep->maxpacket=packet;
	ep->enabled=true;
	ep->halted=false;
	ep->wedged=false;
	if(comp_desc){
		ep->maxburst=comp_desc->bMaxBurst;
		ep->mult=type==USB_ENDPOINT_XFER_ISOC?(comp_desc->bmAttributes&3U)+1U:1U;
	}else{
		ep->maxburst=0;
		ep->mult=(type==USB_ENDPOINT_XFER_ISOC||type==USB_ENDPOINT_XFER_INT)?transactions+1U:1U;
	}
	return 0;
}

int usb_ep_disable(usb_ep*ep){
	int r;
	if(unlikely(!ep||!ep->ops||!ep->ops->disable))RET(EINVAL);
	if(!ep->enabled)return 0;
	if((r=ep->ops->disable(ep))!=0)return r;
	ep->enabled=false;
	ep->desc=NULL;
	ep->comp_desc=NULL;
	ep->maxpacket=0;
	ep->maxburst=0;
	ep->mult=1;
	ep->halted=false;
	ep->wedged=false;
	return 0;
}

usb_request*usb_ep_alloc_request(usb_ep*ep){
	usb_request*request;
	if(unlikely(!ep||!ep->ops||!!ep->ops->alloc_request!=!!ep->ops->free_request))return PSETERR(EINVAL);
	if(ep->ops->alloc_request)request=ep->ops->alloc_request(ep);
	else request=zalloc(sizeof(*request));
	if(!request)return PSETERR(ENOMEM);
	request->ep=ep;
	request->status=EINPROGRESS;
	request->queue.prev=request->queue.next=NULL;
	request->allocated=true;
	request->completion_tracked=false;
	return request;
}

void usb_ep_free_request(usb_ep*ep,usb_request*request){
	if(!ep||!request||request->ep!=ep||!request->allocated||request->queued)return;
	request->allocated=false;
	if(ep->ops&&ep->ops->free_request)ep->ops->free_request(ep,request);
	else free(request);
}

int usb_ep_queue(usb_ep*ep,usb_request*request){
	unsigned streams=0;
	int r;
	if(
		unlikely(
			!ep||!request||request->ep!=ep||!request->allocated||!ep->ops||!ep->ops->queue||
			request->queued||(!request->buf&&request->length)
		)
	)RET(EINVAL);
	if(ep->address&&!ep->enabled)RET(ESHUTDOWN);
	if(ep->desc&&ep->comp_desc&&
	   (ep->desc->bmAttributes&USB_ENDPOINT_XFERTYPE_MASK)==USB_ENDPOINT_XFER_BULK)
		streams=usb_ss_max_streams(ep->comp_desc);
	if(request->stream_id>UINT16_MAX||
	   (streams?(!request->stream_id||request->stream_id>streams):request->stream_id))RET(EINVAL);
	request->actual=0;
	request->status=EINPROGRESS;
	request->queued=true;
	request->queued_at=timer_read_milliseconds();
	request->queue.prev=request->queue.next=NULL;
	if((r=ep->ops->queue(ep,request))!=0){
		request->status=r;
		request->queued=false;
		request->queue.prev=NULL;
		request->queue.next=NULL;
		return r;
	}
	return 0;
}

int usb_ep_dequeue(usb_ep*ep,usb_request*request){
	if(unlikely(!ep||!request||request->ep!=ep||!request->allocated||!request->queued||!ep->ops||!ep->ops->dequeue))RET(EINVAL);
	return ep->ops->dequeue(ep,request);
}

int usb_ep_set_halt(usb_ep*ep,bool value){
	int r;
	if(unlikely(!ep||!ep->ops||!ep->ops->set_halt))RET(EINVAL);
	if((r=ep->ops->set_halt(ep,value))!=0)return r;
	ep->halted=value;
	if(!value)ep->wedged=false;
	return 0;
}

int usb_ep_set_wedge(usb_ep*ep){
	int r;
	if(unlikely(!ep||!ep->ops))RET(EINVAL);
	if(ep->ops->set_wedge)r=ep->ops->set_wedge(ep);
	else if(ep->ops->set_halt)r=ep->ops->set_halt(ep,true);
	else r=ENOTSUP;
	if(!r)ep->halted=ep->wedged=true;
	return r;
}

int usb_ep_fifo_status(usb_ep*ep){
	if(unlikely(!ep))RET(EINVAL);
	if(ep->ops&&ep->ops->fifo_status)
		return ep->ops->fifo_status(ep);
	return ENOTSUP;
}

void usb_ep_fifo_flush(usb_ep*ep){
	if(ep&&ep->ops&&ep->ops->fifo_flush)ep->ops->fifo_flush(ep);
}

void usb_gadget_giveback_request(usb_ep*ep,usb_request*request,int status,size_t actual){
	usb_gadget*gadget;
	usb_request_complete_fn complete;
	bool tracked;
	if(unlikely(!ep||!request||request->ep!=ep||!request->allocated||!request->queued))return;
	request->actual=MIN(actual,request->length);
	request->status=status;
	request->queued=false;
	request->queue.prev=request->queue.next=NULL;
	complete=request->complete;
	gadget=ep->gadget;
	tracked=request->completion_tracked;
	if(complete&&!tracked)tracked=usb_gadget_begin_request_completion(request);
	request->completion_tracked=false;
	if(complete)complete(ep,request);
	if(tracked)gadget_driver_put(gadget);
}

usb_ep*usb_gadget_find_ep(usb_gadget*gadget,uint8_t address){
	usb_ep*ep;
	if(!gadget)return NULL;
	if(!(address&USB_ENDPOINT_NUMBER_MASK))return gadget->ep0;
	for(ep=gadget->endpoints;ep;ep=ep->next)
		if(ep->address==address)return ep;
	return NULL;
}

void usb_gadget_set_state(usb_gadget*gadget,usb_device_state state){
	if(!gadget||state>USB_STATE_SUSPENDED)return;
	spinlock_lock(&gadget->state_lock);
	gadget->state=state;
	spinlock_unlock(&gadget->state_lock);
}

static void gadget_clear_protocol_state(usb_gadget*gadget,usb_device_state state){
	spinlock_lock(&gadget->state_lock);
	gadget->configuration=0;
	gadget->remote_wakeup=false;
	gadget->u1_enabled=false;
	gadget->u2_enabled=false;
	gadget->ltm_enabled=false;
	memzero(gadget->interface_alt,sizeof(gadget->interface_alt));
	gadget->suspended=false;
	gadget->state=state;
	gadget->state_before_suspend=state;
	gadget->delayed_status_pending=false;
	spinlock_unlock(&gadget->state_lock);
}

static void(*link_notify)(void);

void usb_gadget_link_notify(void(*notify)(void)){
	__atomic_store_n(&link_notify,notify,__ATOMIC_RELEASE);
}

static void gadget_link_changed(void){
	void(*notify)(void)=__atomic_load_n(&link_notify,__ATOMIC_ACQUIRE);
	if(notify)notify();
}

static void gadget_disconnect_state(usb_gadget*gadget){
	gadget_clear_protocol_state(gadget,USB_STATE_NOTATTACHED);
	spinlock_lock(&gadget->state_lock);
	gadget->speed=USB_SPEED_UNKNOWN;
	spinlock_unlock(&gadget->state_lock);
	gadget_link_changed();
}

void usb_gadget_udc_disconnect(usb_gadget*gadget){
	usb_gadget_driver*driver;
	if(!gadget)return;
	driver=gadget_driver_get(gadget);
	if(driver&&driver->disconnect)driver->disconnect(gadget);
	gadget_disconnect_state(gadget);
	gadget_draw(gadget,0);
	if(driver)gadget_driver_put(gadget);
}

void usb_gadget_udc_reset(usb_gadget*gadget){
	usb_gadget_driver*driver;
	if(!gadget)return;
	driver=gadget_driver_get(gadget);
	if(driver&&driver->reset)driver->reset(gadget);
	gadget_clear_protocol_state(gadget,USB_STATE_DEFAULT);
	gadget_draw(gadget,0);
	if(driver)gadget_driver_put(gadget);
}

void usb_gadget_udc_suspend(usb_gadget*gadget){
	usb_gadget_driver*driver;
	if(!gadget)return;
	spinlock_lock(&gadget->state_lock);
	if(
		gadget->suspended||!gadget->started||gadget->unregistering||!gadget->driver||
		gadget->callback_users==UINT_MAX
	){
		spinlock_unlock(&gadget->state_lock);
		return;
	}
	gadget->state_before_suspend=gadget->state;
	gadget->state=USB_STATE_SUSPENDED;
	gadget->suspended=true;
	driver=gadget->driver;
	gadget->callback_users++;
	spinlock_unlock(&gadget->state_lock);
	if(driver){
		if(driver->suspend)driver->suspend(gadget);
		gadget_driver_put(gadget);
	}
	gadget_draw(gadget,USB_GADGET_SUSPEND_POWER_MA);
}

void usb_gadget_udc_resume(usb_gadget*gadget){
	usb_gadget_driver*driver;
	if(!gadget)return;
	spinlock_lock(&gadget->state_lock);
	if(
		!gadget->suspended||!gadget->started||gadget->unregistering||!gadget->driver||
		gadget->callback_users==UINT_MAX
	){
		spinlock_unlock(&gadget->state_lock);
		return;
	}
	gadget->state=gadget->state_before_suspend;
	gadget->suspended=false;
	driver=gadget->driver;
	gadget->callback_users++;
	bool configured=gadget->state==USB_STATE_CONFIGURED;
	spinlock_unlock(&gadget->state_lock);
	if(driver){
		if(driver->resume)driver->resume(gadget);
		gadget_driver_put(gadget);
	}
	if(configured)gadget_draw(gadget,usb_gadget_config_power(gadget));
	else gadget_link_changed();
}

static int gadget_pullup(usb_gadget*gadget,bool connected,bool*disconnected){
	bool registered,started,unregistering;
	int r=0;
	if(unlikely(!gadget||!gadget->ops||!gadget->ops->pullup))RET(ENOTSUP);
	if(disconnected)*disconnected=false;
	if((r=mutex_lock(&gadget->lock))!=0)return r;
	spinlock_lock(&gadget->state_lock);
	registered=gadget->registered;
	started=gadget->started;
	unregistering=gadget->unregistering;
	spinlock_unlock(&gadget->state_lock);
	if(!registered||!started||(connected&&unregistering))r=ENODEV;
	else if(!connected&&!gadget->connected)r=0;
	else if(gadget->deactivated)gadget->connected=connected;
	else{
		if((r=gadget->ops->pullup(gadget,connected))==0){
			gadget->connected=connected;
			if(disconnected&&!connected)*disconnected=true;
		}
	}
	mutex_unlock(&gadget->lock);
	return r;
}

static bool gadget_pullup_usable(usb_gadget*gadget){
	bool usable;
	spinlock_lock(&gadget->state_lock);
	usable=gadget->registered&&gadget->started&&!gadget->unregistering;
	spinlock_unlock(&gadget->state_lock);
	return usable;
}

/*
 * The function driver is not told: no SETUP reached it since its last bus
 * reset, so it holds nothing of the host's. A gadget that stops being
 * started meanwhile (an unbind that does not take the lock) stays off.
 */
int usb_gadget_soft_reconnect(usb_gadget*gadget,unsigned off_ms,
	int(*prepare)(usb_gadget*gadget,void*context),void*context){
	int r;
	if(unlikely(!gadget||!gadget->ops||!gadget->ops->pullup))RET(ENOTSUP);
	if((r=mutex_lock(&gadget->lock))!=0)return r;
	if(!gadget_pullup_usable(gadget)||!gadget->connected||gadget->deactivated)r=ENODEV;
	else if(prepare&&(r=prepare(gadget,context))!=0){}
	else if((r=gadget->ops->pullup(gadget,false))==0){
		task_msleep(off_ms);
		if(!gadget_pullup_usable(gadget))r=ENODEV;
		else r=gadget->ops->pullup(gadget,true);
		if(r)gadget->connected=false;
	}
	mutex_unlock(&gadget->lock);
	return r;
}

int usb_gadget_connect(usb_gadget*gadget){
	return gadget_pullup(gadget,true,NULL);
}

int usb_gadget_disconnect(usb_gadget*gadget){
	bool disconnected;
	int r=gadget_pullup(gadget,false,&disconnected);
	if(disconnected)usb_gadget_udc_disconnect(gadget);
	return r;
}

int gadget_disconnect_driver(usb_gadget*gadget,usb_gadget_driver*driver){
	bool disconnected;
	int r;
	if(unlikely(!gadget||!driver))RET(EINVAL);
	r=gadget_pullup(gadget,false,&disconnected);
	if(disconnected&&driver->disconnect)driver->disconnect(gadget);
	if(disconnected)gadget_disconnect_state(gadget);
	return r;
}

int usb_gadget_deactivate(usb_gadget*gadget){
	bool disconnect=false;
	int r=0;
	if(unlikely(!gadget))RET(EINVAL);
	if((r=mutex_lock(&gadget->lock))!=0)return r;
	if(gadget->deactivated)goto done;
	if(gadget->connected){
		if(unlikely(!gadget->ops||!gadget->ops->pullup)){
				r=ENOTSUP;
				goto done;
			}
			if((r=gadget->ops->pullup(gadget,false))!=0)goto done;
			disconnect=true;
		}
	gadget->deactivated=true;
	done:
	mutex_unlock(&gadget->lock);
	if(disconnect)usb_gadget_udc_disconnect(gadget);
	return r;
}

int usb_gadget_activate(usb_gadget*gadget){
	bool registered,started,unregistering;
	int r=0;
	if(unlikely(!gadget))RET(EINVAL);
	if((r=mutex_lock(&gadget->lock))!=0)return r;
	if(!gadget->deactivated)goto done;
	spinlock_lock(&gadget->state_lock);
	registered=gadget->registered;
	started=gadget->started;
	unregistering=gadget->unregistering;
	spinlock_unlock(&gadget->state_lock);
	if(gadget->connected){
		if(!registered||!started||unregistering){
			r=ENODEV;
			goto done;
		}
		if(unlikely(!gadget->ops||!gadget->ops->pullup)){
			r=ENOTSUP;
			goto done;
		}
		if((r=gadget->ops->pullup(gadget,true))!=0)goto done;
	}
	gadget->deactivated=false;
	done:
	mutex_unlock(&gadget->lock);
	return r;
}

int usb_gadget_wakeup(usb_gadget*gadget){
	if(unlikely(!gadget||!gadget->ops||!gadget->ops->wakeup))RET(ENOTSUP);
	return gadget->ops->wakeup(gadget);
}

int usb_gadget_set_selfpowered(usb_gadget*gadget,bool selfpowered){
	int r=0;
	if(unlikely(!gadget))RET(EINVAL);
	if(gadget->ops&&gadget->ops->set_selfpowered)
		r=gadget->ops->set_selfpowered(gadget,selfpowered);
	if(!r){
		spinlock_lock(&gadget->state_lock);
		gadget->selfpowered=selfpowered;
		spinlock_unlock(&gadget->state_lock);
	}
	return r;
}

int usb_gadget_vbus_session(usb_gadget*gadget,bool active){
	if(unlikely(!gadget||!gadget->ops||!gadget->ops->vbus_session))
		RET(ENOTSUP);
	return gadget->ops->vbus_session(gadget,active);
}

int usb_gadget_vbus_draw(usb_gadget*gadget,unsigned milliamps){
	int r;
	if(unlikely(!gadget||!gadget->ops||!gadget->ops->vbus_draw))RET(ENOTSUP);
	if((r=gadget->ops->vbus_draw(gadget,milliamps))==0)
		gadget->milliamps=milliamps;
	return r;
}

unsigned usb_gadget_config_power(const usb_gadget*gadget){
	(void)gadget;
	return USB_GADGET_CONFIG_POWER_MA;
}

/* Like Linux composite: the bus current follows configuration and suspend. */
void gadget_draw(usb_gadget*gadget,unsigned milliamps){
	if(gadget&&gadget->ops&&gadget->ops->vbus_draw)
		(void)usb_gadget_vbus_draw(gadget,milliamps);
	/* Every caller has already stored the new link state. */
	gadget_link_changed();
}

int usb_gadget_frame_number(usb_gadget*gadget){
	if(unlikely(!gadget||!gadget->ops||!gadget->ops->get_frame))RET(ENOTSUP);
	return gadget->ops->get_frame(gadget);
}

usb_device_state gadget_protocol_state_locked(const usb_gadget*gadget){
	if(gadget->state==USB_STATE_SUSPENDED)return gadget->state_before_suspend;
	return gadget->state;
}

int gadget_record_delayed_status(usb_gadget*gadget,const usb_ctrlrequest*request){
	int r=0;
	if(unlikely(!gadget||!request||usb_get_le16(&request->wLength)))return EINVAL;
	spinlock_lock(&gadget->state_lock);
	if(gadget->delayed_status_pending)r=EBUSY;
	else{
		memcpy(&gadget->delayed_status_request,request,sizeof(*request));
		gadget->delayed_status_pending=true;
	}
	spinlock_unlock(&gadget->state_lock);
	if(r)return r;
	return USB_GADGET_DELAYED_STATUS;
}

int usb_gadget_complete_delayed_status(usb_gadget*gadget,int status){
	usb_ctrlrequest request;
	usb_device_state state;
	uint16_t value,index;
	if(unlikely(!gadget))RET(EINVAL);
	spinlock_lock(&gadget->state_lock);
	if(!gadget->delayed_status_pending){
		spinlock_unlock(&gadget->state_lock);
		RET(ENOENT);
	}
	memcpy(&request,&gadget->delayed_status_request,sizeof(request));
	gadget->delayed_status_pending=false;
	if(status){
		spinlock_unlock(&gadget->state_lock);
		return 0;
	}
	state=gadget_protocol_state_locked(gadget);
	value=usb_get_le16(&request.wValue);
	index=usb_get_le16(&request.wIndex);
	if(
		request.bRequest==USB_REQ_SET_CONFIGURATION&&
		request.bRequestType==(USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_DEVICE)
	){
		if(state!=USB_STATE_ADDRESS&&state!=USB_STATE_CONFIGURED)status=ENODEV;
		else{
			gadget->configuration=(uint8_t)value;
			memzero(gadget->interface_alt,sizeof(gadget->interface_alt));
			gadget->state=value?USB_STATE_CONFIGURED:USB_STATE_ADDRESS;
			gadget->suspended=false;
		}
	}else if(
		request.bRequest==USB_REQ_SET_INTERFACE&&
		request.bRequestType==(USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_INTERFACE)
	){
		if(state!=USB_STATE_CONFIGURED||index>=USB_MAX_INTERFACES)status=ENODEV;
		else gadget->interface_alt[index]=(uint8_t)value;
	}
	bool configured=!status&&request.bRequest==USB_REQ_SET_CONFIGURATION&&
		request.bRequestType==(USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_DEVICE);
	spinlock_unlock(&gadget->state_lock);
	if(configured)gadget_draw(gadget,value?usb_gadget_config_power(gadget):0);
	return status;
}
