/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "p9-transport-test"
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<stdlib.h>
#include<kernel/core/log.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include<kernel/virtio/virtio.h>
#include"../../fs/9p/9p/p9-private.h"

typedef struct p9_remove_probe{
	unsigned reset_calls;
	unsigned refs_at_reset;
	bool online_at_reset;
}p9_remove_probe;

static p9_remove_probe probe;
static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void p9_test_reset(virtio_device*vdev){
	p9_transport*transport=vdev->driver_data;
	probe.reset_calls++;
	probe.refs_at_reset=transport->refs;
	probe.online_at_reset=__atomic_load_n(&transport->online,__ATOMIC_ACQUIRE);
}

static const virtio_transport_ops p9_test_ops={
	.reset=p9_test_reset,
};

static uint16_t p9_test_queue_size(virtio_device*vdev,uint16_t index){
	(void)vdev,(void)index;
	return 8;
}

static int p9_test_setup_queue(
	virtio_device*vdev,uint16_t index,uint16_t size,
	dma_addr_t desc,dma_addr_t avail,dma_addr_t used
){
	(void)vdev,(void)index,(void)size,(void)desc,(void)avail,(void)used;
	return 0;
}

static task*remover;

static int p9_test_remover(void*arg){
	p9_transport_remove(arg);
	return 0;
}

// the device goes away instead of answering
static void p9_test_notify_queue(virtio_device*vdev,uint16_t index){
	(void)vdev,(void)index;
	if(remover&&task_start(remover))log_error("start the removal failed");
}

static const virtio_transport_ops p9_test_rpc_ops={
	.reset=p9_test_reset,
	.get_queue_size=p9_test_queue_size,
	.setup_queue=p9_test_setup_queue,
	.notify_queue=p9_test_notify_queue,
};

static void p9_rpc_removed_test(void){
	virtio_device vdev={.ops=&p9_test_rpc_ops,.features=BIT(VIRTIO_F_VERSION_1)};
	uint8_t request[11]={sizeof(request),0,0,0,P9_TCLUNK},response[16];
	p9_transport*transport=zalloc(sizeof(*transport));
	size_t length=1;
	int r;
	if(!check(transport!=NULL,"allocate a 9p transport"))return;
	mutex_init(&transport->rpc_lock,"p9-test-rpc");
	spinlock_init(&transport->active_lock);
	transport->online=true;
	vdev.driver_data=transport;
	transport->vq=virtio_queue_create(&vdev,0,8);
	remover=task_create_kernel_ex("p9-remove-test",p9_test_remover,&vdev,TASK_PRIORITY_DEFAULT,false);
	if(!check(transport->vq&&remover,"prepare a 9p queue and its removal")){
		if(transport->vq)virtio_queue_delete(transport->vq);
		if(remover)task_free(remover);
		free(transport);
		return;
	}
	// the removal frees it
	r=p9_rpc(transport,request,sizeof(request),response,sizeof(response),&length);
	check(r==ENODEV&&!length,"a 9p request fails if its device goes away before the answer");
	while(task_join(remover,NULL)==EINTR);
	remover=NULL;
}

static int p9_transport_self_test(void){
	virtio_device vdev={
		.ops=&p9_test_ops,
	};
	p9_transport*transport=zalloc(sizeof(*transport));
	if(!transport)return ENOMEM;
	mutex_init(&transport->rpc_lock,"p9-test-rpc");
	spinlock_init(&transport->active_lock);
	transport->online=true;
	vdev.driver_data=transport;
	probe=(p9_remove_probe){0};
	passed=failed=0;
	p9_transport_remove(&vdev);
	check(probe.reset_calls==1,"9p removal resets the device once");
	check(probe.refs_at_reset>0,"9p removal owns a teardown reference through reset");
	check(!probe.online_at_reset,"9p removal publishes the offline state before reset");
	p9_rpc_removed_test();
	log_info("9p transport self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	p9_transport,"p9-transport","virtio-9p teardown lifetime",p9_transport_self_test,
	SELFTEST_DEFAULT
);
