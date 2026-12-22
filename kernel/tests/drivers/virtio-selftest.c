/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * VirtIO self tests
 */

#define TAG "virtio-test"
#include<defines.h>
#include<kernel/tests/selftest.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<kernel/virtio/virtio.h>
#include"virtio-selftest.h"
#include<kernel/virtio/virtio-internal.h>

struct test_transport{
	virtio_device vdev;
	uint64_t features;
	uint64_t driver_features;
	uint8_t status;
	uint16_t qsize;
	bool queue_ready;
	bool notified;
	bool callback_called;
	bool callback_during_poll;
	void*poll_cookie;
	void*completed;
	uint32_t completed_length;
	struct virtio_vring_desc*desc;
	struct virtio_vring_avail*avail;
	struct virtio_vring_used*used;
};

static uint8_t test_get_status(virtio_device*vdev){
	return ((struct test_transport*)vdev)->status;
}

static void test_set_status(virtio_device*vdev,uint8_t status){
	((struct test_transport*)vdev)->status=status;
}

static uint64_t test_get_features(virtio_device*vdev){
	return ((struct test_transport*)vdev)->features;
}

static int test_set_features(virtio_device*vdev,uint64_t features){
	((struct test_transport*)vdev)->driver_features=features;
	return 0;
}

static uint16_t test_get_queue_size(virtio_device*vdev,uint16_t index){
	(void)index;
	return ((struct test_transport*)vdev)->qsize;
}

static int test_setup_queue(
	virtio_device*vdev,uint16_t index,uint16_t size,
	dma_addr_t desc,dma_addr_t avail,dma_addr_t used
){
	struct test_transport*t=(struct test_transport*)vdev;
	uintn_t desc_virt,avail_virt,used_virt;
	(void)index;
	if(!size||size>t->qsize)RET(EINVAL);
	desc_virt=mm_phys_to_virt((uintn_t)desc);
	avail_virt=mm_phys_to_virt((uintn_t)avail);
	used_virt=mm_phys_to_virt((uintn_t)used);
	if(desc_virt==UINTN_MAX||avail_virt==UINTN_MAX||used_virt==UINTN_MAX)
		RET(EFAULT);
	t->desc=(void*)desc_virt;
	t->avail=(void*)avail_virt;
	t->used=(void*)used_virt;
	t->queue_ready=true;
	return 0;
}

static void test_del_queue(virtio_device*vdev,uint16_t index){
	(void)index;
	((struct test_transport*)vdev)->queue_ready=false;
}

static void test_notify_queue(virtio_device*vdev,uint16_t index){
	virtio_queue*vq;
	((struct test_transport*)vdev)->notified=true;
	for(vq=vdev->queues;vq&&vq->index!=index;vq=vq->next);
	if(vq&&vq->callback)vq->callback(vq);
}

static void test_reset(virtio_device*vdev){
	((struct test_transport*)vdev)->status=0;
}

static bool test_callback(virtio_queue*vq){
	struct test_transport*t=vq&&vq->vdev?(struct test_transport*)vq->vdev:NULL;
	if(!t)return false;
	t->callback_called=true;
	return true;
}

static bool test_notify_callback(virtio_queue*vq){
	struct test_transport*t=vq&&vq->vdev?(struct test_transport*)vq->vdev:NULL;
	uint32_t length=0;
	if(!t)return false;
	t->callback_called=true;
	t->completed=virtio_queue_get_buf(vq,&length);
	t->completed_length=length;
	return t->completed!=NULL;
}

static bool test_poll_callback(virtio_queue*vq){
	struct test_transport*t=vq&&vq->vdev?(struct test_transport*)vq->vdev:NULL;
	uint32_t length=0;
	if(!t)return false;
	t->callback_during_poll=true;
	t->poll_cookie=virtio_queue_get_buf(vq,&length);
	return t->poll_cookie!=NULL;
}

