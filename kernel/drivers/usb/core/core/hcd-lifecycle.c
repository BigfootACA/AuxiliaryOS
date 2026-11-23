/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"core-registration.h"
#include<kernel/task/handoff.h>
#include<kernel/core/device-handoff.h>

static bool usb_hcd_scan_owned_by_current(usb_hcd*hcd){
	return hcd&&__atomic_load_n(&hcd->scan_owner,__ATOMIC_ACQUIRE)==task_current()&&mutex_is_locked(&hcd->scan_lock);
}

#ifdef CONFIG_FULL_SELFTEST
static usb_hcd_notify_test_hook notify_test_hook;
static void*notify_test_private;
static usb_hcd_notify_test_hook unregister_test_hook;
static void*unregister_test_private;

void usb_hcd_set_notify_test_hook(usb_hcd_notify_test_hook hook,void*private){
	notify_test_private=private;
	notify_test_hook=hook;
}

void usb_hcd_set_unregister_test_hook(usb_hcd_notify_test_hook hook,void*private){
	unregister_test_private=private;
	unregister_test_hook=hook;
}
#endif

static void usb_hcd_scan_acquired(usb_hcd*hcd){
	__atomic_store_n(&hcd->scan_owner,task_current(),__ATOMIC_RELEASE);
}

int usb_hcd_scan_lock(usb_hcd*hcd){
	int r;
	if(unlikely(!hcd))RET(EINVAL);
	if(unlikely(usb_hcd_scan_owned_by_current(hcd)))RET(EDEADLK);
	if((r=mutex_lock(&hcd->scan_lock))==0)usb_hcd_scan_acquired(hcd);
	return r;
}

int usb_hcd_scan_trylock(usb_hcd*hcd){
	int r;
	if(unlikely(!hcd))RET(EINVAL);
	if(unlikely(usb_hcd_scan_owned_by_current(hcd)))RET(EDEADLK);
	if((r=mutex_trylock(&hcd->scan_lock))==0)usb_hcd_scan_acquired(hcd);
	return r;
}

static int usb_hcd_scan_lock_uninterruptible(usb_hcd*hcd){
	int r;
	if(unlikely(usb_hcd_scan_owned_by_current(hcd)))RET(EDEADLK);
	if((r=mutex_lock_uninterruptible(&hcd->scan_lock))==0)usb_hcd_scan_acquired(hcd);
	return r;
}

void usb_hcd_scan_unlock(usb_hcd*hcd){
	if(unlikely(!hcd))return;
	if(WARN_ON(!usb_hcd_scan_owned_by_current(hcd)))return;
	__atomic_store_n(&hcd->scan_owner,NULL,__ATOMIC_RELEASE);
	mutex_unlock(&hcd->scan_lock);
}

static int usb_hcd_poll_worker(void*arg){
	usb_hcd*hcd=arg;
	while(!__atomic_load_n(&hcd->poll_stopping,__ATOMIC_ACQUIRE)){
		if(usb_hcd_scan_trylock(hcd)==0){
			if(hcd->bus.registered&&hcd->started&&!__atomic_load_n(&hcd->handoff_closed,__ATOMIC_ACQUIRE)&&hcd->ops->scan_ports)
				(void)hcd->ops->scan_ports(hcd);
			usb_hcd_scan_unlock(hcd);
		}
		if(__atomic_load_n(&hcd->poll_stopping,__ATOMIC_ACQUIRE))break;
		(void)sched_handoff_wait(&hcd->poll_wait,NULL,NULL,USB_HCD_POLL_INTERVAL_MS);
	}
	return 0;
}

static int usb_hcd_start_poller(usb_hcd*hcd){
	int r;
	if(!hcd->ops->scan_ports)return 0;
	if(hcd->poll_task)return EALREADY;
	__atomic_store_n(&hcd->poll_stopping,false,__ATOMIC_RELEASE);
	hcd->poll_task=task_create_kernel_ex(hcd->bus.name,usb_hcd_poll_worker,hcd,TASK_PRIORITY_DEFAULT,false);
	if(unlikely(!hcd->poll_task))return errno?:ENOMEM;
	if(unlikely((r=task_start(hcd->poll_task))!=0)){
		task_free(hcd->poll_task),hcd->poll_task=NULL;
		return r;
	}
	return 0;
}

