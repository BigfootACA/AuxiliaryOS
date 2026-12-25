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
#include<kernel/task/workqueue.h>
#include<kernel/virtio/virtio.h>
#include<kernel/virtio/virtio-internal.h>
#include "virtio-vsock-protocol.h"

#define VSOCK_RX_FRAME_SIZE (sizeof(virtio_vsock_hdr)+VIRTIO_VSOCK_MAX_PKT_BUF_SIZE)
#define VSOCK_QUEUE_MAX 128U
#define VSOCK_RX_QUEUE 0U
#define VSOCK_TX_QUEUE 1U
#define VSOCK_EVENT_QUEUE 2U
#define VSOCK_CONTROL_BACKLOG_MAX VSOCK_QUEUE_MAX
#define VSOCK_CONTROL_USER_MAX (VSOCK_CONTROL_BACKLOG_MAX-1U)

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
	list node;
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
	bool seqpacket_allow;
	spinlock lock;
	spinlock tx_lock;
	wait_queue rx_wait;
	list_queue rx_pending;
	list_queue tx_pending;
	task*rx_worker;
	wait_queue callback_wait;
	unsigned callback_refs;
	bool reset_pending;
	bool tx_retry_pending;
	bool rx_control_blocked;
	bool stopping;
	list_queue tx_deferred;
	size_t tx_reserved;
	work_struct tx_done_work;
}virtio_vsock;

static spinlock virtio_vsock_active_lock=spinlock_initiator;
static virtio_vsock*virtio_vsock_active;
static const vsock_transport_ops virtio_vsock_transport;

static virtio_vsock*virtio_vsock_active_get(void){
	virtio_vsock*vs;
	spinlock_lock(&virtio_vsock_active_lock);
	vs=virtio_vsock_active;
	if(vs)vs->callback_refs++;
	spinlock_unlock(&virtio_vsock_active_lock);
	return vs;
}

static void virtio_vsock_active_put(virtio_vsock*vs){
	if(!vs)return;
	spinlock_lock(&virtio_vsock_active_lock);
	if(vs->callback_refs)vs->callback_refs--;
	if(!vs->callback_refs)wait_queue_wake_all(&vs->callback_wait);
	spinlock_unlock(&virtio_vsock_active_lock);
}

static void virtio_vsock_deactivate(virtio_vsock*vs){
	spinlock_lock(&virtio_vsock_active_lock);
	if(virtio_vsock_active==vs)virtio_vsock_active=NULL;
	spinlock_unlock(&virtio_vsock_active_lock);
}

static void virtio_vsock_wait_callbacks(virtio_vsock*vs){
	int r;
	if(!vs)return;
	spinlock_lock(&virtio_vsock_active_lock);
	while(vs->callback_refs){
		r=wait_queue_wait_guarded(&vs->callback_wait,&virtio_vsock_active_lock);
		if(r)continue;
	}
	spinlock_unlock(&virtio_vsock_active_lock);
}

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

static uint64_t virtio_vsock_guest_cid(virtio_vsock*vs){
	uint64_t cid;
	uintn_t flags;
	if(unlikely(!vs))return 0;
	flags=spinlock_lock_irqsave(&vs->lock);
	cid=vs->guest_cid;
	spinlock_unlock_irqrestore(&vs->lock,flags);
	return cid;
}

static int virtio_vsock_update_guest_cid(virtio_vsock*vs){
	virtio_vsock_config config;
	uint64_t cid;
	uintn_t flags;
	int r;
	if(unlikely(!vs))RET(EINVAL);
	memzero(&config,sizeof(config));
	if((r=vsock_read_config(vs->vdev,0,&config,sizeof(config)))!=0)return r;
	cid=virtio_le64_to_cpu(config.guest_cid);
	if(cid<3U)RET(EINVAL);
	flags=spinlock_lock_irqsave(&vs->lock);
	vs->guest_cid=cid;
	spinlock_unlock_irqrestore(&vs->lock,flags);
	return 0;
}

static void vsock_packet_header(
	virtio_vsock_hdr*header,uint64_t src_cid,uint64_t dst_cid,
	uint32_t src_port,uint32_t dst_port,uint16_t type,uint16_t op,
	uint32_t flags,uint32_t buf_alloc,uint32_t fwd_count,size_t length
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
	header->buf_alloc=virtio_cpu_to_le32(buf_alloc);
	header->fwd_cnt=virtio_cpu_to_le32(fwd_count);
}

