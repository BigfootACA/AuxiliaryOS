/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Modern VirtIO PCI transport
 */

#define TAG "virtio-pci"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/irq.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#include<kernel/pci/pci.h>
#include<kernel/virtio/virtio.h>
#include<kernel/virtio/virtio-internal.h>
#include<platform.h>

#define PCI_CAP_ID_VNDR             0x09
#define VIRTIO_PCI_TRANSITIONAL_MIN 0x1000
#define VIRTIO_PCI_TRANSITIONAL_MAX 0x103f
#define VIRTIO_PCI_DEVICE_MIN       0x1040
#define VIRTIO_PCI_DEVICE_MAX       0x107f
#define VIRTIO_PCI_CAP_COMMON_CFG   1
#define VIRTIO_PCI_CAP_NOTIFY_CFG   2
#define VIRTIO_PCI_CAP_ISR_CFG      3
#define VIRTIO_PCI_CAP_DEVICE_CFG   4
#define VIRTIO_PCI_ISR_QUEUE        0x01
#define VIRTIO_PCI_ISR_CONFIG       0x02

#define COMMON_DFSELECT             0x00
#define COMMON_DF                   0x04
#define COMMON_GFSELECT             0x08
#define COMMON_GF                   0x0c
#define COMMON_MSIX_CONFIG          0x10
#define COMMON_STATUS               0x14
#define COMMON_GENERATION           0x15
#define COMMON_QSELECT              0x16
#define COMMON_QSIZE                0x18
#define COMMON_QMSIX                0x1a
#define COMMON_QENABLE              0x1c
#define COMMON_QNOFF                0x1e
#define COMMON_QDESC                0x20
#define COMMON_QDRIVER              0x28
#define COMMON_QDEVICE              0x30
#define COMMON_SIZE                 0x38

/* Queues with a cached notify address: notify runs for every frame. */
#define VP_NOTIFY_CACHE             64
#define VP_RESET_TIMEOUT_MS         1000U

struct virtio_pci_region{
	uint8_t*base;
	uint32_t length;
};

struct virtio_pci{
	pci_dev*pdev;
	virtio_device vdev;
	/* COMMON_QSELECT selects the queue for every following common
	 * configuration read, so the select and the read must not interleave. */
	spinlock common_lock;
	/* Each queue's notify address, read once when it is set up, so a
	 * notification writes its own address without the common lock. */
	uint8_t*notify_addr[VP_NOTIFY_CACHE];
	struct virtio_pci_region common;
	struct virtio_pci_region notify;
	struct virtio_pci_region isr;
	struct virtio_pci_region device;
	uint32_t notify_multiplier;
	int irq;
	bool msix;
	bool config_vector_set;
	bool registered;
};

static int vp_device_type(const pci_dev*pdev,uint32_t*type){
	if(unlikely(!pdev||!type))RET(EINVAL);
	if(pdev->device>=VIRTIO_PCI_TRANSITIONAL_MIN&&pdev->device<=VIRTIO_PCI_TRANSITIONAL_MAX)
		*type=pdev->subsystem_device;
	else if(pdev->device>=VIRTIO_PCI_DEVICE_MIN&&pdev->device<=VIRTIO_PCI_DEVICE_MAX)
		*type=pdev->device-VIRTIO_PCI_DEVICE_MIN;
	else RET(ENODEV);
	if(*type==VIRTIO_ID_NONE)RET(ENODEV);
	return 0;
}

static int region_from_cap(
	pci_dev*pdev,unsigned cap,uint8_t length,struct virtio_pci_region*region
){
	uint8_t bar;
	uint32_t offset,size;
	uint64_t bar_size;
	void*base;
	if(length<16)RET(EINVAL);
	CHKRET(pci_read_config_byte(pdev,cap+4,&bar));
	CHKRET(pci_read_config_dword(pdev,cap+8,&offset));
	CHKRET(pci_read_config_dword(pdev,cap+12,&size));
	if(bar>=PCI_NUM_BARS||!size)RET(EINVAL);
	bar_size=pci_resource_len(pdev,bar);
	base=pci_iomap(pdev,bar);
	if(!base||offset>bar_size||size>bar_size-offset)RET(EFAULT);
	log_debug("%s: BAR%u %s start 0x%"FMT_H64" len 0x%"FMT_H64
		" virt %p offset 0x%x size 0x%x",pdev->name,bar,
		pci_resource_start(pdev,bar)?"MMIO":"unassigned",
		pci_resource_start(pdev,bar),bar_size,base,offset,size);
	region->base=(uint8_t*)base+offset,region->length=size;
	return 0;
}

