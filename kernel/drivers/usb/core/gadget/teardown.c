/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "usb-gadget"
#include"gadget-framework.h"
#include<platform.h>

usb_gadget_driver*gadget_driver_get(usb_gadget*gadget){
	usb_gadget_driver*driver;
	spinlock_lock(&gadget->state_lock);
	driver=gadget->started&&!gadget->unregistering?gadget->driver:NULL;
	if(driver){
		if(unlikely(gadget->callback_users==UINT_MAX))driver=NULL;
		else gadget->callback_users++;
	}
	spinlock_unlock(&gadget->state_lock);
	return driver;
}

void gadget_driver_put(usb_gadget*gadget){
	bool wake=false;
	spinlock_lock(&gadget->state_lock);
	if(WARN_ON(!gadget->callback_users)){
		spinlock_unlock(&gadget->state_lock);
		return;
	}
	if(!--gadget->callback_users)wake=true;
	spinlock_unlock(&gadget->state_lock);
	if(wake)(void)wait_queue_wake_all(&gadget->callback_wait);
}

bool usb_gadget_begin_request_completion(usb_request*request){
	usb_gadget*gadget;
	bool tracked=false;
	if(unlikely(!request||!request->complete||!request->ep||!(gadget=request->ep->gadget)))return false;
	spinlock_lock(&gadget->state_lock);
	if(request->completion_tracked)tracked=true;
	else if(likely(gadget->callback_users!=UINT_MAX)){
		gadget->callback_users++;
		request->completion_tracked=true;
		tracked=true;
	}
	spinlock_unlock(&gadget->state_lock);
	return tracked;
}

void gadget_wait_for_callbacks(usb_gadget*gadget){
	while(true){
		unsigned users;
		spinlock_lock(&gadget->state_lock);
		users=gadget->callback_users;
		spinlock_unlock(&gadget->state_lock);
		if(!users)break;
		if(sched_is_enabled())(void)wait_queue_wait_timeout(&gadget->callback_wait,1);
		else cpu_relax();
	}
}

void gadget_clear_pair_locked(usb_gadget*gadget,usb_gadget_driver*driver){
	spinlock_lock(&gadget->state_lock);
	gadget->driver=NULL;
	gadget->starting=false;
	gadget->started=false;
	gadget->max_speed=gadget->controller_max_speed;
	gadget->delayed_status_pending=false;
	spinlock_unlock(&gadget->state_lock);
	driver->gadget=NULL;
	driver->binding=false;
	driver->bound=false;
}

int gadget_unbind_pair(usb_gadget*gadget,usb_gadget_driver*driver){
	bool started;
	int r;
	if(!gadget||!driver)return EINVAL;
	if((r=gadget_disconnect_driver(gadget,driver))!=0&&r!=ENODEV){
		dev_warn(gadget->parent,"gadget disconnect failed during unbind: %s",strerror(r));
		return r;
	}
	spinlock_lock(&gadget->state_lock);
	started=gadget->started;
	gadget->started=false;
	spinlock_unlock(&gadget->state_lock);
	gadget_wait_for_callbacks(gadget);
	if(started&&gadget->ops->udc_stop&&(r=gadget->ops->udc_stop(gadget))!=0){
		spinlock_lock(&gadget->state_lock);
		gadget->started=true;
		spinlock_unlock(&gadget->state_lock);
		return r;
	}
	/* The stop returns requests as well, some perhaps on another CPU. */
	gadget_wait_for_callbacks(gadget);
	if(driver->unbind)driver->unbind(gadget);
	(void)mutex_lock_uninterruptible(&gadget_registry_lock);
	gadget_clear_pair_locked(gadget,driver);
	mutex_unlock(&gadget_registry_lock);
	return 0;
}
