/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * VirtIO-vsock transport for the AF_VSOCK socket family.
 */

#define TAG "virtio-vsock"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/spinlock.h>
#include<kernel/net/vsock.h>
#include<kernel/soc/dma.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/virtio/virtio.h>
#include<kernel/virtio/virtio-internal.h>
#include "virtio-vsock-protocol.h"

#define VSOCK_RX_SIZE (64U*1024U)
#define VSOCK_QUEUE_MAX 128U
#define VSOCK_RX_QUEUE 0U
#define VSOCK_TX_QUEUE 1U
#define VSOCK_EVENT_QUEUE 2U

typedef struct virtio_vsock_rx_buffer{
	list node;
	uint8_t*data;
	dma_addr_t dma;
	size_t size;
	uint32_t used;
}virtio_vsock_rx_buffer;

typedef struct virtio_vsock_event_buffer{
	uint8_t*data;
	dma_addr_t dma;
	size_t size;
}virtio_vsock_event_buffer;

typedef struct virtio_vsock_tx_packet{
	uint8_t*data;
	size_t size;
}virtio_vsock_tx_packet;

typedef struct virtio_vsock{
	virtio_device*vdev;
	virtio_queue*rxq;
	virtio_queue*txq;
	virtio_queue*eventq;
	virtio_vsock_rx_buffer*rx;
	virtio_vsock_event_buffer*events;
	uint16_t rx_count;
	uint16_t event_count;
	uint64_t guest_cid;
	spinlock lock;
	wait_queue rx_wait;
	list_queue rx_pending;
	task*rx_worker;
	bool stopping;
}virtio_vsock;

static virtio_vsock*virtio_vsock_active;

static uint16_t vsock_queue_size(virtio_device*vdev,uint16_t index){
	uint16_t size,selected=1;
	if(unlikely(!vdev||!vdev->ops||!vdev->ops->get_queue_size))return 0;
	size=vdev->ops->get_queue_size(vdev,index);
	if(size>VSOCK_QUEUE_MAX)size=VSOCK_QUEUE_MAX;
	while((uint16_t)(selected<<1)<=size)selected<<=1;
	return size?selected:0;
}

static int vsock_read_config(
	virtio_device*vdev,size_t offset,void*data,size_t length
){
	if(unlikely(!vdev||!vdev->ops||!vdev->ops->read_config))RET(ENOTSUP);
	return vdev->ops->read_config(vdev,offset,data,length);
}

static void vsock_packet_header(
	virtio_vsock_hdr*header,uint64_t src_cid,uint64_t dst_cid,
	uint32_t src_port,uint32_t dst_port,uint16_t type,uint16_t op,
	uint32_t flags,uint32_t fwd_count,size_t length
){
	memzero(header,sizeof(*header));
	header->src_cid=virtio_cpu_to_le64(src_cid);
	header->dst_cid=virtio_cpu_to_le64(dst_cid);
	header->src_port=virtio_cpu_to_le32(src_port);
	header->dst_port=virtio_cpu_to_le32(dst_port);
	header->length=virtio_cpu_to_le32((uint32_t)length);
	header->type=virtio_cpu_to_le16(type);
	header->op=virtio_cpu_to_le16(op);
	header->flags=virtio_cpu_to_le32(flags);
	header->buf_alloc=virtio_cpu_to_le32(VSOCK_RX_SIZE);
	header->fwd_cnt=virtio_cpu_to_le32(fwd_count);
}

static int virtio_vsock_send_frame_with_credit(
	virtio_vsock*vs,uint64_t src_cid,uint64_t dst_cid,
	uint32_t src_port,uint32_t dst_port,uint16_t type,uint16_t op,
	uint32_t flags,uint32_t fwd_count,const void*payload,size_t length
){
	virtio_vsock_tx_packet*packet;
	virtio_sg sg;
	int r;
	if(unlikely(!vs||length>VSOCK_RX_SIZE-sizeof(virtio_vsock_hdr)))RET(EMSGSIZE);
	if(unlikely(length&& !payload))RET(EINVAL);
	packet=malloc(sizeof(*packet)+sizeof(virtio_vsock_hdr)+length);
	if(unlikely(!packet))RET(ENOMEM);
	packet->data=(uint8_t*)(packet+1);
	packet->size=sizeof(virtio_vsock_hdr)+length;
	vsock_packet_header(
		(virtio_vsock_hdr*)packet->data,src_cid,dst_cid,src_port,dst_port,
		type,op,flags,fwd_count,length
	);
	if(length)memcpy(packet->data+sizeof(virtio_vsock_hdr),payload,length);
	sg=(virtio_sg){
		.addr=packet->data,
		.length=packet->size,
		.device_writes=false,
	};
	r=virtio_queue_add(vs->txq,&sg,1,packet);
	if(!r)virtio_queue_kick(vs->txq);
	if(r)free(packet);
	return r;
}