static int parse_capabilities(struct virtio_pci*vp){
	unsigned cap=0;
	while((cap=pci_find_next_capability(vp->pdev,PCI_CAP_ID_VNDR,cap))!=0){
		struct virtio_pci_region region={0};
		uint8_t length,type;
		if(pci_read_config_byte(vp->pdev,cap+2,&length)!=0||pci_read_config_byte(vp->pdev,cap+3,&type)!=0)RET(EIO);
		if(type<VIRTIO_PCI_CAP_COMMON_CFG||type>VIRTIO_PCI_CAP_DEVICE_CFG)continue;
		if(length<16||cap>256-length)RET(EINVAL);
		CHKRET(region_from_cap(vp->pdev,cap,length,&region));
		log_debug("%s: virtio capability type %u at 0x%x",vp->pdev->name,
			type,cap);
		switch(type){
			case VIRTIO_PCI_CAP_COMMON_CFG:
				if(!vp->common.base)vp->common=region;
				break;
			case VIRTIO_PCI_CAP_NOTIFY_CFG:
				if(length<20)RET(EINVAL);
				if(!vp->notify.base){
					CHKRET(pci_read_config_dword(
						vp->pdev,cap+16,&vp->notify_multiplier
					));
					vp->notify=region;
				}
				break;
			case VIRTIO_PCI_CAP_ISR_CFG:
				if(!vp->isr.base)vp->isr=region;
				break;
			case VIRTIO_PCI_CAP_DEVICE_CFG:
				if(!vp->device.base)vp->device=region;
				break;
		}
	}
	if(!vp->common.base||vp->common.length<COMMON_SIZE||!vp->notify.base||vp->notify.length<2||!vp->isr.base||vp->isr.length<1){
		log_debug("%s: missing regions common=%p notify=%p isr=%p",vp->pdev->name,vp->common.base,vp->notify.base,vp->isr.base);
		RET(ENODEV);
	}
	log_debug("%s: common %p notify %p isr %p device %p",vp->pdev->name,
		vp->common.base,vp->notify.base,vp->isr.base,vp->device.base);
	return 0;
}

static uint8_t vp_get_status(virtio_device*vdev){
	struct virtio_pci*vp=vdev->priv;
	return mmio_read8(vp->common.base+COMMON_STATUS);
}

static void vp_set_config_vector(struct virtio_pci*vp){
	if(!vp->msix||vp->config_vector_set)return;
	mmio_write16(vp->common.base+COMMON_MSIX_CONFIG,0);
	if(mmio_read16(vp->common.base+COMMON_MSIX_CONFIG)!=0xffff)
		vp->config_vector_set=true;
}

static void vp_set_status(virtio_device*vdev,uint8_t status){
	struct virtio_pci*vp=vdev->priv;
	mmio_write8(vp->common.base+COMMON_STATUS,status);
	if((status&(VIRTIO_STATUS_ACKNOWLEDGE|VIRTIO_STATUS_DRIVER))==
		(VIRTIO_STATUS_ACKNOWLEDGE|VIRTIO_STATUS_DRIVER))
		vp_set_config_vector(vp);
}

static uint64_t vp_get_features(virtio_device*vdev){
	struct virtio_pci*vp=vdev->priv;
	uint64_t features;
	mmio_write32(vp->common.base+COMMON_DFSELECT,0);
	features=mmio_read32(vp->common.base+COMMON_DF);
	mmio_write32(vp->common.base+COMMON_DFSELECT,1);
	features|=(uint64_t)mmio_read32(vp->common.base+COMMON_DF)<<32;
	return features;
}

static int vp_set_features(virtio_device*vdev,uint64_t features){
	struct virtio_pci*vp=vdev->priv;
	mmio_write32(vp->common.base+COMMON_GFSELECT,0);
	mmio_write32(vp->common.base+COMMON_GF,(uint32_t)features);
	mmio_write32(vp->common.base+COMMON_GFSELECT,1);
	mmio_write32(vp->common.base+COMMON_GF,(uint32_t)(features>>32));
	return 0;
}