bool virtio_vsock_header_matches(
	const virtio_vsock_hdr*header,uint64_t src_cid,uint32_t src_port,
	uint64_t dst_cid,uint32_t dst_port,uint16_t type
){
	if(unlikely(!header))return false;
	return virtio_le64_to_cpu(header->src_cid)==src_cid&&
		virtio_le32_to_cpu(header->src_port)==src_port&&
		virtio_le64_to_cpu(header->dst_cid)==dst_cid&&
		virtio_le32_to_cpu(header->dst_port)==dst_port&&
		virtio_le16_to_cpu(header->type)==type;
}

bool virtio_vsock_tx_defer_required(uint16_t op,int result){
	if(result!=ENOSPC)return false;
	return op==VIRTIO_VSOCK_OP_REQUEST||op==VIRTIO_VSOCK_OP_RESPONSE||
		op==VIRTIO_VSOCK_OP_RST||op==VIRTIO_VSOCK_OP_SHUTDOWN||
		op==VIRTIO_VSOCK_OP_CREDIT_UPDATE||op==VIRTIO_VSOCK_OP_CREDIT_REQUEST;
}

bool virtio_vsock_tx_retry_retains(int result){
	return result!=0;
}

static int virtio_vsock_submit_tx_locked(
	virtio_vsock*vs,virtio_vsock_tx_packet*packet,bool reserved
){
	virtio_sg sg={
		.addr=packet->data,
		.length=packet->size,
		.device_writes=false,
	};
	size_t free_count=virtio_queue_num_free(vs->txq);
	int r;
	if(reserved){
		if(unlikely(!vs->tx_reserved))RET(EINVAL);
	}else if(free_count<=vs->tx_reserved)RET(ENOSPC);
	r=virtio_queue_add(vs->txq,&sg,1,packet);
	if(!r&&reserved)vs->tx_reserved--;
	return r;
}

static void virtio_vsock_set_rx_control_blocked(
	virtio_vsock*vs,bool blocked
){
	uintn_t flags;
	flags=spinlock_lock_irqsave(&vs->lock);
	vs->rx_control_blocked=blocked;
	if(!blocked)wait_queue_wake_one(&vs->rx_wait);
	spinlock_unlock_irqrestore(&vs->lock,flags);
}

static void virtio_vsock_schedule_tx_retry(virtio_vsock*vs){
	uintn_t flags;
	flags=spinlock_lock_irqsave(&vs->lock);
	vs->tx_retry_pending=true;
	wait_queue_wake_one(&vs->rx_wait);
	spinlock_unlock_irqrestore(&vs->lock,flags);
}

static int virtio_vsock_send_frame_with_credit(
	virtio_vsock*vs,uint64_t src_cid,uint64_t dst_cid,
	uint32_t src_port,uint32_t dst_port,uint16_t type,uint16_t op,
	uint32_t flags,uint32_t buf_alloc,uint32_t fwd_count,
	const void*payload,size_t length,bool reserved
){
	virtio_vsock_tx_packet*packet;
	uintn_t irq_flags;
	bool deferred=false,reply;
	int r;
	if(unlikely(!vs||length>VIRTIO_VSOCK_MAX_PKT_BUF_SIZE))RET(EMSGSIZE);
	if(op!=VIRTIO_VSOCK_OP_RST){
		if(unlikely(type!=VIRTIO_VSOCK_TYPE_STREAM&&type!=VIRTIO_VSOCK_TYPE_SEQPACKET))RET(EPROTOTYPE);
		if(unlikely(type==VIRTIO_VSOCK_TYPE_SEQPACKET&&!vs->seqpacket_allow))RET(EPROTONOSUPPORT);
	}
	if(unlikely(length&& !payload))RET(EINVAL);
	packet=malloc(sizeof(*packet)+sizeof(virtio_vsock_hdr)+length);
	if(unlikely(!packet))RET(ENOMEM);
	packet->data=(uint8_t*)(packet+1);
	packet->size=sizeof(virtio_vsock_hdr)+length;
	vsock_packet_header(
		(virtio_vsock_hdr*)packet->data,src_cid,dst_cid,src_port,dst_port,
		type,op,flags,buf_alloc,fwd_count,length
	);
	if(length)memcpy(packet->data+sizeof(virtio_vsock_hdr),payload,length);
	/* The RX worker may use the reserved final slot for a peer reply. */
	reply=task_current()==vs->rx_worker;
	irq_flags=spinlock_lock_irqsave(&vs->tx_lock);
	if(vs->tx_deferred.head&&!reserved)r=ENOSPC;
	else{
		list_queue_push(&vs->tx_pending,&packet->node);
		r=virtio_vsock_submit_tx_locked(vs,packet,reserved);
		if(r)list_queue_remove(&vs->tx_pending,&packet->node);
	}
	if(virtio_vsock_tx_defer_required(op,r)&&
		vs->tx_deferred.count<(reply?VSOCK_CONTROL_BACKLOG_MAX:VSOCK_CONTROL_USER_MAX)){
		list_queue_push(&vs->tx_deferred,&packet->node);
		deferred=true;
		r=0;
		if(vs->tx_deferred.count>=VSOCK_CONTROL_USER_MAX)
			virtio_vsock_set_rx_control_blocked(vs,true);
	}
	spinlock_unlock_irqrestore(&vs->tx_lock,irq_flags);
	if(!r&&!deferred)virtio_queue_kick(vs->txq);
	if(deferred)virtio_vsock_schedule_tx_retry(vs);
	else if(r)
		free(packet);
	return r;
}

