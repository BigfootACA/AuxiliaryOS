/* SPDX-License-Identifier: GPL-2.0-or-later */
/* VirtIO IOMMU provider, based on Linux drivers/iommu/virtio-iommu.c. */

#define TAG "virtio-iommu"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<linux/virtio_iommu.h>
#include<kernel/core/driver.h>
#include<kernel/core/initdata.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/soc/iommu.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/virtio/virtio.h>
#include<platform.h>

#define VIRTIO_ID_IOMMU 23U
#define VIRTIO_IOMMU_REQUEST_VQ 0U
#define VIRTIO_IOMMU_PAGE_SIZE_MASK BIT(PAGE_SIZE_BITS)

typedef struct virtio_iommu_device virtio_iommu_device;
typedef struct virtio_iommu_domain virtio_iommu_domain;

struct virtio_iommu_domain{
	iommu_domain core;
	virtio_iommu_device*device;
	uint32_t id;
	uint32_t*endpoints;
	unsigned endpoint_count;
	virtio_iommu_domain*next;
};

struct virtio_iommu_device{
	virtio_device*vdev;
	virtio_queue*request_queue;
	mutex request_lock;
	spinlock domain_lock;
	virtio_iommu_domain*domains;
	completion request_complete;
	uint64_t page_size_mask;
	uint64_t input_start;
	uint64_t input_end;
	uint32_t first_domain;
	uint32_t last_domain;
	uint32_t next_domain;
	uint32_t page_size;
	bool request_pending;
	bool provider_registered;
	iommu_provider provider;
};

static uint32_t viommu_le32(uint32_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap32(value);
#else
	return value;
#endif
}

static uint64_t viommu_le64(uint64_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap64(value);
#else
	return value;
#endif
}

static int viommu_status(uint8_t status){
	switch(status){
		case VIRTIO_IOMMU_S_OK:return 0;
		case VIRTIO_IOMMU_S_UNSUPP:return ENOSYS;
		case VIRTIO_IOMMU_S_INVAL:return EINVAL;
		case VIRTIO_IOMMU_S_RANGE:return ERANGE;
		case VIRTIO_IOMMU_S_NOENT:return ENOENT;
		case VIRTIO_IOMMU_S_FAULT:return EFAULT;
		case VIRTIO_IOMMU_S_NOMEM:return ENOMEM;
		default:return EIO;
	}
}

static bool viommu_request_irq(virtio_queue*queue){
	virtio_iommu_device*device=queue&&queue->vdev?
		queue->vdev->driver_data:NULL;
	if(unlikely(!device||!device->request_pending))return false;
	if(virtio_queue_is_broken(queue))complete_all(&device->request_complete);
	else complete(&device->request_complete);
	return true;
}

static int viommu_send(virtio_iommu_device*device,void*request,size_t length){
	virtio_iommu_req_tail*tail;
	virtio_sg sg[2];
	void*cookie;
	uint32_t used=0;
	size_t head_length;
	int r;
	if(unlikely(
		!device||!request||length<sizeof(*tail)||
		length>UINT16_MAX
	))RET(EINVAL);
	if((r=mutex_lock(&device->request_lock))!=0)return r;
	tail=(virtio_iommu_req_tail*)((uint8_t*)request+length-sizeof(*tail));
	memzero(tail,sizeof(*tail));
	head_length=length-sizeof(*tail);
	sg[0]=(virtio_sg){
		.addr=request,
		.length=head_length,
		.device_writes=false,
	};
	sg[1]=(virtio_sg){
		.addr=tail,
		.length=sizeof(*tail),
		.device_writes=true,
	};
	completion_reinit(&device->request_complete);
	device->request_pending=true;
	r=virtio_queue_add(device->request_queue,sg,ARRAY_SIZE(sg),request);
	if(r){
		device->request_pending=false;
		mutex_unlock(&device->request_lock);
		return r;
	}
	virtio_queue_kick(device->request_queue);
	if(!sched_is_enabled()){
		while(!(cookie=virtio_queue_get_buf(device->request_queue,&used))){
			if(virtio_queue_is_broken(device->request_queue)){
				mutex_unlock(&device->request_lock);
				return EIO;
			}
			cpu_relax();
		}
	}else{
		while((r=wait_for_completion(&device->request_complete))==EINTR)
			task_yield();
		if(r){
			device->request_pending=false;
			mutex_unlock(&device->request_lock);
			return r;
		}
		cookie=virtio_queue_get_buf(device->request_queue,&used);
	}
	device->request_pending=false;
	if(cookie!=request)r=EIO;
	else r=viommu_status(tail->status);
	mutex_unlock(&device->request_lock);
	return r;
}