static int virtio_vsock_send_frame(
	virtio_vsock*vs,uint64_t src_cid,uint64_t dst_cid,
	uint32_t src_port,uint32_t dst_port,uint16_t type,uint16_t op,
	uint32_t flags,const void*payload,size_t length
){
	return virtio_vsock_send_frame_with_credit(
		vs,src_cid,dst_cid,src_port,dst_port,type,op,flags,0,payload,length
	);
}

static int virtio_vsock_connect(vsock_transport_endpoint*endpoint){
	virtio_vsock*vs=virtio_vsock_active;
	const sockaddr_vm*local,*peer;
	if(unlikely(!vs||!endpoint))RET(ENETUNREACH);
	local=vsock_transport_local(endpoint);
	peer=vsock_transport_peer(endpoint);
	if(unlikely(!local||!peer))RET(EINVAL);
	return virtio_vsock_send_frame(
		vs,vs->guest_cid,peer->svm_cid,local->svm_port,peer->svm_port,
		vsock_transport_type(endpoint),VIRTIO_VSOCK_OP_REQUEST,0,NULL,0
	);
}

static int virtio_vsock_accept(vsock_transport_endpoint*endpoint){
	virtio_vsock*vs=virtio_vsock_active;
	const sockaddr_vm*local,*peer;
	if(unlikely(!vs||!endpoint))RET(ENETUNREACH);
	local=vsock_transport_local(endpoint);
	peer=vsock_transport_peer(endpoint);
	if(unlikely(!local||!peer))RET(EINVAL);
	return virtio_vsock_send_frame(
		vs,vs->guest_cid,peer->svm_cid,local->svm_port,peer->svm_port,
		vsock_transport_type(endpoint),VIRTIO_VSOCK_OP_RESPONSE,0,NULL,0
	);
}

static int virtio_vsock_send(
	vsock_transport_endpoint*endpoint,const void*data,size_t length
){
	virtio_vsock*vs=virtio_vsock_active;
	const sockaddr_vm*local,*peer;
	if(unlikely(!vs||!endpoint))RET(ENETUNREACH);
	local=vsock_transport_local(endpoint);
	peer=vsock_transport_peer(endpoint);
	if(unlikely(!local||!peer))RET(EINVAL);
	return virtio_vsock_send_frame(
		vs,vs->guest_cid,peer->svm_cid,local->svm_port,peer->svm_port,
		vsock_transport_type(endpoint),VIRTIO_VSOCK_OP_RW,0,data,length
	);
}

static int virtio_vsock_credit(
	vsock_transport_endpoint*endpoint,uint32_t fwd_count
){
	virtio_vsock*vs=virtio_vsock_active;
	const sockaddr_vm*local,*peer;
	if(unlikely(!vs||!endpoint))RET(ENETUNREACH);
	local=vsock_transport_local(endpoint);
	peer=vsock_transport_peer(endpoint);
	if(unlikely(!local||!peer))RET(EINVAL);
	return virtio_vsock_send_frame_with_credit(
		vs,vs->guest_cid,peer->svm_cid,local->svm_port,peer->svm_port,
		vsock_transport_type(endpoint),VIRTIO_VSOCK_OP_CREDIT_UPDATE,0,
		fwd_count,NULL,0
	);
}

static int virtio_vsock_shutdown(vsock_transport_endpoint*endpoint,int how){
	virtio_vsock*vs=virtio_vsock_active;
	const sockaddr_vm*local,*peer;
	uint32_t flags=0;
	if(unlikely(!vs||!endpoint))RET(ENETUNREACH);
	local=vsock_transport_local(endpoint);
	peer=vsock_transport_peer(endpoint);
	if(unlikely(!local||!peer))RET(EINVAL);
	if(how==SHUT_RD||how==SHUT_RDWR)flags|=VIRTIO_VSOCK_SHUTDOWN_RCV;
	if(how==SHUT_WR||how==SHUT_RDWR)flags|=VIRTIO_VSOCK_SHUTDOWN_SEND;
	return virtio_vsock_send_frame(
		vs,vs->guest_cid,peer->svm_cid,local->svm_port,peer->svm_port,
		vsock_transport_type(endpoint),VIRTIO_VSOCK_OP_SHUTDOWN,flags,NULL,0
	);
}

