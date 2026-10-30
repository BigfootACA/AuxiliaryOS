/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* QEMU ivshmem-plain shared-memory transport. */

#define TAG "ivshmem"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<kernel/core/irq.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/mm/mmio.h>
#include<kernel/pci/pci.h>
#include<kernel/task/workqueue.h>
#include<platform.h>
#include"ivshmem.h"

#define IVSHMEM_VENDOR_ID              0x1af4U
#define IVSHMEM_DEVICE_ID              0x1110U
#define IVSHMEM_MMIO_BAR               0U
#define IVSHMEM_SHARED_BAR             2U
#define IVSHMEM_MMIO_SIZE              0x10U
#define IVSHMEM_REG_INTRMASK           0x00U
#define IVSHMEM_REG_INTRSTATUS         0x04U
#define IVSHMEM_REG_IVPOSITION         0x08U
#define IVSHMEM_REG_DOORBELL           0x0cU
#define IVSHMEM_MAX_DEVICES            32U
#define IVSHMEM_DOORBELL_VECTOR        0U

typedef struct ivshmem_backing{
	uint8_t*shared;
	size_t size;
}ivshmem_backing;

static spinlock ivshmem_index_lock=spinlock_initiator;
static uint32_t ivshmem_index_map;

static int ivshmem_backing_close(file*fo){
	ivshmem_backing*backing=fo?fo->private:NULL;
	if(!backing)return 0;
	fo->private=NULL;
	free(backing);
	return 0;
}

static int ivshmem_backing_map(file*fo,uintptr_t*address,off_t offset,size_t length,file_flag flag){
	ivshmem_backing*backing=fo?fo->private:NULL;
	if(unlikely(!backing||!address||offset<0))RET(EBADF);
	if(unlikely(flag!=FILE_READ&&flag!=FILE_WRITE))RET(EINVAL);
	if(unlikely((uint64_t)offset>backing->size||length>backing->size-(size_t)offset))RET(EINVAL);
	*address=(uintptr_t)(backing->shared+(size_t)offset);
	return 0;
}

static int ivshmem_backing_get_size(file*fo,size_t*size){
	ivshmem_backing*backing=fo?fo->private:NULL;
	if(unlikely(!backing||!size))RET(EBADF);
	*size=backing->size;
	return 0;
}

static const file_operations ivshmem_backing_fops={
	.close=ivshmem_backing_close,
	.map=ivshmem_backing_map,
	.get_size=ivshmem_backing_get_size,
	.shm_backing=true,
};

static int ivshmem_backing_create(ivshmem_device*device){
	ivshmem_backing*backing;
	file*fo;
	if(unlikely(!device||!device->shared||!device->shared_size))RET(ENODEV);
	if(unlikely(!(backing=zalloc(sizeof(*backing)))))return ENOMEM;
	if(unlikely(!(fo=file_new()))){
		free(backing);
		return ENOMEM;
	}
	backing->shared=device->shared;
	backing->size=device->shared_size;
	fo->ops=&ivshmem_backing_fops;
	fo->private=backing;
	fo->type=FILE_NORMAL;
	fo->mode=S_IRUSR|S_IWUSR;
	fo->flags=FILE_READ|FILE_WRITE;
	strlcpy(fo->name,"anon_inode:[ivshmem]",sizeof(fo->name));
	device->backing=fo;
	return 0;
}

static int ivshmem_info_read(ipcbus_writer*w,const ipcbus_kread*read,void*data){
	ivshmem_device*device=data;
	(void)read;
	uintn_t flags;
	bool ready;
	int r;
	flags=spinlock_lock_irqsave(&device->lock);
	ready=device->published&&!device->removing;
	spinlock_unlock_irqrestore(&device->lock,flags);
	if((r=ipcbus_write_map_begin(w))!=0)return r;
	if((r=ipcbus_write_key(w,"ready"))!=0)return r;
	if((r=ipcbus_write_bool(w,ready))!=0)return r;
	if((r=ipcbus_write_key(w,"index"))!=0)return r;
	if((r=ipcbus_write_int(w,device->index))!=0)return r;
	if((r=ipcbus_write_key(w,"size"))!=0)return r;
	if((r=ipcbus_write_int(w,device->shared_size))!=0)return r;
	if((r=ipcbus_write_key(w,"position"))!=0)return r;
	if((r=ipcbus_write_int(w,device->position))!=0)return r;
	if((r=ipcbus_write_key(w,"doorbell_only"))!=0)return r;
	if((r=ipcbus_write_bool(w,device->doorbell_only))!=0)return r;
	if((r=ipcbus_write_key(w,"irq"))!=0)return r;
	if((r=ipcbus_write_int(w,device->irq))!=0)return r;
	if((r=ipcbus_write_key(w,"irq_available"))!=0)return r;
	if((r=ipcbus_write_bool(w,device->irq_registered))!=0)return r;
	return ipcbus_write_map_end(w);
}