static uint16_t vp_get_queue_size(virtio_device*vdev,uint16_t index){
	struct virtio_pci*vp=vdev->priv;
	uintn_t flags;
	uint16_t size;
	flags=spinlock_lock_irqsave(&vp->common_lock);
	mmio_write16(vp->common.base+COMMON_QSELECT,index);
	size=mmio_read16(vp->common.base+COMMON_QSIZE);
	spinlock_unlock_irqrestore(&vp->common_lock,flags);
	return size;
}

/*
 * Where a queue is notified, from the offset the device reports for it.
 * A region that does not cover the offset has no address.
 */
static uint8_t*vp_notify_address(struct virtio_pci*vp,uint16_t offset){
	uint64_t address=(uint64_t)offset*vp->notify_multiplier;
	if(address>vp->notify.length||2>vp->notify.length-address)return NULL;
	return vp->notify.base+address;
}

static void vp_cache_notify(struct virtio_pci*vp,uint16_t index,uint16_t offset){
	if(index<VP_NOTIFY_CACHE)vp->notify_addr[index]=vp_notify_address(vp,offset);
}

static int vp_setup_queue(
	virtio_device*vdev,uint16_t index,uint16_t size,
	dma_addr_t desc,dma_addr_t avail,dma_addr_t used
){
	struct virtio_pci*vp=vdev->priv;
	uint16_t maximum,notify_offset;
	uintn_t flags;
	flags=spinlock_lock_irqsave(&vp->common_lock);
	mmio_write16(vp->common.base+COMMON_QSELECT,index);
	maximum=mmio_read16(vp->common.base+COMMON_QSIZE);
	if(!maximum||!size||size>maximum){
		spinlock_unlock_irqrestore(&vp->common_lock,flags);
		RET(EINVAL);
	}
	if(mmio_read16(vp->common.base+COMMON_QENABLE)){
		spinlock_unlock_irqrestore(&vp->common_lock,flags);
		RET(EBUSY);
	}
	if(vp->msix){
		/* All queue interrupts share the single vector allocated above. */
		mmio_write16(vp->common.base+COMMON_QMSIX,0);
		if(mmio_read16(vp->common.base+COMMON_QMSIX)==0xffff){
			spinlock_unlock_irqrestore(&vp->common_lock,flags);
			RET(EIO);
		}
	}
	notify_offset=mmio_read16(vp->common.base+COMMON_QNOFF);
	mmio_write16(vp->common.base+COMMON_QSIZE,size);
	mmio_write32(vp->common.base+COMMON_QDESC,(uint32_t)desc);
	mmio_write32(vp->common.base+COMMON_QDESC+4,(uint32_t)(desc>>32));
	mmio_write32(vp->common.base+COMMON_QDRIVER,(uint32_t)avail);
	mmio_write32(vp->common.base+COMMON_QDRIVER+4,(uint32_t)(avail>>32));
	mmio_write32(vp->common.base+COMMON_QDEVICE,(uint32_t)used);
	mmio_write32(vp->common.base+COMMON_QDEVICE+4,(uint32_t)(used>>32));
	mmio_write16(vp->common.base+COMMON_QENABLE,1);
	vp_cache_notify(vp,index,notify_offset);
	spinlock_unlock_irqrestore(&vp->common_lock,flags);
	return 0;
}

static void vp_del_queue(virtio_device*vdev,uint16_t index){
	struct virtio_pci*vp=vdev->priv;
	uintn_t flags;
	flags=spinlock_lock_irqsave(&vp->common_lock);
	mmio_write16(vp->common.base+COMMON_QSELECT,index);
	mmio_write16(vp->common.base+COMMON_QENABLE,0);
	if(index<VP_NOTIFY_CACHE)vp->notify_addr[index]=NULL;
	spinlock_unlock_irqrestore(&vp->common_lock,flags);
}

