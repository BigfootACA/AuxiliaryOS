/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "virtio-broken-wait-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<kernel/storage/block.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/tests/selftest.h>
#include<kernel/virtio/virtio.h>
#include<kernel/virtio/virtio-internal.h>
#include<kernel/storage/virtio-block-test.h>
#include"../../drivers/serial/virtio-console/virtio-console.h"

typedef struct broken_wait_transport{
	virtio_device vdev;
	uint16_t queue_size;
	bool queue_ready;
	struct virtio_vring_desc*desc;
	struct virtio_vring_avail*avail;
	struct virtio_vring_used*used;
	virtio_queue*queue;
	completion*wakeup[2];
	spinlock driver_lock;
	completion callback_done;
	completion probe_started;
	completion probe_done;
	task*probe_task;
	uint32_t probe_used;
	int probe_result;
	bool callback_called;
	bool callback_lock_busy;
	completion*kicked;
	bool break_on_kick;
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
	broken_wait_transport*t=(broken_wait_transport*)vdev;
	(void)index;
	if(t->break_on_kick&&t->used){
		t->used->ring[0].id=virtio_cpu_to_le32(UINT32_MAX);
		t->used->ring[0].len=0;
		t->used->idx=virtio_cpu_to_le16(1);
	}
	if(t->kicked)complete(t->kicked);
}

static void broken_wait_reset(virtio_device*vdev){
	vdev->status=0;
}

static bool broken_wait_callback(virtio_queue*vq){
	broken_wait_transport*t=vq&&vq->vdev?(broken_wait_transport*)vq->vdev:NULL;
	if(!t)return false;
	t->callback_lock_busy=spinlock_trylock(&t->driver_lock)!=0;
	t->callback_called=true;
	if(!t->callback_lock_busy)spinlock_unlock(&t->driver_lock);
	complete(&t->callback_done);
	for(unsigned i=0;i<2;i++)if(t->wakeup[i])complete_all(t->wakeup[i]);
	return true;
}

static int broken_wait_probe(void*arg){
	broken_wait_transport*t=arg;
	spinlock_lock(&t->driver_lock);
	complete(&t->probe_started);
	t->probe_result=virtio_queue_get_buf(t->queue,&t->probe_used)?EIO:0;
	spinlock_unlock(&t->driver_lock);
	complete(&t->probe_done);
	return 0;
}

static bool broken_wait_irq_drain(virtio_queue*queue){
	unsigned attempts=0;
	virtio_queue_disable_cb(queue);
	while(!virtio_queue_enable_cb(queue)&&attempts++<8);
	return attempts<8;
}