static int ivshmem_doorbell_method(ipcbus_kcall*call,void*data){
	ivshmem_device*device=data;
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_view value=ipcbus_view_get(request,"vector");
	ipcbus_writer w;
	const void*reply;
	size_t length;
	uintn_t flags;
	int64_t vector;
	int r;
	if(!value.at)value=request;
	if(!ipcbus_view_int(value,&vector)||vector<0||(uint64_t)vector>UINT32_MAX)
		return -EINVAL;
	flags=spinlock_lock_irqsave(&device->lock);
	r=!device->removing&&device->mmio?0:ENODEV;
	spinlock_unlock_irqrestore(&device->lock,flags);
	if(r)return -r;
	mmio_write32(device->mmio+IVSHMEM_REG_DOORBELL,(uint32_t)vector);
	ipcbus_writer_init(&w,NULL,0);
	r=ipcbus_write_map_begin(&w);
	if(!r)r=ipcbus_write_key(&w,"vector");
	if(!r)r=ipcbus_write_int(&w,vector);
	if(!r)r=ipcbus_write_map_end(&w);
	if(!r)r=ipcbus_writer_finish(&w,&reply,&length);
	if(!r)r=ipcbus_kcall_reply(call,reply,length);
	ipcbus_writer_fini(&w);
	return -r;
}

static int ivshmem_shared_method(ipcbus_kcall*call,void*data){
	ivshmem_device*device=data;
	ipcbus_writer w;
	const void*reply;
	size_t length;
	bool ready;
	uintn_t flags;
	int r;
	mutex_lock(&device->shm_lock);
	flags=spinlock_lock_irqsave(&device->lock);
	ready=!device->removing&&device->backing&&!device->doorbell_only;
	spinlock_unlock_irqrestore(&device->lock,flags);
	if(!ready){
		mutex_unlock(&device->shm_lock);
		return -ENODEV;
	}
	ipcbus_writer_init(&w,NULL,0);
	r=ipcbus_write_map_begin(&w);
	if(!r)r=ipcbus_write_key(&w,"SharedMemory");
	if(!r)r=ipcbus_write_shm(&w,0,0,device->shared_size,true);
	if(!r)r=ipcbus_write_map_end(&w);
	if(!r)r=ipcbus_writer_finish(&w,&reply,&length);
	if(!r)r=ipcbus_kcall_reply_files(call,reply,length,&device->backing,1);
	ipcbus_writer_fini(&w);
	mutex_unlock(&device->shm_lock);
	return -r;
}

static int ivshmem_create_doorbell(ivshmem_device*device){
	int r=ipcbus_kmethod_create(device->path,"Doorbell",ivshmem_doorbell_method,
		device,&device->doorbell);
	return r?r:ipcbus_kmethod_set_perm(device->doorbell,0,0,0600,NULL,0);
}

static int ivshmem_create_shared(ivshmem_device*device){
	int r=ipcbus_kmethod_create(device->path,"SharedMemory",ivshmem_shared_method,
		device,&device->shared_memory);
	return r?r:ipcbus_kmethod_set_perm(device->shared_memory,0,0,0600,NULL,0);
}

static void ivshmem_irq_work(work_struct*work);

void ivshmem_unpublish(ivshmem_device*device){
	if(!device)return;
	ipcbus_kmethod_destroy(device->shared_memory);
	ipcbus_kmethod_destroy(device->doorbell);
	ipcbus_kchannel_destroy(device->events);
	ipcbus_kproperty_destroy(device->info);
	file_unref(device->backing);
	device->shared_memory=NULL;
	device->doorbell=NULL;
	device->events=NULL;
	device->info=NULL;
	device->backing=NULL;
	device->published=false;
}

int ivshmem_publish(ivshmem_device*device,const char*path){
	int n,r;
	if(unlikely(!device||!path||!path[0]))return EINVAL;
	if(device->published)return EBUSY;
	n=snprintf(device->path,sizeof(device->path),"%s",path);
	if(n<0||(size_t)n>=sizeof(device->path))return ENAMETOOLONG;
	spinlock_init(&device->lock);
	mutex_init(&device->shm_lock,"ivshmem-shm");
	INIT_WORK(&device->irq_work,ivshmem_irq_work);
	if(!device->doorbell_only&&(r=ivshmem_backing_create(device))!=0)return r;
	if((r=ipcbus_kchannel_create(device->path,"Events",&device->events))!=0)goto fail;
	if((r=ipcbus_kchannel_set_perm(device->events,0,0,0444,NULL,0))!=0)goto fail;
	if((r=ipcbus_kproperty_create_lazy(device->path,"Info",IPCBUS_PROP_READONLY,
		0444,NULL,ivshmem_info_read,device,&device->info))!=0)goto fail;
	if((r=ipcbus_kproperty_set_perm(device->info,0,0,0444,NULL,0))!=0)goto fail;
	if((r=ivshmem_create_doorbell(device))!=0)goto fail;
	if((r=ivshmem_create_shared(device))!=0)goto fail;
	device->published=true;
	return 0;
fail:
	ivshmem_unpublish(device);
	return r;
}