static void vp_notify_queue(virtio_device*vdev,uint16_t index){
	struct virtio_pci*vp=vdev->priv;
	uint8_t*address=index<VP_NOTIFY_CACHE?vp->notify_addr[index]:NULL;
	if(likely(address)){
		mmio_write16(address,index);
		return;
	}
	/* A queue set up outside the cache, or one the notify region does
	 * not cover: read the offset now rather than lose the notification. */
	uint16_t offset;
	uintn_t flags;
	flags=spinlock_lock_irqsave(&vp->common_lock);
	mmio_write16(vp->common.base+COMMON_QSELECT,index);
	offset=mmio_read16(vp->common.base+COMMON_QNOFF);
	spinlock_unlock_irqrestore(&vp->common_lock,flags);
	if((address=vp_notify_address(vp,offset)))mmio_write16(address,index);
}

typedef struct vp_notify_work{
	virtio_device*vdev;
	uint16_t index;
}vp_notify_work;

static int vp_notify_worker(void*context){
	vp_notify_work*work=context;
	for(unsigned i=0;i<2000;i++)vp_notify_queue(work->vdev,work->index);
	return 0;
}

#ifdef CONFIG_FULL_SELFTEST
typedef void(*vp_reset_test_fn)(struct virtio_pci*vp,bool before,void*private);
static vp_reset_test_fn vp_reset_test_hook;
static void*vp_reset_test_private;
struct vp_reset_probe{
	unsigned reads;
	bool clear;
};

static void vp_reset_probe(struct virtio_pci*vp,bool before,void*private){
	struct vp_reset_probe*probe=private;
	if(before){
		mmio_write8(vp->common.base+COMMON_STATUS,1);
		return;
	}
	if (++probe->reads >= 3 && probe->clear)
		mmio_write8(vp->common.base + COMMON_STATUS, 0);
}
#endif

static void vp_reset(virtio_device*vdev);

/*
 * The notify cache, checked without a device: queues set up over a RAM
 * notify region are notified from several tasks at once, and the common
 * region is absent until the fallback check, so a notification that still
 * read COMMON_QNOFF would fault rather than pass.
 */
int virtio_pci_notify_selftest(void){
	enum{WORKERS=4,QUEUES=8,BYTES=QUEUES*4};
	static const uint16_t offsets[QUEUES]={0,1,2,3,4,5,6,7};
	struct virtio_pci vp;
	virtio_device vdev;
	vp_notify_work work[WORKERS];
	task*threads[WORKERS]={0};
	uint8_t region[BYTES];
	uint16_t common[COMMON_SIZE/2];
	bool live[WORKERS]={0};
	unsigned started=0;
	int failed=0;
	#define vp_check(c,...) do{ \
		if(!(c)){ \
			failed++; \
			log_error("FAIL: %s",#c); \
			log_error(__VA_ARGS__); \
		} \
	}while(0)
	memzero(&vp,sizeof(vp));
	memzero(&vdev,sizeof(vdev));
	memzero(region,sizeof(region));
	memzero(common,sizeof(common));
	spinlock_init(&vp.common_lock);
	vp.notify.base=region,vp.notify.length=sizeof(region),vp.notify_multiplier=4;
	vdev.priv=&vp;
	for(uint16_t i=0;i<QUEUES;i++)vp_cache_notify(&vp,i,offsets[i]);
	for(uint16_t i=0;i<QUEUES;i++)vp_check(
		vp.notify_addr[i]==region+i*4,
		"queue %u address %p",i,vp.notify_addr[i]
	);
	/* An offset the region does not cover has no address. */
	vp_cache_notify(&vp,(uint16_t)(QUEUES-1),UINT16_MAX);
	vp_check(!vp.notify_addr[QUEUES-1],"an uncovered offset has no address");
	vp_cache_notify(&vp,(uint16_t)(QUEUES-1),offsets[QUEUES-1]);
	for(unsigned i=0;i<WORKERS;i++){
		work[i]=(vp_notify_work){.vdev=&vdev,.index=(uint16_t)i};
		threads[i]=task_create_kernel_ex(
			"vp-notify",vp_notify_worker,&work[i],
			TASK_PRIORITY_DEFAULT,false
		);
		if(threads[i]&&!task_start(threads[i]))live[i]=true,started++;
	}
	vp_check(started==WORKERS,"started %u of %d notify workers",started,WORKERS);
	for(unsigned i=0;i<WORKERS;i++){
		int code=-1;
		if(!threads[i])continue;
		if(!live[i]){
			task_free(threads[i]);
			continue;
		}
		if(task_join(threads[i],&code)||code){
			failed++;
			log_error("FAIL: notify worker %u ended %d",i,code);
		}
	}
	for(uint16_t i=0;i<WORKERS;i++)vp_check(
		*(uint16_t*)(region+i*4)==i,
		"queue %u was notified as %u",i,*(uint16_t*)(region+i*4)
	);
	/* Outside the cache a notification reads its offset and still lands. */
	common[COMMON_QNOFF/2]=3;
	vp.common.base=(uint8_t*)common,vp.common.length=sizeof(common);
	vp_notify_queue(&vdev,VP_NOTIFY_CACHE+1U);
	vp_check(
		*(uint16_t*)(region+12)==VP_NOTIFY_CACHE+1U,
		"an uncached queue notified as %u",*(uint16_t*)(region+12)
	);
	#ifdef CONFIG_FULL_SELFTEST
	{
		struct vp_reset_probe probe={.clear=true};
		vp.common.base=(uint8_t*)common,vp.common.length=sizeof(common);
		vdev.priv=&vp;
		vp_reset_test_hook=vp_reset_probe,vp_reset_test_private=&probe;
		vp_reset(&vdev);
		vp_reset_test_hook=NULL,vp_reset_test_private=NULL;
		vp_check(probe.reads>=3&&mmio_read8(vp.common.base+COMMON_STATUS)==0,
			"VirtIO PCI reset polls until device status is zero");
		probe=(struct vp_reset_probe){.clear=false};
		vp_reset_test_hook=vp_reset_probe,vp_reset_test_private=&probe;
		vp_reset(&vdev);
		vp_reset_test_hook=NULL,vp_reset_test_private=NULL;
		vp_check(probe.reads&&mmio_read8(vp.common.base+COMMON_STATUS)==VIRTIO_STATUS_FAILED,
			"VirtIO PCI reset fails after a bounded status wait");
	}
	#endif
	#undef vp_check
	return failed?EIO:0;
}