static void virtio_vsock_close(vsock_transport_endpoint*endpoint){
	virtio_vsock*vs=virtio_vsock_active;
	const sockaddr_vm*local,*peer;
	if(!vs||!endpoint)return;
	local=vsock_transport_local(endpoint);
	peer=vsock_transport_peer(endpoint);
	if(local&&peer)(void)virtio_vsock_send_frame(
		vs,vs->guest_cid,peer->svm_cid,local->svm_port,peer->svm_port,
		vsock_transport_type(endpoint),VIRTIO_VSOCK_OP_RST,0,NULL,0
	);
}

static const vsock_transport_ops virtio_vsock_transport={
	.connect=virtio_vsock_connect,
	.accept=virtio_vsock_accept,
	.send=virtio_vsock_send,
	.credit=virtio_vsock_credit,
	.shutdown=virtio_vsock_shutdown,
	.close=virtio_vsock_close,
};

static bool virtio_vsock_tx_complete(virtio_queue*vq){
	void*cookie;
	uint32_t length;
	bool handled=false;
	while((cookie=virtio_queue_get_buf(vq,&length))){
		(void)length;
		free(cookie);
		handled=true;
	}
	return handled;
}

static int virtio_vsock_requeue_rx(virtio_vsock*vs,virtio_vsock_rx_buffer*buffer){
	virtio_sg sg={
		.addr=buffer->data,
		.length=buffer->size,
		.device_writes=true,
	};
	int r=virtio_queue_add(vs->rxq,&sg,1,buffer);
	if(!r)virtio_queue_kick(vs->rxq);
	return r;
}

static void virtio_vsock_process_rx(
	virtio_vsock*vs,virtio_vsock_rx_buffer*buffer
){
	uint32_t used;
	virtio_vsock_hdr header;
	uint8_t*payload;
	size_t length;
	int r;
	used=buffer->used;
	if(used>=sizeof(header)&&used<=buffer->size){
			memcpy(&header,buffer->data,sizeof(header));
			length=virtio_le32_to_cpu(header.length);
			if(length<=used-sizeof(header)){
				payload=buffer->data+sizeof(header);
				r=vsock_transport_rx(
					virtio_le64_to_cpu(header.src_cid),
					virtio_le32_to_cpu(header.src_port),
					virtio_le64_to_cpu(header.dst_cid),
					virtio_le32_to_cpu(header.dst_port),
					virtio_le16_to_cpu(header.type),
					virtio_le16_to_cpu(header.op),
					virtio_le32_to_cpu(header.flags),payload,length
				);
				if(r&&virtio_le16_to_cpu(header.op)==VIRTIO_VSOCK_OP_REQUEST)
					(void)virtio_vsock_send_frame(
						vs,vs->guest_cid,virtio_le64_to_cpu(header.src_cid),
						virtio_le32_to_cpu(header.dst_port),
						virtio_le32_to_cpu(header.src_port),
						virtio_le16_to_cpu(header.type),VIRTIO_VSOCK_OP_RST,
						0,NULL,0
					);
			}
	}
	if(virtio_vsock_requeue_rx(vs,buffer)!=0){
		spinlock_lock(&vs->lock);
		vs->stopping=true;
		wait_queue_wake_all(&vs->rx_wait);
		spinlock_unlock(&vs->lock);
	}
}

static bool virtio_vsock_rx_complete(virtio_queue*vq){
	virtio_vsock*vs=vq&&vq->vdev?vq->vdev->driver_data:NULL;
	virtio_vsock_rx_buffer*buffer;
	uint32_t used;
	bool handled=false;
	if(!vs)return false;
	while((buffer=virtio_queue_get_buf(vq,&used))){
		buffer->used=used;
		spinlock_lock(&vs->lock);
		list_queue_push(&vs->rx_pending,&buffer->node);
		wait_queue_wake_one(&vs->rx_wait);
		spinlock_unlock(&vs->lock);
		handled=true;
	}
	return handled;
}

static int virtio_vsock_rx_worker(void*arg){
	virtio_vsock*vs=arg;
	virtio_vsock_rx_buffer*buffer;
	list*node;
	int r;
	for(;;){
		node=NULL;
		r=0;
		spinlock_lock(&vs->lock);
		while(!(node=list_queue_pop(&vs->rx_pending))&&!vs->stopping){
			r=wait_queue_wait_guarded(&vs->rx_wait,&vs->lock);
			if(r)break;
		}
		if(r){
			spinlock_unlock(&vs->lock);
			return r;
		}
		if(vs->stopping&&!node){
			spinlock_unlock(&vs->lock);
			return 0;
		}
		spinlock_unlock(&vs->lock);
		buffer=(virtio_vsock_rx_buffer*)(
			(uint8_t*)node-	offsetof(virtio_vsock_rx_buffer,node)
		);
		virtio_vsock_process_rx(vs,buffer);
	}
}