static void virtio_vsock_retry_deferred_tx(virtio_vsock*vs){
	virtio_vsock_tx_packet*packet;
	list*node;
	uintn_t flags;
	bool added=false;
	int r;
	for(;;){
		packet=NULL;
		flags=spinlock_lock_irqsave(&vs->tx_lock);
		node=vs->tx_deferred.head;
		if(!node){
			spinlock_unlock_irqrestore(&vs->tx_lock,flags);
			break;
		}
		container_val(found,node,virtio_vsock_tx_packet,node);
		packet=found;
		r=virtio_vsock_submit_tx_locked(vs,packet,false);
		if(!r){
			list_queue_remove(&vs->tx_deferred,&packet->node);
			list_queue_push(&vs->tx_pending,&packet->node);
			added=true;
		}
		if(vs->tx_deferred.count<VSOCK_CONTROL_USER_MAX)
			virtio_vsock_set_rx_control_blocked(vs,false);
		spinlock_unlock_irqrestore(&vs->tx_lock,flags);
		if(virtio_vsock_tx_retry_retains(r)){
			if(r!=ENOSPC)
				log_warn("virtio-vsock: failed to retry a control frame: %s",strerror(r));
			break;
		}
	}
	if(added){
		virtio_queue_kick(vs->txq);
		vsock_transport_tx_complete(&virtio_vsock_transport);
	}
}

static int virtio_vsock_send_endpoint_frame(
	virtio_vsock*vs,vsock_transport_endpoint*endpoint,uint16_t op,
	uint32_t flags,const void*payload,size_t length,bool reserved
){
	const sockaddr_vm*local,*peer;
	uint32_t buf_alloc,fwd_count;
	uint64_t guest_cid;
	int r;
	if(unlikely(!vs||!endpoint))RET(EINVAL);
	local=vsock_transport_local(endpoint);
	peer=vsock_transport_peer(endpoint);
	if(unlikely(!local||!peer))RET(EINVAL);
	if((r=vsock_transport_credit_state(endpoint,&buf_alloc,&fwd_count))!=0)
		return r;
	guest_cid=virtio_vsock_guest_cid(vs);
	return virtio_vsock_send_frame_with_credit(
		vs,guest_cid,peer->svm_cid,local->svm_port,peer->svm_port,
		vsock_transport_type(endpoint),op,flags,buf_alloc,fwd_count,
		payload,length,reserved
	);
}

static int virtio_vsock_connect(vsock_transport_endpoint*endpoint){
	virtio_vsock*vs=virtio_vsock_active_get();
	int r;
	if(unlikely(!vs||!endpoint)){
		virtio_vsock_active_put(vs);
		RET(ENETUNREACH);
	}
	r=virtio_vsock_send_endpoint_frame(
		vs,endpoint,VIRTIO_VSOCK_OP_REQUEST,0,NULL,0,false
	);
	virtio_vsock_active_put(vs);
	return r;
}

static int virtio_vsock_accept(vsock_transport_endpoint*endpoint){
	virtio_vsock*vs=virtio_vsock_active_get();
	int r;
	if(unlikely(!vs||!endpoint)){
		virtio_vsock_active_put(vs);
		RET(ENETUNREACH);
	}
	r=virtio_vsock_send_endpoint_frame(
		vs,endpoint,VIRTIO_VSOCK_OP_RESPONSE,0,NULL,0,false
	);
	virtio_vsock_active_put(vs);
	return r;
}

static int virtio_vsock_send(
	vsock_transport_endpoint*endpoint,const void*data,size_t length,
	uint32_t flags,bool reserved
){
	virtio_vsock*vs=virtio_vsock_active_get();
	int r;
	if(unlikely(!vs||!endpoint)){
		virtio_vsock_active_put(vs);
		RET(ENETUNREACH);
	}
	r=virtio_vsock_send_endpoint_frame(
		vs,endpoint,VIRTIO_VSOCK_OP_RW,flags,data,length,reserved
	);
	virtio_vsock_active_put(vs);
	return r;
}

