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
#include<sys/stat.h>
#include<kernel/core/irq.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/mm/mmio.h>
#include<kernel/pci/pci.h>
#include<platform.h>

#define IVSHMEM_VENDOR_ID              0x1af4U
#define IVSHMEM_DEVICE_ID              0x1110U
#define IVSHMEM_MMIO_BAR               0U
#define IVSHMEM_SHARED_BAR             2U
#define IVSHMEM_MMIO_SIZE              0x10U
#define IVSHMEM_REG_INTRMASK           0x00U
#define IVSHMEM_REG_INTRSTATUS         0x04U
#define IVSHMEM_REG_IVPOSITION         0x08U
#define IVSHMEM_REG_DOORBELL           0x0cU
#define IVSHMEM_CHAR_MAJOR             245U
#define IVSHMEM_MAX_DEVICES            32U
#define IVSHMEM_DOORBELL_VECTOR        0U

typedef struct ivshmem_device{
	pci_dev*pdev;
	uint8_t*mmio;
	uint8_t*shared;
	size_t shared_size;
	unsigned index;
	unsigned irq;
	unsigned users;
	bool vectors_allocated;
	bool irq_registered;
	bool devfs_registered;
	bool doorbell_only;
	bool removing;
	spinlock lock;
	char name[32];
}ivshmem_device;

static spinlock ivshmem_index_lock=spinlock_initiator;
static uint32_t ivshmem_index_map;

static int ivshmem_open(file*fo,void*argument){
	ivshmem_device*device=argument;
	uintn_t flags;
	int r=0;
	if(unlikely(!fo||!device))RET(EINVAL);
	flags=spinlock_lock_irqsave(&device->lock);
	if(unlikely(device->removing||!device->mmio))r=ENODEV;
	else if(unlikely(device->users==UINT_MAX))r=EOVERFLOW;
	else device->users++;
	spinlock_unlock_irqrestore(&device->lock,flags);
	if(r)return r;
	fo->private=device;
	return 0;
}

static int ivshmem_close(file*fo){
	ivshmem_device*device=fo?fo->private:NULL;
	uintn_t flags;
	if(!device)return 0;
	flags=spinlock_lock_irqsave(&device->lock);
	if(unlikely(!device->users))WARN_ON(true);
	else device->users--;
	spinlock_unlock_irqrestore(&device->lock,flags);
	fo->private=NULL;
	return 0;
}

static int ivshmem_read(file*fo,void*buffer,size_t length,size_t*done){
	ivshmem_device*device=fo?fo->private:NULL;
	uintn_t flags;
	size_t offset,copy;
	if(unlikely(!device||!buffer||!done))RET(EINVAL);
	*done=0;
	if(device->doorbell_only)return 0;
	if(unlikely(!device->shared))RET(ENODEV);
	flags=spinlock_lock_irqsave(&device->lock);
	if(unlikely(fo->pos<0)){
		spinlock_unlock_irqrestore(&device->lock,flags);
		RET(EINVAL);
	}
	offset=(size_t)fo->pos;
	if(offset>=device->shared_size){
		spinlock_unlock_irqrestore(&device->lock,flags);
		return 0;
	}
	copy=MIN(length,device->shared_size-offset);
	fo->pos+=(off_t)copy,*done=copy;
	spinlock_unlock_irqrestore(&device->lock,flags);
	memcpy(buffer,device->shared+offset,copy);
	return 0;
}

static int ivshmem_write(file*fo,const void*buffer,size_t length,size_t*done){
	ivshmem_device*device=fo?fo->private:NULL;
	uintn_t flags;
	size_t offset,copy;
	if(unlikely(!device||!buffer||!done))RET(EINVAL);
	*done=0;
	if(device->doorbell_only){
		uint32_t vector;
		if(length<sizeof(vector))RET(EINVAL);
		memcpy(&vector,buffer,sizeof(vector));
		mmio_write32(device->mmio+IVSHMEM_REG_DOORBELL,vector);
		*done=sizeof(vector);
		return 0;
	}
	if(unlikely(!device->shared))RET(ENODEV);
	flags=spinlock_lock_irqsave(&device->lock);
	if(unlikely(fo->pos<0)){
		spinlock_unlock_irqrestore(&device->lock,flags);
		RET(EINVAL);
	}
	offset=(size_t)fo->pos;
	if(offset>=device->shared_size){
		spinlock_unlock_irqrestore(&device->lock,flags);
		return length?ENOSPC:0;
	}
	copy=MIN(length,device->shared_size-offset);
	fo->pos+=(off_t)copy,*done=copy;
	spinlock_unlock_irqrestore(&device->lock,flags);
	memcpy(device->shared+offset,buffer,copy);
	if(device->mmio){
		mem_barrier();
		mmio_write32(device->mmio+IVSHMEM_REG_DOORBELL,IVSHMEM_DOORBELL_VECTOR);
	}
	return 0;
}