static bool virtio_vsock_event_complete(virtio_queue*vq){
	virtio_vsock*vs=vq&&vq->vdev?vq->vdev->driver_data:NULL;
	virtio_vsock_event_buffer*event;
	uint32_t used;
	bool handled=false;
	if(!vs)return false;
	while((event=virtio_queue_get_buf(vq,&used))){
		handled=true;
		if(used>=sizeof(virtio_vsock_event)&&
			virtio_le32_to_cpu(((virtio_vsock_event*)event->data)->id)==
			VIRTIO_VSOCK_EVENT_TRANSPORT_RESET)
			log_warn("virtio-vsock: transport reset event");
		(void)virtio_queue_add(
			vs->eventq,&(virtio_sg){
				.addr=event->data,
				.length=event->size,
				.device_writes=true,
			},1,event
		);
	}
	if(handled)virtio_queue_kick(vs->eventq);
	return handled;
}

static int virtio_vsock_alloc_resources(virtio_vsock*vs){
	uint16_t rx_size,event_size;
	rx_size=vsock_queue_size(vs->vdev,VSOCK_RX_QUEUE);
	event_size=vsock_queue_size(vs->vdev,VSOCK_EVENT_QUEUE);
	if(rx_size<2||event_size<2)RET(ENOSPC);
	vs->rx_count=rx_size;
	vs->event_count=event_size;
	vs->rx=zalloc(sizeof(*vs->rx)*vs->rx_count);
	vs->events=zalloc(sizeof(*vs->events)*vs->event_count);
	if(!vs->rx||!vs->events)RET(ENOMEM);
	for(uint16_t i=0;i<vs->rx_count;i++){
		vs->rx[i].size=VSOCK_RX_SIZE;
		vs->rx[i].data=dma_alloc_coherent(
			vs->vdev->dev,vs->rx[i].size,&vs->rx[i].dma
		);
		if(!vs->rx[i].data)RET(ENOMEM);
	}
	for(uint16_t i=0;i<vs->event_count;i++){
		vs->events[i].size=sizeof(virtio_vsock_event);
		vs->events[i].data=dma_alloc_coherent(
			vs->vdev->dev,vs->events[i].size,&vs->events[i].dma
		);
		if(!vs->events[i].data)RET(ENOMEM);
	}
	return 0;
}

static void virtio_vsock_free_resources(virtio_vsock*vs){
	if(!vs)return;
	if(vs->rx)for(uint16_t i=0;i<vs->rx_count;i++)if(vs->rx[i].data)
		dma_free_coherent(vs->vdev->dev,vs->rx[i].size,vs->rx[i].data,vs->rx[i].dma);
	if(vs->events)for(uint16_t i=0;i<vs->event_count;i++)if(vs->events[i].data)
		dma_free_coherent(vs->vdev->dev,vs->events[i].size,vs->events[i].data,vs->events[i].dma);
	free(vs->rx);
	free(vs->events);
}