static int usb_hcd_stop_poller(usb_hcd*hcd){
	task*poller;
	int r;
	if(!hcd)return EINVAL;
	__atomic_store_n(&hcd->poll_stopping,true,__ATOMIC_RELEASE);
	poller=hcd->poll_task;
	(void)wait_queue_wake_all(&hcd->poll_wait);
	if(poller&&(r=task_join(poller,NULL))!=0)return r;
	hcd->poll_task=NULL;
	return 0;
}

static void usb_hcd_notify_event_body(usb_hcd*hcd,bool port_change){
#ifdef CONFIG_FULL_SELFTEST
	if(notify_test_hook)notify_test_hook(hcd,notify_test_private);
#endif
	(void)wait_queue_wake_all(&hcd->event_wait);
	if(port_change)(void)wait_queue_wake_all(&hcd->poll_wait);
}

static void usb_hcd_notify_event_done(usb_hcd*hcd){
	bool wake=false;
	uintn_t flags=spinlock_lock_irqsave(&hcd->notifier_lock);
	unsigned old=__atomic_load_n(&hcd->event_notifiers,__ATOMIC_ACQUIRE);
	if(WARN_ON(!old)){
		spinlock_unlock_irqrestore(&hcd->notifier_lock,flags);
		return;
	}
	while(!__atomic_compare_exchange_n(
		&hcd->event_notifiers,&old,old-1,false,
		__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE
	)){
		if(WARN_ON(!old)){
			spinlock_unlock_irqrestore(&hcd->notifier_lock,flags);
			return;
		}
	}
	wake=old==1&&__atomic_load_n(&hcd->stopping,__ATOMIC_ACQUIRE);
	spinlock_unlock_irqrestore(&hcd->notifier_lock,flags);
	if(wake)(void)wait_queue_wake_all(&hcd->event_wait);
}

static bool usb_hcd_event_count_inc(usb_hcd*hcd){
	unsigned old=__atomic_load_n(&hcd->event_notifiers,__ATOMIC_ACQUIRE);
	while(true){
		if(WARN_ON(old==UINT_MAX))return false;
		if(__atomic_compare_exchange_n(
			&hcd->event_notifiers,&old,old+1,false,
			__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE
		))return true;
	}
}

void usb_hcd_notify_event(usb_hcd*hcd,bool port_change){
	uintn_t flags;
	if(!hcd)return;
	flags=spinlock_lock_irqsave(&hcd->notifier_lock);
	if(!hcd->event_admission||!usb_hcd_event_count_inc(hcd)){
		spinlock_unlock_irqrestore(&hcd->notifier_lock,flags);
		return;
	}
	spinlock_unlock_irqrestore(&hcd->notifier_lock,flags);
	usb_hcd_notify_event_body(hcd,port_change);
	usb_hcd_notify_event_done(hcd);
}

int usb_hcd_acquire_device(usb_device*udev,usb_hcd**out){
	usb_hcd*hcd;
	int r=0;
	if(unlikely(!udev||!out))RET(EINVAL);
	*out=NULL;
	spinlock_lock(&usb_lock);
	if(
		!udev->bus||!(hcd=udev->bus->hcd)||!udev->bus->registered||
		!hcd->started||__atomic_load_n(&hcd->stopping,__ATOMIC_ACQUIRE)||
		udev->unregistering||(!udev->registered&&!udev->enumerating)
	)r=ENODEV;
	else if(hcd->handoff_closed)r=EBUSY;
	else if(udev->admission_blocked)r=EACCES;
	else if(udev->configuring&&udev->configuration_owner!=task_current())r=EBUSY;
	else if(hcd->submitters==UINT_MAX||udev->submitters==UINT_MAX||udev->users==UINT_MAX)r=EOVERFLOW;
	else{
		hcd->submitters++;
		udev->submitters++;
		udev->users++;
		*out=hcd;
	}
	spinlock_unlock(&usb_lock);
	return r;
}

int usb_hcd_acquire_urb(usb_urb*urb,usb_hcd**out,usb_device**device_out){
	usb_device*udev;
	int r;
	if(unlikely(!urb||!out||!device_out||(udev=urb->dev)==NULL))RET(EINVAL);
	*device_out=NULL;
	if((r=usb_hcd_acquire_device(udev,out))==0)*device_out=udev;
	return r;
}