static int virtio_vsock_credit(
	vsock_transport_endpoint*endpoint,uint32_t fwd_count
){
	virtio_vsock*vs=virtio_vsock_active_get();
	int r;
	(void)fwd_count;
	if(unlikely(!vs||!endpoint)){
		virtio_vsock_active_put(vs);
		RET(ENETUNREACH);
	}
	r=virtio_vsock_send_endpoint_frame(
		vs,endpoint,VIRTIO_VSOCK_OP_CREDIT_UPDATE,0,NULL,0,false
	);
	virtio_vsock_active_put(vs);
	return r;
}

static int virtio_vsock_unsent_bytes(
	vsock_transport_endpoint*endpoint,size_t*out
){
	virtio_vsock*vs=virtio_vsock_active_get();
	const sockaddr_vm*local,*peer;
	virtio_vsock_tx_packet*packet;
	virtio_vsock_hdr header;
	list*node;
	size_t bytes=0,length;
	uint16_t type;
	uintn_t flags;
	int r=0;
	if(unlikely(!endpoint||!out)){
		virtio_vsock_active_put(vs);
		RET(EINVAL);
	}
	if(unlikely(!vs))RET(ENETUNREACH);
	local=vsock_transport_local(endpoint);
	peer=vsock_transport_peer(endpoint);
	type=vsock_transport_type(endpoint);
	if(unlikely(!local||!peer)){
		virtio_vsock_active_put(vs);
		RET(EINVAL);
	}
	flags=spinlock_lock_irqsave(&vs->tx_lock);
	for(node=vs->tx_pending.head;node;node=node->next){
		container_val(found,node,virtio_vsock_tx_packet,node);
		packet=found;
		if(packet->size<sizeof(header))continue;
		memcpy(&header,packet->data,sizeof(header));
		length=virtio_le32_to_cpu(header.length);
		if(
			virtio_le16_to_cpu(header.op)!=VIRTIO_VSOCK_OP_RW||
			!virtio_vsock_header_matches(
				&header,local->svm_cid,local->svm_port,
				peer->svm_cid,peer->svm_port,type
			)
		)continue;
		if(length>packet->size-sizeof(header))continue;
		if(length>SIZE_MAX-bytes){
			r=EOVERFLOW;
			break;
		}
		bytes+=length;
	}
	spinlock_unlock_irqrestore(&vs->tx_lock,flags);
	virtio_vsock_active_put(vs);
	if(r)return SETERR(r);
	*out=bytes;
	return 0;
}

static int virtio_vsock_cancel(vsock_transport_endpoint*endpoint){
	virtio_vsock*vs=virtio_vsock_active_get();
	const sockaddr_vm*local,*peer;
	list_queue dropped=(list_queue)list_queue_initiator;
	virtio_vsock_tx_packet*packet;
	virtio_vsock_hdr header;
	list*node,*next;
	uint16_t type;
	uintn_t flags;
	bool retry;
	size_t canceled=0;
	if(unlikely(!endpoint||!vs)){
		virtio_vsock_active_put(vs);
		RET(endpoint?ENETUNREACH:EINVAL);
	}
	local=vsock_transport_local(endpoint);
	peer=vsock_transport_peer(endpoint);
	type=vsock_transport_type(endpoint);
	if(unlikely(!local||!peer)){
		virtio_vsock_active_put(vs);
		RET(EINVAL);
	}
	flags=spinlock_lock_irqsave(&vs->tx_lock);
	for(node=vs->tx_deferred.head;node;node=next){
		next=node->next;
		container_val(found,node,virtio_vsock_tx_packet,node);
		packet=found;
		if(packet->size<sizeof(header))continue;
		memcpy(&header,packet->data,sizeof(header));
		if(!virtio_vsock_header_matches(
			&header,local->svm_cid,local->svm_port,
			peer->svm_cid,peer->svm_port,type
		))continue;
		list_queue_remove(&vs->tx_deferred,node);
		list_queue_push(&dropped,node);
		canceled++;
	}
	if(vs->tx_deferred.count<VSOCK_CONTROL_USER_MAX)
		virtio_vsock_set_rx_control_blocked(vs,false);
	retry=vs->tx_deferred.head!=NULL;
	spinlock_unlock_irqrestore(&vs->tx_lock,flags);
	while((node=list_queue_pop(&dropped))){
		container_val(found,node,virtio_vsock_tx_packet,node);
		free(found);
	}
	if(retry)virtio_vsock_schedule_tx_retry(vs);
	if(canceled)vsock_transport_tx_complete(&virtio_vsock_transport);
	virtio_vsock_active_put(vs);
	return 0;
}

