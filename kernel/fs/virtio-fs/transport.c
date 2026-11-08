/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * VirtIO-FS request transport, based on Linux fs/fuse/virtio_fs.c.
 */

#define TAG "virtio-fs"
#include"virtio-fs-private.h"
#include<assert.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/task/task-api.h>
#include<platform.h>

typedef struct virtio_fs_config{
	uint8_t tag[VIRTIO_FS_MAX_TAG];
	uint32_t num_request_queues;
}cdecl_attr_packed virtio_fs_config;

typedef struct virtio_fs_rpc_request{
	completion done;
	uint32_t length;
	int status;
	bool finished;
}virtio_fs_rpc_request;

static spinlock virtio_fs_transports_lock=spinlock_initiator;
static virtio_fs_transport*virtio_fs_transports;
static void virtio_fs_put_core(fuse_transport*core);

static uint32_t virtio_fs_le32(uint32_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap32(value);
#else
	return value;
#endif
}

static uint16_t virtio_fs_queue_size(virtio_device*vdev,uint16_t index){
	uint16_t size,selected=1;
	if(unlikely(!vdev||!vdev->ops||!vdev->ops->get_queue_size))return 0;
	size=vdev->ops->get_queue_size(vdev,index);
	if(!size)return 0;
	while(selected<=UINT16_MAX/2U&&selected<=size/2U)selected=(uint16_t)(selected*2U);
	return selected;
}

static bool virtio_fs_queue_irq(virtio_queue*queue){
	virtio_fs_transport*transport=queue&&queue->vdev?
		queue->vdev->driver_data:NULL;
	void*cookie;
	uint32_t used;
	uintn_t flags;
	bool handled=false;
	if(unlikely(!transport))return false;
	while((cookie=virtio_queue_get_buf(queue,&used))){
		virtio_fs_rpc_request*request=cookie;
		flags=spinlock_lock_irqsave(&transport->active_lock);
		if(transport->active==request&&
			!__atomic_load_n(&request->finished,__ATOMIC_ACQUIRE)){
			request->length=used;
			request->status=0;
			__atomic_store_n(&request->finished,true,__ATOMIC_RELEASE);
			complete(&request->done);
		}
		spinlock_unlock_irqrestore(&transport->active_lock,flags);
		handled=true;
	}
	return handled;
}

static void virtio_fs_rpc_activate(
	virtio_fs_transport*transport,virtio_fs_rpc_request*request
){
	uintn_t flags=spinlock_lock_irqsave(&transport->active_lock);
	if(!__atomic_load_n(&transport->online,__ATOMIC_ACQUIRE)){
		request->status=ENODEV;
		__atomic_store_n(&request->finished,true,__ATOMIC_RELEASE);
		complete(&request->done);
		spinlock_unlock_irqrestore(&transport->active_lock,flags);
		return;
	}
	transport->active=request;
	spinlock_unlock_irqrestore(&transport->active_lock,flags);
}

static void virtio_fs_rpc_deactivate(
	virtio_fs_transport*transport,virtio_fs_rpc_request*request
){
	uintn_t flags=spinlock_lock_irqsave(&transport->active_lock);
	if(transport->active==request)transport->active=NULL;
	spinlock_unlock_irqrestore(&transport->active_lock,flags);
}

static void virtio_fs_rpc_poll(
	virtio_fs_transport*transport,virtio_queue*queue,
	virtio_fs_rpc_request*request
){
	void*cookie;
	uint32_t used;
	uintn_t flags;
	while(!__atomic_load_n(&request->finished,__ATOMIC_ACQUIRE)){
		if(!(cookie=virtio_queue_get_buf(queue,&used))){
			cpu_relax();
			continue;
		}
		flags=spinlock_lock_irqsave(&transport->active_lock);
		if(transport->active==request&&
			!__atomic_load_n(&request->finished,__ATOMIC_ACQUIRE)){
			request->length=used;
			request->status=cookie==request?0:EIO;
			__atomic_store_n(&request->finished,true,__ATOMIC_RELEASE);
		}
		spinlock_unlock_irqrestore(&transport->active_lock,flags);
	}
}

static int virtio_fs_read_config(
	virtio_device*vdev,virtio_fs_config*config
){
	if(unlikely(!vdev||!config||!vdev->ops||!vdev->ops->read_config))RET(ENOTSUP);
	return vdev->ops->read_config(vdev,0,config,sizeof(*config));
}

virtio_fs_transport*virtio_fs_transport_find(const char*tag){
	virtio_fs_transport*transport;
	if(unlikely(!tag||!tag[0]))return NULL;
	spinlock_lock(&virtio_fs_transports_lock);
	for(transport=virtio_fs_transports;transport;transport=transport->next)
		if(__atomic_load_n(&transport->online,__ATOMIC_ACQUIRE)&&!strcmp(transport->tag,tag)){
			transport->refs++;
			break;
		}
	spinlock_unlock(&virtio_fs_transports_lock);
	return transport;
}

