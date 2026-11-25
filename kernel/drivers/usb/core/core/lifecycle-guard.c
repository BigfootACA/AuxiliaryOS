/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * USB callback and device state transition guards
 */

#include"core-registration.h"
#include<kernel/core/device-handoff.h>

static usb_callback_guard*callback_guards;

void usb_callback_guard_enter(usb_callback_guard*guard,usb_hcd*hcd,usb_device*udev){
	if(unlikely(!guard))return;
	guard->hcd=hcd;
	guard->udev=udev;
	guard->owner=task_current();
	spinlock_lock(&usb_lock);
	guard->next=callback_guards;
	callback_guards=guard;
	spinlock_unlock(&usb_lock);
}

void usb_callback_guard_exit(usb_callback_guard*guard){
	usb_callback_guard**at;
	if(unlikely(!guard))return;
	spinlock_lock(&usb_lock);
	for(at=&callback_guards;*at&&*at!=guard;at=&(*at)->next);
	if(*at)*at=guard->next;
	spinlock_unlock(&usb_lock);
	guard->next=NULL;
}

static bool callback_owner_matches(const usb_callback_guard*guard,const task*owner){
	return guard->owner==owner;
}

bool usb_callback_conflicts_hcd(usb_hcd*hcd){
	usb_callback_guard*guard;
	task*owner=task_current();
	bool conflict=false;
	if(unlikely(!hcd))return false;
	spinlock_lock(&usb_lock);
	for(guard=callback_guards;guard;guard=guard->next)
		if(guard->hcd==hcd&&callback_owner_matches(guard,owner)){
			conflict=true;
			break;
		}
	spinlock_unlock(&usb_lock);
	return conflict;
}

bool usb_callback_conflicts_device(usb_device*udev){
	usb_callback_guard*guard;
	task*owner=task_current();
	usb_bus*bus;
	bool conflict=false;
	if(unlikely(!udev))return false;
	spinlock_lock(&usb_lock);
	bus=udev->bus;
	for(guard=callback_guards;guard;guard=guard->next)
		if(callback_owner_matches(guard,owner)&&(guard->udev==udev||(bus&&guard->udev&&guard->udev->bus==bus))){
			conflict=true;
			break;
		}
	spinlock_unlock(&usb_lock);
	return conflict;
}

static int usb_device_begin_configuration_common(
	usb_device*udev,usb_interface*owned_probe,bool allow_reader_owner
){
	task*owner=task_current();
	if(unlikely(!udev))RET(EINVAL);
	int r=device_handoff_mutation_begin();
	if(r)return SETERR(r);
	spinlock_lock(&usb_lock);
	if((!udev->registered&&!udev->enumerating)||udev->unregistering)r=ENODEV;
	else if(udev->num_interfaces>USB_MAX_INTERFACES||(udev->num_interfaces&&!udev->interfaces))r=EINVAL;
	else if(owned_probe&&(owned_probe->udev!=udev||!owned_probe->probing))r=EINVAL;
	else if(udev->configuring)r=udev->configuration_owner==owner?EDEADLK:EBUSY;
	else if(udev->configuration_readers&&(
		!allow_reader_owner||udev->configuration_reader_owner!=owner
	))r=EBUSY;
	/* The reset owner still holds the device reference for its transaction. */
	else if(udev->submitters>(udev->reset_owner==owner?1U:0U))r=EBUSY;
	else for(unsigned i=0;i<udev->num_interfaces;i++){
		usb_interface*interface=&udev->interfaces[i];
		if(
			(interface->probing&&interface!=owned_probe)||
			(interface->driver&&interface->driver->unregistering&&interface!=owned_probe)
		){
			r=EBUSY;
			break;
		}
	}
	if(!r){
		udev->configuration_owner=owner;
		udev->configuring=true;
	}
	spinlock_unlock(&usb_lock);
	if(r)device_handoff_mutation_end();
	return r;
}

int usb_device_begin_configuration(usb_device*udev,usb_interface*owned_probe){
	return usb_device_begin_configuration_common(udev,owned_probe,false);
}

int usb_device_begin_interface_configuration(usb_device*udev,usb_interface*owned_probe){
	return usb_device_begin_configuration_common(udev,owned_probe,true);
}

int usb_device_begin_unclaimed_configuration(usb_device*udev){
	return usb_device_begin_configuration_common(udev,NULL,true);
}

int usb_device_begin_configuration_read(usb_device*udev){
	int r=0;
	if(unlikely(!udev))RET(EINVAL);
	spinlock_lock(&usb_lock);
	if(!udev->registered&&!udev->enumerating)r=ENODEV;
	else if(udev->configuring)r=EBUSY;
	else if(udev->configuration_readers==UINT_MAX)r=EOVERFLOW;
	else{
		if(!udev->configuration_readers)udev->configuration_reader_owner=task_current();
		else if(udev->configuration_reader_owner!=task_current())udev->configuration_reader_owner=NULL;
		udev->configuration_readers++;
	}
	spinlock_unlock(&usb_lock);
	return r;
}

void usb_device_end_configuration_read(usb_device*udev){
	if(unlikely(!udev))return;
	spinlock_lock(&usb_lock);
	if(WARN_ON(!udev->configuration_readers)){
		spinlock_unlock(&usb_lock);
		return;
	}
	if(!--udev->configuration_readers)udev->configuration_reader_owner=NULL;
	spinlock_unlock(&usb_lock);
}

int usb_device_disconnect_configuration(usb_device*udev){
	usb_driver*owners[USB_MAX_INTERFACES]={0};
	unsigned count;
	int r=0;
	if(unlikely(!udev))RET(EINVAL);
	spinlock_lock(&usb_lock);
	if(!udev->configuring||udev->configuration_owner!=task_current())r=EPERM;
	else if(udev->num_interfaces>USB_MAX_INTERFACES||(udev->num_interfaces&&!udev->interfaces))r=EINVAL;
	else for(count=0;count<udev->num_interfaces;count++){
		usb_interface*interface=&udev->interfaces[count];
		if(interface->claim_owner||interface->probing){
			r=EBUSY;
			break;
		}
	}
	if(!r)for(count=0;count<udev->num_interfaces;count++){
		usb_interface*interface=&udev->interfaces[count];
		owners[count]=interface->driver;
		if(owners[count])interface->probing=true;
	}
	spinlock_unlock(&usb_lock);
	if(r)return r;
	for(count=0;count<udev->num_interfaces;count++)
		if(owners[count]&&owners[count]->disconnect)owners[count]->disconnect(&udev->interfaces[count]);
	spinlock_lock(&usb_lock);
	for(count=0;count<udev->num_interfaces;count++)if(owners[count]){
		usb_interface*interface=&udev->interfaces[count];
		if(interface->driver==owners[count])interface->driver=NULL,interface->id=NULL,interface->data=NULL;
		interface->probing=false;
	}
	spinlock_unlock(&usb_lock);
	return 0;
}

void usb_device_end_configuration(usb_device*udev){
	if(unlikely(!udev))return;
	spinlock_lock(&usb_lock);
	if(WARN_ON(!udev->configuring||udev->configuration_owner!=task_current())){
		spinlock_unlock(&usb_lock);
		return;
	}
	udev->configuring=false;
	udev->configuration_owner=NULL;
	spinlock_unlock(&usb_lock);
	device_handoff_mutation_end();
}