static void ivshmem_irq_work(work_struct*work){
	ivshmem_device*device=container_of(work,ivshmem_device,irq_work);
	uintn_t flags;
	uint32_t status;
	ipcbus_writer w;
	const void*value;
	size_t length;
	int r;
	flags=spinlock_lock_irqsave(&device->lock);
	status=device->pending;
	device->pending=0;
	spinlock_unlock_irqrestore(&device->lock,flags);
	if(!status||!device->events||!ipcbus_kchannel_listening(device->events))return;
	ipcbus_writer_init(&w,NULL,0);
	r=ipcbus_write_map_begin(&w);
	if(!r)r=ipcbus_write_key(&w,"Status");
	if(!r)r=ipcbus_write_int(&w,status);
	if(!r)r=ipcbus_write_map_end(&w);
	if(!r)r=ipcbus_writer_finish(&w,&value,&length);
	if(!r)r=ipcbus_kchannel_send(device->events,value,length);
	ipcbus_writer_fini(&w);
	if(r)log_debug("ivshmem event send failed: %s",strerror(r));
}

static bool ivshmem_irq(unsigned irq,void*argument){
	ivshmem_device*device=argument;
	uint32_t status;
	uintn_t flags;
	(void)irq;
	if(unlikely(!device||!device->mmio))return false;
	status=mmio_read32(device->mmio+IVSHMEM_REG_INTRSTATUS);
	if(!status)return false;
	mmio_write32(device->mmio+IVSHMEM_REG_INTRSTATUS,status);
	flags=spinlock_lock_irqsave(&device->lock);
	device->pending|=status;
	spinlock_unlock_irqrestore(&device->lock,flags);
	(void)queue_work(system_highpri_wq,&device->irq_work);
	return true;
}

static int ivshmem_alloc_index(unsigned*index){
	uintn_t flags;
	if(unlikely(!index))RET(EINVAL);
	flags=spinlock_lock_irqsave(&ivshmem_index_lock);
	for(unsigned candidate=0;candidate<IVSHMEM_MAX_DEVICES;candidate++){
		uint32_t mask=(uint32_t)BIT(candidate);
		if(ivshmem_index_map&mask)continue;
		ivshmem_index_map|=mask;
		*index=candidate;
		spinlock_unlock_irqrestore(&ivshmem_index_lock,flags);
		return 0;
	}
	spinlock_unlock_irqrestore(&ivshmem_index_lock,flags);
	return ENOSPC;
}

static void ivshmem_free_index(unsigned index){
	uintn_t flags;
	if(unlikely(index>=IVSHMEM_MAX_DEVICES))return;
	flags=spinlock_lock_irqsave(&ivshmem_index_lock);
	ivshmem_index_map&=~(uint32_t)BIT(index);
	spinlock_unlock_irqrestore(&ivshmem_index_lock,flags);
}

static void ivshmem_disable_irq(ivshmem_device*device){
	if(!device)return;
	if(device->irq_registered){
		irq_disable(device->irq);
		(void)irq_unregister_handler(device->irq,ivshmem_irq,device);
		device->irq_registered=false;
	}
	(void)cancel_work_sync(&device->irq_work);
}