void virtio_fs_transport_put(virtio_fs_transport*transport){
	bool release=false;
	if(!transport)return;
	spinlock_lock(&virtio_fs_transports_lock);
	if(WARN_ON(!transport->refs))transport->refs=0;
	else transport->refs--;
	if(transport->removed&&!transport->refs)release=true;
	spinlock_unlock(&virtio_fs_transports_lock);
	if(release)free(transport);
}

int virtio_fs_rpc(
	virtio_fs_super*super,const void*request,size_t request_length,
	void*response,size_t response_capacity,size_t*response_length
){
	virtio_fs_transport*transport=super&&super->transport?super->transport->private:NULL;
	virtio_fs_rpc_request rpc;
	virtio_sg sg[2];
	const fuse_in_header*input=request;
	fuse_out_header*output=response;
	int r;
	if(response_length)*response_length=0;
	if(unlikely(!transport||!request||request_length<sizeof(*input)||
		!response||response_capacity<sizeof(*output)))RET(EINVAL);
	if(unlikely(input->len!=request_length||input->unique==0))RET(EINVAL);
	CHKRET(mutex_lock(&transport->rpc_lock));
	if(unlikely(!__atomic_load_n(&transport->online,__ATOMIC_ACQUIRE)||
		!transport->request_queue)){
		r=ENODEV;
		goto out_unlock;
	}
	completion_init(&rpc.done,"virtio-fs-rpc");
	rpc.length=0;
	rpc.status=0;
	rpc.finished=false;
	virtio_fs_rpc_activate(transport,&rpc);
	if(rpc.finished){
		r=rpc.status;
		goto out_active;
	}
	sg[0]=(virtio_sg){.addr=(void*)request,.length=request_length};
	sg[1]=(virtio_sg){.addr=response,.length=response_capacity,.device_writes=true};
	if(unlikely((r=virtio_queue_add(transport->request_queue,sg,2,&rpc))!=0))
		goto out_active;
	virtio_queue_kick(transport->request_queue);
	if(!sched_is_enabled())virtio_fs_rpc_poll(
		transport,transport->request_queue,&rpc
	);
	else{
		r=wait_for_completion_uninterruptible(&rpc.done);
		if(r)goto out_active;
	}
	if((r=rpc.status)!=0)goto out_active;
	if(response_length)*response_length=rpc.length;
out_active:
	virtio_fs_rpc_deactivate(transport,&rpc);
out_unlock:
	mutex_unlock(&transport->rpc_lock);
	return r;
}

int virtio_fs_rpc_no_reply(
	virtio_fs_super*super,const void*request,size_t request_length
){
	virtio_fs_transport*transport=super&&super->transport?super->transport->private:NULL;
	virtio_fs_rpc_request rpc;
	virtio_sg sg;
	const fuse_in_header*input=request;
	int r;
	if(unlikely(!transport||!request||request_length<sizeof(*input)))RET(EINVAL);
	if(unlikely(input->len!=request_length||input->unique==0))RET(EINVAL);
	CHKRET(mutex_lock(&transport->rpc_lock));
	if(unlikely(!__atomic_load_n(&transport->online,__ATOMIC_ACQUIRE)||
		!transport->hiprio_queue)){
		r=ENODEV;
		goto out_unlock;
	}
	completion_init(&rpc.done,"virtio-fs-no-reply");
	rpc.length=0;
	rpc.status=0;
	rpc.finished=false;
	virtio_fs_rpc_activate(transport,&rpc);
	if(rpc.finished){
		r=rpc.status;
		goto out_active;
	}
	sg=(virtio_sg){.addr=(void*)request,.length=request_length};
	if(unlikely((r=virtio_queue_add(transport->hiprio_queue,&sg,1,&rpc))!=0))
		goto out_active;
	virtio_queue_kick(transport->hiprio_queue);
	if(!sched_is_enabled())virtio_fs_rpc_poll(
		transport,transport->hiprio_queue,&rpc
	);
	else{
		r=wait_for_completion_uninterruptible(&rpc.done);
		if(r)goto out_active;
	}
	if((r=rpc.status)!=0)goto out_active;
	if(rpc.length)r=EPROTO;
out_active:
	virtio_fs_rpc_deactivate(transport,&rpc);
out_unlock:
	mutex_unlock(&transport->rpc_lock);
	return r;
}

