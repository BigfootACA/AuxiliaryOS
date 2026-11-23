/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * USB host, device and interface registration
 *
 */

#include"core-registration.h"
#include"usb-objects.h"
#include<kernel/core/device-handoff.h>
#include<kernel/core/module.h>

spinlock usb_lock=spinlock_initiator;
usb_hcd*hcds;
usb_device*devices;
usb_interface*interfaces;
usb_driver*usb_drivers;
static uint32_t usb_model_serial;

#ifdef CONFIG_MODULES
static void usb_modalias(usb_interface*interface,char*buffer,size_t size){
	usb_device_descriptor*d=&interface->udev->descriptor;
	usb_interface_descriptor*i=&interface->cur_altsetting->desc;
	snprintf(buffer,size,"usb:v%04Xp%04Xd%04Xdc%02Xdsc%02Xdp%02Xic%02Xisc%02Xip%02Xin%02X",
		usb_get_le16(&d->idVendor),usb_get_le16(&d->idProduct),usb_get_le16(&d->bcdDevice),
		d->bDeviceClass,d->bDeviceSubClass,d->bDeviceProtocol,
		i->bInterfaceClass,i->bInterfaceSubClass,i->bInterfaceProtocol,i->bInterfaceNumber);
}

int usb_modalias_snapshot(char*buffer,size_t stride,size_t capacity,size_t*count){
	if(!count||stride<100||(capacity&&!buffer))return EINVAL;
	size_t total=0;
	spinlock_lock(&usb_lock);
	for(usb_interface*interface=interfaces;interface;interface=interface->next)if(interface->cur_altsetting){
		if(total<capacity)usb_modalias(interface,buffer+total*stride,stride);
		total++;
	}
	spinlock_unlock(&usb_lock);
	*count=total;
	return total>capacity?ENOSPC:0;
}
#endif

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
	if((flags&USB_DEVICE_ID_MATCH_INT_SUBCLASS)&&i->bInterfaceSubClass!=id->bInterfaceSubClass)return false;
	if((flags&USB_DEVICE_ID_MATCH_INT_PROTOCOL)&&i->bInterfaceProtocol!=id->bInterfaceProtocol)return false;
	return true;
}

const usb_device_id*usb_match_id(usb_interface*interface,const usb_device_id*ids){
	const usb_device_id*id;
	if(unlikely(!interface||!interface->udev||!interface->cur_altsetting||!ids))
		return NULL;
	for(id=ids;id->match_flags;id++)if(id_matches(interface,id))return id;
	return NULL;
}

unsigned usb_configuration_match_score(usb_device*udev){
	usb_driver*driver;
	unsigned score=0;
	if(unlikely(!udev||!udev->interfaces))return 0;
	spinlock_lock(&usb_lock);
	for(unsigned index=0;index<udev->num_interfaces;index++){
		usb_interface*interface=&udev->interfaces[index];
		for(driver=usb_drivers;driver;driver=driver->next)
			if(driver->registered&&!driver->unregistering&&usb_match_id(interface,driver->id_table)){
				score++;
				break;
			}
	}
	spinlock_unlock(&usb_lock);
	return score;
}

/* Specific drivers first, then fallbacks; @skip passes over declined ones. */
static usb_driver *usb_match_driver_locked(usb_interface *interface, unsigned int skip,
					   const usb_device_id **id)
{
	for (unsigned int pass = 0; pass < 2; pass++) {
		for (usb_driver *driver = usb_drivers; driver; driver = driver->next) {
			const usb_device_id *match;

			if (!driver->registered || driver->unregistering ||
			    driver->fallback != (pass == 1))
				continue;
			match = usb_match_id(interface, driver->id_table);
			if (!match || skip--)
				continue;
			*id = match;
			return driver;
		}
	}
	return NULL;
}