static int ivshmem_probe(pci_dev*pdev,const struct pci_device_id*id){
	ivshmem_device*device;
	unsigned index=0;
	bool has_shared;
	int count,r;
	(void)id;
	if(unlikely(!pdev||!(pdev->resource[IVSHMEM_MMIO_BAR].flags&PCI_RESOURCE_MEM)))RET(ENODEV);
	if(unlikely(pci_resource_len(pdev,IVSHMEM_MMIO_BAR)<IVSHMEM_MMIO_SIZE))RET(ENODEV);
	has_shared=!!(pdev->resource[IVSHMEM_SHARED_BAR].flags&PCI_RESOURCE_MEM)&&
		pci_resource_len(pdev,IVSHMEM_SHARED_BAR)!=0;
	if((r=ivshmem_alloc_index(&index))!=0)return r;
	if((r=pci_enable_device(pdev))!=0)goto fail_index;
	if(!(device=zalloc(sizeof(*device)))){
		r=ENOMEM;
		goto fail_disable;
	}
	device->pdev=pdev,device->index=index;
	device->mmio=pci_iomap(pdev,IVSHMEM_MMIO_BAR);
	device->shared=has_shared?pci_iomap(pdev,IVSHMEM_SHARED_BAR):NULL;
	device->shared_size=has_shared?pci_resource_len(pdev,IVSHMEM_SHARED_BAR):0;
	device->doorbell_only=!has_shared;
	if(!device->mmio||(!device->doorbell_only&&!device->shared)){
		r=EFAULT;
		goto fail;
	}
	device->position=mmio_read32(device->mmio+IVSHMEM_REG_IVPOSITION);
	r=snprintf(device->path,sizeof(device->path),"/kernel/pci/ivshmem/%u",index);
	if(r<0||(size_t)r>=sizeof(device->path)){
		r=EOVERFLOW;
		goto fail;
	}
	if((r=ivshmem_publish(device,device->path))!=0)goto fail;
	count=pci_alloc_irq_vectors(pdev,1,1,PCI_IRQ_MSIX|PCI_IRQ_MSI|PCI_IRQ_LEGACY);
	if(count==1){
		r=pci_irq_vector(pdev,0);
		if(r<0){
			r=-r;
			pci_free_irq_vectors(pdev);
			goto fail_publish;
		}
		device->irq=(unsigned)r;
		if((r=irq_register(device->irq,ivshmem_irq,device,"ivshmem"))!=0){
			pci_free_irq_vectors(pdev);
			goto fail_publish;
		}
		device->vectors_allocated=true,device->irq_registered=true;
		irq_enable(device->irq);
	}else if(count<0)log_debug("%s: IRQ unavailable, events remain unavailable",pdev->name);
	pci_set_drvdata(pdev,device);
	log_info(
		"%s: ivshmem %s at %s size 0x%zx position %u%s",
		pdev->name,device->doorbell_only?"doorbell":"shared memory",device->path,
		device->shared_size,device->position,
		device->irq_registered?" with IRQ":""
	);
	return 0;
fail_publish:
	ivshmem_disable_irq(device);
	ivshmem_unpublish(device);
fail:
	free(device);
fail_disable:
	pci_disable_device(pdev);
fail_index:
	ivshmem_free_index(index);
	return r;
}

static int ivshmem_quiesce(pci_dev*pdev){
	ivshmem_device*device=pci_get_drvdata(pdev);
	uintn_t flags;
	int r;
	if(!device)return 0;
	mutex_lock(&device->shm_lock);
	flags=spinlock_lock_irqsave(&device->lock);
	device->removing=true;
	spinlock_unlock_irqrestore(&device->lock,flags);
	mutex_unlock(&device->shm_lock);
	/* Wait for a reply in flight before deciding whether memory is still used. */
	ipcbus_kmethod_destroy(device->shared_memory);
	device->shared_memory=NULL;
	if(device->backing&&file_ref_count(device->backing)>1){
		flags=spinlock_lock_irqsave(&device->lock);
		device->removing=false;
		spinlock_unlock_irqrestore(&device->lock,flags);
		if((r=ivshmem_create_shared(device))!=0){
			log_error("%s: cannot restore SharedMemory: %s",pdev->name,strerror(r));
			return r;
		}
		return EBUSY;
	}
	ivshmem_disable_irq(device);
	ivshmem_unpublish(device);
	flags=spinlock_lock_irqsave(&device->lock);
	device->removing=false;
	spinlock_unlock_irqrestore(&device->lock,flags);
	return 0;
}

static void ivshmem_remove(pci_dev*pdev){
	ivshmem_device*device=pci_get_drvdata(pdev);
	unsigned index;
	int r;
	if(!device)return;
	if((r=ivshmem_quiesce(pdev))!=0){
		log_warn("%s: removal failed, retaining device: %s",pdev->name,strerror(r));
		return;
	}
	if(device->vectors_allocated)pci_free_irq_vectors(pdev);
	pci_set_drvdata(pdev,NULL);
	index=device->index;
	free(device);
	pci_disable_device(pdev);
	ivshmem_free_index(index);
}

static const struct pci_device_id ivshmem_ids[]={
	{.vendor=IVSHMEM_VENDOR_ID,.device=IVSHMEM_DEVICE_ID,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{},
};

static pci_driver ivshmem_driver={
	.name="ivshmem",
	.id_table=ivshmem_ids,
	.probe=ivshmem_probe,
	.quiesce=ivshmem_quiesce,
	.remove=ivshmem_remove,
};

REGISTER_PCI_DRIVER(ivshmem_driver);
