/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * USB host, device and interface registration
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
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>
#include<list.h>
#include<kernel/kernel.h>
#include<kernel/spinlock.h>
#include<kernel/task.h>
#include<kernel/sync.h>
#include<kernel/driver.h>
#include<kernel/usb.h>
#include"usb-internal.h"

static spinlock usb_lock=spinlock_initiator;
static usb_hcd*hcds;
static usb_device*devices;
static usb_interface*interfaces;
static usb_driver*drivers;

static bool id_matches(usb_interface*interface,const usb_device_id*id){
	usb_device_descriptor*d=&interface->udev->descriptor;
	usb_interface_descriptor*i=&interface->cur_altsetting->desc;
	uint32_t flags=id->match_flags;
	uint16_t vendor=usb_get_le16(&d->idVendor),product=usb_get_le16(&d->idProduct);
	uint16_t version=usb_get_le16(&d->bcdDevice);
	if((flags&USB_DEVICE_ID_MATCH_VENDOR)&&vendor!=id->idVendor)return false;
	if((flags&USB_DEVICE_ID_MATCH_PRODUCT)&&product!=id->idProduct)return false;
	if((flags&USB_DEVICE_ID_MATCH_DEV_LO)&&version<id->bcdDevice_lo)return false;
	if((flags&USB_DEVICE_ID_MATCH_DEV_HI)&&version>id->bcdDevice_hi)return false;
	if((flags&USB_DEVICE_ID_MATCH_DEV_CLASS)&&d->bDeviceClass!=id->bDeviceClass)return false;
	if((flags&USB_DEVICE_ID_MATCH_DEV_SUBCLASS)&&d->bDeviceSubClass!=id->bDeviceSubClass)
		return false;
	if((flags&USB_DEVICE_ID_MATCH_DEV_PROTOCOL)&&d->bDeviceProtocol!=id->bDeviceProtocol)
		return false;
	if((flags&USB_DEVICE_ID_MATCH_INT_CLASS)&&i->bInterfaceClass!=id->bInterfaceClass)
		return false;
	if((flags&USB_DEVICE_ID_MATCH_INT_SUBCLASS)&&
		i->bInterfaceSubClass!=id->bInterfaceSubClass)return false;
	if((flags&USB_DEVICE_ID_MATCH_INT_PROTOCOL)&&
		i->bInterfaceProtocol!=id->bInterfaceProtocol)return false;
	return true;
}

const usb_device_id*usb_match_id(usb_interface*interface,const usb_device_id*ids){
	const usb_device_id*id;
	if(unlikely(!interface||!interface->udev||!interface->cur_altsetting||!ids))
		return NULL;
	for(id=ids;id->match_flags;id++)if(id_matches(interface,id))return id;
	return NULL;
}

int usb_bind_interface(usb_interface*interface){
	const usb_device_id*id=NULL;
	usb_driver*driver;
	int r;
	spinlock_lock(&usb_lock);
	if(!interface->registered||!interface->udev->configuration_value||
	   interface->driver||interface->claim_owner||
	   interface->probing){
		spinlock_unlock(&usb_lock);
		return 0;
	}
	for(driver=drivers;driver;driver=driver->next)
		if(driver->registered&&(id=usb_match_id(interface,driver->id_table)))break;
	if(!driver){
		spinlock_unlock(&usb_lock);
		return 0;
	}
	interface->driver=driver,interface->id=id,interface->probing=true;
	spinlock_unlock(&usb_lock);
	r=driver->probe?driver->probe(interface,id):0;
	spinlock_lock(&usb_lock);
	interface->probing=false;
	if(r||!driver->registered)interface->driver=NULL,interface->id=NULL;
	spinlock_unlock(&usb_lock);
	return r;
}