#ifdef CONFIG_MODULES
static int usb_bind_interface_impl(usb_interface*interface,char*alias,size_t size){
	const usb_device_id*id=NULL;
	usb_device*udev;
	usb_driver*driver;
	int r=0;
	spinlock_lock(&usb_lock);
	/* A configuration replacement may have retired the caller's pointer. */
	usb_interface*live;
	for(live=interfaces;live&&live!=interface;live=live->next);
	if(
		!live||!(udev=interface->udev)||!interface->registered||
		!udev->registered||udev->unregistering||udev->configuring||udev->admission_blocked||!udev->configuration_value||
		interface->driver||interface->claim_owner||interface->probing
	){
		spinlock_unlock(&usb_lock);
		return 0;
	}
	if(unlikely(udev->users==UINT_MAX)){
		spinlock_unlock(&usb_lock);
		RET(EOVERFLOW);
	}
	udev->users++;
	interface->probing=true;
	for(unsigned skip=0;;skip++){
		driver=usb_match_driver_locked(interface,skip,&id);
		if(!driver){r=0;break;}
		interface->driver=driver,interface->id=id;
		spinlock_unlock(&usb_lock);
		r=driver->probe?driver->probe(interface,id):0;
		spinlock_lock(&usb_lock);
		bool valid=interface->registered&&interface->driver==driver&&driver->registered&&
			!driver->unregistering&&!udev->unregistering;
		if(!r&&valid)break;
		interface->driver=NULL,interface->id=NULL,interface->data=NULL;
		if(!valid||(r!=ENODEV&&r!=ENXIO))break;
	}
	if(alias&&interface->cur_altsetting)usb_modalias(interface,alias,size);
	interface->probing=false;
	spinlock_unlock(&usb_lock);
	usb_put_device(udev);
	return r;
}

int usb_bind_interface(usb_interface*interface){
	int r=device_handoff_mutation_begin();
	if(r)return SETERR(r);
#ifdef CONFIG_MODULES
	char alias[128]={0};
	r=usb_bind_interface_impl(interface,alias,sizeof(alias));
#else
	r=usb_bind_interface_impl(interface,NULL,0);
#endif
	device_handoff_mutation_end();
#ifdef CONFIG_MODULES
	if(alias[0])module_alias_notify(alias);
#endif
	return r;
}
#else
static int usb_bind_interface_impl(usb_interface *interface, unsigned int skip, bool *tried)
{
	const usb_device_id*id=NULL;
	usb_device*udev;
	usb_driver*driver;
	int r;
	*tried = false;
	spinlock_lock(&usb_lock);
	if(
		!interface||!(udev=interface->udev)||!interface->registered||
		!udev->registered||udev->unregistering||udev->configuring||udev->admission_blocked||!udev->configuration_value||
		interface->driver||interface->claim_owner||interface->probing
	){
		spinlock_unlock(&usb_lock);
		return 0;
	}
	driver = usb_match_driver_locked(interface, skip, &id);
	if(!driver){
		spinlock_unlock(&usb_lock);
		return 0;
	}
	if(unlikely(udev->users==UINT_MAX)){
		spinlock_unlock(&usb_lock);
		RET(EOVERFLOW);
	}
	udev->users++;
	interface->driver=driver,interface->id=id,interface->probing=true;
	*tried = true;
	spinlock_unlock(&usb_lock);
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
	return r;
}

int usb_bind_interface(usb_interface*interface){
	int r=device_handoff_mutation_begin();
	bool tried;
	if(r)return SETERR(r);
	/* Like Linux, ENODEV/ENXIO from probe means "not mine": try the next match. */
	for (unsigned int skip = 0;; skip++) {
		r = usb_bind_interface_impl(interface, skip, &tried);
		if (!tried || (r != ENODEV && r != ENXIO))
			break;
	}
	device_handoff_mutation_end();
	return r;
}
#endif

int usb_replace_configuration(usb_device*udev,usb_device*replacement){
	usb_config_descriptor config;
	usb_interface**at;
	usb_interface*interfaces_value;
	uint8_t*blob;
	size_t length;
	unsigned count;
	bool published;
	if(unlikely(!udev||!replacement||!replacement->interfaces||!replacement->num_interfaces))RET(EINVAL);
	spinlock_lock(&usb_lock);
	if((!udev->registered&&!udev->enumerating)||udev->unregistering){
		spinlock_unlock(&usb_lock);
		RET(ENODEV);
	}
	published=udev->registered;
	for(unsigned i=0;i<udev->num_interfaces;i++){
		usb_interface*interface=&udev->interfaces[i];
		if(
			interface->driver||interface->claim_owner||interface->probing||
			(interface->driver&&interface->driver->unregistering)
		){
			spinlock_unlock(&usb_lock);
			RET(EBUSY);
		}
	}
	for(unsigned i=0;i<udev->num_interfaces;i++){
		usb_interface*interface=&udev->interfaces[i];
		if(published){
			for(at=&interfaces;*at&&*at!=interface;at=&(*at)->next);
			if(*at)*at=interface->next;
		}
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
		interface->udev=udev,interface->registered=published;
		if(published)interface->next=interfaces,interfaces=interface;
	}
	spinlock_unlock(&usb_lock);
	usb_release_parsed_configuration(replacement);
	return 0;
}