static bool viommu_domain_used_locked(
	virtio_iommu_device*device,uint32_t id
){
	virtio_iommu_domain*domain;
	for(domain=device->domains;domain;domain=domain->next)
		if(domain->id==id)return true;
	return false;
}

static iommu_domain*viommu_domain_alloc(
	iommu_provider*provider,device*consumer,const iommu_fwspec*specs,unsigned int count
){
	virtio_iommu_device*device=provider?provider->private:NULL;
	virtio_iommu_domain*domain;
	uint64_t attempts,start,last;
	uint32_t id;
	bool found=false;
	(void)consumer;
	(void)specs;(void)count;
	if(unlikely(!device))return NULL;
	if(!(domain=zalloc(sizeof(*domain))))return NULL;
	start=MAX((uint64_t)device->first_domain,1U);
	last=device->last_domain;
	if(start>last){
		free(domain);
		SETERR(ENOSPC);
		return NULL;
	}
	id=device->next_domain;
	if(id<start||id>last)id=(uint32_t)start;
	attempts=last-start+1U;
	spinlock_lock(&device->domain_lock);
	while(attempts--){
		if(!viommu_domain_used_locked(device,id)){
			found=true;
			break;
		}
		id=id==last?(uint32_t)start:id+1U;
	}
	if(!found){
		spinlock_unlock(&device->domain_lock);
		free(domain);
		SETERR(ENOSPC);
		return NULL;
	}
	domain->device=device;
	domain->id=id;
	domain->core.private=domain;
	domain->core.aperture_start=device->input_start;
	domain->core.aperture_end=device->input_end;
	domain->core.dma_direct=false;
	domain->next=device->domains;
	device->domains=domain;
	device->next_domain=id==last?(uint32_t)start:id+1U;
	spinlock_unlock(&device->domain_lock);
	return &domain->core;
}

static void viommu_domain_free(iommu_domain*core){
	virtio_iommu_domain*domain=core?core->private:NULL;
	virtio_iommu_device*device=domain?domain->device:NULL;
	virtio_iommu_domain**at;
	if(!domain||!device)return;
	spinlock_lock(&device->domain_lock);
	for(at=&device->domains;*at&&*at!=domain;at=&(*at)->next);
	if(*at)*at=domain->next;
	spinlock_unlock(&device->domain_lock);
	free(domain->endpoints);
	free(domain);
}

static int viommu_attach(
	iommu_domain*core,device*consumer,const iommu_fwspec*specs,unsigned count
){
	virtio_iommu_domain*domain=core?core->private:NULL;
	uint32_t*endpoints;
	unsigned attached=0;
	int r;
	(void)consumer;
	if(unlikely(!domain||!domain->device||!specs||!count))RET(EINVAL);
	if((size_t)count>SIZE_MAX/sizeof(*endpoints))RET(EOVERFLOW);
	if(!(endpoints=zalloc((size_t)count*sizeof(*endpoints))))RET(ENOMEM);
	for(;attached<count;attached++){
		if(specs[attached].args_count!=1){
			r=EINVAL;
			break;
		}
		virtio_iommu_req_attach request={
			.head={.type=VIRTIO_IOMMU_T_ATTACH},
			.domain=viommu_le32(domain->id),
			.endpoint=viommu_le32(specs[attached].args[0]),
		};
		r=viommu_send(domain->device,&request,sizeof(request));
		if(r)break;
		endpoints[attached]=specs[attached].args[0];
	}
	if(r){
		while(attached){
			virtio_iommu_req_detach request={
				.head={.type=VIRTIO_IOMMU_T_DETACH},
				.domain=viommu_le32(domain->id),
				.endpoint=viommu_le32(endpoints[--attached]),
			};
			(void)viommu_send(domain->device,&request,sizeof(request));
		}
		free(endpoints);
		return r;
	}
	domain->endpoints=endpoints;
	domain->endpoint_count=count;
	return 0;
}

static int viommu_detach(iommu_domain*core,device*consumer){
	virtio_iommu_domain*domain=core?core->private:NULL;
	unsigned i;
	int first=0,r;
	(void)consumer;
	if(unlikely(!domain||!domain->device))RET(EINVAL);
	for(i=0;i<domain->endpoint_count;i++){
		virtio_iommu_req_detach request={
			.head={.type=VIRTIO_IOMMU_T_DETACH},
			.domain=viommu_le32(domain->id),
			.endpoint=viommu_le32(domain->endpoints[i]),
		};
		r=viommu_send(domain->device,&request,sizeof(request));
		if(r&&!first)first=r;
	}
	if(first)return first;
	free(domain->endpoints);
	domain->endpoints=NULL;
	domain->endpoint_count=0;
	return 0;
}