static int ivshmem_set_pos(file*fo,off_t position){
	ivshmem_device*device=fo?fo->private:NULL;
	uintn_t flags;
	if(unlikely(!device||position<0||(uint64_t)position>device->shared_size))RET(EINVAL);
	flags=spinlock_lock_irqsave(&device->lock);
	fo->pos=position;
	spinlock_unlock_irqrestore(&device->lock,flags);
	return 0;
}

static int ivshmem_get_pos(file*fo,off_t*position){
	ivshmem_device*device=fo?fo->private:NULL;
	uintn_t flags;
	if(unlikely(!device||!position))RET(EBADF);
	flags=spinlock_lock_irqsave(&device->lock);
	*position=fo->pos;
	spinlock_unlock_irqrestore(&device->lock,flags);
	return 0;
}

static int ivshmem_get_size(file*fo,size_t*size){
	ivshmem_device*device=fo?fo->private:NULL;
	if(unlikely(!device||!size))RET(EBADF);
	*size=device->shared_size;
	return 0;
}

static int ivshmem_map(file*fo,uintptr_t*address,off_t offset,size_t length,file_flag flag){
	ivshmem_device*device=fo?fo->private:NULL;
	if(unlikely(!device||!address||offset<0))RET(EBADF);
	if(device->doorbell_only)RET(ENODEV);
	if(unlikely(flag!=FILE_READ&&flag!=FILE_WRITE))RET(EINVAL);
	if(unlikely((uint64_t)offset>device->shared_size||length>device->shared_size-(size_t)offset))RET(EINVAL);
	*address=(uintptr_t)(device->shared+(size_t)offset);
	return 0;
}

static const file_operations ivshmem_fops={
	.open=ivshmem_open,
	.close=ivshmem_close,
	.read=ivshmem_read,
	.write=ivshmem_write,
	.map=ivshmem_map,
	.set_pos=ivshmem_set_pos,
	.get_pos=ivshmem_get_pos,
	.get_size=ivshmem_get_size,
};

static bool ivshmem_irq(unsigned irq,void*argument){
	ivshmem_device*device=argument;
	uint32_t status;
	(void)irq;
	if(unlikely(!device||!device->mmio))return false;
	status=mmio_read32(device->mmio+IVSHMEM_REG_INTRSTATUS);
	if(!status)return false;
	mmio_write32(device->mmio+IVSHMEM_REG_INTRSTATUS,status);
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

static int ivshmem_probe(pci_dev*pdev,const struct pci_device_id*id){
	ivshmem_device*device;
	uint32_t position=0;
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
	spinlock_init(&device->lock);
	position=mmio_read32(device->mmio+IVSHMEM_REG_IVPOSITION);
	count=pci_alloc_irq_vectors(pdev,1,1,PCI_IRQ_MSIX|PCI_IRQ_MSI|PCI_IRQ_LEGACY);
	if(count==1){
		r=pci_irq_vector(pdev,0);
		if(r<0){
			r=-r;
			pci_free_irq_vectors(pdev);
			goto fail;
		}
		device->irq=(unsigned)r;
		if((r=irq_register(device->irq,ivshmem_irq,device,"ivshmem"))!=0){
			pci_free_irq_vectors(pdev);
			goto fail;
		}
		device->vectors_allocated=true,device->irq_registered=true;
		irq_enable(device->irq);
	}else if(count<0)log_debug("%s: IRQ unavailable, shared memory remains pollable",pdev->name);
	snprintf(device->name,sizeof(device->name),"ivshmem%u",index);
	r=devfs_register(
		device->name,FILE_CHAR,makedev(IVSHMEM_CHAR_MAJOR,index),
		S_IRUSR|S_IWUSR|S_IRGRP|S_IWGRP,&ivshmem_fops,device
	);
	if(r)goto fail_irq;
	device->devfs_registered=true;
	pci_set_drvdata(pdev,device);
	log_info(
		"%s: ivshmem %s %s size 0x%zx position %u%s",
		pdev->name,device->doorbell_only?"doorbell":"shared memory",device->name,
		device->shared_size,position,
		device->irq_registered?" with IRQ":""
	);
	return 0;
fail_irq:
	if(device->irq_registered){
		irq_disable(device->irq);
		(void)irq_unregister_handler(device->irq,ivshmem_irq,device);
	}
	if(device->vectors_allocated)pci_free_irq_vectors(pdev);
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
	flags=spinlock_lock_irqsave(&device->lock);
	if(device->users){
		spinlock_unlock_irqrestore(&device->lock,flags);
		return EBUSY;
	}
	device->removing=true;
	spinlock_unlock_irqrestore(&device->lock,flags);
	if(device->devfs_registered){
		r=devfs_unregister(
			device->name,FILE_CHAR,makedev(IVSHMEM_CHAR_MAJOR,device->index)
		);
		if(r&&r!=ENODEV){
			flags=spinlock_lock_irqsave(&device->lock);
			device->removing=false;
			spinlock_unlock_irqrestore(&device->lock,flags);
			return r;
		}
		device->devfs_registered=false;
	}
	if(device->irq_registered){
		irq_disable(device->irq);
		if((r=irq_unregister_handler(device->irq,ivshmem_irq,device))!=0)return r;
		device->irq_registered=false;
	}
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