static int virtio_vsock_shutdown(vsock_transport_endpoint*endpoint,int how){
	virtio_vsock*vs=virtio_vsock_active_get();
	uint32_t flags=0;
	int r;
	if(unlikely(!vs||!endpoint)){
		virtio_vsock_active_put(vs);
		RET(ENETUNREACH);
	}
	if(how==SHUT_RD||how==SHUT_RDWR)flags|=VIRTIO_VSOCK_SHUTDOWN_RCV;
	if(how==SHUT_WR||how==SHUT_RDWR)flags|=VIRTIO_VSOCK_SHUTDOWN_SEND;
	r=virtio_vsock_send_endpoint_frame(
		vs,endpoint,VIRTIO_VSOCK_OP_SHUTDOWN,flags,NULL,0,false
	);
	virtio_vsock_active_put(vs);
	return r;
}

static void virtio_vsock_close(vsock_transport_endpoint*endpoint){
	virtio_vsock*vs=virtio_vsock_active_get();
	if(!vs||!endpoint){
		virtio_vsock_active_put(vs);
		return;
	}
	(void)virtio_vsock_send_endpoint_frame(
		vs,endpoint,VIRTIO_VSOCK_OP_RST,0,NULL,0,false
	);
	virtio_vsock_active_put(vs);
}

static uint32_t virtio_vsock_local_cid(void){
	virtio_vsock*vs=virtio_vsock_active_get();
	uint32_t cid=VMADDR_CID_ANY;
	if(vs)cid=(uint32_t)virtio_vsock_guest_cid(vs);
	virtio_vsock_active_put(vs);
	return cid;
}

static int virtio_vsock_reserve(size_t frames){
	virtio_vsock*vs=virtio_vsock_active_get();
	size_t free_count;
	uintn_t flags;
	int r=0;
	if(unlikely(!vs||!frames)){
		virtio_vsock_active_put(vs);
		RET(vs?EINVAL:ENETUNREACH);
	}
	flags=spinlock_lock_irqsave(&vs->tx_lock);
	free_count=virtio_queue_num_free(vs->txq);
	if(frames>vs->txq->size)r=EMSGSIZE;
	else if(vs->tx_deferred.head||free_count<vs->tx_reserved||frames>free_count-vs->tx_reserved)
		r=ENOSPC;
	else vs->tx_reserved+=frames;
	spinlock_unlock_irqrestore(&vs->tx_lock,flags);
	virtio_vsock_active_put(vs);
	return r;
}

static void virtio_vsock_release(size_t frames){
	virtio_vsock*vs=virtio_vsock_active_get();
	uintn_t flags;
	bool retry;
	if(!vs||!frames){
		virtio_vsock_active_put(vs);
		return;
	}
	flags=spinlock_lock_irqsave(&vs->tx_lock);
	frames=MIN(frames,vs->tx_reserved);
	vs->tx_reserved-=frames;
	retry=vs->tx_deferred.head!=NULL;
	spinlock_unlock_irqrestore(&vs->tx_lock,flags);
	if(retry)virtio_vsock_schedule_tx_retry(vs);
	if(frames)vsock_transport_tx_complete(&virtio_vsock_transport);
	virtio_vsock_active_put(vs);
}

static bool virtio_vsock_writable(void){
	virtio_vsock*vs=virtio_vsock_active_get();
	size_t free_count;
	uintn_t flags;
	bool writable=false;
	if(vs){
		flags=spinlock_lock_irqsave(&vs->tx_lock);
		free_count=virtio_queue_num_free(vs->txq);
		writable=!vs->tx_deferred.head&&free_count>vs->tx_reserved;
		spinlock_unlock_irqrestore(&vs->tx_lock,flags);
	}
	virtio_vsock_active_put(vs);
	return writable;
}

static const vsock_transport_ops virtio_vsock_transport={
	.name="virtio",
	.get_local_cid=virtio_vsock_local_cid,
	.connect=virtio_vsock_connect,
	.accept=virtio_vsock_accept,
	.reserve=virtio_vsock_reserve,
	.release=virtio_vsock_release,
	.send=virtio_vsock_send,
	.credit=virtio_vsock_credit,
	.cancel=virtio_vsock_cancel,
	.unsent_bytes=virtio_vsock_unsent_bytes,
	.writable=virtio_vsock_writable,
	.shutdown=virtio_vsock_shutdown,
	.close=virtio_vsock_close,
	.max_payload=VIRTIO_VSOCK_MAX_PKT_BUF_SIZE,
};