static void vp_reset(virtio_device*vdev){
	struct virtio_pci*vp=vdev->priv;
	uintn_t flags;
	uint8_t status;
	uint64_t started=timer_is_initialized()?timer_read_milliseconds():0;
	unsigned attempts=0;
	vp_set_status(vdev,0);
	#ifdef CONFIG_FULL_SELFTEST
	if(vp_reset_test_hook)vp_reset_test_hook(vp,true,vp_reset_test_private);
	#endif
	do{
		status=vp_get_status(vdev);
	#ifdef CONFIG_FULL_SELFTEST
		if(vp_reset_test_hook)vp_reset_test_hook(vp,false,vp_reset_test_private);
	#endif
		if(!status)break;
		if((started&&timer_read_milliseconds()-started>=VP_RESET_TIMEOUT_MS)||
			(!started&&++attempts>=VP_RESET_TIMEOUT_MS)){
			vp_set_status(vdev,VIRTIO_STATUS_FAILED);
			log_error("VirtIO PCI reset did not complete within %u ms",VP_RESET_TIMEOUT_MS);
			break;
		}
		if(sched_is_enabled())task_msleep(1);
		else cpu_relax();
	}while(status);
	/* The reset disabled every queue: their addresses are stale. */
	flags=spinlock_lock_irqsave(&vp->common_lock);
	memzero(vp->notify_addr,sizeof(vp->notify_addr));
	spinlock_unlock_irqrestore(&vp->common_lock,flags);
}

static int vp_read_config(
	virtio_device*vdev,size_t offset,void*buffer,size_t length
){
	struct virtio_pci*vp=vdev->priv;
	uint8_t before,after,*out=buffer;
	uint64_t value=0;
	size_t i;
	if(unlikely(!buffer&&length))RET(EINVAL);
	if(!vp->device.base)RET(ENODEV);
	if(offset>vp->device.length||length>vp->device.length-offset)RET(EINVAL);
	do{
		before=mmio_read8(vp->common.base+COMMON_GENERATION);
		for(i=0;i<length;i++)out[i]=mmio_read8(vp->device.base+offset+i);
		after=mmio_read8(vp->common.base+COMMON_GENERATION);
	}while(before!=after);
	for(i=0;i<length&&i<sizeof(value);i++)
		value|=(uint64_t)out[i]<<(i*8);
	log_debug("%s: config read offset 0x%zx length %zu generation %u value 0x%"FMT_H64,
		vp->pdev->name,offset,length,after,value);
	return 0;
}