static int viommu_map(
	iommu_domain*core,uint64_t iova,uint64_t paddr,size_t size,unsigned prot
){
	virtio_iommu_domain*domain=core?core->private:NULL;
	virtio_iommu_req_map request;
	uint64_t last;
	uint32_t flags=0;
	if(unlikely(!domain||!domain->device||!size))RET(EINVAL);
	if(unlikely(iova>UINT64_MAX-(size-1)))RET(EOVERFLOW);
	if(unlikely(paddr>UINT64_MAX-(size-1)))RET(EOVERFLOW);
	last=iova+size-1U;
	if(
		iova<domain->core.aperture_start||last>domain->core.aperture_end||
		(iova%domain->device->page_size)||(paddr%domain->device->page_size)||
		(size%domain->device->page_size)
	)RET(ERANGE);
	if(prot&IOMMU_READ)flags|=VIRTIO_IOMMU_MAP_F_READ;
	if(prot&IOMMU_WRITE)flags|=VIRTIO_IOMMU_MAP_F_WRITE;
	if(!flags)RET(EINVAL);
	request=(virtio_iommu_req_map){
		.head={.type=VIRTIO_IOMMU_T_MAP},
		.domain=viommu_le32(domain->id),
		.virt_start=viommu_le64(iova),
		.virt_end=viommu_le64(last),
		.phys_start=viommu_le64(paddr),
		.flags=viommu_le32(flags),
	};
	return viommu_send(domain->device,&request,sizeof(request));
}

static size_t viommu_unmap(iommu_domain*core,uint64_t iova,size_t size){
	virtio_iommu_domain*domain=core?core->private:NULL;
	virtio_iommu_req_unmap request;
	uint64_t last;
	if(unlikely(!domain||!domain->device||!size))return 0;
	if(iova>UINT64_MAX-(size-1U))return 0;
	last=iova+size-1U;
	if(
		iova<domain->core.aperture_start||last>domain->core.aperture_end||
		iova%domain->device->page_size||size%domain->device->page_size
	)return 0;
	request=(virtio_iommu_req_unmap){
		.head={.type=VIRTIO_IOMMU_T_UNMAP},
		.domain=viommu_le32(domain->id),
		.virt_start=viommu_le64(iova),
		.virt_end=viommu_le64(last),
	};
	return viommu_send(domain->device,&request,sizeof(request))?0:size;
}

static uint64_t viommu_iova_to_phys(iommu_domain*core,uint64_t iova){
	(void)core;
	(void)iova;
	return UINT64_MAX;
}

static void viommu_flush_all(iommu_domain*core){
	(void)core;
}

static const iommu_ops viommu_ops={
	.domain_alloc=viommu_domain_alloc,
	.domain_free=viommu_domain_free,
	.attach_dev=viommu_attach,
	.detach_dev=viommu_detach,
	.map=viommu_map,
	.unmap=viommu_unmap,
	.iova_to_phys=viommu_iova_to_phys,
	.flush_all=viommu_flush_all,
};

static int viommu_read_config(virtio_device*vdev,virtio_iommu_config*config){
	if(unlikely(!vdev||!config||!vdev->ops->read_config))RET(ENOTSUP);
	CHKRET(vdev->ops->read_config(vdev,0,config,sizeof(*config)));
	config->page_size_mask=viommu_le64(config->page_size_mask);
	config->input_range.start=viommu_le64(config->input_range.start);
	config->input_range.end=viommu_le64(config->input_range.end);
	config->domain_range.start=viommu_le32(config->domain_range.start);
	config->domain_range.end=viommu_le32(config->domain_range.end);
	config->probe_size=viommu_le32(config->probe_size);
	return 0;
}

