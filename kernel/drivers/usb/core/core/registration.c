#include"core-registration.h"
#include"usb-objects.h"
#include<kernel/core/device-handoff.h>

static int usb_get_child_device(usb_device*parent,usb_device**out){
	usb_device*child;
	int r=0;
	if(unlikely(!parent||!out))RET(EINVAL);
	*out=NULL;
	spinlock_lock(&usb_lock);
	for(child=devices;child;child=child->next)
		if(child->registered&&child->parent==parent)break;
	if(child){
		if(child->unregistering)r=EBUSY;
		else if(child->users==UINT_MAX)r=EOVERFLOW;
		else child->users++,*out=child;
	}
	spinlock_unlock(&usb_lock);
	return r;
}

int usb_unregister_children(usb_device*udev){
	usb_hcd*hcd;
	bool unlock=false;
	int r;
	if(unlikely(!udev))RET(EINVAL);
	spinlock_lock(&usb_lock);
	hcd=udev->bus?udev->bus->hcd:NULL;
	spinlock_unlock(&usb_lock);
	if(hcd){
		r=usb_hcd_scan_lock(hcd);
		if(!r)unlock=true;
		else if(r!=EDEADLK)return r;
	}
	while(true){
		usb_device*child=NULL;
		if(unlikely((r=usb_get_child_device(udev,&child))!=0))break;
		if(!child){
			r=0;
			break;
		}
		r=usb_unregister_device(child);
		usb_put_device(child);
		if(unlikely(r!=0))break;
	}
	if(unlock)usb_hcd_scan_unlock(hcd);
	return r;
}

static void usb_wait_for_device_submitters(usb_device*udev){
	usb_hcd*hcd;
	while(true){
		unsigned submitters;
		spinlock_lock(&usb_lock);
		submitters=udev->submitters;
		hcd=udev->bus?udev->bus->hcd:NULL;
		spinlock_unlock(&usb_lock);
		if(!submitters)break;
		usb_cancel_device_urbs(udev);
		if(hcd&&sched_is_enabled())(void)wait_queue_wait_timeout(&hcd->event_wait,1);
		else cpu_relax();
	}
}

static int usb_unregister_device_impl(usb_device*udev){
	usb_device**at;
	void*claim_owners[USB_MAX_INTERFACES]={0};
	unsigned n;
	int r;
	if(unlikely(!udev))RET(EINVAL);
	if(unlikely(usb_callback_conflicts_device(udev)))RET(EDEADLK);
	spinlock_lock(&usb_lock);
	for(at=&devices;*at&&*at!=udev;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&usb_lock);
		RET(ENOENT);
	}
	if(udev->unregistering){
		spinlock_unlock(&usb_lock);
		RET(EBUSY);
	}
	if(udev->num_interfaces>USB_MAX_INTERFACES||udev->configuring){
		spinlock_unlock(&usb_lock);
		RET(EBUSY);
	}
	for(n=0;n<udev->num_interfaces;n++){
		usb_interface*interface=&udev->interfaces[n];
		if(interface->probing||(interface->driver&&interface->driver->unregistering)){
			spinlock_unlock(&usb_lock);
			RET(EBUSY);
		}
		claim_owners[n]=interface->claim_owner;
	}
	udev->unregistering=true;
	for(n=0;n<udev->num_interfaces;n++)udev->interfaces[n].claim_owner=NULL;
	spinlock_unlock(&usb_lock);
	/* The final submitter release follows its completion callback, so HCD
	 * private state and parsed descriptors remain valid through completion. */
	usb_wait_for_device_submitters(udev);
	/* Keep the topology valid throughout disconnect.  Hub callbacks retain
	 * child references, but the core owns publication order and must never
	 * expose a registered child whose parent has already disappeared. */
	if(unlikely((r=usb_unregister_children(udev))!=0))goto retry;
	if(unlikely((r=usbdev_unregister_device(udev))!=0)){
	retry:
		spinlock_lock(&usb_lock);
		for(n=0;n<udev->num_interfaces;n++)udev->interfaces[n].claim_owner=claim_owners[n];
		udev->unregistering=false;
		spinlock_unlock(&usb_lock);
		return r;
	}
	/* Keep interfaces published and pin their drivers until every disconnect
	 * callback has returned.  Driver removal sees probing/unregistering and
	 * can retry without racing freed owner storage. */
	spinlock_lock(&usb_lock);
	for(n=0;n<udev->num_interfaces;n++)
		if(udev->interfaces[n].driver)udev->interfaces[n].probing=true;
	spinlock_unlock(&usb_lock);
	for(n=0;n<udev->num_interfaces;n++){
		usb_interface*interface=&udev->interfaces[n];
		usb_driver*driver=interface->driver;
		if(driver&&driver->disconnect)driver->disconnect(interface);
	}
	spinlock_lock(&usb_lock);
	for(at=&devices;*at&&*at!=udev;at=&(*at)->next);
	if(!*at){
		udev->unregistering=false;
		spinlock_unlock(&usb_lock);
		RET(ENOENT);
	}
	*at=udev->next,udev->next=NULL,udev->registered=false;
	udev->unregistering=false;
	for(n=0;n<udev->num_interfaces;n++){
		usb_interface*interface=&udev->interfaces[n],**pos;
		interface->driver=NULL,interface->id=NULL,interface->data=NULL;
		interface->probing=false;
		for(pos=&interfaces;*pos&&*pos!=interface;pos=&(*pos)->next);
		if(*pos)*pos=interface->next;
		interface->next=NULL,interface->registered=false;
	}
	spinlock_unlock(&usb_lock);
	usb_objects_removed(udev);
	if(udev->hcd_data&&udev->bus&&udev->bus->hcd&&udev->bus->hcd->ops&&udev->bus->hcd->ops->free_device)
		udev->bus->hcd->ops->free_device(udev->bus->hcd,udev);
	usb_release_address(udev);
	usb_put_device(udev);
	return 0;
}