int usb_disconnect_interface(usb_interface*interface){
	usb_driver*driver;
	if(unlikely(!interface))RET(EINVAL);
	spinlock_lock(&usb_lock);
	if(!interface->registered){spinlock_unlock(&usb_lock);RET(ENODEV);}
	if(interface->claim_owner||interface->probing){
		spinlock_unlock(&usb_lock);RET(EBUSY);
	}
	if(!(driver=interface->driver)){spinlock_unlock(&usb_lock);RET(ENODATA);}
	interface->driver=NULL,interface->id=NULL,interface->probing=true;
	spinlock_unlock(&usb_lock);
	if(driver->disconnect)driver->disconnect(interface);
	spinlock_lock(&usb_lock);
	interface->probing=false;
	spinlock_unlock(&usb_lock);
	return 0;
}

int usb_disconnect_claim_interface(usb_interface*interface,void*owner,
	bool if_driver,bool except_driver,const char*name,size_t name_length
){
	usb_driver*driver;
	if(unlikely(!interface||!owner||!name))RET(EINVAL);
	spinlock_lock(&usb_lock);
	if(!interface->registered){spinlock_unlock(&usb_lock);RET(ENODEV);}
	if(interface->claim_owner){
		int r=interface->claim_owner==owner?0:EBUSY;
		spinlock_unlock(&usb_lock);
		return r;
	}
	if(interface->probing){spinlock_unlock(&usb_lock);RET(EBUSY);}
	driver=interface->driver;
	if(driver&&((if_driver&&strncmp(name,driver->name,name_length)!=0)||
	   (except_driver&&strncmp(name,driver->name,name_length)==0))){
		spinlock_unlock(&usb_lock);RET(EBUSY);
	}
	interface->claim_owner=owner;
	if(driver)
		interface->driver=NULL,interface->id=NULL,interface->probing=true;
	spinlock_unlock(&usb_lock);
	if(driver&&driver->disconnect)driver->disconnect(interface);
	if(driver){
		spinlock_lock(&usb_lock);
		interface->probing=false;
		spinlock_unlock(&usb_lock);
	}
	return 0;
}

int usb_replace_configuration(usb_device*udev,usb_device*replacement){
	usb_config_descriptor config;
	usb_interface**at;
	usb_interface*interfaces_value;
	uint8_t*blob;
	size_t length;
	unsigned count;
	if(unlikely(!udev||!replacement||!replacement->interfaces||
	   !replacement->num_interfaces))RET(EINVAL);
	spinlock_lock(&usb_lock);
	if(!udev->registered){spinlock_unlock(&usb_lock);RET(ENODEV);}
	for(unsigned i=0;i<udev->num_interfaces;i++){
		usb_interface*interface=&udev->interfaces[i];
		if(interface->driver||interface->claim_owner||interface->probing){
			spinlock_unlock(&usb_lock);
			RET(EBUSY);
		}
	}
	for(unsigned i=0;i<udev->num_interfaces;i++){
		usb_interface*interface=&udev->interfaces[i];
		for(at=&interfaces;*at&&*at!=interface;at=&(*at)->next);
		if(*at)*at=interface->next;
		interface->next=NULL,interface->registered=false;
	}
	config=udev->config,udev->config=replacement->config;
	replacement->config=config;
	blob=udev->config_blob,udev->config_blob=replacement->config_blob;
	replacement->config_blob=blob;
	length=udev->config_length,udev->config_length=replacement->config_length;
	replacement->config_length=length;
	interfaces_value=udev->interfaces,udev->interfaces=replacement->interfaces;
	replacement->interfaces=interfaces_value;
	count=udev->num_interfaces,udev->num_interfaces=replacement->num_interfaces;
	replacement->num_interfaces=count;
	for(unsigned i=0;i<udev->num_interfaces;i++){
		usb_interface*interface=&udev->interfaces[i];
		interface->udev=udev,interface->registered=true;
		interface->next=interfaces,interfaces=interface;
	}
	spinlock_unlock(&usb_lock);
	usb_release_parsed_configuration(replacement);
	return 0;
}

