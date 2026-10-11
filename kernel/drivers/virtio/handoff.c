/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/virtio/virtio-internal.h>
#include<kernel/time/timer.h>
#include<kernel/task/task-api.h>
#include<errno.h>
#include<platform.h>

int virtio_handoff_drain(virtio_device*vdev,uint64_t timeout_ms){
	if(!vdev||!vdev->ops||!vdev->ops->set_status||!vdev->ops->get_status||!timeout_ms)return EINVAL;
	if(__atomic_load_n(&vdev->removing,__ATOMIC_ACQUIRE))return ENODEV;
	/* Sequential ordering forbids both closure and a new IRQ reader observing
	 * the old value of the other's gate before the drain reports completion. */
	__atomic_store_n(&vdev->handoff_closed,true,__ATOMIC_SEQ_CST);
	/* Pair closure with every publisher that passed its earlier queue check. */
	for(virtio_queue*q=vdev->queues;q;q=q->next){
		struct virtio_split_queue*split=virtio_split(q);
		uintn_t flags=spinlock_lock_irqsave(&split->lock);
		spinlock_unlock_irqrestore(&split->lock,flags);
	}
	uint64_t now=timer_read_milliseconds();
	uint64_t deadline=timeout_ms>UINT64_MAX-now?UINT64_MAX:now+timeout_ms;
	while(__atomic_load_n(&vdev->interrupt_readers,__ATOMIC_SEQ_CST)){
		if(timer_read_milliseconds()>=deadline)return ETIMEDOUT;
		cpu_relax();
	}
	return 0;
}

void virtio_handoff_resume(virtio_device*vdev){
	if(!vdev)return;
	__atomic_store_n(&vdev->handoff_closed,false,__ATOMIC_RELEASE);
	/* Keep pending completion cookies/rings intact. IRQs may have been acked
	 * while their callbacks were gated, so ring consumers poll again normally. */
	for(virtio_queue*q=vdev->queues;q;q=q->next)(void)virtio_queue_kick(q);
	(void)virtio_interrupt_queues(vdev);
	(void)virtio_interrupt_config(vdev);
}

int virtio_handoff_stop(virtio_device*vdev,uint64_t timeout_ms){
	if(!vdev||!timeout_ms||!__atomic_load_n(&vdev->handoff_closed,__ATOMIC_ACQUIRE))return EINVAL;
	if(__atomic_load_n(&vdev->interrupt_readers,__ATOMIC_ACQUIRE))return EBUSY;
	/* The remove/reset helpers may allocate, wait for workers or free buffers.
	 * Here raw status access stops DMA while every old buffer remains owned. */
	vdev->ops->set_status(vdev,0);
	uint64_t now=timer_read_milliseconds();
	uint64_t deadline=timeout_ms>UINT64_MAX-now?UINT64_MAX:now+timeout_ms;
	while(vdev->ops->get_status(vdev)){
		if(timer_read_milliseconds()>=deadline)return ETIMEDOUT;
		cpu_relax();
	}
	vdev->status=0;
	return 0;
}