int usb_unregister_device(usb_device*udev){
	int r=device_handoff_mutation_begin();
	if(r)return SETERR(r);
	r=usb_unregister_device_impl(udev);
	device_handoff_mutation_end();
	return r;
}

static bool usb_interface_probe_candidate(usb_interface*interface){
	usb_device*udev=interface?interface->udev:NULL;
	if(!interface||!interface->registered||!udev||!udev->registered)return false;
	return !udev->unregistering&&!udev->admission_blocked&&!udev->configuring&&!interface->driver&&!interface->claim_owner&&!interface->probing;
}

static int usb_reserve_driver_probes(usb_driver*driver,usb_interface***out,size_t*out_count){
	usb_interface**snapshot=NULL,**grown;
	size_t capacity=0,count,used;
	const usb_device_id*id;
	bool retry;
	int r=0;
	if(unlikely(!driver||!out||!out_count))RET(EINVAL);
	*out=NULL,*out_count=0;
	while(true){
		spinlock_lock(&usb_lock);
		count=0;
		for(usb_interface*interface=interfaces;interface;interface=interface->next)
			if(usb_interface_probe_candidate(interface)&&usb_match_id(interface,driver->id_table))
				count++;
		spinlock_unlock(&usb_lock);
		if(count>capacity){
			if(count>SIZE_MAX/sizeof(*snapshot)){
				r=EOVERFLOW;
				break;
			}
			grown=realloc(snapshot,count*sizeof(*snapshot));
			if(unlikely(!grown)){
				r=ENOMEM;
				break;
			}
			snapshot=grown,capacity=count;
		}
		spinlock_lock(&usb_lock);
		used=0,retry=false;
		if(!driver->registered||driver->unregistering)r=EBUSY;
		for(usb_interface*interface=interfaces;!r&&interface;interface=interface->next){
			usb_device*udev=interface->udev;
			if(!usb_interface_probe_candidate(interface)||!(id=usb_match_id(interface,driver->id_table)))continue;
			if(used>=capacity){
				retry=true;
				break;
			}
			if(unlikely(udev->users==UINT_MAX)){
				r=EOVERFLOW;
				break;
			}
			udev->users++;
			interface->driver=driver,interface->id=id,interface->probing=true;
			snapshot[used++]=interface;
		}
		spinlock_unlock(&usb_lock);
		if(r||retry){
			spinlock_lock(&usb_lock);
			for(size_t i=0;i<used;i++){
				usb_interface*interface=snapshot[i];
				if(interface->driver==driver&&interface->probing)
					interface->driver=NULL,interface->id=NULL,
					interface->probing=false;
			}
			spinlock_unlock(&usb_lock);
			for(size_t i=0;i<used;i++)usb_put_device(snapshot[i]->udev);
			if(retry&&!r)continue;
			break;
		}
		*out=snapshot,*out_count=used;
		return 0;
	}
	free(snapshot);
	return r;
}

