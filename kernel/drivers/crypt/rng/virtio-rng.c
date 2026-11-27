/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* VirtIO 1.x entropy device, based on Linux drivers/char/hw_random/virtio-rng.c. */

#define TAG "virtio-rng"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/virtio/virtio.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<platform.h>

#define VIRTIO_ID_RNG 4
#define VIRTIO_RNG_BUFFER_SIZE 64U

typedef struct virtio_rng{
	virtio_device*vdev;
	virtio_queue*vq;
	hwrng_device hwrng;
	completion complete;
	uint8_t data[VIRTIO_RNG_BUFFER_SIZE] __attribute__((aligned(16)));
	bool pending;
	bool removed;
}virtio_rng;

static bool vrng_irq(virtio_queue*vq){
	virtio_rng*rng=vq&&vq->vdev?vq->vdev->driver_data:NULL;
	if(unlikely(!rng||!__atomic_load_n(&rng->pending,__ATOMIC_ACQUIRE)))return false;
	if(virtio_queue_is_broken(vq))complete_all(&rng->complete);
	else complete(&rng->complete);
	return true;
}

static int vrng_complete(
	virtio_rng*rng,void*buffer,size_t maximum,size_t*actual,bool wait
){
	void*cookie;
	uint32_t used=0;
	int r;
	for(;;){
		cookie=virtio_queue_get_buf(rng->vq,&used);
		if(cookie)break;
		if(virtio_queue_is_broken(rng->vq))RET(EIO);
		if(__atomic_load_n(&rng->removed,__ATOMIC_ACQUIRE))RET(ENODEV);
		if(!wait)RET(EAGAIN);
		if(!sched_is_enabled()){
			cpu_relax();
			continue;
		}
		/* Poll the used ring before sleeping. This is also a recovery path for
		 * a completed request whose MSI-X notification was lost. */
		r=wait_for_completion_timeout(&rng->complete,1000);
		if(r&&r!=ETIMEDOUT&&r!=EINTR)return r;
	}
	if(unlikely(__atomic_load_n(&rng->removed,__ATOMIC_ACQUIRE)))RET(ENODEV);
	if(unlikely(cookie!=rng||used==0||used>sizeof(rng->data)))RET(EIO);
	used=MIN(used,(uint32_t)maximum);
	memcpy(buffer,rng->data,used);
	*actual=(size_t)used;
	__atomic_store_n(&rng->pending,false,__ATOMIC_RELEASE);
	return 0;
}

static int vrng_issue(virtio_rng*rng,size_t requested){
	virtio_sg sg;
	int r;
	memzero(rng->data,requested);
	completion_reinit(&rng->complete);
	__atomic_store_n(&rng->pending,true,__ATOMIC_RELEASE);
	sg=(virtio_sg){
		.addr=rng->data,
		.length=requested,
		.device_writes=true,
	};
	r=virtio_queue_add(rng->vq,&sg,1,rng);
	if(unlikely(r!=0)){
		__atomic_store_n(&rng->pending,false,__ATOMIC_RELEASE);
		return r;
	}
	virtio_queue_kick(rng->vq);
	return 0;
}

static int vrng_read_common(
	hwrng_device*core,void*buffer,size_t maximum,size_t*actual,bool wait
){
	virtio_rng*rng=core?core->private:NULL;
	size_t requested;
	int r;
	if(unlikely(!rng||!buffer||!actual||!maximum))RET(EINVAL);
	*actual=0;
	if(unlikely(__atomic_load_n(&rng->removed,__ATOMIC_ACQUIRE)))RET(ENODEV);
	requested=MIN(maximum,sizeof(rng->data));
	if(!__atomic_load_n(&rng->pending,__ATOMIC_ACQUIRE)){
		r=vrng_issue(rng,requested);
		if(r)return r;
	}
	return vrng_complete(rng,buffer,maximum,actual,wait);
}

static int vrng_read(hwrng_device*core,void*buffer,size_t maximum,size_t*actual){
	return vrng_read_common(core,buffer,maximum,actual,true);
}

static int vrng_read_nonblock(
	hwrng_device*core,void*buffer,size_t maximum,size_t*actual
){
	return vrng_read_common(core,buffer,maximum,actual,false);
}

static const hwrng_ops vrng_ops={
	.read=vrng_read,
	.read_nonblock=vrng_read_nonblock,
};

static int vrng_probe(virtio_device*vdev){
	virtio_rng*rng;
	uint16_t qsize;
	int r;
	if(unlikely(!vdev||!vdev->dev||vdev->device_id!=VIRTIO_ID_RNG))RET(EINVAL);
	if(unlikely(!(rng=zalloc(sizeof(*rng)))))RET(ENOMEM);
	rng->vdev=vdev;
	vdev->driver_data=rng;
	if(unlikely((r=virtio_negotiate_features(vdev,0))!=0))goto fail;
	qsize=vdev->ops->get_queue_size(vdev,0);
	if(unlikely(!qsize)){
		r=ENOSPC;
		goto fail;
	}
	if(unlikely(!(rng->vq=virtio_queue_create(vdev,0,qsize)))){
		r=errno?:ENOMEM;
		goto fail;
	}
	completion_init(&rng->complete,"virtio-rng");
	virtio_queue_set_callback(rng->vq,vrng_irq);
	if(unlikely((r=virtio_set_status(
		vdev,vdev->status|VIRTIO_STATUS_DRIVER_OK
	))!=0))goto fail_queue;
	rng->hwrng=(hwrng_device){
		.name="virtio-rng",
		.dev=vdev->dev,
		.ops=&vrng_ops,
		.private=rng,
		.quality=1024,
	};
	if(unlikely((r=hwrng_register(&rng->hwrng))!=0))goto fail_queue;
	dev_info(vdev->dev,"registered VirtIO entropy source");
	return 0;
fail_queue:
	virtio_reset_device(vdev);
	virtio_queue_delete(rng->vq),rng->vq=NULL;
fail:
	vdev->driver_data=NULL;
	free(rng);
	return r;
}

static void vrng_remove(virtio_device*vdev){
	virtio_rng*rng=vdev?vdev->driver_data:NULL;
	if(!rng)return;
	__atomic_store_n(&rng->removed,true,__ATOMIC_RELEASE);
	/* Wake a reader before unregister waits for active users to drain. */
	complete(&rng->complete);
	(void)hwrng_unregister(&rng->hwrng);
	virtio_reset_device(vdev);
	virtio_synchronize_interrupts(vdev);
	if(rng->vq)virtio_queue_delete(rng->vq);
	vdev->driver_data=NULL;
	free(rng);
}

static const virtio_device_id vrng_ids[]={
	{VIRTIO_ID_RNG,VIRTIO_VENDOR_ANY},
	{VIRTIO_ID_NONE,0},
};

static virtio_driver vrng_driver={
	.name="virtio-rng",
	.ids=vrng_ids,
	.probe=vrng_probe,
	.remove=vrng_remove,
};

static void vrng_register(void){
	int r=virtio_register_driver(&vrng_driver);
	if(r&&r!=EEXIST)log_warn("failed to register virtio-rng: %s",strerror(r));
}
KERNEL_CONSTRUCTOR(vrng_register);