static int broken_wait_early_poll(virtio_queue*queue){
	uint32_t used;
	virtio_queue_disable_cb(queue);
	for(unsigned attempts=0;attempts<8;attempts++){
		if(virtio_queue_get_buf(queue,&used))return 0;
		if(virtio_queue_enable_cb(queue))return EIO;
	}
	return ETIMEDOUT;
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

struct broken_wait_vblk_call{
	virtio_queue*queue;
	bio request;
	bio_vec vector;
	uint8_t data[512];
	completion done;
	int result;
	bool polling;
};

struct broken_wait_irq_call{
	virtio_queue*queue;
	completion done;
	bool result;
};

static int broken_wait_vblk_worker(void*arg){
	struct broken_wait_vblk_call*call=arg;
	call->result=virtio_blk_submit_selftest(call->queue,&call->request,call->polling);
	complete(&call->done);
	return 0;
}

static int broken_wait_irq_worker(void*arg){
	struct broken_wait_irq_call*call=arg;
	call->result=virtio_queue_interrupt(call->queue);
	complete(&call->done);
	return 0;
}

static void broken_wait_check(bool good,const char*message,int*failed,int*passed){
	if(good)(*passed)++;
	else{
		(*failed)++;
		log_error("FAIL: %s",message);
	}
}

static void broken_wait_transport_init(broken_wait_transport*t,uint32_t id){
	t->queue_size=8;
	t->vdev.ops=&broken_wait_ops;
	t->vdev.device_id=id;
	t->vdev.vendor_id=0x12345678;
	spinlock_init(&t->driver_lock);
}

static bool broken_wait_vblk_irq_case(
	broken_wait_transport*t,int*failed,int*passed
){
	completion kicked=completion_initiator("virtio-blk-irq-kicked");
	struct broken_wait_vblk_call*submit=zalloc(sizeof(*submit));
	struct broken_wait_irq_call*interrupt=zalloc(sizeof(*interrupt));
	task*submit_task=NULL;
	task*interrupt_task=NULL;
	bool stuck=false;
	if(!submit||!interrupt){
		broken_wait_check(false,"allocate production virtio-blk IRQ fixture",failed,passed);
		free(submit),free(interrupt);
		return false;
	}
	t->kicked=&kicked;
	submit->queue=t->queue;
	submit->vector=(bio_vec){.data=submit->data,.len=sizeof(submit->data)};
	submit->request=(bio){
		.op=BIO_READ,.vecs=&submit->vector,.vec_count=1,.bytes=sizeof(submit->data),
	};
	submit->done=completion_initiator("virtio-blk-irq-submit-done");
	submit_task=task_create_kernel_ex(
		"virtio-blk-irq-submit",broken_wait_vblk_worker,submit,
		TASK_PRIORITY_DEFAULT,false
	);
	broken_wait_check(submit_task&&!task_start(submit_task),
		"start production virtio-blk IRQ submit",failed,passed);
	if(!submit_task)goto out;
	if(wait_for_completion_timeout(&kicked,100)==ETIMEDOUT){
		broken_wait_check(false,"production virtio-blk IRQ submit was not kicked",
			failed,passed);
		goto out;
	}
	t->used->ring[0].id=virtio_cpu_to_le32(UINT32_MAX);
	t->used->ring[0].len=0;
	t->used->idx=virtio_cpu_to_le16(1);
	interrupt->queue=t->queue;
	interrupt->done=completion_initiator("virtio-blk-irq-trigger-done");
	interrupt_task=task_create_kernel_ex(
		"virtio-blk-irq-trigger",broken_wait_irq_worker,interrupt,
		TASK_PRIORITY_DEFAULT,false
	);
	broken_wait_check(interrupt_task&&!task_start(interrupt_task),
		"start production vblk_irq trigger",failed,passed);
	if(!interrupt_task)goto out;
	if(wait_for_completion_timeout(&interrupt->done,100)==ETIMEDOUT){
		broken_wait_check(false,
			"production vblk_irq drain exits after a broken queue",failed,passed);
		stuck=true;
		goto out;
	}
	broken_wait_check(!selftest_task_join(interrupt_task,NULL),
		"join production vblk_irq trigger",failed,passed);
	interrupt_task=NULL;
	if(wait_for_completion_timeout(&submit->done,100)==ETIMEDOUT){
		broken_wait_check(false,
			"production vblk_irq wakes the pending submit",failed,passed);
		stuck=true;
		goto out;
	}
	broken_wait_check(!selftest_task_join(submit_task,NULL)&&submit->result==EIO&&
		virtio_queue_is_broken(t->queue),
		"production vblk_irq completes the pending request with EIO",failed,passed);
	submit_task=NULL;
out:
	t->kicked=NULL;
	if(interrupt_task&&!stuck){
		if(wait_for_completion_timeout(&interrupt->done,100)==ETIMEDOUT)stuck=true;
		else{(void)selftest_task_join(interrupt_task,NULL);interrupt_task=NULL;}
	}
	if(submit_task&&!stuck){
		if(wait_for_completion_timeout(&submit->done,100)==ETIMEDOUT)stuck=true;
		else{(void)selftest_task_join(submit_task,NULL);submit_task=NULL;}
	}
	if(!stuck){
		virtio_queue_delete(t->queue);
		t->queue=NULL;
		free(submit),free(interrupt);
	}
	return stuck;
}

static bool broken_wait_vblk_poll_case(
	broken_wait_transport*t,int*failed,int*passed
){
	completion kicked=completion_initiator("virtio-blk-poll-kicked");
	struct broken_wait_vblk_call*submit=zalloc(sizeof(*submit));
	task*submit_task=NULL;
	bool stuck=false;
	uint32_t used=0;
	if(!submit){
		broken_wait_check(false,"allocate production virtio-blk polling fixture",failed,passed);
		return false;
	}
	t->kicked=&kicked;
	t->break_on_kick=true;
	submit->queue=t->queue;
	submit->polling=true;
	submit->vector=(bio_vec){.data=submit->data,.len=sizeof(submit->data)};
	submit->request=(bio){
		.op=BIO_READ,.vecs=&submit->vector,.vec_count=1,.bytes=sizeof(submit->data),
	};
	submit->done=completion_initiator("virtio-blk-poll-submit-done");
	submit_task=task_create_kernel_ex(
		"virtio-blk-poll-submit",broken_wait_vblk_worker,submit,
		TASK_PRIORITY_DEFAULT,false
	);
	broken_wait_check(submit_task&&!task_start(submit_task),
		"start production virtio-blk polling submit",failed,passed);
	if(!submit_task)goto out;
	if(wait_for_completion_timeout(&kicked,100)==ETIMEDOUT){
		broken_wait_check(false,"production virtio-blk polling submit was not kicked",
			failed,passed);
		goto out;
	}
	t->used->ring[0].id=virtio_cpu_to_le32(UINT32_MAX);
	t->used->ring[0].len=0;
	t->used->idx=virtio_cpu_to_le16(1);
	broken_wait_check(!virtio_queue_get_buf(t->queue,&used),
		"mark the polling queue broken from malformed used data",failed,passed);
	if(wait_for_completion_timeout(&submit->done,100)==ETIMEDOUT){
		broken_wait_check(false,
			"production vblk_submit_req polling returns EIO after a broken queue",
			failed,passed);
		stuck=true;
		goto out;
	}
	broken_wait_check(!selftest_task_join(submit_task,NULL)&&submit->result==EIO&&
		virtio_queue_is_broken(t->queue),
		"production vblk_submit_req polling returns EIO",failed,passed);
	submit_task=NULL;
out:
	t->kicked=NULL;
	if(submit_task&&!stuck){
		if(wait_for_completion_timeout(&submit->done,100)==ETIMEDOUT)stuck=true;
		else{(void)selftest_task_join(submit_task,NULL);submit_task=NULL;}
	}
	if(!stuck){
		virtio_queue_delete(t->queue);
		t->queue=NULL;
		free(submit);
	}
	return stuck;
}

typedef struct broken_wait_endio_context{
	unsigned calls;
}broken_wait_endio_context;

static void broken_wait_count_endio(bio*b){
	broken_wait_endio_context*context=b?b->private:NULL;
	if(context)context->calls++;
}

static void broken_wait_complete_then_break(void*arg){
	broken_wait_transport*t=arg;
	if(!t||!t->avail||!t->used)return;
	t->used->ring[0].id=virtio_cpu_to_le32(
		virtio_le16_to_cpu(t->avail->ring[0])
	);
	t->used->ring[0].len=virtio_cpu_to_le32(513);
	t->used->ring[1].id=virtio_cpu_to_le32(UINT32_MAX);
	t->used->ring[1].len=0;
	t->used->idx=virtio_cpu_to_le16(2);
	(void)virtio_queue_interrupt(t->queue);
}

static bool broken_wait_vblk_completed_case(
	broken_wait_transport*t,int*failed,int*passed
){
	uint8_t first_data[512]={0},second_data[512]={0};
	bio_vec first_vector={.data=first_data,.len=sizeof(first_data)};
	bio_vec second_vector={.data=second_data,.len=sizeof(second_data)};
	broken_wait_endio_context first_endio={0},second_endio={0};
	bio first={
		.op=BIO_READ,.vecs=&first_vector,.vec_count=1,.bytes=sizeof(first_data),
		.private=&first_endio,.end_io=broken_wait_count_endio,
	};
	bio second={
		.op=BIO_READ,.vecs=&second_vector,.vec_count=1,.bytes=sizeof(second_data),
		.private=&second_endio,.end_io=broken_wait_count_endio,
	};
	int r;
	bool stuck=false;
	r=virtio_blk_test_complete_then_break(t->queue,&first,&second,
		broken_wait_complete_then_break,t,100);
	broken_wait_check(!r&&first.status==EIO&&second.status==EIO&&
		first_endio.calls==1&&second_endio.calls==1,
		"complete a used request once before the following used id breaks the queue",
		failed,passed);
	if(r==ETIMEDOUT)stuck=true;
	if(!stuck){
		virtio_queue_delete(t->queue);
		t->queue=NULL;
	}
	return stuck;
}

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
	broken_wait_transport*irq_transport=zalloc(sizeof(*irq_transport));
	broken_wait_transport*poll_transport=zalloc(sizeof(*poll_transport));
	broken_wait_transport*completed_transport=zalloc(sizeof(*completed_transport));
	broken_wait_transport transport={.queue_size=8};
	virtio_sg sg;
	virtio_queue*queue=NULL;
	broken_wait_call calls[2]={0};
	uint8_t data[8]={0};
	task*worker=NULL;
	task*worker2=NULL;
	bool probe_stuck=false;
	int failed=0,passed=0;
#define check(condition,message) do{ \
	if(!(condition)){failed++;log_error("FAIL: %s",message);} \
	else passed++; \
}while(0)
	if(!irq_transport||!poll_transport||!completed_transport){
		check(false,"allocate production virtio-blk transports");
		goto block_done;
	}
	broken_wait_transport_init(irq_transport,2);
	irq_transport->queue=virtio_queue_create(&irq_transport->vdev,0,8);
	check(irq_transport->queue!=NULL,"create production virtio-blk IRQ queue");
	if(irq_transport->queue){
		if(!broken_wait_vblk_irq_case(irq_transport,&failed,&passed))free(irq_transport);
		irq_transport=NULL;
	}
	broken_wait_transport_init(poll_transport,2);
	poll_transport->queue=virtio_queue_create(&poll_transport->vdev,0,8);
	check(poll_transport->queue!=NULL,"create production virtio-blk polling queue");
	if(poll_transport->queue){
		if(!broken_wait_vblk_poll_case(poll_transport,&failed,&passed))free(poll_transport);
		poll_transport=NULL;
	}
	broken_wait_transport_init(completed_transport,2);
	completed_transport->queue=virtio_queue_create(
		&completed_transport->vdev,0,8
	);
	check(completed_transport->queue!=NULL,
		"create the queue for completion-before-break coverage");
	if(completed_transport->queue){
		if(!broken_wait_vblk_completed_case(completed_transport,&failed,&passed))
			free(completed_transport);
		completed_transport=NULL;
	}