int usb_claim_interface(usb_interface*interface,void*owner){
	int r=0;
	if(unlikely(!interface||!owner))RET(EINVAL);
	spinlock_lock(&usb_lock);
	if(!interface->registered||!interface->udev||interface->udev->unregistering)r=ENODEV;
	else if(interface->udev->admission_blocked)r=EACCES;
	else if(interface->udev->configuring)r=EBUSY;
	else if(interface->driver||interface->probing||(interface->claim_owner&&interface->claim_owner!=owner))r=EBUSY;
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
	if(!bus->registered){
		spinlock_unlock(&usb_lock);
		RET(ENODEV);
	}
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

usb_device*usb_alloc_device(usb_bus*bus,usb_device*parent,unsigned port,usb_speed speed){
	usb_device*udev;
	if(unlikely(!bus||!bus->registered||!port||speed<=USB_SPEED_UNKNOWN||speed>USB_SPEED_SUPER_PLUS))EPRET(EINVAL);
	if(unlikely(!(udev=zalloc(sizeof(*udev)))))EPRET(ENOMEM);
	if(parent&&unlikely(!usb_get_device(parent))){
		free(udev);
		return NULL;
	}
	strlcpy(udev->name,"usb-device",sizeof(udev->name));
	udev->bus=bus,udev->parent=parent,udev->port=port,udev->speed=speed;
	udev->users=1,udev->submitters=0,udev->allocated=true,udev->enumerating=true;
	return udev;
}

usb_device*usb_get_device(usb_device*udev){
	if(unlikely(!udev))return NULL;
	spinlock_lock(&usb_lock);
	if(!udev->users||udev->users==UINT_MAX){
		spinlock_unlock(&usb_lock);
		SETERR(udev->users?EOVERFLOW:ENODEV);
		return NULL;
	}
	udev->users++;
	spinlock_unlock(&usb_lock);
	return udev;
}

void usb_put_device(usb_device*udev){
	usb_device*parent=NULL;
	bool release=false,allocated=false;
	if(unlikely(!udev))return;
	spinlock_lock(&usb_lock);
	if(WARN_ON(!udev->users)){
		spinlock_unlock(&usb_lock);
		return;
	}
	if(!--udev->users){
		release=true,allocated=udev->allocated;
		parent=udev->parent,udev->parent=NULL;
	}
	spinlock_unlock(&usb_lock);
	if(!release)return;
	usb_release_configuration(udev);
	usb_release_bos_descriptor(udev);
	if(allocated)free(udev);
	if(parent)usb_put_device(parent);
}

void usb_free_device(usb_device*udev){
	if(!udev||udev->registered)return;
	if(udev->hcd_data&&udev->bus&&udev->bus->hcd&&udev->bus->hcd->ops&&udev->bus->hcd->ops->free_device)
		udev->bus->hcd->ops->free_device(udev->bus->hcd,udev);
	usb_release_address(udev);
	if(udev->users)usb_put_device(udev);
	else{
		usb_release_configuration(udev);
		usb_release_bos_descriptor(udev);
	}
}

usb_device*usb_find_device(usb_bus*bus,uint8_t address){
	usb_device*udev,*found=NULL;
	if(unlikely(!bus||!address))return NULL;
	spinlock_lock(&usb_lock);
	for(udev=devices;udev;udev=udev->next)
		if(udev->registered&&!udev->unregistering&&udev->bus==bus&&udev->address==address){
			if(udev->users<UINT_MAX)udev->users++,found=udev;
			else SETERR(EOVERFLOW);
			break;
		}
	spinlock_unlock(&usb_lock);
	return found;
}

usb_device*usb_find_port_device(usb_bus*bus,usb_device*parent,unsigned port){
	usb_device*udev,*found=NULL;
	if(unlikely(!bus||!port))return NULL;
	spinlock_lock(&usb_lock);
	for(udev=devices;udev;udev=udev->next)
		if(udev->registered&&!udev->unregistering&&udev->bus==bus&&udev->parent==parent&&udev->port==port){
			if(udev->users<UINT_MAX)udev->users++,found=udev;
			else SETERR(EOVERFLOW);
			break;
		}
	spinlock_unlock(&usb_lock);
	return found;
}

bool usb_port_is_registered(usb_bus*bus,usb_device*parent,unsigned port){
	usb_device*udev;
	bool found=false;
	if(unlikely(!bus||!port))return false;
	spinlock_lock(&usb_lock);
	for(udev=devices;udev;udev=udev->next)
		if(udev->registered&&!udev->unregistering&&udev->bus==bus&&udev->parent==parent&&udev->port==port){
			found=true;
			break;
		}
	spinlock_unlock(&usb_lock);
	return found;
}

bool usb_device_is_registered(const usb_device*udev){
	bool registered;
	if(unlikely(!udev))return false;
	spinlock_lock(&usb_lock);
	registered=udev->registered&&!udev->unregistering;
	spinlock_unlock(&usb_lock);
	return registered;
}

usb_device*usb_get_device_by_devt(dev_t dev){
	unsigned busnum=(unsigned)minor(dev)/128+1;
	unsigned address=(unsigned)minor(dev)%128+1;
	usb_device*udev,*found=NULL;
	if(major(dev)!=189||busnum>=USB_MAX_BUSES||address>USB_MAX_ADDRESS)return NULL;
	spinlock_lock(&usb_lock);
	for(udev=devices;udev;udev=udev->next)
		if(udev->registered&&!udev->unregistering&&(unsigned)udev->bus->busnum==busnum&&udev->address==address){
		if(udev->users<UINT_MAX)udev->users++,found=udev;
		else SETERR(EOVERFLOW);
		break;
	}
	spinlock_unlock(&usb_lock);
	return found;
}

bool usb_block_new_devices;

static int usb_register_device_impl(usb_device*udev){
	usb_device*it,**at;
	uint32_t model_id;
	unsigned n;
	int r;
	if(unlikely(!udev||!udev->bus||!udev->address||udev->address>USB_MAX_ADDRESS))RET(EINVAL);
	if(unlikely(!udev->interfaces||!udev->num_interfaces||udev->num_interfaces>USB_MAX_INTERFACES))RET(EINVAL);
	for(n=0;n<udev->num_interfaces;n++)if(udev->interfaces[n].udev!=udev||!udev->interfaces[n].cur_altsetting)RET(EINVAL);
	spinlock_lock(&usb_lock);
	if(udev->configuring){
		spinlock_unlock(&usb_lock);
		RET(EBUSY);
	}
	if(
		!udev->bus->registered||!udev->bus->hcd||!udev->bus->hcd->started||
		__atomic_load_n(&udev->bus->hcd->stopping,__ATOMIC_ACQUIRE)
	){
		spinlock_unlock(&usb_lock);
		RET(ENODEV);
	}
	if(
		udev->parent&&(
			!udev->parent->registered||udev->parent->unregistering||
			udev->parent->configuring||udev->parent->admission_blocked||udev->parent->bus!=udev->bus
		)
	){
		spinlock_unlock(&usb_lock);
		RET(ENODEV);
	}
	for(it=devices;it;it=it->next)if(it==udev||(it->bus==udev->bus&&(it->address==udev->address||(it->parent==udev->parent&&it->port==udev->port))))break;
	if(it||(!udev->address_reserved&&
		(udev->bus->address_map[udev->address/64]&BIT(udev->address%64)))){
		spinlock_unlock(&usb_lock);
		RET(EEXIST);
	}
	if(udev->users==UINT_MAX){
		spinlock_unlock(&usb_lock);
		RET(EOVERFLOW);
	}
	do{
		model_id=++usb_model_serial;
		if(!model_id)model_id=++usb_model_serial;
		for(it=devices;it&&it->model_id!=model_id;it=it->next);
	}while(it);
	udev->model_id=model_id;
	udev->admission_blocked=usb_block_new_devices;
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
	/* Pin parsed interface storage while publication callbacks run. */
	udev->users++;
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
		usb_put_device(udev);
		return r;
	}
	for(n=0;n<udev->num_interfaces;n++)usb_bind_interface(&udev->interfaces[n]);
	usb_put_device(udev);
	usb_objects_added(udev);
	return 0;
}

int usb_register_device(usb_device*udev){
	int r=device_handoff_mutation_begin();
	if(r)return SETERR(r);
	r=usb_register_device_impl(udev);
	device_handoff_mutation_end();
	return r;
}