void usb_hcd_release_device(usb_hcd*hcd,usb_device*udev){
	bool wake=false,notifier_active;
	if(unlikely(!hcd||!udev))return;
	spinlock_lock(&usb_lock);
	if(WARN_ON(!hcd->submitters||!udev->submitters)){
		spinlock_unlock(&usb_lock);
		return;
	}
	hcd->submitters--;
	udev->submitters--;
	wake=(!hcd->submitters&&__atomic_load_n(&hcd->stopping,__ATOMIC_ACQUIRE))||
		(!udev->submitters&&udev->unregistering);
	notifier_active=wake&&usb_hcd_event_count_inc(hcd);
	spinlock_unlock(&usb_lock);
	if(notifier_active){
		if(wake)usb_hcd_notify_event_body(hcd,false);
		usb_hcd_notify_event_done(hcd);
	}
	usb_put_device(udev);
}

void usb_hcd_release_urb(usb_hcd*hcd,usb_device*udev){
	usb_hcd_release_device(hcd,udev);
}

int usb_hcd_begin_enumeration(usb_hcd*hcd){
	if(unlikely(!hcd))RET(EINVAL);
	int r=device_handoff_mutation_begin();
	if(r)return SETERR(r);
	spinlock_lock(&usb_lock);
	if(!hcd->bus.registered||!hcd->started||__atomic_load_n(&hcd->stopping,__ATOMIC_ACQUIRE))r=ENODEV;
	else if(hcd->handoff_closed)r=EBUSY;
	else if(hcd->enumerators==UINT_MAX)r=EOVERFLOW;
	else hcd->enumerators++;
	spinlock_unlock(&usb_lock);
	if(r)device_handoff_mutation_end();
	return r;
}

void usb_hcd_end_enumeration(usb_hcd*hcd){
	bool wake=false,notifier_active;
	if(unlikely(!hcd))return;
	spinlock_lock(&usb_lock);
	if(WARN_ON(!hcd->enumerators)){
		spinlock_unlock(&usb_lock);
		return;
	}
	hcd->enumerators--;
	wake=!hcd->enumerators&&__atomic_load_n(&hcd->stopping,__ATOMIC_ACQUIRE);
	notifier_active=wake&&usb_hcd_event_count_inc(hcd);
	spinlock_unlock(&usb_lock);
	if(notifier_active){
		if(wake)usb_hcd_notify_event_body(hcd,false);
		usb_hcd_notify_event_done(hcd);
	}
	device_handoff_mutation_end();
}

static int usb_register_hcd_impl(usb_hcd*hcd){
	usb_hcd*it,**at;
	int busnum,r;
	if(unlikely(!hcd||!hcd->bus.name[0]||!hcd->ops||!hcd->ops->submit_urb))RET(EINVAL);
	if(hcd->bus.registered)RET(EALREADY);
	hcd->started=false,hcd->stopping=false,hcd->active_urb=NULL;
	hcd->handoff_closed=false;
	hcd->submitters=0,hcd->enumerators=0;
	__atomic_store_n(&hcd->event_notifiers,0,__ATOMIC_RELEASE);
	spinlock_init(&hcd->notifier_lock);
	hcd->event_admission=true;
	hcd->bus.hcd=hcd;
	memzero(hcd->bus.address_map,sizeof(hcd->bus.address_map));
	mutex_init(&hcd->io_lock,hcd->bus.name);
	mutex_init(&hcd->scan_lock,hcd->bus.name);
	hcd->scan_owner=NULL;
	spinlock_init(&hcd->state_lock);
	mutex_init(&hcd->bus.enum_lock,hcd->bus.name);
	hcd->poll_wait=(wait_queue)wait_queue_initiator(hcd->bus.name);
	hcd->event_wait=(wait_queue)wait_queue_initiator(hcd->bus.name);
	hcd->poll_task=NULL,hcd->poll_stopping=false;
	if(hcd->ops->start&&(r=hcd->ops->start(hcd))!=0){
		hcd->bus.hcd=NULL;
		return r;
	}
	hcd->started=true;
	spinlock_lock(&usb_lock);
	for(it=hcds;it;it=it->next)if(it==hcd||(hcd->bus.busnum>0&&it->bus.busnum==hcd->bus.busnum))break;
	if(it){
		spinlock_unlock(&usb_lock);
		if(hcd->ops->stop)hcd->ops->stop(hcd);
		hcd->started=false,hcd->bus.hcd=NULL;
		RET(EEXIST);
	}
	if(hcd->bus.busnum<=0){
		for(busnum=1;busnum<USB_MAX_BUSES;busnum++){
			for(it=hcds;it&&it->bus.busnum!=busnum;it=it->next);
			if(!it)break;
		}
		if(busnum>=USB_MAX_BUSES){
			spinlock_unlock(&usb_lock);
			if(hcd->ops->stop)hcd->ops->stop(hcd);
			hcd->started=false,hcd->bus.hcd=NULL;
			RET(ENOSPC);
		}
		hcd->bus.busnum=busnum;
	}else if(hcd->bus.busnum>=USB_MAX_BUSES){
		spinlock_unlock(&usb_lock);
		if(hcd->ops->stop)hcd->ops->stop(hcd);
		hcd->started=false,hcd->bus.hcd=NULL;
		RET(EINVAL);
	}
	hcd->bus.hcd=hcd,hcd->bus.registered=true;
	hcd->next=hcds,hcds=hcd;
	spinlock_unlock(&usb_lock);
	if(unlikely((r=usb_hcd_start_poller(hcd))!=0))goto poll_fail;
	return 0;
poll_fail:
	spinlock_lock(&usb_lock);
	for(at=&hcds;*at&&*at!=hcd;at=&(*at)->next);
	if(*at)*at=hcd->next;
	hcd->next=NULL,hcd->bus.registered=false,hcd->bus.hcd=NULL;
	spinlock_unlock(&usb_lock);
	if(hcd->ops->stop)hcd->ops->stop(hcd);
	hcd->started=false;
	return r;
}

