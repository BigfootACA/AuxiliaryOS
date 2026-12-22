#define TAG "usb-gadget"
#include"gadget-framework.h"
static int gadget_delegate_setup(usb_gadget*gadget,usb_gadget_driver*driver,const usb_ctrlrequest*request){
	int r=driver->setup(gadget,request);
	if(r==USB_GADGET_DELAYED_STATUS)return gadget_record_delayed_status(gadget,request);
	return r;
}
static int setup_response(void*response,size_t capacity,size_t wanted,uint16_t host_length,size_t*response_length,bool*internal_response){
	if(wanted>host_length)wanted=host_length;
	if(wanted&&(!response||capacity<wanted))RET(ENOSPC);
	*response_length=wanted;
	*internal_response=true;
	return 0;
}
static int gadget_dispatch_setup(
	usb_gadget*gadget,usb_gadget_driver*driver,const usb_ctrlrequest*request,
	void*response,size_t capacity,size_t*response_length,bool*internal_response
){
	usb_ep*ep;
	uint16_t value,index,length,status=0;
	usb_device_state state;
	uint8_t configuration,alternate=0;
	bool selfpowered,remote_wakeup,u1_enabled,u2_enabled,ltm_enabled;
	uint8_t recip;
	int r;
	value=usb_get_le16(&request->wValue);
	index=usb_get_le16(&request->wIndex);
	length=usb_get_le16(&request->wLength);
	recip=request->bRequestType&USB_RECIP_MASK;
	/* A new SETUP packet aborts any older delayed status transaction. */
	spinlock_lock(&gadget->state_lock);
	gadget->delayed_status_pending=false;
	state=gadget_protocol_state_locked(gadget);
	configuration=gadget->configuration;
	selfpowered=gadget->selfpowered;
	remote_wakeup=gadget->remote_wakeup;
	u1_enabled=gadget->u1_enabled;
	u2_enabled=gadget->u2_enabled;
	ltm_enabled=gadget->ltm_enabled;
	if(index<USB_MAX_INTERFACES)alternate=gadget->interface_alt[index];
	spinlock_unlock(&gadget->state_lock);
	if((request->bRequestType&USB_TYPE_MASK)!=USB_TYPE_STANDARD)
		return gadget_delegate_setup(gadget,driver,request);
	switch(request->bRequest){
		case USB_REQ_GET_STATUS:
			if(value||length!=2)RET(EINVAL);
			switch(recip){
				case USB_RECIP_DEVICE:
					if(
						request->bRequestType!=(USB_DIR_IN|USB_TYPE_STANDARD|USB_RECIP_DEVICE)||
						index||(state!=USB_STATE_ADDRESS&&state!=USB_STATE_CONFIGURED)
					)
						RET(EINVAL);
					if(selfpowered)status|=BIT(USB_DEV_STAT_SELF_POWERED);
					if(gadget->speed>=USB_SPEED_SUPER){
						if(u1_enabled)status|=BIT(USB_DEV_STAT_U1_ENABLED);
						if(u2_enabled)status|=BIT(USB_DEV_STAT_U2_ENABLED);
						if(ltm_enabled)status|=BIT(USB_DEV_STAT_LTM_ENABLED);
					}else if(remote_wakeup)
						status|=BIT(USB_DEV_STAT_REMOTE_WAKEUP);
					break;
				case USB_RECIP_ENDPOINT:
					if(
						request->bRequestType!=(USB_DIR_IN|USB_TYPE_STANDARD|USB_RECIP_ENDPOINT)||
						(index&~(USB_DIR_IN|USB_ENDPOINT_NUMBER_MASK))||
						(state!=USB_STATE_ADDRESS&&state!=USB_STATE_CONFIGURED)||
						((index&USB_ENDPOINT_NUMBER_MASK)&&state!=USB_STATE_CONFIGURED)
					)RET(EINVAL);
					ep=usb_gadget_find_ep(gadget,(uint8_t)index);
					if(!ep||((index&USB_ENDPOINT_NUMBER_MASK)&&!ep->enabled))RET(EINVAL);
					if(ep->halted)status|=BIT(USB_ENDPOINT_HALT);
					break;
				case USB_RECIP_INTERFACE:
					if(
						request->bRequestType!=(USB_DIR_IN|USB_TYPE_STANDARD|USB_RECIP_INTERFACE)||
						index>=USB_MAX_INTERFACES||state!=USB_STATE_CONFIGURED
					)RET(EINVAL);
					return gadget_delegate_setup(gadget,driver,request);
				default:RET(EINVAL);
			}
			if(capacity<2||!response)RET(ENOSPC);
			((uint8_t*)response)[0]=(uint8_t)status;
			((uint8_t*)response)[1]=(uint8_t)(status>>8);
			return setup_response(response,capacity,2,length,response_length,internal_response);
		case USB_REQ_CLEAR_FEATURE:
		case USB_REQ_SET_FEATURE:{
			bool set=request->bRequest==USB_REQ_SET_FEATURE;
			if((request->bRequestType&USB_DIR_IN)||length)RET(EINVAL);
			if(
				recip==USB_RECIP_DEVICE&&value==USB_DEVICE_REMOTE_WAKEUP&&
				request->bRequestType==(USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_DEVICE)
			){
				if(index||state!=USB_STATE_CONFIGURED)RET(EINVAL);
				spinlock_lock(&gadget->state_lock);
				gadget->remote_wakeup=set;
				spinlock_unlock(&gadget->state_lock);
				*internal_response=true;
				return 0;
			}
			if(
				recip==USB_RECIP_ENDPOINT&&value==USB_ENDPOINT_HALT&&
				request->bRequestType==(USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_ENDPOINT)
			){
				if(
					(index&~(USB_DIR_IN|USB_ENDPOINT_NUMBER_MASK))||
					!(index&USB_ENDPOINT_NUMBER_MASK)||state!=USB_STATE_CONFIGURED
				)RET(EINVAL);
				ep=usb_gadget_find_ep(gadget,(uint8_t)index);
				if(
					!ep||!ep->enabled||!ep->desc||
					(ep->desc->bmAttributes&USB_ENDPOINT_XFERTYPE_MASK)==USB_ENDPOINT_XFER_ISOC
				)RET(EINVAL);
				/* A wedge ignores the host's clear request, but still ACKs it. */
				if(!set&&ep->wedged){
					*internal_response=true;
					return 0;
				}
				CHKRET(usb_ep_set_halt(ep,set));
				if(!set&&driver->endpoint_cleared)driver->endpoint_cleared(gadget,ep);
				*internal_response=true;
				return 0;
			}
			return gadget_delegate_setup(gadget,driver,request);
		}
		case USB_REQ_GET_CONFIGURATION:
			if(
				request->bRequestType!=(USB_DIR_IN|USB_TYPE_STANDARD|USB_RECIP_DEVICE)||
				value||index||length!=1||(state!=USB_STATE_ADDRESS&&state!=USB_STATE_CONFIGURED)
			)RET(EINVAL);
			if(!response||capacity<1)RET(ENOSPC);
			*(uint8_t*)response=configuration;
			return setup_response(response,capacity,1,length,response_length,internal_response);
		case USB_REQ_SET_CONFIGURATION:
			if(
				request->bRequestType!=(USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_DEVICE)||
				index||length||value>UINT8_MAX||(state!=USB_STATE_ADDRESS&&state!=USB_STATE_CONFIGURED)
			)RET(EINVAL);
			r=driver->setup(gadget,request);
			if(r==USB_GADGET_DELAYED_STATUS)return gadget_record_delayed_status(gadget,request);
			if(r)return r;
			spinlock_lock(&gadget->state_lock);
			state=gadget_protocol_state_locked(gadget);
			if(state==USB_STATE_ADDRESS||state==USB_STATE_CONFIGURED){
				gadget->configuration=(uint8_t)value;
				memzero(gadget->interface_alt,sizeof(gadget->interface_alt));
				gadget->state=value?USB_STATE_CONFIGURED:USB_STATE_ADDRESS;
				gadget->suspended=false;
				r=0;
			}else r=ENODEV;
			spinlock_unlock(&gadget->state_lock);
			if(!r)gadget_draw(gadget,value?usb_gadget_config_power(gadget):0);
			if(!r)*internal_response=true;
			return r;
		case USB_REQ_GET_INTERFACE:
			if(
				request->bRequestType!=(USB_DIR_IN|USB_TYPE_STANDARD|USB_RECIP_INTERFACE)||
				value||index>=USB_MAX_INTERFACES||length!=1||state!=USB_STATE_CONFIGURED
			)RET(EINVAL);
			if(!response||capacity<1)RET(ENOSPC);
			*(uint8_t*)response=alternate;
			return setup_response(response,capacity,1,length,response_length,internal_response);
		case USB_REQ_SET_INTERFACE:
			if(
				request->bRequestType!=(USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_INTERFACE)||
				index>=USB_MAX_INTERFACES||value>UINT8_MAX||length||state!=USB_STATE_CONFIGURED
			)RET(EINVAL);
			r=driver->setup(gadget,request);
			if(r==USB_GADGET_DELAYED_STATUS)return gadget_record_delayed_status(gadget,request);
			if(r)return r;
			spinlock_lock(&gadget->state_lock);
			if(gadget_protocol_state_locked(gadget)==USB_STATE_CONFIGURED){
				gadget->interface_alt[index]=(uint8_t)value;
				r=0;
			}
			else r=ENODEV;
			spinlock_unlock(&gadget->state_lock);
			if(!r)*internal_response=true;
			return r;
		default:return gadget_delegate_setup(gadget,driver,request);
	}
}