block_done:
	if(irq_transport)free(irq_transport);
	if(poll_transport)free(poll_transport);
	if(completed_transport)free(completed_transport);
	transport.vdev.ops=&broken_wait_ops;
	transport.vdev.device_id=0xfffd;
	transport.vdev.vendor_id=0x12345678;
	spinlock_init(&transport.driver_lock);
	transport.callback_done=completion_initiator("virtio-broken-wait-callback");
	transport.probe_started=completion_initiator("virtio-broken-wait-probe-started");
	transport.probe_done=completion_initiator("virtio-broken-wait-probe-done");
	check(!virtio_register_device(&transport.vdev),"register the broken-queue transport");
	queue=virtio_queue_create(&transport.vdev,0,8);
	check(queue&&transport.queue_ready,"create the queue used by the waiting caller");
	if(!queue)goto out;
	transport.queue=queue;
	virtio_queue_set_callback(queue,broken_wait_callback);
	sg=(virtio_sg){
		.addr=data,
		.length=sizeof(data),
		.dma=(dma_addr_t)mm_virt_to_phys((uintn_t)data),
		.dma_mapped=true,
	};
	check(!virtio_queue_add(queue,&sg,1,&calls[0]),"post a response buffer");
	transport.used->ring[0].id=virtio_cpu_to_le32(UINT32_MAX);
	transport.used->ring[0].len=0;
	transport.used->idx=virtio_cpu_to_le16(1);
	check(!virtio_queue_get_buf(queue,&transport.probe_used),
		"mark the queue broken from malformed used data");
	check(broken_wait_irq_drain(queue),
		"IRQ drain exits after a broken queue");
	check(broken_wait_early_poll(queue)==EIO,
		"early polling returns EIO after a broken queue");
	transport.probe_task=task_create_kernel_ex(
		"virtio-broken-wait-probe",broken_wait_probe,&transport,
		TASK_PRIORITY_DEFAULT,false
	);
	check(transport.probe_task&&!task_start(transport.probe_task),
		"start the driver-lock broken queue probe");
	if(transport.probe_task)check(
		!wait_for_completion_timeout(&transport.probe_started,100),
		"enter the broken queue probe while the driver lock is held"
	);
	if(transport.probe_task&&wait_for_completion_timeout(&transport.probe_done,100)==ETIMEDOUT){
		failed++;
		probe_stuck=true;
		log_error("FAIL: broken queue callback reentered a held driver lock");
		goto out;
	}else if(transport.probe_task){
		check(!selftest_task_join(transport.probe_task,NULL)&&transport.probe_result==0,
			"return from broken get_buf without callback reentry");
		transport.probe_task=NULL;
		check(!transport.callback_called,
			"do not invoke the broken callback while the driver lock is held");
		check(broken_wait_callback(queue),"run the broken callback after releasing the driver lock");
		check(!transport.callback_lock_busy,
			"the broken callback acquires the driver lock after release");
		check(!wait_for_completion_timeout(&transport.callback_done,100),
			"complete the broken callback after the driver lock is released");
	}
	for(unsigned i=0;i<2;i++){
		calls[i].queue=queue;
		calls[i].expected=&calls[i];
		calls[i].entered=completion_initiator(i?"virtio-broken-wait-entered-2":"virtio-broken-wait-entered-1");
		calls[i].done=completion_initiator(i?"virtio-broken-wait-done-2":"virtio-broken-wait-done-1");
		calls[i].controller.receive_event=completion_initiator(i?"virtio-broken-wait-event-2":"virtio-broken-wait-event-1");
		transport.wakeup[i]=&calls[i].controller.receive_event;
	}
	worker=task_create_kernel_ex(
		"virtio-broken-wait-1",broken_wait_worker,&calls[0],
		TASK_PRIORITY_DEFAULT,false
	);
	check(worker&&!task_start(worker),"start the first caller waiting for a response");
	worker2=task_create_kernel_ex(
		"virtio-broken-wait-2",broken_wait_worker,&calls[1],
		TASK_PRIORITY_DEFAULT,false
	);
	check(worker2&&!task_start(worker2),"start the second caller waiting for a response");
	if(worker){
		check(!wait_for_completion_timeout(&calls[0].entered,100),"enter the first blocking wait");
		if(worker2)check(!wait_for_completion_timeout(&calls[1].entered,100),"enter the second blocking wait");
		for(unsigned i=0;i<2;i++)if(wait_for_completion_timeout(&calls[i].done,100)==ETIMEDOUT){
			calls[i].controller.stopping=true;
			complete_all(&calls[i].controller.receive_event);
		}
		check(!selftest_task_join(worker,NULL)&&calls[0].result==EIO,
			"wake the first blocked caller and return EIO for a broken queue");
		worker=NULL;
		if(worker2)check(!selftest_task_join(worker2,NULL)&&calls[1].result==EIO,
			"wake the second blocked caller and return EIO for a broken queue");
		worker2=NULL;
	}
out:
	transport.wakeup[0]=transport.wakeup[1]=NULL;
	if(worker){
		calls[0].controller.stopping=true;
		complete_all(&calls[0].controller.receive_event);
		(void)selftest_task_join(worker,NULL);
	}
	if(worker2){
		calls[1].controller.stopping=true;
		complete_all(&calls[1].controller.receive_event);
		(void)selftest_task_join(worker2,NULL);
	}
	if(transport.probe_task){
		/* The red tree is intentionally left with the stuck probe until poweroff. */
		probe_stuck=true;
		queue=NULL;
	}
	if(queue)virtio_queue_delete(queue);
	if(!probe_stuck)(void)virtio_unregister_device(&transport.vdev);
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
