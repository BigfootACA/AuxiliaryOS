/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * VirtIO core
 */

#define TAG "virtio"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/log.h>
#include<kernel/spinlock.h>
#include<kernel/virtio.h>
#include<platform.h>
#include"virtio-internal.h"

static spinlock virtio_lock=spinlock_initiator;
static virtio_device*virtio_devices;
static virtio_driver*virtio_drivers;

static bool virtio_match_id(const virtio_device_id*id,virtio_device*vdev){
	if(!id||!vdev)return false;
	if(id->device!=vdev->device_id)return false;
	return id->vendor==VIRTIO_VENDOR_ANY||id->vendor==vdev->vendor_id;
}

static const virtio_device_id*virtio_match_driver(virtio_driver*vdrv,virtio_device*vdev){
	const virtio_device_id*id;
	if(!vdrv||!vdev||!vdrv->ids)return NULL;
	for(id=vdrv->ids;id->device!=VIRTIO_ID_NONE;id++)
		if(virtio_match_id(id,vdev))return id;
	return NULL;
}

static int virtio_probe_driver(virtio_device*vdev,virtio_driver*vdrv){
	const virtio_device_id*id;
	int r;
	if(!vdev||!vdrv||vdev->driver)return 0;
	id=virtio_match_driver(vdrv,vdev);
	if(!id)return 0;
	vdev->driver=vdrv;
	if(vdrv->probe&&(r=vdrv->probe(vdev))!=0){
		vdev->driver=NULL;
		return r;
	}
	return 0;
}

int virtio_set_status(virtio_device*vdev,uint8_t status){
	if(unlikely(!vdev||!vdev->ops||!vdev->ops->set_status))RET(EINVAL);
	vdev->status=status;
	vdev->ops->set_status(vdev,status);
	return 0;
}

void virtio_reset_device(virtio_device*vdev){
	if(!vdev||!vdev->ops)return;
	if(vdev->ops->reset)vdev->ops->reset(vdev);
	else if(vdev->ops->set_status)vdev->ops->set_status(vdev,0);
	vdev->status=0;
}

bool virtio_interrupt_begin(virtio_device*vdev){
	if(unlikely(!vdev))return false;
	__atomic_add_fetch(&vdev->interrupt_readers,1,__ATOMIC_ACQUIRE);
	if(unlikely(__atomic_load_n(&vdev->removing,__ATOMIC_ACQUIRE))){
		__atomic_sub_fetch(&vdev->interrupt_readers,1,__ATOMIC_RELEASE);
		return false;
	}
	return true;
}

void virtio_interrupt_end(virtio_device*vdev){
	if(vdev)__atomic_sub_fetch(&vdev->interrupt_readers,1,__ATOMIC_RELEASE);
}

void virtio_synchronize_interrupts(virtio_device*vdev){
	if(!vdev)return;
	while(__atomic_load_n(&vdev->interrupt_readers,__ATOMIC_ACQUIRE))cpu_relax();
}

bool virtio_interrupt_queues(virtio_device*vdev){
	virtio_queue*vq;
	bool handled=false;
	if(!virtio_interrupt_begin(vdev))return false;
	for(vq=vdev->queues;vq;vq=vq->next)handled|=virtio_queue_interrupt(vq);
	virtio_interrupt_end(vdev);
	return handled;
}

int virtio_negotiate_features(virtio_device*vdev,uint64_t wanted){
	uint64_t features;
	uint8_t status;
	if(unlikely(!vdev||!vdev->ops||!vdev->ops->get_features||!vdev->ops->set_features))RET(EINVAL);
	vdev->device_features=vdev->ops->get_features(vdev);
	features=(wanted|BIT(VIRTIO_F_VERSION_1))&vdev->device_features;
	if(unlikely(!(features&BIT(VIRTIO_F_VERSION_1)))){
		log_warn("virtio: device %u lacks VERSION_1 in negotiate (offered=0x%"FMT_H64")",
			vdev->device_id,vdev->device_features);
		RET(ENOTSUP);
	}
	CHKRET(vdev->ops->set_features(vdev,features));
	vdev->features=features;
	status=(vdev->ops->get_status?vdev->ops->get_status(vdev):vdev->status)|VIRTIO_STATUS_FEATURES_OK;
	CHKRET(virtio_set_status(vdev,status));
	status=vdev->ops->get_status?vdev->ops->get_status(vdev):vdev->status;
	if(unlikely(!(status&VIRTIO_STATUS_FEATURES_OK))){
		log_warn("virtio: device %u rejected features (wanted=0x%"FMT_H64", offered=0x%"FMT_H64", accepted=0x%"FMT_H64", status=0x%x)",
			vdev->device_id,wanted,vdev->device_features,features,status);
		RET(ENOTSUP);
	}
	return 0;
}