int usb_claim_interface(usb_interface*interface,void*owner){
	int r=0;
	if(unlikely(!interface||!owner))RET(EINVAL);
	spinlock_lock(&usb_lock);
	if(!interface->registered)r=ENODEV;
	else if(interface->driver||
	        (interface->claim_owner&&interface->claim_owner!=owner))r=EBUSY;
	else interface->claim_owner=owner;
	spinlock_unlock(&usb_lock);
	return r;
}

int usb_release_interface_claim(usb_interface*interface,void*owner){
	int r=0;
	if(unlikely(!interface||!owner))RET(EINVAL);
	spinlock_lock(&usb_lock);
	if(interface->claim_owner!=owner)r=EINVAL;
	else interface->claim_owner=NULL;
	spinlock_unlock(&usb_lock);
	return r;
}

int usb_allocate_address(usb_bus*bus,uint8_t*address){
	unsigned n;
	if(unlikely(!bus||!address))RET(EINVAL);
	spinlock_lock(&usb_lock);
	if(!bus->registered){spinlock_unlock(&usb_lock);RET(ENODEV);}
	for(n=1;n<=USB_MAX_ADDRESS;n++)if(!(bus->address_map[n/64]&BIT(n%64))){
		bus->address_map[n/64]|=BIT(n%64);
		*address=(uint8_t)n;
		spinlock_unlock(&usb_lock);
		return 0;
	}
	spinlock_unlock(&usb_lock);
	RET(ENOSPC);
}

void usb_release_address(usb_device*udev){
	if(!udev||!udev->bus||!udev->address_reserved||!udev->address)return;
	spinlock_lock(&usb_lock);
	udev->bus->address_map[udev->address/64]&=~BIT(udev->address%64);
	udev->address_reserved=false;
	spinlock_unlock(&usb_lock);
}

usb_device*usb_alloc_device(usb_bus*bus,usb_device*parent,unsigned port,
	usb_speed speed
){
	usb_device*udev;
	if(unlikely(!bus||!bus->registered||!port||speed<=USB_SPEED_UNKNOWN||
		speed>USB_SPEED_SUPER_PLUS))EPRET(EINVAL);
	if(unlikely(!(udev=zalloc(sizeof(*udev)))))EPRET(ENOMEM);
	strlcpy(udev->name,"usb-device",sizeof(udev->name));
	udev->bus=bus,udev->parent=parent,udev->port=port,udev->speed=speed;
	udev->users=1,udev->allocated=true,udev->enumerating=true;
	return udev;
}

usb_device*usb_get_device(usb_device*udev){
	if(unlikely(!udev))return NULL;
	spinlock_lock(&usb_lock);
	if(!udev->users){
		spinlock_unlock(&usb_lock);
		return NULL;
	}
	udev->users++;
	spinlock_unlock(&usb_lock);
	return udev;
}

void usb_put_device(usb_device*udev){
	bool release=false,allocated=false;
	if(unlikely(!udev))return;
	spinlock_lock(&usb_lock);
	if(WARN_ON(!udev->users)){
		spinlock_unlock(&usb_lock);
		return;
	}
	if(!--udev->users)release=true,allocated=udev->allocated;
	spinlock_unlock(&usb_lock);
	if(!release)return;
	usb_release_configuration(udev);
	if(allocated)free(udev);
}

void usb_free_device(usb_device*udev){
	if(!udev||udev->registered)return;
	usb_release_address(udev);
	if(udev->users)usb_put_device(udev);
	else usb_release_configuration(udev);
}

usb_device*usb_find_device(usb_bus*bus,uint8_t address){
	usb_device*udev,*found=NULL;
	spinlock_lock(&usb_lock);
	for(udev=devices;udev;udev=udev->next)
		if(udev->bus==bus&&udev->address==address){found=udev;break;}
	spinlock_unlock(&usb_lock);
	return found;
}