static int virtio_vsock_probe(virtio_device*vdev){
	virtio_vsock*vs;
	virtio_vsock_config config;
	int r;
	if(unlikely(!vdev||vdev->device_id!=VIRTIO_ID_VSOCK))RET(EINVAL);
	if(virtio_vsock_active)RET(EBUSY);
	if(unlikely(!(vs=zalloc(sizeof(*vs)))))RET(ENOMEM);
	spinlock_init(&vs->lock);
	vs->rx_wait=(wait_queue)wait_queue_initiator("virtio-vsock-rx");
	vs->rx_pending=(list_queue)list_queue_initiator;
	vs->vdev=vdev;
	vdev->driver_data=vs;
	r=virtio_negotiate_features(vdev,BIT(VIRTIO_VSOCK_F_SEQPACKET));
	if(r)goto fail;
	memzero(&config,sizeof(config));
	if((r=vsock_read_config(vdev,0,&config,sizeof(config)))!=0)goto fail;
	vs->guest_cid=virtio_le64_to_cpu(config.guest_cid);
	if(vs->guest_cid<3U) {
		r=EINVAL;
		goto fail;
	}
	vs->rxq=virtio_queue_create(
		vdev,VSOCK_RX_QUEUE,vsock_queue_size(vdev,VSOCK_RX_QUEUE)
	);
	vs->txq=virtio_queue_create(
		vdev,VSOCK_TX_QUEUE,vsock_queue_size(vdev,VSOCK_TX_QUEUE)
	);
	vs->eventq=virtio_queue_create(
		vdev,VSOCK_EVENT_QUEUE,vsock_queue_size(vdev,VSOCK_EVENT_QUEUE)
	);
	if(!vs->rxq||!vs->txq||!vs->eventq){
		r=errno?:ENOMEM;
		goto fail;
	}
	if((r=virtio_vsock_alloc_resources(vs))!=0)goto fail;
	virtio_queue_set_callback(vs->rxq,virtio_vsock_rx_complete);
	virtio_queue_set_callback(vs->txq,virtio_vsock_tx_complete);
	virtio_queue_set_callback(vs->eventq,virtio_vsock_event_complete);
	for(uint16_t i=0;i<vs->rx_count;i++)if((r=virtio_vsock_requeue_rx(vs,&vs->rx[i]))!=0)goto fail;
	for(uint16_t i=0;i<vs->event_count;i++){
		r=virtio_queue_add(
			vs->eventq,&(virtio_sg){
				.addr=vs->events[i].data,
				.length=vs->events[i].size,
				.device_writes=true,
			},1,&vs->events[i]
		);
		if(r)goto fail;
	}
	if((r=vsock_transport_register(&virtio_vsock_transport))!=0)goto fail;
	virtio_vsock_active=vs;
	vs->rx_worker=task_create_kernel_ex(
		"virtio-vsock-rx",virtio_vsock_rx_worker,vs,TASK_PRIORITY_DEFAULT,false
	);
	if(!vs->rx_worker){
		r=errno?:ENOMEM;
		goto fail_registered;
	}
	if((r=task_start(vs->rx_worker))!=0){
		task_free(vs->rx_worker);
		vs->rx_worker=NULL;
		goto fail_registered;
	}
	if((r=virtio_set_status(vdev,vdev->status|VIRTIO_STATUS_DRIVER_OK))!=0)goto fail_registered;
	virtio_queue_kick(vs->rxq);
	virtio_queue_kick(vs->eventq);
	log_info("virtio-vsock: guest CID %llu",(unsigned long long)vs->guest_cid);
	return 0;
fail_registered:
	spinlock_lock(&vs->lock);
	vs->stopping=true;
	wait_queue_wake_all(&vs->rx_wait);
	spinlock_unlock(&vs->lock);
	if(vs->rx_worker){
		(void)task_join(vs->rx_worker,NULL);
		vs->rx_worker=NULL;
	}
	virtio_vsock_active=NULL;
	(void)vsock_transport_unregister(&virtio_vsock_transport);
fail:
	if(vs->eventq)virtio_queue_delete(vs->eventq);
	if(vs->txq)virtio_queue_delete(vs->txq);
	if(vs->rxq)virtio_queue_delete(vs->rxq);
	virtio_vsock_free_resources(vs);
	virtio_reset_device(vdev);
	vdev->driver_data=NULL;
	free(vs);
	return r;
}

static void virtio_vsock_remove(virtio_device*vdev){
	virtio_vsock*vs=vdev?vdev->driver_data:NULL;
	if(!vs)return;
	spinlock_lock(&vs->lock);
	vs->stopping=true;
	wait_queue_wake_all(&vs->rx_wait);
	spinlock_unlock(&vs->lock);
	if(vs->rx_worker){
		(void)task_join(vs->rx_worker,NULL);
		vs->rx_worker=NULL;
	}
	virtio_vsock_active=NULL;
	(void)vsock_transport_unregister(&virtio_vsock_transport);
	virtio_reset_device(vdev);
	if(vs->eventq)virtio_queue_delete(vs->eventq);
	if(vs->txq)virtio_queue_delete(vs->txq);
	if(vs->rxq)virtio_queue_delete(vs->rxq);
	virtio_vsock_free_resources(vs);
	vdev->driver_data=NULL;
	free(vs);
}

static const virtio_device_id virtio_vsock_ids[]={
	{VIRTIO_ID_VSOCK,VIRTIO_VENDOR_ANY},
	{VIRTIO_ID_NONE,0},
};

static virtio_driver virtio_vsock_driver={
	.name="virtio-vsock",
	.ids=virtio_vsock_ids,
	.features=BIT(VIRTIO_VSOCK_F_SEQPACKET),
	.probe=virtio_vsock_probe,
	.remove=virtio_vsock_remove,
};

static void virtio_vsock_register(void){
	int r=virtio_register_driver(&virtio_vsock_driver);
	if(r&&r!=EEXIST)log_warn("failed to register virtio-vsock: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(virtio_vsock_register);
