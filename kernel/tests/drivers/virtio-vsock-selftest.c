/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * VirtIO vsock wire-format self test.
 */

#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<vm_sockets.h>
#include<sys/socket.h>
#include<platform.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/cache.h>
#include<kernel/mm/memory.h>
#include<kernel/net/socket.h>
#include<kernel/net/vsock.h>
#include<kernel/task/task.h>
#include<kernel/virtio/virtio.h>
#include<kernel/virtio/virtio-internal.h>
#include"../../drivers/net/virtio/virtio-vsock-protocol.h"

#define TEST_QUEUES 3U
#define TEST_QUEUE_SIZE 8U
#define TEST_TX_QUEUE 1U
#define TEST_GUEST_CID 77U

typedef struct vsock_fake_queue{
	struct virtio_vring_avail*avail;
	struct virtio_vring_used*used;
	uint16_t used_idx;
}vsock_fake_queue;

typedef struct vsock_fake_device{
	virtio_device vdev;
	uint8_t status;
	vsock_fake_queue queue[TEST_QUEUES];
	bool interrupted;
}vsock_fake_device;

static uint8_t fake_get_status(virtio_device*vdev){
	return ((vsock_fake_device*)vdev)->status;
}

static void fake_set_status(virtio_device*vdev,uint8_t status){
	((vsock_fake_device*)vdev)->status=status;
}

static uint64_t fake_get_features(virtio_device*vdev){
	(void)vdev;
	return BIT(VIRTIO_F_VERSION_1);
}

static int fake_set_features(virtio_device*vdev,uint64_t features){
	(void)vdev,(void)features;
	return 0;
}

static uint16_t fake_get_queue_size(virtio_device*vdev,uint16_t index){
	(void)vdev;
	return index<TEST_QUEUES?TEST_QUEUE_SIZE:0;
}

static int fake_setup_queue(
	virtio_device*vdev,uint16_t index,uint16_t size,
	dma_addr_t desc,dma_addr_t avail,dma_addr_t used
){
	vsock_fake_queue*queue=&((vsock_fake_device*)vdev)->queue[index];
	uintn_t avail_virt=mm_phys_to_virt((uintn_t)avail);
	uintn_t used_virt=mm_phys_to_virt((uintn_t)used);
	(void)size,(void)desc;
	if(avail_virt==UINTN_MAX||used_virt==UINTN_MAX)RET(EFAULT);
	queue->avail=(void*)avail_virt;
	queue->used=(void*)used_virt;
	return 0;
}

static void fake_del_queue(virtio_device*vdev,uint16_t index){
	((vsock_fake_device*)vdev)->queue[index]=(vsock_fake_queue){0};
}

static void fake_notify_queue(virtio_device*vdev,uint16_t index){
	(void)vdev,(void)index;
}

static int fake_read_config(virtio_device*vdev,size_t off,void*buffer,size_t length){
	virtio_vsock_config config={.guest_cid=virtio_cpu_to_le64(TEST_GUEST_CID)};
	(void)vdev;
	if(off>sizeof(config)||length>sizeof(config)-off)RET(EINVAL);
	memcpy(buffer,(uint8_t*)&config+off,length);
	return 0;
}

static const virtio_transport_ops fake_ops={
	.get_status=fake_get_status,
	.set_status=fake_set_status,
	.get_features=fake_get_features,
	.set_features=fake_set_features,
	.get_queue_size=fake_get_queue_size,
	.setup_queue=fake_setup_queue,
	.del_queue=fake_del_queue,
	.notify_queue=fake_notify_queue,
	.read_config=fake_read_config,
};

static void fake_interrupt(void*arg){
	vsock_fake_device*fake=arg;
	fake->interrupted=virtio_interrupt_queues(&fake->vdev);
}

