/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_SOC_DMA_BUFFER_H
#define KERNEL_SOC_DMA_BUFFER_H
#include<kernel/mm/page.h>
#include<kernel/soc/dma.h>

typedef struct dma_buffer_view{
	page**pages;
	size_t npages,size;
	void*cpu,*owner;
	unsigned refs;
	bool uncached;
}dma_buffer_view;

/* Pins an exact owned allocation, including its CPU alias, until final put. */
extern int dma_buffer_acquire(device*dev,void*cpu,dma_addr_t dma,size_t size,dma_buffer_view**out);
extern void dma_buffer_get(dma_buffer_view*view);
extern void dma_buffer_put(dma_buffer_view*view);
#endif