static const virtio_transport_ops test_ops={
	.get_status=test_get_status,
	.set_status=test_set_status,
	.get_features=test_get_features,
	.set_features=test_set_features,
	.get_queue_size=test_get_queue_size,
	.setup_queue=test_setup_queue,
	.del_queue=test_del_queue,
	.notify_queue=test_notify_queue,
	.reset=test_reset,
};

static int virtio_selftest(void){
	struct test_transport t={0};
	virtio_queue*vq;
	// zeroed: an entry not marked dma_mapped is mapped by the queue itself
	virtio_sg sg[2]={0};
	uint8_t out[16],in[32];
	uint32_t len=0;
	void*cookie=(void*)0x1234;
	int failed=0;
	#define check(c) do{ \
		if(!(c)){ \
			failed++; \
			log_error("FAIL: %s",#c); \
		} \
	}while(0)
	t.features=BIT(VIRTIO_F_VERSION_1)|BIT(1)|BIT(5);
	t.qsize=16;
	t.vdev.ops=&test_ops;
	/* Do not bind this transport-core fixture to a real device driver. */
	t.vdev.device_id=0xfffe;
	t.vdev.vendor_id=0x12345678;
	check(virtio_register_device(&t.vdev)==0);
	check((t.status&(VIRTIO_STATUS_ACKNOWLEDGE|VIRTIO_STATUS_DRIVER))==(VIRTIO_STATUS_ACKNOWLEDGE|VIRTIO_STATUS_DRIVER));
	check(virtio_interrupt_begin(&t.vdev));
	virtio_interrupt_end(&t.vdev);
	check(virtio_negotiate_features(&t.vdev,BIT(5))==0);
	check((t.driver_features&(BIT(VIRTIO_F_VERSION_1)|BIT(5)))==(BIT(VIRTIO_F_VERSION_1)|BIT(5)));
	vq=virtio_queue_create(&t.vdev,0,16);
	check(vq&&t.queue_ready);
	if(vq){
		memzero(out,sizeof(out));
		memzero(in,sizeof(in));
		sg[0].addr=out,sg[0].length=sizeof(out),sg[0].device_writes=false;
		sg[0].dma=(dma_addr_t)mm_virt_to_phys((uintn_t)out),sg[0].dma_mapped=true;
		sg[1].addr=in,sg[1].length=sizeof(in),sg[1].device_writes=true;
		check(virtio_queue_add(vq,sg,2,cookie)==0);
		check(virtio_queue_num_free(vq)==14);
		check(virtio_le16_to_cpu(t.avail->idx)==1);
		t.used->flags=virtio_cpu_to_le16(VIRTIO_USED_F_NO_NOTIFY);
		t.notified=false;
		check(virtio_queue_kick(vq)&&t.notified);
		t.used->flags=0;
		check(virtio_queue_kick(vq)&&t.notified);
		check(!t.callback_called);
		virtio_queue_set_callback(vq,test_callback);
		t.used->ring[0].id=t.avail->ring[0];
		t.used->ring[0].len=virtio_cpu_to_le32(sizeof(in));
		t.used->idx=virtio_cpu_to_le16(1);
		check(virtio_queue_interrupt(vq)&&t.callback_called);
		check(virtio_queue_get_buf(vq,&len)==cookie&&len==sizeof(in));
		check(virtio_queue_num_free(vq)==16);
		check(virtio_queue_add(vq,sg,2,cookie)==0);
		t.used->ring[1].id=t.avail->ring[1];
		t.used->ring[1].len=0;
		t.used->idx=virtio_cpu_to_le16(2);
		check(virtio_queue_get_buf(vq,&len)==cookie);
		check(virtio_queue_num_free(vq)==16);

		/*
		 * A transport may complete synchronously while notifying.  The
		 * callback must be able to inspect the queue without taking the
		 * same lock again.
		 */
		t.callback_called=false;
		virtio_queue_set_callback(vq,test_notify_callback);
		check(virtio_queue_add(vq,sg,2,cookie)==0);
		t.used->ring[2].id=t.avail->ring[2];
		t.used->ring[2].len=virtio_cpu_to_le32(sizeof(in));
		t.used->idx=virtio_cpu_to_le16(3);
		t.notified=false;
		t.completed=NULL,t.completed_length=0;
		check(virtio_queue_kick(vq)&&t.notified&&t.callback_called);
		check(t.completed==cookie&&t.completed_length==sizeof(in));
		check(virtio_queue_num_free(vq)==16);

		/*
		 * Boot-time consumers poll while the transport may unmask and
		 * consume the same used buffer.  The callback result must be
		 * retained and returned to the poller.
		 */
		t.callback_during_poll=false;
		t.poll_cookie=NULL;
		virtio_queue_set_callback(vq,test_poll_callback);
		check(virtio_queue_add(vq,sg,2,cookie)==0);
		t.used->ring[3].id=t.avail->ring[3];
		t.used->ring[3].len=0;
		t.used->idx=virtio_cpu_to_le16(4);
		t.notified=false;
		check(virtio_queue_kick(vq)&&t.notified&&t.callback_during_poll);
		check(t.poll_cookie==cookie);
		check(virtio_queue_add(vq,sg,2,cookie)==0);
		{
			uint16_t head=virtio_le16_to_cpu(t.avail->ring[4]);
			t.desc[head].flags=virtio_cpu_to_le16(VIRTIO_DESC_F_NEXT);
			t.desc[head].next=virtio_cpu_to_le16(head);
			t.used->ring[4].id=virtio_cpu_to_le32(head);
			t.used->ring[4].len=virtio_cpu_to_le32(UINT32_MAX);
			t.used->idx=virtio_cpu_to_le16(5);
			check(virtio_queue_get_buf(vq,&len)==cookie&&
				len==sizeof(in)&&virtio_queue_num_free(vq)==16);
		}
		{
			virtio_sg fail_sg[2]={sg[0],{
				.addr=out,.length=sizeof(out),.device_writes=true,
				.dma=UINT64_MAX,.dma_mapped=true,
			}};
			check(virtio_queue_add(vq,fail_sg,2,cookie)==EFAULT&&
				virtio_queue_num_free(vq)==16);
		}
		check(virtio_queue_add(vq,sg,2,cookie)==0);
		{
			uint16_t head=virtio_le16_to_cpu(t.avail->ring[5]);
			t.used->ring[5].id=virtio_cpu_to_le32(UINT32_C(0x10000)|head);
			t.used->ring[5].len=0;
			t.used->idx=virtio_cpu_to_le16(6);
			check(virtio_queue_get_buf(vq,&len)==NULL&&
				virtio_queue_num_free(vq)==14);
			t.used->ring[5].id = virtio_cpu_to_le32(head);
			check(virtio_queue_is_broken(vq)&&
				virtio_queue_get_buf(vq,&len)==NULL&&
				virtio_queue_num_free(vq)==14);
			check(virtio_queue_is_broken(vq)&&
				virtio_queue_get_buf(vq,&len)==NULL&&
				virtio_queue_num_free(vq)==14);
		}
		check(virtio_queue_detach_unused(vq)==cookie&&
			virtio_queue_num_free(vq)==16);
		check(!virtio_queue_detach_unused(vq)&&
			virtio_queue_add(vq,sg,2,cookie)==ENOSPC);
		virtio_queue_delete(vq);
		check(!t.queue_ready);
	}
	virtio_unregister_device(&t.vdev);
	check(!virtio_interrupt_begin(&t.vdev));
	check(virtio_net_selftest()==0);
	check(virtio_pci_transport_selftest()==0);
	check(virtio_pci_notify_selftest()==0);
	if(failed)log_error("VirtIO self-test: %d failures",failed);
	else log_info("VirtIO self-test: all checks passed");
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(virtio,"virtio","VirtIO self test",virtio_selftest,SELFTEST_DEFAULT);
