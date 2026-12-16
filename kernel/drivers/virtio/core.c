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
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/sync.h>
#include<kernel/virtio/virtio.h>
#include<kernel/soc/iommu.h>
#include<platform.h>
#include<kernel/virtio/virtio-internal.h>
#include<kernel/core/device-handoff.h>

static mutex virtio_lifecycle_lock=mutex_initiator("virtio-lifecycle");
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
		if(!vdev->probe_deferred&&(!vdev->dev||!vdev->dev->remove_pending))
			vdev->driver = NULL;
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

int virtio_reset_device(virtio_device*vdev){
	uint8_t status;
	if(unlikely(!vdev||!vdev->ops))RET(EINVAL);
	if(vdev->ops->reset)vdev->ops->reset(vdev);
	else if(vdev->ops->set_status)vdev->ops->set_status(vdev,0);
	else return ENOTSUP;
	status=vdev->ops->get_status?vdev->ops->get_status(vdev):0;
	if(unlikely(status)){
		vdev->status=status;
		return EIO;
	}
	vdev->status=0;
	return 0;
}

bool virtio_interrupt_begin(virtio_device*vdev){
	if(unlikely(!vdev))return false;
	__atomic_add_fetch(&vdev->interrupt_readers,1,__ATOMIC_SEQ_CST);
	if(unlikely(__atomic_load_n(&vdev->interrupt_closed,__ATOMIC_SEQ_CST)||
		__atomic_load_n(&vdev->removing,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&vdev->handoff_closed,__ATOMIC_SEQ_CST))){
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

void virtio_interrupt_close(virtio_device*vdev){
	if(!vdev)return;
	__atomic_store_n(&vdev->interrupt_closed,true,__ATOMIC_SEQ_CST);
	virtio_synchronize_interrupts(vdev);
}

void virtio_interrupt_open(virtio_device*vdev){
	if(!vdev)return;
	__atomic_store_n(&vdev->interrupt_closed,false,__ATOMIC_RELEASE);
}

bool virtio_interrupt_queues(virtio_device*vdev){
	virtio_queue*vq;
	bool handled=false;
	if(!virtio_interrupt_begin(vdev))return false;
	for(vq=vdev->queues;vq;vq=vq->next)handled|=virtio_queue_interrupt(vq);
	virtio_interrupt_end(vdev);
	return handled;
}

bool virtio_interrupt_config(virtio_device*vdev){
	void(*callback)(virtio_device*vdev);
	bool handled;
	if(!virtio_interrupt_begin(vdev))return false;
	callback=vdev->config_changed;
	handled=callback!=NULL;
	if(callback)callback(vdev);
	virtio_interrupt_end(vdev);
	return handled;
}

int virtio_negotiate_features(virtio_device*vdev,uint64_t wanted){
	uint64_t features;
	uint8_t status;
	if(unlikely(!vdev||!vdev->ops||!vdev->ops->get_features||!vdev->ops->set_features))RET(EINVAL);
	vdev->device_features=vdev->ops->get_features(vdev);
	features=wanted&vdev->device_features;
	if(!vdev->legacy)features|=BIT(VIRTIO_F_VERSION_1)&vdev->device_features;
	if(unlikely(!vdev->legacy&&!(features&BIT(VIRTIO_F_VERSION_1)))){
		log_warn("virtio: device %u lacks VERSION_1 in negotiate (offered=0x%"FMT_H64")",vdev->device_id,vdev->device_features);
		RET(ENOTSUP);
	}
	if(vdev->dev&&iommu_device_is_attached(vdev->dev)){
		if(vdev->legacy||!(vdev->device_features&BIT(VIRTIO_F_ACCESS_PLATFORM))){
			log_warn("virtio: device %u requires ACCESS_PLATFORM",vdev->device_id);
			RET(ENOTSUP);
		}
		features|=BIT(VIRTIO_F_ACCESS_PLATFORM);
	}
	CHKRET(vdev->ops->set_features(vdev,features));
	vdev->features=features;
	if(vdev->ops->get_status)status=vdev->ops->get_status(vdev);
	else status=vdev->status;
	if(!vdev->legacy){
		status|=VIRTIO_STATUS_FEATURES_OK;
		CHKRET(virtio_set_status(vdev,status));
	}
	if(vdev->ops->get_status)status=vdev->ops->get_status(vdev);
	else status=vdev->status;
	if(unlikely(!vdev->legacy&&!(status&VIRTIO_STATUS_FEATURES_OK))){
		log_warn(
			"virtio: device %u rejected features (wanted=0x%"FMT_H64", offered=0x%"FMT_H64", accepted=0x%"FMT_H64", status=0x%x)",
			vdev->device_id,wanted,vdev->device_features,features,status
		);
		RET(ENOTSUP);
	}
	return 0;
}

int virtio_begin_device(virtio_device*vdev){
	int r;
	if(unlikely(!vdev||!vdev->ops||!vdev->ops->get_features))RET(EINVAL);
	vdev->device_features=vdev->ops->get_features(vdev);
	if(unlikely(!vdev->legacy&&!(vdev->device_features&BIT(VIRTIO_F_VERSION_1)))){
		log_warn("virtio: device %u lacks VERSION_1 (features=0x%"FMT_H64")",
			vdev->device_id,vdev->device_features);
		RET(ENOTSUP);
	}
	if((r=virtio_set_status(vdev,VIRTIO_STATUS_ACKNOWLEDGE))!=0)return r;
	return virtio_set_status(vdev,
		VIRTIO_STATUS_ACKNOWLEDGE|VIRTIO_STATUS_DRIVER);
}

static void virtio_unlink_device_locked(virtio_device*vdev){
	virtio_device**it;
	for(it=&virtio_devices;*it&&*it!=vdev;it=&(*it)->next);
	if(*it)*it=vdev->next;
	vdev->next=NULL;
}

static int virtio_register_device_impl(virtio_device*vdev){
	virtio_driver*vdrv;
	int r=0;
	if(unlikely(!vdev||!vdev->ops||!vdev->ops->get_features||!vdev->ops->set_features||!vdev->ops->setup_queue||!vdev->ops->notify_queue))RET(EINVAL);
	mutex_lock_uninterruptible(&virtio_lifecycle_lock);
	__atomic_store_n(&vdev->removing,false,__ATOMIC_RELEASE);
	__atomic_store_n(&vdev->interrupt_closed,false,__ATOMIC_RELEASE);
	vdev->probe_deferred=false;
	vdev->remove_prepared=false;
	if((r=virtio_reset_device(vdev))!=0)goto fail_unlock;
	if((r=virtio_begin_device(vdev))!=0)goto fail_unlock;
	for(virtio_device*it=virtio_devices;it;it=it->next)if(it==vdev){
		r=EEXIST;
		break;
	}
	if(!r){
		vdev->next=virtio_devices;
		virtio_devices=vdev;
	}
	vdrv=virtio_drivers;
	if(r)goto fail_unlock;
	for(;vdrv&&!vdev->driver;vdrv=vdrv->next){
		r=virtio_probe_driver(vdev,vdrv);
		if(r){
			log_warn("virtio: driver %s probe failed for device %u: %s",vdrv->name,vdev->device_id,strerror(r));
			break;
		}
	}
	if (r && (!vdev->dev || !vdev->dev->remove_pending)&&
		!vdev->probe_deferred) {
		vdev->driver=NULL;
		if(vdev->queues){
			if(virtio_reset_device(vdev)==0)
				while(vdev->queues)virtio_queue_delete(vdev->queues);
		}else (void)virtio_reset_device(vdev);
	}
	if(r)virtio_unlink_device_locked(vdev);
	mutex_unlock(&virtio_lifecycle_lock);
	return r;
	fail_unlock:
	mutex_unlock(&virtio_lifecycle_lock);
	return r;
	/* not reached */
}

int virtio_register_device(virtio_device*vdev){
	int error=device_handoff_mutation_begin();
	if(error)return error;
	error=virtio_register_device_impl(vdev);
	device_handoff_mutation_end();
	return error;
}

static int virtio_prepare_remove_locked(virtio_device*vdev){
	int r;
	if(unlikely(!vdev))return EINVAL;
	if(vdev->remove_prepared)return 0;
	if(vdev->driver&&vdev->driver->prepare_remove&&
		(r=vdev->driver->prepare_remove(vdev))!=0)return r;
	vdev->remove_prepared=true;
	return 0;
}

static int virtio_prepare_remove_device_impl(virtio_device*vdev){
	int r;
	if(unlikely(!vdev))return EINVAL;
	mutex_lock_uninterruptible(&virtio_lifecycle_lock);
	r=virtio_prepare_remove_locked(vdev);
	mutex_unlock(&virtio_lifecycle_lock);
	return r;
}

int virtio_prepare_remove_device(virtio_device*vdev){
	int error=device_handoff_mutation_begin();
	if(error)return error;
	error=virtio_prepare_remove_device_impl(vdev);
	device_handoff_mutation_end();
	return error;
}

static int virtio_unregister_device_locked(virtio_device*vdev){
	int r;
	if(!vdev)return EINVAL;
	if((r=virtio_prepare_remove_locked(vdev))!=0)return r;
	__atomic_store_n(&vdev->removing,true,__ATOMIC_RELEASE);
	virtio_synchronize_interrupts(vdev);
	if(vdev->driver&&vdev->driver->remove)vdev->driver->remove(vdev);
	if(vdev->queues){
		if((r=virtio_reset_device(vdev))!=0){
			__atomic_store_n(&vdev->removing,false,__ATOMIC_RELEASE);
			return r;
		}
		while(vdev->queues)virtio_queue_delete(vdev->queues);
	}else (void)virtio_reset_device(vdev);
	vdev->driver=NULL;
	virtio_unlink_device_locked(vdev);
	vdev->probe_deferred=false;
	vdev->remove_prepared=false;
	return 0;
}

static int virtio_unregister_device_impl(virtio_device*vdev){
	int r;
	if(unlikely(!vdev))return EINVAL;
	mutex_lock_uninterruptible(&virtio_lifecycle_lock);
	r=virtio_unregister_device_locked(vdev);
	mutex_unlock(&virtio_lifecycle_lock);
	return r;
}

int virtio_unregister_device(virtio_device*vdev){
	int error=device_handoff_mutation_begin();
	if(error)return error;
	error=virtio_unregister_device_impl(vdev);
	device_handoff_mutation_end();
	return error;
}

static int virtio_register_driver_impl(virtio_driver*vdrv){
	virtio_device*vdev;
	int r=0;
	if(unlikely(!vdrv||!vdrv->name||!vdrv->ids))RET(EINVAL);
	mutex_lock_uninterruptible(&virtio_lifecycle_lock);
	for(virtio_driver*it=virtio_drivers;it;it=it->next)
		if(it==vdrv||strcmp(it->name,vdrv->name)==0){
			r=EEXIST;
			break;
		}
	if(!r){
		vdrv->next=virtio_drivers;
		virtio_drivers=vdrv;
	}
	vdev=virtio_devices;
	if(r){
		mutex_unlock(&virtio_lifecycle_lock);
		RET(r);
	}
	for(;vdev;vdev=vdev->next)if(!vdev->driver){
		int probe=virtio_probe_driver(vdev,vdrv);
		if(probe)log_warn(
			"virtio: driver %s probe failed for device %u: %s",
			vdrv->name,vdev->device_id,strerror(probe)
		);
	}
	mutex_unlock(&virtio_lifecycle_lock);
	return 0;
}

int virtio_register_driver(virtio_driver*vdrv){
	int error=device_handoff_mutation_begin();
	if(error)return error;
	error=virtio_register_driver_impl(vdrv);
	device_handoff_mutation_end();
	return error;
}

static int virtio_try_unregister_driver_impl(virtio_driver*vdrv){
	virtio_driver**it;
	virtio_device*vdev;
	int r;
	if(unlikely(!vdrv))return EINVAL;
	mutex_lock_uninterruptible(&virtio_lifecycle_lock);
	if(vdrv->prepare_remove&&!vdrv->cancel_remove){
		mutex_unlock(&virtio_lifecycle_lock);
		return ENOTSUP;
	}
	vdev=virtio_devices;
	for(;vdev;vdev=vdev->next)if(vdev->driver==vdrv){
		if((r=virtio_prepare_remove_locked(vdev))!=0)goto cancel;
	}
	vdev=virtio_devices;
	for(;vdev;vdev=vdev->next)if(vdev->driver==vdrv){
		__atomic_store_n(&vdev->removing,true,__ATOMIC_RELEASE);
		virtio_synchronize_interrupts(vdev);
		if(vdrv->remove)vdrv->remove(vdev);
		vdev->driver=NULL;
		__atomic_store_n(&vdev->removing,false,__ATOMIC_RELEASE);
		vdev->remove_prepared=false;
	}
	for(it=&virtio_drivers;*it&&*it!=vdrv;it=&(*it)->next);
	if(*it)*it=vdrv->next;
	vdrv->next=NULL;
	mutex_unlock(&virtio_lifecycle_lock);
	return 0;
	cancel:
	for(vdev=virtio_devices;vdev;vdev=vdev->next)
		if(vdev->driver==vdrv&&vdev->remove_prepared){
			if(vdrv->cancel_remove)vdrv->cancel_remove(vdev);
			vdev->remove_prepared=false;
		}
	mutex_unlock(&virtio_lifecycle_lock);
	return r;
}

int virtio_try_unregister_driver(virtio_driver*vdrv){
	int error=device_handoff_mutation_begin();
	if(error)return error;
	error=virtio_try_unregister_driver_impl(vdrv);
	device_handoff_mutation_end();
	return error;
}

void virtio_unregister_driver(virtio_driver*vdrv){
	int r;
	if(!vdrv)return;
	if((r=virtio_try_unregister_driver(vdrv))!=0)
		log_warn("virtio: driver %s could not be unregistered: %s",vdrv->name?:"<unnamed>",strerror(r));
}