usb_device*usb_get_device_by_devt(dev_t dev){
	unsigned busnum=(unsigned)minor(dev)/128+1;
	unsigned address=(unsigned)minor(dev)%128+1;
	usb_device*udev,*found=NULL;
	if(major(dev)!=189||busnum>=USB_MAX_BUSES||address>USB_MAX_ADDRESS)return NULL;
	spinlock_lock(&usb_lock);
	for(udev=devices;udev;udev=udev->next)if(udev->registered&&
	   !udev->unregistering&&
	   (unsigned)udev->bus->busnum==busnum&&udev->address==address){
		udev->users++,found=udev;
		break;
	}
	spinlock_unlock(&usb_lock);
	return found;
}

int usb_register_device(usb_device*udev){
	usb_device*it,**at;
	unsigned n;
	int r;
	if(unlikely(!udev||!udev->bus||!udev->bus->registered||!udev->address||
		udev->address>USB_MAX_ADDRESS||!udev->interfaces||!udev->num_interfaces))
		RET(EINVAL);
	for(n=0;n<udev->num_interfaces;n++)if(udev->interfaces[n].udev!=udev||
		!udev->interfaces[n].cur_altsetting)RET(EINVAL);
	spinlock_lock(&usb_lock);
	for(it=devices;it;it=it->next)if(it==udev||
		(it->bus==udev->bus&&(it->address==udev->address||
		(it->parent==udev->parent&&it->port==udev->port))))break;
	if(it||(!udev->address_reserved&&
		(udev->bus->address_map[udev->address/64]&BIT(udev->address%64)))){
		spinlock_unlock(&usb_lock);
		RET(EEXIST);
	}
	if(!udev->address_reserved){
		udev->bus->address_map[udev->address/64]|=BIT(udev->address%64);
		udev->address_reserved=true;
	}
	if(!udev->users)udev->users=1;
	udev->next=devices,devices=udev,udev->registered=true,udev->enumerating=false;
	for(n=0;n<udev->num_interfaces;n++){
		usb_interface*interface=&udev->interfaces[n];
		interface->next=interfaces,interfaces=interface,interface->registered=true;
	}
	spinlock_unlock(&usb_lock);
	if(unlikely((r=usbdev_register_device(udev))!=0)){
		spinlock_lock(&usb_lock);
		for(at=&devices;*at&&*at!=udev;at=&(*at)->next);
		if(*at)*at=udev->next;
		udev->next=NULL,udev->registered=false,udev->enumerating=true;
		for(n=0;n<udev->num_interfaces;n++){
			usb_interface*interface=&udev->interfaces[n],**pos;
			for(pos=&interfaces;*pos&&*pos!=interface;pos=&(*pos)->next);
			if(*pos)*pos=interface->next;
			interface->next=NULL,interface->registered=false;
		}
		spinlock_unlock(&usb_lock);
		return r;
	}
	for(n=0;n<udev->num_interfaces;n++)usb_bind_interface(&udev->interfaces[n]);
	return 0;
}

int usb_unregister_device(usb_device*udev){
	usb_device**at;
	unsigned n;
	int r;
	if(unlikely(!udev))RET(EINVAL);
	spinlock_lock(&usb_lock);
	for(at=&devices;*at&&*at!=udev;at=&(*at)->next);
	if(!*at||udev->unregistering){spinlock_unlock(&usb_lock);RET(ENOENT);}
	udev->unregistering=true;
	spinlock_unlock(&usb_lock);
	if(unlikely((r=usbdev_unregister_device(udev))!=0)){
		spinlock_lock(&usb_lock);
		udev->unregistering=false;
		spinlock_unlock(&usb_lock);
		return r;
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
		for(pos=&interfaces;*pos&&*pos!=interface;pos=&(*pos)->next);
		if(*pos)*pos=interface->next;
		interface->next=NULL,interface->registered=false;
	}
	spinlock_unlock(&usb_lock);
	for(n=0;n<udev->num_interfaces;n++){
		usb_interface*interface=&udev->interfaces[n];
		usb_driver*driver=interface->driver;
		interface->driver=NULL,interface->id=NULL;
		if(driver&&driver->disconnect)driver->disconnect(interface);
	}
	usb_release_address(udev);
	usb_put_device(udev);
	return 0;
}