static int viommu_probe(virtio_device*vdev){
	virtio_iommu_device*device;
	virtio_iommu_config config;
	uint16_t queue_size;
	uint64_t wanted=BIT(VIRTIO_IOMMU_F_INPUT_RANGE)|
		BIT(VIRTIO_IOMMU_F_DOMAIN_RANGE)|BIT(VIRTIO_IOMMU_F_MAP_UNMAP);
	int r;
	if(unlikely(!vdev||vdev->device_id!=VIRTIO_ID_IOMMU))RET(EINVAL);
	if(!(device=zalloc(sizeof(*device))))RET(ENOMEM);
	device->vdev=vdev;
	mutex_init(&device->request_lock,"virtio-iommu-request");
	spinlock_init(&device->domain_lock);
	if((r=virtio_negotiate_features(vdev,wanted))!=0)goto fail;
	if(!(vdev->features&BIT(VIRTIO_IOMMU_F_MAP_UNMAP))){
		r=ENOTSUP;
		goto fail;
	}
	if((r=viommu_read_config(vdev,&config))!=0)goto fail;
	if(
		!(config.page_size_mask&VIRTIO_IOMMU_PAGE_SIZE_MASK)||
		((vdev->features&BIT(VIRTIO_IOMMU_F_INPUT_RANGE))&&
			config.input_range.start>config.input_range.end)||
		((vdev->features&BIT(VIRTIO_IOMMU_F_DOMAIN_RANGE))&&
			config.domain_range.start>config.domain_range.end)
	){
		r=EINVAL;
		goto fail;
	}
	device->page_size_mask=config.page_size_mask;
	/* INPUT_RANGE and DOMAIN_RANGE are optional.  Their config fields are
	 * undefined unless the corresponding feature was negotiated. */
	device->input_start=0;
	device->input_end=UINT64_MAX;
	device->first_domain=0;
	device->last_domain=UINT32_MAX;
	if(vdev->features&BIT(VIRTIO_IOMMU_F_INPUT_RANGE)){
		device->input_start=config.input_range.start;
		device->input_end=config.input_range.end;
	}
	if(vdev->features&BIT(VIRTIO_IOMMU_F_DOMAIN_RANGE)){
		device->first_domain=config.domain_range.start;
		device->last_domain=config.domain_range.end;
	}
	device->next_domain=MAX(device->first_domain,1U);
	device->page_size=VIRTIO_IOMMU_PAGE_SIZE_MASK;
	queue_size=vdev->ops->get_queue_size(vdev,VIRTIO_IOMMU_REQUEST_VQ);
	if(!queue_size){
		r=ENOSPC;
		goto fail;
	}
	if(!(device->request_queue=virtio_queue_create(
		vdev,VIRTIO_IOMMU_REQUEST_VQ,queue_size
	))){
		r=errno?:ENOMEM;
		goto fail;
	}
	completion_init(&device->request_complete,"virtio-iommu-request");
	virtio_queue_set_callback(device->request_queue,viommu_request_irq);
	vdev->driver_data=device;
	if((r=virtio_set_status(vdev,vdev->status|VIRTIO_STATUS_DRIVER_OK))!=0)goto fail_queue;
	device->provider=(iommu_provider){
		.dev=vdev->dev,
		.ops=&viommu_ops,
		.iommu_cells=1,
		.private=device,
	};
	if((r=iommu_provider_register(&device->provider))!=0)goto fail_queue;
	device->provider_registered=true;
	dev_info(
		vdev->dev,
		"VirtIO IOMMU: IOVA %#llx-%#llx page size %#x domains %u-%u",
		(unsigned long long)device->input_start,
		(unsigned long long)device->input_end,device->page_size,
		device->first_domain,device->last_domain
	);
	return 0;
fail_queue:
	if(device->request_queue)virtio_queue_delete(device->request_queue);
	virtio_reset_device(vdev);
fail:
	vdev->driver_data=NULL;
	free(device);
	return r;
}

static void viommu_remove(virtio_device*vdev){
	virtio_iommu_device*device=vdev?vdev->driver_data:NULL;
	virtio_iommu_domain*domain;
	if(!device)return;
	if(device->provider_registered){
		int r=iommu_provider_unregister(&device->provider);
		if(r){
			dev_warn(vdev->dev,"VirtIO IOMMU still has attached devices: %s",strerror(r));
			return;
		}
		device->provider_registered=false;
	}
	while((domain=device->domains)){
		device->domains=domain->next;
		free(domain->endpoints);
		free(domain);
	}
	virtio_reset_device(vdev);
	if(device->request_queue)virtio_queue_delete(device->request_queue);
	vdev->driver_data=NULL;
	free(device);
}

static const virtio_device_id viommu_ids[]={
	{VIRTIO_ID_IOMMU,VIRTIO_VENDOR_ANY},
	{VIRTIO_ID_NONE,0},
};

static virtio_driver viommu_driver={
	.name="virtio-iommu",
	.ids=viommu_ids,
	.features=BIT(VIRTIO_IOMMU_F_INPUT_RANGE)|
		BIT(VIRTIO_IOMMU_F_DOMAIN_RANGE)|BIT(VIRTIO_IOMMU_F_MAP_UNMAP),
	.probe=viommu_probe,
	.remove=viommu_remove,
};

static void viommu_register(void){
	int r=virtio_register_driver(&viommu_driver);
	if(r&&r!=EEXIST)log_warn("failed to register virtio-iommu: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(viommu_register);
