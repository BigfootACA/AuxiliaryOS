/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * VirtIO 9P transport. Requests are serialized because the filesystem layer
 * does not need a large outstanding-RPC window, while the queue remains
 * interrupt driven for normal operation.
 */

#define TAG "virtio-9p"
#include"p9-private.h"
#include<assert.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/task-api.h>
#include<platform.h>

#define VIRTIO_ID_9P 9U
#define P9_QUEUE_SIZE 128U

typedef struct p9_rpc_request{
	completion done;
	uint32_t length;
	int status;
	bool finished;
}p9_rpc_request;

static spinlock p9_transports_lock=spinlock_initiator;
static p9_transport*p9_transports;

static uint16_t p9_transport_le16(uint16_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap16(value);
#else
	return value;
#endif
}

static bool p9_transport_irq(virtio_queue*vq){
	p9_transport*transport=vq&&vq->vdev?vq->vdev->driver_data:NULL;
	void*cookie;
	uint32_t length;
	uintn_t flags;
	bool handled=false;
	if(unlikely(!transport))return false;
	while((cookie=virtio_queue_get_buf(vq,&length))){
		p9_rpc_request*request=cookie;
		flags=spinlock_lock_irqsave(&transport->active_lock);
		if(transport->active==request&&!request->finished){
			request->length=length;
			request->status=0;
			request->finished=true;
			complete(&request->done);
			handled=true;
		}
		spinlock_unlock_irqrestore(&transport->active_lock,flags);
	}
	if(virtio_queue_is_broken(vq)){
		p9_rpc_request*request;
		flags=spinlock_lock_irqsave(&transport->active_lock);
		request=transport->active;
		if(request&&!request->finished){
			request->status=EIO;
			request->finished=true;
			complete_all(&request->done);
			handled=true;
		}
		spinlock_unlock_irqrestore(&transport->active_lock,flags);
	}
	return handled;
}

static bool p9_rpc_activate(
	p9_transport*transport,p9_rpc_request*request
){
	uintn_t flags=spinlock_lock_irqsave(&transport->active_lock);
	if(!__atomic_load_n(&transport->online,__ATOMIC_ACQUIRE)){
		spinlock_unlock_irqrestore(&transport->active_lock,flags);
		return false;
	}
	transport->active=request;
	spinlock_unlock_irqrestore(&transport->active_lock,flags);
	return true;
}

static void p9_rpc_deactivate(
	p9_transport*transport,p9_rpc_request*request
){
	uintn_t flags=spinlock_lock_irqsave(&transport->active_lock);
	if(transport->active==request)transport->active=NULL;
	spinlock_unlock_irqrestore(&transport->active_lock,flags);
}

p9_transport*p9_transport_find(const char*tag){
	p9_transport*transport;
	if(unlikely(!tag||!tag[0]))return NULL;
	spinlock_lock(&p9_transports_lock);
	for(transport=p9_transports;transport;transport=transport->next)
		if(__atomic_load_n(&transport->online,__ATOMIC_ACQUIRE)&&
			!strcmp(transport->tag,tag)){
			transport->refs++;
			break;
		}
	spinlock_unlock(&p9_transports_lock);
	return transport;
}

void p9_transport_put(p9_transport*transport){
	bool release=false;
	if(!transport)return;
	spinlock_lock(&p9_transports_lock);
	if(WARN_ON(!transport->refs))transport->refs=0;
	else transport->refs--;
	if(!__atomic_load_n(&transport->online,__ATOMIC_ACQUIRE)&&!transport->refs)
		release=true;
	spinlock_unlock(&p9_transports_lock);
	if(release)free(transport);
}

uint32_t p9_alloc_fid(p9_transport*transport){
	uint32_t fid;
	if(!transport)return P9_NOFID;
	fid=__atomic_fetch_add(&transport->next_fid,1,__ATOMIC_RELAXED);
	if(!fid||fid==P9_NOFID)fid=__atomic_fetch_add(&transport->next_fid,1,__ATOMIC_RELAXED);
	return fid;
}

int p9_rpc(
	p9_transport*transport,const uint8_t*request,size_t request_length,
	uint8_t*response,size_t response_capacity,size_t*response_length
){
	p9_rpc_request rpc;
	virtio_sg sg[2];
	void*cookie;
	uint32_t used=0;
	uint32_t declared;
	size_t header_offset;
	int r;
	if(response_length)*response_length=0;
	if(unlikely(
		!transport||!request||request_length<7||!response||response_capacity<7
	))RET(EINVAL);
	CHKRET(mutex_lock(&transport->rpc_lock));
	if(unlikely(!transport->online||!transport->vq)){
		r=ENODEV;
		goto out_unlock;
	}
	completion_init(&rpc.done,"virtio-9p-rpc");
	rpc.length=0;
	rpc.status=0;
	rpc.finished=false;
	if(!p9_rpc_activate(transport,&rpc)){
		r=ENODEV;
		goto out_unlock;
	}
	if(rpc.finished){
		r=rpc.status;
		goto out_active;
	}
	sg[0]=(virtio_sg){.addr=(void*)request,.length=request_length};
	sg[1]=(virtio_sg){.addr=response,.length=response_capacity,.device_writes=true};
	if(unlikely((r=virtio_queue_add(transport->vq,sg,2,&rpc))!=0))goto out_active;
	virtio_queue_kick(transport->vq);
	if(!sched_is_enabled()){
		while(!(cookie=virtio_queue_get_buf(transport->vq,&used))){
			if(virtio_queue_is_broken(transport->vq)){
				r=EIO;
				goto out_active;
			}
			if(!__atomic_load_n(&transport->online,__ATOMIC_ACQUIRE)){
				r=ENODEV;
				goto out_active;
			}
			cpu_relax();
		}
		if(cookie!=&rpc){
			r=EIO;
			goto out_active;
		}
		rpc.length=used;
	}else{
		r=wait_for_completion_uninterruptible(&rpc.done);
		if(r)goto out_active;
		if((r=rpc.status)!=0)goto out_active;
	}
	used=rpc.length;
	if(unlikely(used<7||used>response_capacity)){
		r=EPROTO;
		goto out_active;
	}
	header_offset=0;
	if(unlikely(
		p9_packet_get_u32(response,used,&header_offset,&declared)!=0||
		declared!=used
	)){
		r=EPROTO;
		goto out_active;
	}
	if(response_length)*response_length=used;
	r=p9_packet_error(response,used);
	if(r)goto out_active;
	if(response[4]!=(uint8_t)(request[4]+1U))r=EPROTO;
out_active:
	p9_rpc_deactivate(transport,&rpc);
out_unlock:
	mutex_unlock(&transport->rpc_lock);
	return r;
}

