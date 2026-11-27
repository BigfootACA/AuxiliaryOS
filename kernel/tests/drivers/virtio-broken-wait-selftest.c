/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "virtio-broken-wait-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/tests/selftest.h>
#include<kernel/virtio/virtio.h>
#include<kernel/virtio/virtio-internal.h>
#include"../../drivers/serial/virtio-console/virtio-console.h"

typedef struct broken_wait_transport{
	virtio_device vdev;
	uint16_t queue_size;
	bool queue_ready;
	struct virtio_vring_desc*desc;
	struct virtio_vring_avail*avail;
	struct virtio_vring_used*used;
	completion*wakeup;
}broken_wait_transport;

static uint8_t broken_wait_status(virtio_device*vdev){
	return vdev->status;
}

static void broken_wait_set_status(virtio_device*vdev,uint8_t status){
	vdev->status=status;
}

static uint64_t broken_wait_features(virtio_device*vdev){
	(void)vdev;
	return BIT(VIRTIO_F_VERSION_1);
}

static int broken_wait_set_features(virtio_device*vdev,uint64_t features){
	vdev->features=features;
	return 0;
}

static uint16_t broken_wait_queue_size(virtio_device*vdev,uint16_t index){
	broken_wait_transport*t=(broken_wait_transport*)vdev;
	(void)index;
	return t->queue_size;
}

static int broken_wait_setup_queue(
	virtio_device*vdev,uint16_t index,uint16_t size,
	dma_addr_t desc,dma_addr_t avail,dma_addr_t used
){
	broken_wait_transport*t=(broken_wait_transport*)vdev;
	(void)index;
	if(!size||size>t->queue_size)return EINVAL;
	t->desc=(void*)mm_phys_to_virt((uintn_t)desc);
	t->avail=(void*)mm_phys_to_virt((uintn_t)avail);
	t->used=(void*)mm_phys_to_virt((uintn_t)used);
	if((uintn_t)t->desc==UINTN_MAX||
		(uintn_t)t->avail==UINTN_MAX||
		(uintn_t)t->used==UINTN_MAX)return EFAULT;
	t->queue_ready=true;
	return 0;
}

static void broken_wait_delete_queue(virtio_device*vdev,uint16_t index){
	broken_wait_transport*t=(broken_wait_transport*)vdev;
	(void)index;
	t->queue_ready=false;
}

static void broken_wait_notify_queue(virtio_device*vdev,uint16_t index){
	(void)vdev;
	(void)index;
}

static void broken_wait_reset(virtio_device*vdev){
	vdev->status=0;
}

static bool broken_wait_callback(virtio_queue*vq){
	broken_wait_transport*t=vq&&vq->vdev?(broken_wait_transport*)vq->vdev:NULL;
	if(!t)return false;
	if(t->wakeup)complete_all(t->wakeup);
	return true;
}

static const virtio_transport_ops broken_wait_ops={
	.get_status=broken_wait_status,
	.set_status=broken_wait_set_status,
	.get_features=broken_wait_features,
	.set_features=broken_wait_set_features,
	.get_queue_size=broken_wait_queue_size,
	.setup_queue=broken_wait_setup_queue,
	.del_queue=broken_wait_delete_queue,
	.notify_queue=broken_wait_notify_queue,
	.reset=broken_wait_reset,
};

typedef struct broken_wait_call{
	virtio_console_controller controller;
	completion entered;
	completion done;
	virtio_queue*queue;
	void*expected;
	int result;
	uint32_t used;
}broken_wait_call;

static int broken_wait_worker(void*arg){
	broken_wait_call*call=arg;
	complete(&call->entered);
	call->result=virtio_console_wait_used(
		&call->controller,call->queue,&call->controller.receive_event,
		call->expected,&call->used
	);
	complete(&call->done);
	return 0;
}

static int broken_wait_selftest(void){
	broken_wait_transport transport={.queue_size=8};
	virtio_sg sg;
	virtio_queue*queue=NULL;
	broken_wait_call call={0};
	uint8_t data[8]={0};
	task*worker=NULL;
	uint32_t used=0;
	int failed=0,passed=0;
#define check(condition,message) do{ \
	if(!(condition)){failed++;log_error("FAIL: %s",message);} \
	else passed++; \
}while(0)
	transport.vdev.ops=&broken_wait_ops;
	transport.vdev.device_id=0xfffd;
	transport.vdev.vendor_id=0x12345678;
	check(!virtio_register_device(&transport.vdev),"register the broken-queue transport");
	queue=virtio_queue_create(&transport.vdev,0,8);
	check(queue&&transport.queue_ready,"create the queue used by the waiting caller");
	if(!queue)goto out;
	virtio_queue_set_callback(queue,broken_wait_callback);
	sg=(virtio_sg){
		.addr=data,
		.length=sizeof(data),
		.dma=(dma_addr_t)mm_virt_to_phys((uintn_t)data),
		.dma_mapped=true,
	};
	check(!virtio_queue_add(queue,&sg,1,&call),"post a response buffer");
	call.queue=queue;
	call.expected=&call;
	call.entered=completion_initiator("virtio-broken-wait-entered");
	call.done=completion_initiator("virtio-broken-wait-done");
	call.controller.receive_event=completion_initiator("virtio-broken-wait-event");
	transport.wakeup=&call.controller.receive_event;
	worker=task_create_kernel_ex(
		"virtio-broken-wait",broken_wait_worker,&call,
		TASK_PRIORITY_DEFAULT,false
	);
	check(worker&&!task_start(worker),"start a caller waiting for a response");
	if(worker){
		check(!wait_for_completion_timeout(&call.entered,100),"enter the blocking wait");
		transport.used->ring[0].id=virtio_cpu_to_le32(UINT32_MAX);
		transport.used->ring[0].len=0;
		transport.used->idx=virtio_cpu_to_le16(1);
		check(!virtio_queue_get_buf(queue,&used),"reject the malformed used descriptor");
		if(wait_for_completion_timeout(&call.done,100)==ETIMEDOUT){
			call.controller.stopping=true;
			complete_all(&call.controller.receive_event);
		}
		check(!task_join(worker,NULL)&&call.result==EIO,
			"wake every blocked caller and return EIO for a broken queue");
		worker=NULL;
	}
out:
	transport.wakeup=NULL;
	if(worker){
		call.controller.stopping=true;
		complete_all(&call.controller.receive_event);
		(void)task_join(worker,NULL);
	}
	if(queue)virtio_queue_delete(queue);
	(void)virtio_unregister_device(&transport.vdev);
	if(failed)log_error("VirtIO broken wait self-test: %d failures",failed);
	else log_info("VirtIO broken wait self-test: %d passed, 0 failed",passed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	virtio_broken_wait,"virtio-broken-wait",
	"VirtIO broken queue wakes blocked callers",broken_wait_selftest,
	SELFTEST_DEFAULT
);