static int vp_write_config(
	virtio_device*vdev,size_t offset,const void*buffer,size_t length
){
	struct virtio_pci*vp=vdev->priv;
	const uint8_t*input=buffer;
	if(unlikely(!buffer&&length))RET(EINVAL);
	if(!vp->device.base)RET(ENODEV);
	if(offset>vp->device.length||length>vp->device.length-offset)RET(EINVAL);
	for(size_t i=0;i<length;i++)mmio_write8(vp->device.base+offset+i,input[i]);
	mem_barrier();
	return 0;
}

static const virtio_transport_ops vp_ops={
	.get_status=vp_get_status,
	.set_status=vp_set_status,
	.get_features=vp_get_features,
	.set_features=vp_set_features,
	.get_queue_size=vp_get_queue_size,
	.setup_queue=vp_setup_queue,
	.del_queue=vp_del_queue,
	.notify_queue=vp_notify_queue,
	.reset=vp_reset,
	.read_config=vp_read_config,
	.write_config=vp_write_config,
};

static bool vp_interrupt(unsigned irq,void*arg){
	struct virtio_pci*vp=arg;
	uint8_t status;
	bool handled=false;
	(void)irq;
	if(vp->msix){
		/* The single allocated vector carries every queue and configuration
		 * notification. MSI-X identifies the device without using the ISR
		 * status byte, so a late notification is still owned by this handler. */
		(void)virtio_interrupt_queues(&vp->vdev);
		(void)virtio_interrupt_config(&vp->vdev);
		return true;
	}
	status=mmio_read8(vp->isr.base);
	if(status&VIRTIO_PCI_ISR_QUEUE)
		handled|=virtio_interrupt_queues(&vp->vdev);
	if(status&VIRTIO_PCI_ISR_CONFIG)
		handled|=virtio_interrupt_config(&vp->vdev);
	return handled||status!=0;
}

static int vp_probe(pci_dev*pdev,const struct pci_device_id*id){
	struct virtio_pci*vp;
	uint32_t type;
	int count,r;
	(void)id;
	if(unlikely(!irq_is_ready()))RET(EPROBE_DEFER);
	CHKRET(vp_device_type(pdev,&type));
	if(unlikely(!(vp=zalloc(sizeof(*vp)))))RET(ENOMEM);
	vp->pdev=pdev,vp->irq=-1;
	spinlock_init(&vp->common_lock);
	if((r=pci_enable_device(pdev))!=0)goto fail;
	pci_set_master(pdev);
	{
		uint16_t command=0;
		uint32_t bar=0;
		(void)pci_read_config_word(pdev,PCI_COMMAND,&command);
		(void)pci_read_config_dword(pdev,PCI_BASE_ADDRESS_0+16,&bar);
		log_debug("%s: command 0x%x BAR4 0x%x",pdev->name,command,bar);
	}
	if((r=parse_capabilities(vp))!=0){
		if(r!=ENODEV)
			log_warn("virtio-pci: %s capability parse failed: %s",pdev->name,strerror(r));
		goto disable;
	}
	count=pci_alloc_irq_vectors(
		pdev,1,1,PCI_IRQ_MSIX|PCI_IRQ_MSI|PCI_IRQ_LEGACY
	);
	if(count!=1){
		r=count?:ENOSPC;
		log_debug("%s: interrupt vector allocation failed: %s",pdev->name,strerror(r));
		goto disable;
	}
	vp->msix=pdev->irq_mode==PCI_IRQ_MSIX;
	log_debug("%s: irq %d mode %s",pdev->name,pci_irq_vector(pdev,0),
		vp->msix?"MSI-X":pdev->irq_mode==PCI_IRQ_MSI?"MSI":"INTx");
	vp->irq=pci_irq_vector(pdev,0);
	if(vp->irq<0){
		r=-vp->irq;
		goto vectors;
	}
	if((r=irq_register(vp->irq,vp_interrupt,vp,"virtio-pci"))!=0)goto vectors;
	irq_enable(vp->irq);
	vp->vdev.ops=&vp_ops;
	vp->vdev.dev=pci_dma_device(pdev);
	vp->vdev.device_id=type;
	vp->vdev.vendor_id=pdev->subsystem_vendor?:pdev->vendor;
	vp->vdev.priv=vp;
	pci_set_drvdata(pdev,vp);
	if((r=virtio_register_device(&vp->vdev))!=0)goto irq;
	if(vp->msix&&!vp->config_vector_set){
		log_warn("%s: device rejects the MSI-X configuration vector",pdev->name);
		r=EIO;
		goto unregister;
	}
	vp->registered=true;
	return 0;
unregister:
	if((r=virtio_unregister_device(&vp->vdev))!=0){
		log_error("virtio-pci: refusing cleanup of %s: %s",pdev->name,strerror(r));
		return r;
	}
irq:
	pci_set_drvdata(pdev,NULL);
	irq_unregister_handler(vp->irq,vp_interrupt,vp);
	virtio_synchronize_interrupts(&vp->vdev);
vectors:
	pci_free_irq_vectors(pdev);
disable:
	pci_clear_master(pdev);
	pci_disable_device(pdev);
fail:
	free(vp);
	return r;
}