static void virtio_vsock_tx_done(work_struct*work){
	(void)work;
	vsock_transport_tx_complete(&virtio_vsock_transport);
}

static bool virtio_vsock_tx_complete(virtio_queue*vq){
	virtio_vsock*vs=vq&&vq->vdev?vq->vdev->driver_data:NULL;
	virtio_vsock_tx_packet*packet;
	void*cookie;
	uint32_t length;
	uintn_t flags;
	bool handled=false;
	if(!vs)return false;
	while((cookie=virtio_queue_get_buf(vq,&length))){
		packet=cookie;
		(void)length;
		flags=spinlock_lock_irqsave(&vs->tx_lock);
		list_queue_remove(&vs->tx_pending,&packet->node);
		spinlock_unlock_irqrestore(&vs->tx_lock,flags);
		free(packet);
		handled=true;
	}
	if(handled){
		flags=spinlock_lock_irqsave(&vs->tx_lock);
		if(vs->tx_deferred.head)virtio_vsock_schedule_tx_retry(vs);
		spinlock_unlock_irqrestore(&vs->tx_lock,flags);
		/* The socket layer's locks do not mask this interrupt. */
		(void)queue_work(system_highpri_wq,&vs->tx_done_work);
	}
	return handled;
}

static void virtio_vsock_release_pending_tx(virtio_vsock*vs){
	virtio_vsock_tx_packet*packet;
	list*node;
	uintn_t flags;
	if(!vs)return;
	for(;;){
		flags=spinlock_lock_irqsave(&vs->tx_lock);
		node=list_queue_pop(&vs->tx_pending);
		if(!node)node=list_queue_pop(&vs->tx_deferred);
		spinlock_unlock_irqrestore(&vs->tx_lock,flags);
		if(!node)break;
		packet=(virtio_vsock_tx_packet*)((uint8_t*)node- offsetof(virtio_vsock_tx_packet,node));
		free(packet);
	}
}

static int virtio_vsock_requeue_rx(virtio_vsock*vs,virtio_vsock_rx_buffer*buffer){
	virtio_sg sg={
		.addr=buffer->data,
		.length=buffer->size,
		.device_writes=true,
		.dma=buffer->dma,
		.dma_mapped=true,
	};
	int r=virtio_queue_add(vs->rxq,&sg,1,buffer);
	if(!r)virtio_queue_kick(vs->rxq);
	return r;
}

int virtio_vsock_reply_reset_required(uint16_t op,int result){
	if(!result||op==VIRTIO_VSOCK_OP_RST)return false;
	if(op==VIRTIO_VSOCK_OP_REQUEST)return true;
	return result==ENOENT||result==EPROTO||result==EPROTOTYPE||result==ECONNRESET||
		result==ENOBUFS||result==ENOMEM;
}

static void virtio_vsock_process_rx(
	virtio_vsock*vs,virtio_vsock_rx_buffer*buffer
){
	uint32_t used;
	virtio_vsock_hdr header;
	uint8_t*payload;
	size_t length;
	uint16_t type,op;
	uint64_t dst_cid,guest_cid;
	uintn_t flags;
	int r;
	used=buffer->used;
	if(used>=sizeof(header)&&used<=buffer->size){
		memcpy(&header,buffer->data,sizeof(header));
		length=virtio_le32_to_cpu(header.length);
		type=virtio_le16_to_cpu(header.type);
		op=virtio_le16_to_cpu(header.op);
		dst_cid=virtio_le64_to_cpu(header.dst_cid);
		guest_cid=virtio_vsock_guest_cid(vs);
		if(length==used-sizeof(header)&&dst_cid==guest_cid&&
			(op==VIRTIO_VSOCK_OP_RW||length==0)){
			payload=buffer->data+sizeof(header);
			if(type!=VIRTIO_VSOCK_TYPE_STREAM&&type!=VIRTIO_VSOCK_TYPE_SEQPACKET)
				r=EPROTOTYPE;
			else if(type==VIRTIO_VSOCK_TYPE_SEQPACKET&&!vs->seqpacket_allow)
				r=EPROTOTYPE;
			else r=vsock_transport_rx(
				virtio_le64_to_cpu(header.src_cid),
				virtio_le32_to_cpu(header.src_port),dst_cid,
				virtio_le32_to_cpu(header.dst_port),type,op,
				virtio_le32_to_cpu(header.flags),
				virtio_le32_to_cpu(header.buf_alloc),
				virtio_le32_to_cpu(header.fwd_cnt),payload,length
			);
			if(virtio_vsock_reply_reset_required(op,r))(void)virtio_vsock_send_frame_with_credit(
				vs,guest_cid,virtio_le64_to_cpu(header.src_cid),
				virtio_le32_to_cpu(header.dst_port),
				virtio_le32_to_cpu(header.src_port),type,VIRTIO_VSOCK_OP_RST,
				0,0,0,NULL,0,false
			);
		}
	}
	if(virtio_vsock_requeue_rx(vs,buffer)!=0){
		flags=spinlock_lock_irqsave(&vs->lock);
		vs->stopping=true;
		wait_queue_wake_all(&vs->rx_wait);
		spinlock_unlock_irqrestore(&vs->lock,flags);
	}
}