/* The device finishes the connection request while the transport list is locked on this CPU. */
static int virtio_vsock_tx_interrupt_test(void){
	vsock_fake_device*fake=zalloc(sizeof(*fake));
	vsock_fake_queue*tx;
	socket_address address={.length=sizeof(sockaddr_vm)};
	sockaddr_vm remote={.svm_family=AF_VSOCK,.svm_cid=VMADDR_CID_HOST,.svm_port=5000U};
	file*client=NULL;
	int failed=0,r;
	if(!fake)return 1;
	fake->vdev.ops=&fake_ops;
	fake->vdev.device_id=VIRTIO_ID_VSOCK;
	fake->vdev.vendor_id=0x554d4551;
	r=virtio_register_device(&fake->vdev);
	tx=&fake->queue[TEST_TX_QUEUE];
	if(r||!tx->used){
		if(!r)(void)virtio_unregister_device(&fake->vdev);
		free(fake);
		if(r==EBUSY&&vsock_transport_online()){
			log_info("virtio-vsock selftest: a real transport is active, interrupt test skipped");
			return 0;
		}
		log_error("virtio-vsock selftest: cannot probe the test device: %d",r);
		return 1;
	}
	memcpy(address.data,&remote,sizeof(remote));
	r=socket_create_file(AF_VSOCK,SOCK_STREAM|SOCK_NONBLOCK,0,&client);
	if(!r)r=socket_connect(socket_from_file(client),&address,SOCK_NONBLOCK);
	if(r!=EINPROGRESS||virtio_le16_to_cpu(tx->avail->idx)!=1U){
		log_error("virtio-vsock selftest: no connection request was sent: %d",r);
		failed++;
		goto done;
	}
	unsigned before=vsock_test_tx_complete_count();
	tx->used->ring[0].id=virtio_cpu_to_le32(virtio_le16_to_cpu(tx->avail->ring[0]));
	tx->used->ring[0].len=0;
	mem_barrier();
	tx->used->idx=virtio_cpu_to_le16(++tx->used_idx);
	cache_wb_data(tx->used,sizeof(*tx->used)+TEST_QUEUE_SIZE*sizeof(tx->used->ring[0]));
	log_info("virtio-vsock selftest: transmit interrupt with the transport list locked");
	selftest_watchdog_arm(selftest_wait_budget());
	vsock_test_transport_locked(fake_interrupt,fake);
	if(!fake->interrupted){
		log_error("virtio-vsock selftest: the interrupt found no completed frame");
		failed++;
	}
	selftest_wait_while(vsock_test_tx_complete_count()==before)task_msleep(1);
	selftest_watchdog_disarm();
done:
	if(client)file_unref(client);
	(void)virtio_unregister_device(&fake->vdev);
	free(fake);
	return failed;
}