int usb_register_hcd(usb_hcd*hcd){
	int r=device_handoff_mutation_begin();
	if(r)return SETERR(r);
	r=usb_register_hcd_impl(hcd);
	device_handoff_mutation_end();
	return r;
}

static int usb_scan_hcd_locked(usb_hcd*hcd){
	int r;
	if(unlikely(!hcd->bus.registered||!hcd->started||__atomic_load_n(&hcd->stopping,__ATOMIC_ACQUIRE)))r=ENODEV;
	else if(__atomic_load_n(&hcd->handoff_closed,__ATOMIC_ACQUIRE))r=EBUSY;
	else{
		r=hcd->ops->scan_ports(hcd);
		if(r<0)r=-r;
	}
	return r;
}

int usb_rescan_hcd(usb_hcd*hcd){
	int r;
	if(unlikely(!hcd||!hcd->ops||!hcd->ops->scan_ports))RET(ENOTSUP);
	if(unlikely(usb_callback_conflicts_hcd(hcd)))RET(EDEADLK);
	if(unlikely((r=usb_hcd_scan_lock(hcd))!=0))return r;
	r=usb_scan_hcd_locked(hcd);
	usb_hcd_scan_unlock(hcd);
	return r;
}

int usb_rescan_parent_hcd(device*dev){
	usb_hcd*hcd=NULL,*it;
	device*parent;
	int r=ENODEV;
	if(unlikely(!dev))RET(EINVAL);
	spinlock_lock(&usb_lock);
	for(parent=dev->parent;parent&&!hcd;parent=parent->parent)
		for(it=hcds;it;it=it->next)
			if(it->dev==parent&&it->bus.registered&&it->started&&!__atomic_load_n(&it->stopping,__ATOMIC_ACQUIRE)){
				hcd=it;
				r=usb_hcd_scan_trylock(hcd);
				break;
			}
	spinlock_unlock(&usb_lock);
	if(!hcd)return r;
	if(r)return r;
	if(unlikely(usb_callback_conflicts_hcd(hcd)))r=EDEADLK;
	else r=usb_scan_hcd_locked(hcd);
	usb_hcd_scan_unlock(hcd);
	return r;
}