static int usb_register_driver_impl(usb_driver*driver){
	usb_driver*it;
	usb_interface**snapshot=NULL;
	size_t count=0;
	int r;
	if(unlikely(!driver||!driver->name[0]||!driver->id_table))RET(EINVAL);
	spinlock_lock(&usb_lock);
	for(it=usb_drivers;it;it=it->next)
		if(it==driver||strcmp(it->name,driver->name)==0)break;
	if(it){
		spinlock_unlock(&usb_lock);
		RET(EEXIST);
	}
	driver->next=usb_drivers,usb_drivers=driver,driver->registered=true;
	driver->unregistering=false;
	spinlock_unlock(&usb_lock);
	if(unlikely((r=usb_reserve_driver_probes(driver,&snapshot,&count))!=0)){
		(void)usb_unregister_driver(driver);
		return r;
	}
	for(size_t i=0;i<count;i++){
		usb_interface*interface=snapshot[i];
		usb_device*udev=interface->udev;
		const usb_device_id*id=interface->id;
		if(driver->probe)r=driver->probe(interface,id);
		else r=0;
		spinlock_lock(&usb_lock);
		interface->probing=false;
		if(
			r||!interface->registered||interface->driver!=driver||!driver->registered||
			driver->unregistering||udev->unregistering
		)
			interface->driver=NULL,interface->id=NULL,interface->data=NULL;
		spinlock_unlock(&usb_lock);
		usb_put_device(udev);
	}
	free(snapshot);
	return 0;
}

int usb_register_driver(usb_driver*driver){
	int r=device_handoff_mutation_begin();
	if(r)return SETERR(r);
	r=usb_register_driver_impl(driver);
	device_handoff_mutation_end();
	return r;
}

static int usb_unregister_driver_impl(usb_driver*driver){
	usb_driver**at;
	usb_interface*interface;
	int r=0;
	if(unlikely(!driver))RET(EINVAL);
	spinlock_lock(&usb_lock);
	for(at=&usb_drivers;*at&&*at!=driver;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&usb_lock);
		RET(ENOENT);
	}
	if(driver->unregistering){
		spinlock_unlock(&usb_lock);
		RET(EBUSY);
	}
	for(interface=interfaces;interface;interface=interface->next)
		if(
			interface->driver==driver&&
			(interface->probing||!interface->udev||interface->udev->unregistering||interface->udev->configuring)
		){
			spinlock_unlock(&usb_lock);
			RET(EBUSY);
		}
	driver->unregistering=true;
	spinlock_unlock(&usb_lock);
	while(true){
		usb_device*udev;
		spinlock_lock(&usb_lock);
		for(interface=interfaces;interface&&interface->driver!=driver;interface=interface->next);
		if(!interface){
			spinlock_unlock(&usb_lock);
			break;
		}
		udev=interface->udev;
		if(unlikely(!udev||udev->users==UINT_MAX)){
			r=udev?EOVERFLOW:ENODEV;
			spinlock_unlock(&usb_lock);
			break;
		}
		udev->users++,interface->probing=true;
		spinlock_unlock(&usb_lock);
		if(driver->pre_disconnect)driver->pre_disconnect(interface);
		if(unlikely((r=usb_device_begin_configuration(udev,interface))!=0)){
			spinlock_lock(&usb_lock);
			interface->probing=false;
			spinlock_unlock(&usb_lock);
			usb_put_device(udev);
			break;
		}
		if(unlikely((r=usb_unregister_children(udev))!=0)){
			usb_device_end_configuration(udev);
			spinlock_lock(&usb_lock);
			interface->probing=false;
			spinlock_unlock(&usb_lock);
			usb_put_device(udev);
			break;
		}
		if(driver->disconnect)driver->disconnect(interface);
		spinlock_lock(&usb_lock);
		if(interface->driver==driver)
			interface->driver=NULL,interface->id=NULL,interface->data=NULL;
		interface->probing=false;
		spinlock_unlock(&usb_lock);
		usb_device_end_configuration(udev);
		(void)usb_bind_interface(interface);
		usb_put_device(udev);
	}
	spinlock_lock(&usb_lock);
	if(r)driver->unregistering=false;
	else{
		for(at=&usb_drivers;*at&&*at!=driver;at=&(*at)->next);
		if(!*at)r=ENOENT;
		else *at=driver->next,driver->next=NULL,driver->registered=false;
		driver->unregistering=false;
	}
	spinlock_unlock(&usb_lock);
	if(r)return r;
	return 0;
}

int usb_unregister_driver(usb_driver*driver){
	int r=device_handoff_mutation_begin();
	if(r)return SETERR(r);
	r=usb_unregister_driver_impl(driver);
	device_handoff_mutation_end();
	return r;
}