static int p9_read_tag(virtio_device*vdev,char*out,size_t capacity){
	uint16_t length;
	int r;
	if(unlikely(!vdev||!vdev->ops||!vdev->ops->read_config||!out||capacity<2))RET(EINVAL);
	if((r=vdev->ops->read_config(vdev,0,&length,sizeof(length)))!=0)return r;
	length=p9_transport_le16(length);
	if(unlikely(!length||length>=capacity))RET(EPROTO);
	if((r=vdev->ops->read_config(vdev,2,out,length))!=0)return r;
	out[length]=0;
	return 0;
}

static int p9_probe(virtio_device*vdev){
	p9_transport*transport;
	uint16_t queue_size;
	int r;
	if(unlikely(!vdev||vdev->device_id!=VIRTIO_ID_9P))RET(EINVAL);
	if(unlikely(!(transport=zalloc(sizeof(*transport)))))RET(ENOMEM);
	transport->vdev=vdev;
	transport->online=true;
	transport->next_fid=2;
	mutex_init(&transport->rpc_lock,"virtio-9p-rpc");
	spinlock_init(&transport->active_lock);
	if((r=p9_read_tag(vdev,transport->tag,sizeof(transport->tag)))!=0)goto fail;
	if((r=virtio_negotiate_features(vdev,0))!=0)goto fail;
	queue_size=vdev->ops->get_queue_size?vdev->ops->get_queue_size(vdev,0):0;
	while(queue_size>P9_QUEUE_SIZE)queue_size>>=1;
	if(unlikely(!queue_size)){r=ENOSPC;goto fail;}
	if(unlikely(!(transport->vq=virtio_queue_create(vdev,0,queue_size)))){
		r=errno?:ENOMEM;
		goto fail;
	}
	virtio_queue_set_callback(transport->vq,p9_transport_irq);
	if((r=virtio_set_status(vdev,vdev->status|VIRTIO_STATUS_DRIVER_OK))!=0)goto fail_queue;
	vdev->driver_data=transport;
	spinlock_lock(&p9_transports_lock);
	transport->next=p9_transports;
	p9_transports=transport;
	spinlock_unlock(&p9_transports_lock);
	dev_info(vdev->dev,"virtio-9p: registered mount tag %s",transport->tag);
	return 0;
fail_queue:
	virtio_reset_device(vdev);
	virtio_queue_delete(transport->vq);
fail:
	free(transport);
	return r;
}

void p9_transport_remove(virtio_device*vdev){
	p9_transport*transport=vdev?vdev->driver_data:NULL;
	p9_rpc_request*active;
	p9_transport**at;
	uintn_t flags;
	if(!transport)return;
	spinlock_lock(&p9_transports_lock);
	for(at=&p9_transports;*at&&*at!=transport;at=&(*at)->next);
	if(*at)*at=transport->next;
	transport->next=NULL;
	/* Keep the object alive until reset, IRQ drain and queue teardown end. */
	transport->refs++;
	spinlock_unlock(&p9_transports_lock);
	flags=spinlock_lock_irqsave(&transport->active_lock);
	__atomic_store_n(&transport->online,false,__ATOMIC_RELEASE);
	active=transport->active;
	spinlock_unlock_irqrestore(&transport->active_lock,flags);
	virtio_reset_device(vdev);
	virtio_synchronize_interrupts(vdev);
	if(active){
		flags=spinlock_lock_irqsave(&transport->active_lock);
		if(transport->active==active&&!active->finished){
			active->status=ENODEV;
			active->finished=true;
			complete(&active->done);
		}
		spinlock_unlock_irqrestore(&transport->active_lock,flags);
	}
	/* Let a woken RPC clear its active request before destroying the queue. */
	mutex_lock_uninterruptible(&transport->rpc_lock);
	if(transport->vq)virtio_queue_delete(transport->vq);
	transport->vq=NULL;
	mutex_unlock(&transport->rpc_lock);
	vdev->driver_data=NULL;
	p9_transport_put(transport);
}

static const virtio_device_id p9_ids[]={
	{VIRTIO_ID_9P,VIRTIO_VENDOR_ANY},
	{VIRTIO_ID_NONE,0},
};

static virtio_driver p9_driver={
	.name="virtio-9p",
	.ids=p9_ids,
	.probe=p9_probe,
	.remove=p9_transport_remove,
};

static void p9_register(void){
	int r=virtio_register_driver(&p9_driver);
	if(r&&r!=EEXIST)log_warn("failed to register virtio-9p: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(p9_register);