int usb_gadget_dispatch_setup(usb_gadget*gadget,const usb_ctrlrequest*request,void*response,size_t capacity,size_t*response_length,bool*internal_response){
	usb_gadget_driver*driver;
	int r;
	if(unlikely(!gadget||!request||!response_length||!internal_response))RET(EINVAL);
	*response_length=0;
	*internal_response=false;
	if(!(driver=gadget_driver_get(gadget)))RET(ENODEV);
	r=gadget_dispatch_setup(gadget,driver,request,response,capacity,response_length,internal_response);
	gadget_driver_put(gadget);
	return r;
}
static int gadget_bind_pair_unlock(usb_gadget*gadget,usb_gadget_driver*driver){
	bool bound=false,udc_started=false,valid;
	int cleanup,r;
	if(
		!gadget->registered||gadget->unregistering||gadget->starting||gadget->driver||
		!driver->registered||driver->unregistering||driver->binding||driver->gadget||
		(driver->udc_name&&strcmp(driver->udc_name,gadget->name))
	)r=EBUSY;
	else{
		spinlock_lock(&gadget->state_lock);
		gadget->driver=driver;
		gadget->starting=true;
		gadget->max_speed=MIN(gadget->controller_max_speed,driver->max_speed);
		spinlock_unlock(&gadget->state_lock);
		driver->gadget=gadget;
		driver->binding=true;
		r=0;
	}
	mutex_unlock(&gadget_registry_lock);
	if(r)return r;
	if((r=driver->bind(gadget,driver))==0)bound=true;
	if(!r&&(r=gadget->ops->udc_start(gadget,driver))==0)udc_started=true;
	(void)mutex_lock_uninterruptible(&gadget_registry_lock);
	valid=!r&&gadget->registered&&!gadget->unregistering&&
		gadget->starting&&gadget->driver==driver&&driver->registered&&
		!driver->unregistering&&driver->binding&&driver->gadget==gadget;
	if(valid){
		spinlock_lock(&gadget->state_lock);
		gadget->started=true;
		spinlock_unlock(&gadget->state_lock);
	}else if(!r)r=ENODEV;
	mutex_unlock(&gadget_registry_lock);
	if(valid&&(r=usb_gadget_connect(gadget))!=0)valid=false;
	if(valid){
		(void)mutex_lock_uninterruptible(&gadget_registry_lock);
		spinlock_lock(&gadget->state_lock);
		gadget->starting=false;
		spinlock_unlock(&gadget->state_lock);
		driver->binding=false;
		driver->bound=true;
		mutex_unlock(&gadget_registry_lock);
		return 0;
	}
	if(!valid){
		if(udc_started){
			spinlock_lock(&gadget->state_lock);
			gadget->started=false;
			spinlock_unlock(&gadget->state_lock);
			gadget_wait_for_callbacks(gadget);
			cleanup=0;
			if(gadget->ops->udc_stop)cleanup=gadget->ops->udc_stop(gadget);
			if(cleanup){
				(void)mutex_lock_uninterruptible(&gadget_registry_lock);
				spinlock_lock(&gadget->state_lock);
				gadget->starting=false;
				gadget->started=true;
				spinlock_unlock(&gadget->state_lock);
				driver->binding=false;
				driver->bound=true;
				mutex_unlock(&gadget_registry_lock);
				return cleanup;
			}
		}
		if(bound&&driver->unbind)driver->unbind(gadget);
		(void)mutex_lock_uninterruptible(&gadget_registry_lock);
		if(gadget->driver==driver&&driver->gadget==gadget)gadget_clear_pair_locked(gadget,driver);
		mutex_unlock(&gadget_registry_lock);
		return r;
	}
	return r;
}
static int gadget_validate_endpoints(usb_gadget*gadget){
	uint32_t addresses=0;
	usb_ep*ep;
	unsigned count=0;
	if(gadget->max_speed<USB_SPEED_FULL||gadget->max_speed>USB_SPEED_SUPER_PLUS)RET(EINVAL);
	if(
		!gadget->ep0||!gadget->ep0->ops||!gadget->ep0->ops->queue||
		!gadget->ep0->ops->dequeue||!gadget->ep0->caps.type_control||
		!gadget->ep0->caps.dir_in||!gadget->ep0->caps.dir_out||
		!!gadget->ep0->ops->alloc_request!=!!gadget->ep0->ops->free_request
	)RET(EINVAL);
	for(ep=gadget->endpoints;ep;ep=ep->next){
		uint8_t address=ep->address;
		unsigned bit;
		if(
			unlikely(
				ep==gadget->ep0||count++>=USB_MAX_ENDPOINTS||!ep->name||!ep->name[0]||
				!ep->ops||!ep->ops->enable||!ep->ops->disable||!ep->ops->queue||!ep->ops->dequeue||
				!!ep->ops->alloc_request!=!!ep->ops->free_request||
				!(ep->caps.type_iso||ep->caps.type_bulk||ep->caps.type_int)||!(ep->caps.dir_in||ep->caps.dir_out)
			)
		)RET(EINVAL);
		if(!address)continue;
		if(unlikely(!(address&USB_ENDPOINT_NUMBER_MASK)||(address&~(USB_DIR_IN|USB_ENDPOINT_NUMBER_MASK))))RET(EINVAL);
		bit=(address&USB_ENDPOINT_NUMBER_MASK)+
			(address&USB_DIR_IN?16U:0U);
		if(unlikely(addresses&BIT(bit)))RET(EEXIST);
		addresses|=BIT(bit);
	}
	return 0;
}
int usb_add_gadget_udc(device*parent,usb_gadget*gadget){
	usb_gadget_driver*driver=NULL;
	usb_gadget*it;
	usb_ep*ep;
	int r;
	if(
		unlikely(
			!parent||!gadget||!gadget->name||!gadget->name[0]||!gadget->ops||
			!gadget->ops->pullup||!gadget->ops->udc_start||!gadget->ops->udc_stop
		)
	)RET(EINVAL);
	CHKRET(gadget_validate_endpoints(gadget));
	if((r=mutex_lock(&gadget_registry_lock))!=0)return r;
	for(it=udcs;it;it=it->next)if(it==gadget||!strcmp(it->name,gadget->name))break;
	if(it){
		mutex_unlock(&gadget_registry_lock);
		RET(EEXIST);
	}
	mutex_init(&gadget->lock,gadget->name);
	spinlock_init(&gadget->state_lock);
	gadget->callback_wait=(wait_queue)wait_queue_initiator("usb-gadget-callback");
	gadget->parent=parent;
	gadget->speed=USB_SPEED_UNKNOWN;
	gadget->controller_max_speed=gadget->max_speed;
	gadget->driver=NULL;
	gadget->state=USB_STATE_NOTATTACHED;
	gadget->state_before_suspend=USB_STATE_NOTATTACHED;
	gadget->configuration=0;
	gadget->milliamps=0;
	gadget->callback_users=0;
	gadget->registered=true;
	gadget->starting=false;
	gadget->started=false;
	gadget->unregistering=false;
	gadget->connected=false;
	gadget->deactivated=false;
	gadget->selfpowered=false;
	gadget->remote_wakeup=false;
	gadget->suspended=false;
	gadget->u1_enabled=false;
	gadget->u2_enabled=false;
	gadget->ltm_enabled=false;
	gadget->delayed_status_pending=false;
	memzero(gadget->interface_alt,sizeof(gadget->interface_alt));
	gadget->ep0->gadget=gadget;
	gadget->ep0->address=0;
	gadget->ep0->desc=NULL;
	gadget->ep0->comp_desc=NULL;
	gadget->ep0->maxpacket=0;
	gadget->ep0->maxburst=0;
	gadget->ep0->mult=1;
	gadget->ep0->enabled=false;
	gadget->ep0->claimed=false;
	gadget->ep0->halted=false;
	gadget->ep0->wedged=false;
	for(ep=gadget->endpoints;ep;ep=ep->next){
		ep->gadget=gadget;
		ep->desc=NULL;
		ep->comp_desc=NULL;
		ep->maxpacket=0;
		ep->maxburst=0;
		ep->mult=1;
		ep->enabled=false;
		ep->claimed=false;
		ep->halted=false;
		ep->wedged=false;
	}
	gadget->next=udcs;
	udcs=gadget;
	for(driver=gadget_drivers;driver;driver=driver->next)
		if(!driver->gadget&&!driver->unregistering&&(!driver->udc_name||!strcmp(driver->udc_name,gadget->name)))break;
	if(driver)r=gadget_bind_pair_unlock(gadget,driver);
	else mutex_unlock(&gadget_registry_lock);
	if(driver&&r)dev_warn(parent,"failed to bind gadget driver %s: %s",driver->name,strerror(r));
	return 0;
}

