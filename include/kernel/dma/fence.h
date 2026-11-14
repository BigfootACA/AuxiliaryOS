/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DMA_FENCE_H
#define KERNEL_DMA_FENCE_H
#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/spinlock.h>

typedef struct dma_fence dma_fence;
typedef struct dma_fence_cb dma_fence_cb;
typedef void(*dma_fence_func_t)(dma_fence*fence,dma_fence_cb*cb);
typedef struct dma_fence_ops{
	const char*(*get_driver_name)(dma_fence*fence);
	const char*(*get_timeline_name)(dma_fence*fence);
	void(*release)(dma_fence*fence);
	void(*set_deadline)(dma_fence*fence,uint64_t deadline_ns);
}dma_fence_ops;
struct dma_fence_cb{
	dma_fence_cb*next;
	dma_fence_func_t func;
};
struct dma_fence{
	spinlock*lock;
	const dma_fence_ops*ops;
	uint64_t context,seqno,timestamp_ns;
	dma_fence_cb*callbacks;
	unsigned refs;
	int error;
	bool signaled;
};

/* Callbacks and deadline hooks hold fence->lock with IRQs masked; only queue
 * work or wake waiters. Remove synchronizes with an executing callback.
 * Hold a fence reference across every operation, including callback removal. */
extern void dma_fence_init(dma_fence*f,const dma_fence_ops*ops,spinlock*lock,uint64_t context,uint64_t seqno);
extern uint64_t dma_fence_context_alloc(unsigned count);
extern dma_fence*dma_fence_get(dma_fence*f);
extern void dma_fence_put(dma_fence*f);
extern int dma_fence_get_status(dma_fence*f);
extern bool dma_fence_is_signaled(dma_fence*f);
extern int dma_fence_set_error(dma_fence*f,int error);
extern int dma_fence_signal(dma_fence*f);
extern int dma_fence_add_callback(dma_fence*f,dma_fence_cb*cb,dma_fence_func_t func);
extern bool dma_fence_remove_callback(dma_fence*f,dma_fence_cb*cb);
extern void dma_fence_set_deadline(dma_fence*f,uint64_t deadline_ns);
#endif