int virtio_register_device(virtio_device*vdev){
	virtio_driver*vdrv;
	int r=0;
	if(unlikely(!vdev||!vdev->ops||!vdev->ops->get_features||
		!vdev->ops->set_features||!vdev->ops->setup_queue||
		!vdev->ops->notify_queue))RET(EINVAL);
	__atomic_store_n(&vdev->removing,false,__ATOMIC_RELEASE);
	virtio_reset_device(vdev);
	vdev->device_features=vdev->ops->get_features(vdev);
	if(unlikely(!(vdev->device_features&BIT(VIRTIO_F_VERSION_1)))){
		log_warn("virtio: device %u lacks VERSION_1 (features=0x%"FMT_H64")",
			vdev->device_id,vdev->device_features);
		RET(ENOTSUP);
	}
	CHKRET(virtio_set_status(vdev,VIRTIO_STATUS_ACKNOWLEDGE));
	CHKRET(virtio_set_status(vdev,VIRTIO_STATUS_ACKNOWLEDGE|VIRTIO_STATUS_DRIVER));
	spinlock_lock(&virtio_lock);
	for(virtio_device*it=virtio_devices;it;it=it->next)if(it==vdev){r=EEXIST;break;}
	if(!r){vdev->next=virtio_devices;virtio_devices=vdev;}
	spinlock_unlock(&virtio_lock);
	if(r)RET(r);
	spinlock_lock(&virtio_lock);
	vdrv=virtio_drivers;
	spinlock_unlock(&virtio_lock);
	for(;vdrv&&!vdev->driver;vdrv=vdrv->next){
		r=virtio_probe_driver(vdev,vdrv);
		if(r){
			log_warn("virtio: driver %s probe failed for device %u: %s",
				vdrv->name,vdev->device_id,strerror(r));
			break;
		}
	}
	if(r){
		virtio_unregister_device(vdev);
		return r;
	}
	return 0;
}

void virtio_unregister_device(virtio_device*vdev){
	virtio_device**it;
	if(!vdev)return;
	__atomic_store_n(&vdev->removing,true,__ATOMIC_RELEASE);
	virtio_synchronize_interrupts(vdev);
	if(vdev->driver&&vdev->driver->remove)vdev->driver->remove(vdev);
	vdev->driver=NULL;
	while(vdev->queues)virtio_queue_delete(vdev->queues);
	virtio_reset_device(vdev);
	spinlock_lock(&virtio_lock);
	for(it=&virtio_devices;*it&&*it!=vdev;it=&(*it)->next);
	if(*it)*it=vdev->next;
	vdev->next=NULL;
	spinlock_unlock(&virtio_lock);
}

int virtio_register_driver(virtio_driver*vdrv){
	virtio_device*vdev;
	int r=0;
	if(unlikely(!vdrv||!vdrv->name||!vdrv->ids))RET(EINVAL);
	spinlock_lock(&virtio_lock);
	for(virtio_driver*it=virtio_drivers;it;it=it->next)
		if(it==vdrv||strcmp(it->name,vdrv->name)==0){r=EEXIST;break;}
	if(!r){vdrv->next=virtio_drivers;virtio_drivers=vdrv;}
	vdev=virtio_devices;
	spinlock_unlock(&virtio_lock);
	if(r)RET(r);
	for(;vdev;vdev=vdev->next)if(!vdev->driver){
		r=virtio_probe_driver(vdev,vdrv);
		if(r)return r;
	}
	return 0;
}

void virtio_unregister_driver(virtio_driver*vdrv){
	virtio_driver**it;
	virtio_device*vdev;
	if(!vdrv)return;
	spinlock_lock(&virtio_lock);
	vdev=virtio_devices;
	spinlock_unlock(&virtio_lock);
	for(;vdev;vdev=vdev->next)if(vdev->driver==vdrv){
		__atomic_store_n(&vdev->removing,true,__ATOMIC_RELEASE);
		virtio_synchronize_interrupts(vdev);
		if(vdrv->remove)vdrv->remove(vdev);
		vdev->driver=NULL;
		__atomic_store_n(&vdev->removing,false,__ATOMIC_RELEASE);
	}
	spinlock_lock(&virtio_lock);
	for(it=&virtio_drivers;*it&&*it!=vdrv;it=&(*it)->next);
	if(*it)*it=vdrv->next;
	vdrv->next=NULL;
	spinlock_unlock(&virtio_lock);
}