static int vp_quiesce(pci_dev*pdev){
	struct virtio_pci*vp=pci_get_drvdata(pdev);
	int r;
	if(!vp||!vp->registered)return 0;
	if((r=virtio_unregister_device(&vp->vdev))!=0)return r;
	vp->registered=false;
	return 0;
}

static void vp_remove(pci_dev*pdev){
	struct virtio_pci*vp=pci_get_drvdata(pdev);
	int r;
	if(!vp)return;
	if(vp->registered){
		if((r=virtio_unregister_device(&vp->vdev))!=0){
			log_error("virtio-pci: refusing remove of %s: %s",pdev->name,strerror(r));
			return;
		}
		vp->registered=false;
	}
	if(vp->irq>=0){
		irq_unregister_handler(vp->irq,vp_interrupt,vp);
		virtio_synchronize_interrupts(&vp->vdev);
	}
	pci_free_irq_vectors(pdev);
	pci_clear_master(pdev);
	pci_disable_device(pdev);
	pci_set_drvdata(pdev,NULL);
	free(vp);
}

static const struct pci_device_id vp_ids[]={
	{
		.vendor=0x1af4,
		.device=PCI_ANY_ID,
		.subvendor=PCI_ANY_ID,
		.subdevice=PCI_ANY_ID,
	},
	{},
};

static int vp_handoff_prepare(pci_dev*pdev,void**prepared){
	struct virtio_pci*vp=pci_get_drvdata(pdev);
	if(!vp||!vp->registered||!vp->vdev.ops->set_status||!vp->vdev.ops->get_status)return ENOTSUP;
	*prepared=&vp->vdev;
	return 0;
}

static int vp_handoff_drain(pci_dev*pdev,void*prepared){
	(void)pdev;
	return virtio_handoff_drain(prepared,1000);
}

static void vp_handoff_rollback(pci_dev*pdev,void*prepared){
	(void)pdev;
	virtio_handoff_resume(prepared);
}

static void vp_handoff_release(pci_dev*pdev,void*prepared){
	(void)pdev;
	(void)prepared;
}

static int vp_handoff_stop(pci_dev*pdev,void*prepared){
	(void)pdev;
	return virtio_handoff_stop(prepared,1000);
}

static const pci_handoff_ops vp_handoff_ops={
	.prepare=vp_handoff_prepare,
	.drain=vp_handoff_drain,
	.rollback=vp_handoff_rollback,
	.release=vp_handoff_release,
	.stop=vp_handoff_stop,
};

static pci_driver vp_driver={
	.name="virtio-pci",
	.id_table=vp_ids,
	.probe=vp_probe,
	.quiesce=vp_quiesce,
	.remove=vp_remove,
	.handoff=&vp_handoff_ops,
};

REGISTER_PCI_DRIVER(vp_driver);