int usb_register_driver(usb_driver*driver){
	usb_driver*it;
	usb_interface*interface;
	if(unlikely(!driver||!driver->name[0]||!driver->id_table))RET(EINVAL);
	spinlock_lock(&usb_lock);
	for(it=drivers;it;it=it->next)
		if(it==driver||strcmp(it->name,driver->name)==0)break;
	if(it){spinlock_unlock(&usb_lock);RET(EEXIST);}
	driver->next=drivers,drivers=driver,driver->registered=true;
	spinlock_unlock(&usb_lock);
	for(interface=interfaces;interface;interface=interface->next)
		usb_bind_interface(interface);
	return 0;
}

int usb_unregister_driver(usb_driver*driver){
	usb_driver**at;
	usb_interface*interface;
	if(unlikely(!driver))RET(EINVAL);
	spinlock_lock(&usb_lock);
	for(at=&drivers;*at&&*at!=driver;at=&(*at)->next);
	if(!*at){spinlock_unlock(&usb_lock);RET(ENOENT);}
	*at=driver->next,driver->next=NULL,driver->registered=false;
	spinlock_unlock(&usb_lock);
	for(interface=interfaces;interface;interface=interface->next)
		if(interface->driver==driver){
			interface->driver=NULL,interface->id=NULL;
			if(driver->disconnect)driver->disconnect(interface);
			usb_bind_interface(interface);
		}
	return 0;
}

int usb_register_hcd(usb_hcd*hcd){
	usb_hcd*it;
	int busnum,r;
	if(unlikely(!hcd||!hcd->bus.name[0]||!hcd->ops||!hcd->ops->submit_urb))
		RET(EINVAL);
	if(hcd->bus.registered)RET(EALREADY);
	hcd->started=false,hcd->bus.hcd=hcd;
	memzero(hcd->bus.address_map,sizeof(hcd->bus.address_map));
	mutex_init(&hcd->io_lock,hcd->bus.name);
	mutex_init(&hcd->bus.enum_lock,hcd->bus.name);
	if(hcd->ops->start&&(r=hcd->ops->start(hcd))!=0){hcd->bus.hcd=NULL;return r;}
	hcd->started=true;
	spinlock_lock(&usb_lock);
	for(it=hcds;it;it=it->next)if(it==hcd||(hcd->bus.busnum>0&&
		it->bus.busnum==hcd->bus.busnum))break;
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
	return 0;
}

int usb_unregister_hcd(usb_hcd*hcd){
	usb_hcd**at;
	usb_device*udev;
	if(unlikely(!hcd))RET(EINVAL);
	if(!hcd->bus.registered)RET(ENOENT);
	while(true){
		spinlock_lock(&usb_lock);
		for(udev=devices;udev&&udev->bus!=&hcd->bus;udev=udev->next);
		spinlock_unlock(&usb_lock);
		if(!udev)break;
		usb_unregister_device(udev);
	}
	spinlock_lock(&usb_lock);
	for(at=&hcds;*at&&*at!=hcd;at=&(*at)->next);
	if(!*at){spinlock_unlock(&usb_lock);RET(ENOENT);}
	*at=hcd->next,hcd->next=NULL,hcd->bus.registered=false,hcd->bus.hcd=NULL;
	spinlock_unlock(&usb_lock);
	if(hcd->started&&hcd->ops->stop)hcd->ops->stop(hcd);
	hcd->started=false;
	return 0;
}