static bool virtio_vsock_rx_complete(virtio_queue*vq){
	virtio_vsock*vs=vq&&vq->vdev?vq->vdev->driver_data:NULL;
	virtio_vsock_rx_buffer*buffer;
	uint32_t used;
	uintn_t flags;
	bool handled=false;
	if(!vs)return false;
	while((buffer=virtio_queue_get_buf(vq,&used))){
		buffer->used=used;
		flags=spinlock_lock_irqsave(&vs->lock);
		list_queue_push(&vs->rx_pending,&buffer->node);
		wait_queue_wake_one(&vs->rx_wait);
		spinlock_unlock_irqrestore(&vs->lock,flags);
		handled=true;
	}
	return handled;
}

static void virtio_vsock_handle_reset(virtio_vsock*vs){
	int r;
	if((r=virtio_vsock_update_guest_cid(vs))!=0)
		log_warn("virtio-vsock: failed to update guest CID: %s",strerror(r));
	r=vsock_transport_reset(&virtio_vsock_transport,ECONNRESET);
	if(r&&r!=ENOENT)log_warn("virtio-vsock: failed to reset transport: %s",strerror(r));
}

static int virtio_vsock_rx_worker(void*arg){
	virtio_vsock*vs=arg;
	virtio_vsock_rx_buffer*buffer;
	list*node;
	uintn_t flags;
	bool reset,retry_tx;
	int r;
	for(;;){
		node=NULL;
		reset=false;
		retry_tx=false;
		r=0;
		flags=spinlock_lock_irqsave(&vs->lock);
		while(
			!vs->tx_retry_pending&&!vs->reset_pending&&
			(!vs->rx_pending.head||vs->rx_control_blocked)&&!vs->stopping
		){
			r=wait_queue_wait_guarded_irqsave(
				&vs->rx_wait,&vs->lock,&flags
			);
			if(r)break;
		}
		if(r){
			spinlock_unlock_irqrestore(&vs->lock,flags);
			return r;
		}
		if(vs->tx_retry_pending){
			vs->tx_retry_pending=false;
			retry_tx=true;
		}else if(vs->reset_pending){
			vs->reset_pending=false;
			reset=true;
		}else node=list_queue_pop(&vs->rx_pending);
		if(vs->stopping&&!retry_tx&&!reset&&!node){
			spinlock_unlock_irqrestore(&vs->lock,flags);
			return 0;
		}
		spinlock_unlock_irqrestore(&vs->lock,flags);
		if(retry_tx){
			virtio_vsock_retry_deferred_tx(vs);
			continue;
		}
		if(reset){
			virtio_vsock_handle_reset(vs);
			continue;
		}
		buffer=(virtio_vsock_rx_buffer*)(
			(uint8_t*)node- offsetof(virtio_vsock_rx_buffer,node)
		);
		virtio_vsock_process_rx(vs,buffer);
	}
}