static int usb_unregister_hcd_impl(usb_hcd*hcd){
	usb_hcd**at;
	usb_device*udev,*child;
	usb_urb*active;
	bool any,io_locked=false,poll_stopped=false;
	int r;
	if(unlikely(!hcd))RET(EINVAL);
	if(unlikely(usb_callback_conflicts_hcd(hcd)))RET(EDEADLK);
	/* A pending signal must not strand a controller after teardown starts. */
	if(unlikely((r=usb_hcd_scan_lock_uninterruptible(hcd))!=0))return r;
	{
		uintn_t notifier_flags=spinlock_lock_irqsave(&hcd->notifier_lock);
		hcd->event_admission=false;
		spinlock_unlock_irqrestore(&hcd->notifier_lock,notifier_flags);
		spinlock_lock(&usb_lock);
	if(!hcd->bus.registered){
		spinlock_unlock(&usb_lock);
		r=ENOENT;
		goto done;
	}
	__atomic_store_n(&hcd->stopping,true,__ATOMIC_RELEASE);
	spinlock_unlock(&usb_lock);
	}
	poll_stopped=!!hcd->poll_task;
	if(unlikely((r=usb_hcd_stop_poller(hcd))!=0))goto done;
	spinlock_lock(&hcd->state_lock);
	for(active=hcd->active_urb;active;active=active->active_next)
		__atomic_store_n(&active->cancel_requested,true,__ATOMIC_RELEASE);
	spinlock_unlock(&hcd->state_lock);
	(void)wait_queue_wake_all(&hcd->event_wait);
	/* Reject later submissions and drain requests which raced with stopping. */
	if((r=mutex_lock_uninterruptible(&hcd->io_lock))!=0)goto done;
	mutex_unlock(&hcd->io_lock);
	while(true){
		unsigned enumerators,submitters,event_notifiers;
		spinlock_lock(&usb_lock);
		submitters=hcd->submitters;
		enumerators=hcd->enumerators;
		spinlock_unlock(&usb_lock);
		{
			uintn_t notifier_flags=spinlock_lock_irqsave(&hcd->notifier_lock);
				event_notifiers=__atomic_load_n(&hcd->event_notifiers,__ATOMIC_ACQUIRE);
			spinlock_unlock_irqrestore(&hcd->notifier_lock,notifier_flags);
		}
		if(!submitters&&!enumerators&&!event_notifiers)break;
		if(sched_is_enabled())(void)wait_queue_wait_timeout(&hcd->event_wait,1);
		else cpu_relax();
	}
	while(true){
		spinlock_lock(&usb_lock);
		any=false;
		/* Always remove a leaf first so parent topology remains valid. */
		for(udev=devices;udev;udev=udev->next){
			if(udev->bus!=&hcd->bus)continue;
			any=true;
			for(child=devices;child;child=child->next)
				if(child->bus==&hcd->bus&&child->parent==udev)break;
			if(!child){
				if(udev->users==UINT_MAX)r=EOVERFLOW;
				else udev->users++;
				break;
			}
		}
		spinlock_unlock(&usb_lock);
		if(r)goto done;
		if(!udev){
			if(any){
				r=ELOOP;
				goto done;
			}
			break;
		}
		r=usb_unregister_device(udev);
		usb_put_device(udev);
		if(r)goto done;
	}
	/* Disconnect callbacks completed; serialize final shutdown and removal. */
	if((r=mutex_lock_uninterruptible(&hcd->io_lock))!=0)goto done;
	io_locked=true;
#ifdef CONFIG_FULL_SELFTEST
	if(unregister_test_hook)unregister_test_hook(hcd,unregister_test_private);
#endif
	spinlock_lock(&usb_lock);
	for(at=&hcds;*at&&*at!=hcd;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&usb_lock);
		r=ENOENT;
		goto done;
	}
	*at=hcd->next,hcd->next=NULL,hcd->bus.registered=false,hcd->bus.hcd=NULL;
	spinlock_unlock(&usb_lock);
	if(hcd->started&&hcd->ops->stop)hcd->ops->stop(hcd);
	hcd->started=false;
	r=0;
done:
	if(io_locked)mutex_unlock(&hcd->io_lock);
	if(r&&hcd->bus.registered){
		int restart;
		uintn_t notifier_flags=spinlock_lock_irqsave(&hcd->notifier_lock);
		hcd->event_admission=true;
		spinlock_unlock_irqrestore(&hcd->notifier_lock,notifier_flags);
		spinlock_lock(&usb_lock);
		__atomic_store_n(&hcd->stopping,false,__ATOMIC_RELEASE);
		spinlock_unlock(&usb_lock);
		if(poll_stopped&&!hcd->poll_task&&(restart=usb_hcd_start_poller(hcd))!=0)r=restart;
	}
	usb_hcd_scan_unlock(hcd);
	return r;
}

int usb_unregister_hcd(usb_hcd*hcd){
	int r=device_handoff_mutation_begin();
	if(r)return SETERR(r);
	r=usb_unregister_hcd_impl(hcd);
	device_handoff_mutation_end();
	return r;
}