static int virtio_fs_probe(virtio_device*vdev){
	virtio_fs_config config;
	virtio_fs_transport*transport;
	uint32_t queues;
	uint16_t queue_size;
	int r;
	if(unlikely(!vdev||vdev->device_id!=VIRTIO_ID_FS))RET(EINVAL);
	if((r=virtio_fs_read_config(vdev,&config))!=0)return r;
	queues=virtio_fs_le32(config.num_request_queues);
	if(unlikely(!queues||queues>=UINT16_MAX))RET(ENODEV);
	if(unlikely(!(transport=zalloc(sizeof(*transport)))))RET(ENOMEM);
	transport->vdev=vdev;
	transport->core=(fuse_transport){.private=transport,.rpc=virtio_fs_rpc,
		.forget=virtio_fs_rpc_no_reply,.put=virtio_fs_put_core};
	transport->queue_count=queues+1U;
	transport->max_request=VIRTIO_FS_MAX_REQUEST;
	memcpy(transport->tag,config.tag,VIRTIO_FS_MAX_TAG);
	transport->tag[VIRTIO_FS_MAX_TAG]=0;
	if(unlikely(!transport->tag[0])){r=EINVAL;goto fail;}
	mutex_init(&transport->rpc_lock,"virtio-fs-rpc");
	spinlock_init(&transport->active_lock);
	if((r=virtio_negotiate_features(vdev,0))!=0)goto fail;
	queue_size=virtio_fs_queue_size(vdev,0);
	if(unlikely(!queue_size)){r=ENOSPC;goto fail;}
	if(unlikely(!(transport->hiprio_queue=virtio_queue_create(vdev,0,queue_size)))){
		r=errno?:ENOMEM;
		goto fail;
	}
	virtio_queue_set_callback(transport->hiprio_queue,virtio_fs_queue_irq);
	queue_size=virtio_fs_queue_size(vdev,1);
	if(unlikely(!queue_size)){r=ENOSPC;goto fail_hiprio;}
	if(unlikely(!(transport->request_queue=virtio_queue_create(vdev,1,queue_size)))){
		r=errno?:ENOMEM;
		goto fail_hiprio;
	}
	virtio_queue_set_callback(transport->request_queue,virtio_fs_queue_irq);
	if((r=virtio_set_status(vdev,vdev->status|VIRTIO_STATUS_DRIVER_OK))!=0)
		goto fail_queue;
	__atomic_store_n(&transport->online,true,__ATOMIC_RELEASE);
	vdev->driver_data=transport;
	spinlock_lock(&virtio_fs_transports_lock);
	transport->next=virtio_fs_transports;
	virtio_fs_transports=transport;
	spinlock_unlock(&virtio_fs_transports_lock);
	dev_info(vdev->dev,"virtio-fs: registered tag %s using 1 of %u request queue%s",
		transport->tag,queues,queues==1?"":"s");
	return 0;
fail_queue:
	virtio_reset_device(vdev);
	virtio_queue_delete(transport->request_queue);
fail_hiprio:
	virtio_queue_delete(transport->hiprio_queue);
fail:
	free(transport);
	return r;
}

static void virtio_fs_put_core(fuse_transport*core){
	virtio_fs_transport_put(core->private);
}

fuse_transport*virtio_fs_connect(const char*tag){
	virtio_fs_transport*transport=virtio_fs_transport_find(tag);
	return transport?&transport->core:NULL;
}

static void virtio_fs_remove(virtio_device*vdev){
	virtio_fs_transport*transport=vdev?vdev->driver_data:NULL;
	virtio_fs_rpc_request*active;
	virtio_fs_transport**at;
	uintn_t flags;
	bool release;
	if(!transport)return;
	spinlock_lock(&virtio_fs_transports_lock);
	for(at=&virtio_fs_transports;*at&&*at!=transport;at=&(*at)->next);
	if(*at)*at=transport->next;
	transport->next=NULL;
	spinlock_unlock(&virtio_fs_transports_lock);
	flags=spinlock_lock_irqsave(&transport->active_lock);
	__atomic_store_n(&transport->online,false,__ATOMIC_RELEASE);
	active=transport->active;
	spinlock_unlock_irqrestore(&transport->active_lock,flags);
	virtio_reset_device(vdev);
	virtio_synchronize_interrupts(vdev);
	if(active){
		flags=spinlock_lock_irqsave(&transport->active_lock);
		if(transport->active==active&&
			!__atomic_load_n(&active->finished,__ATOMIC_ACQUIRE)){
			active->status=ENODEV;
			__atomic_store_n(&active->finished,true,__ATOMIC_RELEASE);
			complete(&active->done);
		}
		spinlock_unlock_irqrestore(&transport->active_lock,flags);
	}
	mutex_lock_uninterruptible(&transport->rpc_lock);
	if(transport->request_queue)virtio_queue_delete(transport->request_queue);
	if(transport->hiprio_queue)virtio_queue_delete(transport->hiprio_queue);
	transport->request_queue=NULL;
	transport->hiprio_queue=NULL;
	mutex_unlock(&transport->rpc_lock);
	vdev->driver_data=NULL;
	spinlock_lock(&virtio_fs_transports_lock);
	transport->removed=true;
	release=!transport->refs;
	spinlock_unlock(&virtio_fs_transports_lock);
	if(release)free(transport);
}

static const virtio_device_id virtio_fs_ids[]={
	{VIRTIO_ID_FS,VIRTIO_VENDOR_ANY},
	{VIRTIO_ID_NONE,0},
};

static virtio_driver virtio_fs_driver={
	.name="virtio-fs",
	.ids=virtio_fs_ids,
	.probe=virtio_fs_probe,
	.remove=virtio_fs_remove,
};

static void virtio_fs_register(void){
	int r=virtio_register_driver(&virtio_fs_driver);
	if(r&&r!=EEXIST)log_warn("failed to register virtio-fs: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(virtio_fs_register);