usb_device_state usb_gadget_link_state(usb_gadget_driver*driver,usb_speed*speed){
	usb_device_state state=USB_STATE_NOTATTACHED;
	usb_gadget*gadget;
	*speed=USB_SPEED_UNKNOWN;
	(void)mutex_lock_uninterruptible(&gadget_registry_lock);
	if(driver->bound&&(gadget=driver->gadget)){
		spinlock_lock(&gadget->state_lock);
		if(gadget->started&&!gadget->unregistering&&gadget->connected){
			state=gadget->state;
			if(state!=USB_STATE_NOTATTACHED)*speed=gadget->speed;
		}
		spinlock_unlock(&gadget->state_lock);
	}
	mutex_unlock(&gadget_registry_lock);
	return state;
}

int usb_del_gadget_udc(usb_gadget*gadget){
	usb_gadget**at;
	usb_gadget_driver*driver;
	int r;
	if(unlikely(!gadget))RET(EINVAL);
	if((r=mutex_lock(&gadget_registry_lock))!=0)return r;
	for(at=&udcs;*at&&*at!=gadget;at=&(*at)->next);
	if(!*at||!gadget->registered){
		mutex_unlock(&gadget_registry_lock);
		RET(ENOENT);
	}
	if(gadget->unregistering||gadget->starting||(gadget->driver&&(gadget->driver->binding||gadget->driver->unregistering))){
		mutex_unlock(&gadget_registry_lock);
		RET(EBUSY);
	}
	spinlock_lock(&gadget->state_lock);
	if(gadget->callback_users){
		spinlock_unlock(&gadget->state_lock);
		mutex_unlock(&gadget_registry_lock);
		RET(EBUSY);
	}
	gadget->unregistering=true;
	driver=gadget->driver;
	spinlock_unlock(&gadget->state_lock);
	mutex_unlock(&gadget_registry_lock);
	gadget_wait_for_callbacks(gadget);
	if(driver&&(r=gadget_unbind_pair(gadget,driver))!=0){
		(void)mutex_lock_uninterruptible(&gadget_registry_lock);
		spinlock_lock(&gadget->state_lock);
		gadget->unregistering=false;
		spinlock_unlock(&gadget->state_lock);
		mutex_unlock(&gadget_registry_lock);
		return r;
	}
	(void)mutex_lock_uninterruptible(&gadget_registry_lock);
	for(at=&udcs;*at&&*at!=gadget;at=&(*at)->next);
	if(*at)*at=gadget->next;
	spinlock_lock(&gadget->state_lock);
	gadget->next=NULL;
	gadget->registered=false;
	gadget->unregistering=false;
	gadget->delayed_status_pending=false;
	spinlock_unlock(&gadget->state_lock);
	mutex_unlock(&gadget_registry_lock);
	return 0;
}
int usb_gadget_register_driver(usb_gadget_driver*driver){
	usb_gadget*gadget=NULL;
	usb_gadget_driver*it;
	int r=0;
	if(
		unlikely(
			!driver||!driver->name||!driver->name[0]||!driver->bind||!driver->unbind||!driver->setup||
			driver->max_speed<USB_SPEED_FULL||driver->max_speed>USB_SPEED_SUPER_PLUS
		)
	)
		RET(EINVAL);
	if((r=mutex_lock(&gadget_registry_lock))!=0)return r;
	for(it=gadget_drivers;it;it=it->next)if(it==driver||!strcmp(it->name,driver->name))break;
	if(it){
		mutex_unlock(&gadget_registry_lock);
		RET(EEXIST);
	}
	driver->gadget=NULL;
	driver->binding=false;
	driver->bound=false;
	driver->unregistering=false;
	driver->registered=true;
	driver->next=gadget_drivers;
	gadget_drivers=driver;
	for(gadget=udcs;gadget;gadget=gadget->next)
		if(!gadget->driver&&!gadget->unregistering&&(!driver->udc_name||!strcmp(driver->udc_name,gadget->name)))break;
	if(gadget)r=gadget_bind_pair_unlock(gadget,driver);
	else mutex_unlock(&gadget_registry_lock);
	if(gadget&&r)dev_warn(gadget->parent,"failed to bind gadget driver %s: %s",driver->name,strerror(r));
	return r;
}
int usb_gadget_unregister_driver(usb_gadget_driver*driver){
	usb_gadget_driver**at;
	usb_gadget*gadget;
	int r;
	if(unlikely(!driver))RET(EINVAL);
	if((r=mutex_lock(&gadget_registry_lock))!=0)return r;
	for(at=&gadget_drivers;*at&&*at!=driver;at=&(*at)->next);
	if(!*at||!driver->registered){
		mutex_unlock(&gadget_registry_lock);
		RET(ENOENT);
	}
	if(driver->unregistering||driver->binding||(driver->gadget&&(driver->gadget->starting||driver->gadget->unregistering))){
		mutex_unlock(&gadget_registry_lock);
		RET(EBUSY);
	}
	gadget=driver->gadget;
	if(gadget){
		spinlock_lock(&gadget->state_lock);
		if(gadget->callback_users){
			spinlock_unlock(&gadget->state_lock);
			mutex_unlock(&gadget_registry_lock);
			RET(EBUSY);
		}
		gadget->unregistering=true;
		spinlock_unlock(&gadget->state_lock);
	}
	driver->unregistering=true;
	mutex_unlock(&gadget_registry_lock);
	if(gadget)gadget_wait_for_callbacks(gadget);
	if(gadget&&(r=gadget_unbind_pair(gadget,driver))!=0){
		(void)mutex_lock_uninterruptible(&gadget_registry_lock);
		driver->unregistering=false;
		spinlock_lock(&gadget->state_lock);
		gadget->unregistering=false;
		spinlock_unlock(&gadget->state_lock);
		mutex_unlock(&gadget_registry_lock);
		return r;
	}
	(void)mutex_lock_uninterruptible(&gadget_registry_lock);
	for(at=&gadget_drivers;*at&&*at!=driver;at=&(*at)->next);
	if(*at)*at=driver->next;
	driver->next=NULL;
	driver->registered=false;
	driver->unregistering=false;
	if(gadget){
		spinlock_lock(&gadget->state_lock);
		gadget->unregistering=false;
		spinlock_unlock(&gadget->state_lock);
	}
	mutex_unlock(&gadget_registry_lock);
	return 0;
}
