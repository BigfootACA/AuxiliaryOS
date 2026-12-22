/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"core-registration.h"

int usb_disconnect_interface(usb_interface*interface){
	usb_device*udev;
	usb_driver*driver;
	int r;
	if(unlikely(!interface))RET(EINVAL);
	spinlock_lock(&usb_lock);
	if(!(udev=interface->udev)||!interface->registered||!udev->registered||udev->unregistering||udev->configuring){
		spinlock_unlock(&usb_lock);
		RET(ENODEV);
	}
	if(interface->claim_owner||interface->probing){
		spinlock_unlock(&usb_lock);
		RET(EBUSY);
	}
	if(!(driver=interface->driver)){
		spinlock_unlock(&usb_lock);
		RET(ENODATA);
	}
	if(driver->unregistering){
		spinlock_unlock(&usb_lock);
		RET(EBUSY);
	}
	if(unlikely(udev->users==UINT_MAX)){
		spinlock_unlock(&usb_lock);
		RET(EOVERFLOW);
	}
	udev->users++,interface->probing=true;
	spinlock_unlock(&usb_lock);
	if(driver->pre_disconnect)driver->pre_disconnect(interface);
	r=usb_device_begin_interface_configuration(udev,interface);
	if(unlikely(r!=0)){
		spinlock_lock(&usb_lock);
		interface->probing=false;
		spinlock_unlock(&usb_lock);
		usb_put_device(udev);
		return r;
	}
	if(unlikely((r=usb_unregister_children(udev))!=0)){
		usb_device_end_configuration(udev);
		spinlock_lock(&usb_lock);
		interface->probing=false;
		spinlock_unlock(&usb_lock);
		usb_put_device(udev);
		return r;
	}
	if(driver->disconnect)driver->disconnect(interface);
	spinlock_lock(&usb_lock);
	if(interface->driver==driver)interface->driver=NULL,interface->id=NULL,interface->data=NULL;
	interface->probing=false;
	spinlock_unlock(&usb_lock);
	usb_device_end_configuration(udev);
	usb_put_device(udev);
	return 0;
}

int usb_disconnect_claim_interface(usb_interface*interface,void*owner,bool if_driver,bool except_driver,const char*name,size_t name_length){
	usb_device*udev;
	usb_driver*driver;
	int r;
	if(unlikely(!interface||!owner||!name))RET(EINVAL);
	spinlock_lock(&usb_lock);
	if(!(udev=interface->udev)||!interface->registered||!udev->registered||udev->unregistering||udev->configuring){
		spinlock_unlock(&usb_lock);
		RET(ENODEV);
	}
	if(interface->claim_owner){
		int r=interface->claim_owner==owner?0:EBUSY;
		spinlock_unlock(&usb_lock);
		return r;
	}
	if(interface->probing){
		spinlock_unlock(&usb_lock);
		RET(EBUSY);
	}
	driver=interface->driver;
	if(driver&&driver->unregistering){
		spinlock_unlock(&usb_lock);
		RET(EBUSY);
	}
	if(
		driver&&(
			(if_driver&&strncmp(name,driver->name,name_length)!=0)||
			(except_driver&&strncmp(name,driver->name,name_length)==0)
		)
	){
		spinlock_unlock(&usb_lock);
		RET(EBUSY);
	}
	interface->claim_owner=owner;
	if(driver){
		if(unlikely(udev->users==UINT_MAX)){
			interface->claim_owner=NULL;
			spinlock_unlock(&usb_lock);
			RET(EOVERFLOW);
		}
		udev->users++,interface->probing=true;
	}
	spinlock_unlock(&usb_lock);
	if(driver){
		if(driver->pre_disconnect)driver->pre_disconnect(interface);
		r=usb_device_begin_interface_configuration(udev,interface);
		if(unlikely(r!=0)){
			spinlock_lock(&usb_lock);
			if(interface->claim_owner==owner)interface->claim_owner=NULL;
			interface->probing=false;
			spinlock_unlock(&usb_lock);
			usb_put_device(udev);
			return r;
		}
	}
	if(driver&&unlikely((r=usb_unregister_children(udev))!=0)){
		usb_device_end_configuration(udev);
		spinlock_lock(&usb_lock);
		if(interface->claim_owner==owner)interface->claim_owner=NULL;
		interface->probing=false;
		spinlock_unlock(&usb_lock);
		usb_put_device(udev);
		return r;
	}
	if(driver&&driver->disconnect)driver->disconnect(interface);
	if(driver){
		spinlock_lock(&usb_lock);
		if(interface->driver==driver)interface->driver=NULL,interface->id=NULL,interface->data=NULL;
		interface->probing=false;
		spinlock_unlock(&usb_lock);
		usb_device_end_configuration(udev);
		usb_put_device(udev);
	}
	return 0;
}