static int virtio_vsock_selftest(void){
	virtio_vsock_hdr connection={
		.src_cid=virtio_cpu_to_le64(3U),
		.dst_cid=virtio_cpu_to_le64(42U),
		.src_port=virtio_cpu_to_le32(5000U),
		.dst_port=virtio_cpu_to_le32(6000U),
		.type=virtio_cpu_to_le16(VIRTIO_VSOCK_TYPE_STREAM),
	};
	int failed=0;
#define check(_condition,_message) do{ \
	if(!(_condition)){ \
		failed++; \
		log_error("virtio-vsock selftest: %s",(_message)); \
	} \
}while(0)
	check(
		sizeof(virtio_vsock_config)==8&&
		offsetof(virtio_vsock_config,guest_cid)==0,
		"configuration ABI"
	);
	check(
		sizeof(virtio_vsock_hdr)==44&&
		offsetof(virtio_vsock_hdr,src_port)==16&&
		offsetof(virtio_vsock_hdr,dst_port)==20&&
		offsetof(virtio_vsock_hdr,type)==28&&
		offsetof(virtio_vsock_hdr,op)==30,
		"packet header ABI"
	);
	check(
		VIRTIO_VSOCK_MAX_PKT_BUF_SIZE==64U*1024U&&
		VIRTIO_VSOCK_MAX_PKT_BUF_SIZE+sizeof(virtio_vsock_hdr)==65580U,
		"maximum packet payload size"
	);
	check(
		VIRTIO_ID_VSOCK==19U&&
		VIRTIO_VSOCK_TYPE_STREAM==1U&&
		VIRTIO_VSOCK_TYPE_SEQPACKET==2U&&
		VIRTIO_VSOCK_OP_REQUEST==1U&&
		VIRTIO_VSOCK_OP_RESPONSE==2U&&
		VIRTIO_VSOCK_OP_RST==3U&&
		VIRTIO_VSOCK_OP_SHUTDOWN==4U&&
		VIRTIO_VSOCK_OP_RW==5U,
		"protocol identifiers"
	);
	check(
		VIRTIO_VSOCK_OP_CREDIT_UPDATE==6U&&
		VIRTIO_VSOCK_OP_CREDIT_REQUEST==7U,
		"credit operation identifiers"
	);
	check(
		VIRTIO_VSOCK_SHUTDOWN_RCV==1U&&
		VIRTIO_VSOCK_SHUTDOWN_SEND==2U&&
		VIRTIO_VSOCK_SEQ_EOM==1U&&
		VIRTIO_VSOCK_SEQ_EOR==2U&&
		VSOCK_TRANSPORT_SEQ_EOM==VIRTIO_VSOCK_SEQ_EOM&&
		VSOCK_TRANSPORT_SEQ_EOR==VIRTIO_VSOCK_SEQ_EOR,
		"operation flags"
	);
	check(
		sizeof(virtio_vsock_event)==4U&&
		VIRTIO_VSOCK_EVENT_TRANSPORT_RESET==0U,
		"transport reset event ABI"
	);
	check(
		!virtio_vsock_reply_reset_required(VIRTIO_VSOCK_OP_RST,ENOENT)&&
		virtio_vsock_reply_reset_required(VIRTIO_VSOCK_OP_RW,ENOENT)&&
		virtio_vsock_reply_reset_required(VIRTIO_VSOCK_OP_RW,EPROTO)&&
		virtio_vsock_reply_reset_required(VIRTIO_VSOCK_OP_RW,EPROTOTYPE)&&
		virtio_vsock_reply_reset_required(VIRTIO_VSOCK_OP_REQUEST,EAGAIN)&&
		virtio_vsock_reply_reset_required(VIRTIO_VSOCK_OP_RW,ENOBUFS)&&
		!virtio_vsock_reply_reset_required(VIRTIO_VSOCK_OP_CREDIT_REQUEST,EAGAIN)&&
		!virtio_vsock_reply_reset_required(VIRTIO_VSOCK_OP_RW,0),
		"reset reply policy"
	);
	check(
		virtio_vsock_tx_defer_required(VIRTIO_VSOCK_OP_REQUEST,ENOSPC)&&
		virtio_vsock_tx_defer_required(VIRTIO_VSOCK_OP_RESPONSE,ENOSPC)&&
		virtio_vsock_tx_defer_required(VIRTIO_VSOCK_OP_RST,ENOSPC)&&
		virtio_vsock_tx_defer_required(VIRTIO_VSOCK_OP_SHUTDOWN,ENOSPC)&&
		virtio_vsock_tx_defer_required(VIRTIO_VSOCK_OP_CREDIT_UPDATE,ENOSPC)&&
		virtio_vsock_tx_defer_required(VIRTIO_VSOCK_OP_CREDIT_REQUEST,ENOSPC)&&
		!virtio_vsock_tx_defer_required(VIRTIO_VSOCK_OP_RW,ENOSPC)&&
		!virtio_vsock_tx_defer_required(VIRTIO_VSOCK_OP_RST,EFAULT),
		"control frame retry policy"
	);
	check(
		virtio_vsock_tx_retry_retains(ENOSPC)&&
		virtio_vsock_tx_retry_retains(EFAULT)&&
		!virtio_vsock_tx_retry_retains(0),
		"queued control retry ownership"
	);
	check(
		virtio_vsock_header_matches(
			&connection,3U,5000U,42U,6000U,VIRTIO_VSOCK_TYPE_STREAM
		)&&!virtio_vsock_header_matches(
			&connection,3U,5000U,42U,6001U,VIRTIO_VSOCK_TYPE_STREAM
		)&&!virtio_vsock_header_matches(
			&connection,3U,5000U,42U,6000U,VIRTIO_VSOCK_TYPE_SEQPACKET
		),
		"queued connection frame matching"
	);
	check(
		sizeof(sockaddr_vm)==sizeof(struct sockaddr)&&
		offsetof(sockaddr_vm,svm_port)==4&&
		offsetof(sockaddr_vm,svm_cid)==8&&
		offsetof(sockaddr_vm,svm_flags)==12,
		"userspace address ABI"
	);
#undef check
	failed+=virtio_vsock_tx_interrupt_test();
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	virtio_vsock,"virtio-vsock","VirtIO vsock wire-format self test",
	virtio_vsock_selftest,SELFTEST_DEFAULT
);
