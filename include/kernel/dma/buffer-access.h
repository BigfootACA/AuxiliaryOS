/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DMA_BUFFER_ACCESS_H
#define KERNEL_DMA_BUFFER_ACCESS_H
#include<kernel/dma/buffer.h>

typedef struct dma_buf_access dma_buf_access;
typedef struct dma_buf_access_ops{
	/* Called in worker context under the buffer mutex. Do not reenter it.
	 * A failed start must leave no DMA active. A successful reset or
	 * isolate must establish that DMA can no longer reach the mapping. */
	int(*start)(void*work,void*mapping);
	int(*reset)(void*work);
	int(*isolate)(void*work);
}dma_buf_access_ops;

/* Nonzero deadline is an absolute CLOCK_MONOTONIC time in nanoseconds. */
extern int dma_buf_access_new(dma_buf_attachment*attachment,bool write,file*acquire,
	uint64_t deadline,const dma_buf_access_ops*ops,void*work,dma_buf_access**out);
extern file*dma_buf_access_export(dma_buf_access*access);
/* Progress returns EAGAIN while blocked, or the exact terminal errno. */
extern int dma_buf_access_try_start(dma_buf_access*access);
/* Normal completion is only valid once the device has retired DMA. */
extern int dma_buf_access_complete(dma_buf_access*access,int error);
/* Cancellation/owner death can leave an unsettled access. Keep its handle
 * and retry after isolation is possible or complete with proof of retirement.
 * Work must be owned by the importer or stay live until access_put succeeds. */
extern int dma_buf_access_cancel(dma_buf_access*access,int error);
extern void dma_buf_access_owner_dead(dma_buf_attachment*attachment);
extern int dma_buf_access_put(dma_buf_access*access);
#endif