static bool virtio_vsock_event_complete(virtio_queue*vq){
	virtio_vsock*vs=vq&&vq->vdev?vq->vdev->driver_data:NULL;
	virtio_vsock_event_buffer*event;
	uint32_t used;
	uintn_t flags;
	bool handled=false;
	if(!vs)return false;
	while((event=virtio_queue_get_buf(vq,&used))){
		handled=true;
		if(used==sizeof(virtio_vsock_event)&&
			virtio_le32_to_cpu(((virtio_vsock_event*)event->data)->id)==
			VIRTIO_VSOCK_EVENT_TRANSPORT_RESET){
			flags=spinlock_lock_irqsave(&vs->lock);
			vs->reset_pending=true;
			wait_queue_wake_one(&vs->rx_wait);
			spinlock_unlock_irqrestore(&vs->lock,flags);
		}
		if(virtio_queue_add(
			vs->eventq,&(virtio_sg){
				.addr=event->data,
				.length=event->size,
				.device_writes=true,
				.dma=event->dma,
				.dma_mapped=true,
			},1,event
		)!=0){
			flags=spinlock_lock_irqsave(&vs->lock);
			vs->stopping=true;
			wait_queue_wake_all(&vs->rx_wait);
			spinlock_unlock_irqrestore(&vs->lock,flags);
		}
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
		vs->rx[i].size=VSOCK_RX_FRAME_SIZE;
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
	uintn_t flags;
	int r;
	if(unlikely(!vdev||vdev->device_id!=VIRTIO_ID_VSOCK))RET(EINVAL);
	spinlock_lock(&virtio_vsock_active_lock);
	if(virtio_vsock_active){
		spinlock_unlock(&virtio_vsock_active_lock);
		RET(EBUSY);
	}
	spinlock_unlock(&virtio_vsock_active_lock);
	if(unlikely(!(vs=zalloc(sizeof(*vs)))))RET(ENOMEM);
	spinlock_init(&vs->lock);
	spinlock_init(&vs->tx_lock);
	INIT_WORK(&vs->tx_done_work,virtio_vsock_tx_done);
	vs->rx_wait=(wait_queue)wait_queue_initiator("virtio-vsock-rx");
	vs->callback_wait=(wait_queue)wait_queue_initiator("virtio-vsock-callback");
	vs->rx_pending=(list_queue)list_queue_initiator;
	vs->tx_pending=(list_queue)list_queue_initiator;
	vs->tx_deferred=(list_queue)list_queue_initiator;
	vs->vdev=vdev;
	vdev->driver_data=vs;
	r=virtio_negotiate_features(vdev,BIT(VIRTIO_VSOCK_F_SEQPACKET));
	if(r)goto fail;
	vs->seqpacket_allow=has_bit(vdev->features,BIT(VIRTIO_VSOCK_F_SEQPACKET));
	if((r=virtio_vsock_update_guest_cid(vs))!=0)goto fail;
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
				.dma=vs->events[i].dma,
				.dma_mapped=true,
			},1,&vs->events[i]
		);
		if(r)goto fail;
	}
	spinlock_lock(&virtio_vsock_active_lock);
	if(virtio_vsock_active){
		spinlock_unlock(&virtio_vsock_active_lock);
		r=EBUSY;
		goto fail;
	}
	virtio_vsock_active=vs;
	spinlock_unlock(&virtio_vsock_active_lock);
	if((r=vsock_transport_register(&virtio_vsock_transport))!=0){
		virtio_vsock_deactivate(vs);
		goto fail;
	}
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
	log_info("virtio-vsock: guest CID %llu",(unsigned long long)virtio_vsock_guest_cid(vs));
	return 0;
fail_registered:
	flags=spinlock_lock_irqsave(&vs->lock);
	vs->stopping=true;
	wait_queue_wake_all(&vs->rx_wait);
	spinlock_unlock_irqrestore(&vs->lock,flags);
	virtio_vsock_deactivate(vs);
	(void)vsock_transport_unregister(&virtio_vsock_transport);
	if(vs->rx_worker){
		(void)task_join(vs->rx_worker,NULL);
		vs->rx_worker=NULL;
	}
	virtio_vsock_wait_callbacks(vs);
fail:
	virtio_reset_device(vdev);
	if(vs->eventq)virtio_queue_delete(vs->eventq);
	if(vs->txq)virtio_queue_delete(vs->txq);
	if(vs->rxq)virtio_queue_delete(vs->rxq);
	cancel_work_sync(&vs->tx_done_work);
	virtio_vsock_release_pending_tx(vs);
	virtio_vsock_free_resources(vs);
	vdev->driver_data=NULL;
	free(vs);
	return r;
}

static void virtio_vsock_remove(virtio_device*vdev){
	virtio_vsock*vs=vdev?vdev->driver_data:NULL;
	uintn_t flags;
	if(!vs)return;
	flags=spinlock_lock_irqsave(&vs->lock);
	vs->stopping=true;
	wait_queue_wake_all(&vs->rx_wait);
	spinlock_unlock_irqrestore(&vs->lock,flags);
	virtio_vsock_deactivate(vs);
	(void)vsock_transport_unregister(&virtio_vsock_transport);
	if(vs->rx_worker){
		(void)task_join(vs->rx_worker,NULL);
		vs->rx_worker=NULL;
	}
	virtio_vsock_wait_callbacks(vs);
	virtio_reset_device(vdev);
	if(vs->eventq)virtio_queue_delete(vs->eventq);
	if(vs->txq)virtio_queue_delete(vs->txq);
	if(vs->rxq)virtio_queue_delete(vs->rxq);
	cancel_work_sync(&vs->tx_done_work);
	virtio_vsock_release_pending_tx(vs);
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
