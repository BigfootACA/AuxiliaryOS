/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DMA_BUFFER_PRIVATE_H
#define KERNEL_DMA_BUFFER_PRIVATE_H
#include<kernel/dma/buffer.h>
#include<kernel/task/sync.h>

struct dma_buf_attachment{
	dma_buf*buf;
	dma_buf_import_ops ops;
	void*device,*mapping;
	dma_buf_attachment*next;
	dma_direction dir;
	unsigned refs;
	bool owner_dead;
};

struct dma_buf{
	file*fo;
	mutex lock;
	/* The generic dma_buffer_view owns the page-array pin. */
	dma_buffer_view*storage;
	size_t size;
	unsigned npages,nsg,order;
	bool contiguous;
	dma_sg*sg;
	struct page**pages;
	dma_buf_attachment*attachments;
	struct dma_buf_access*accesses;
	struct dma_fence*last_writer;
	const void*cpu_owner;
	struct mm_struct*write_mm;
	dma_direction cpu_dir;
	bool quarantined;
	void*charge_context;
	dma_buf_charge_release_fn charge_release;
	size_t charge_bytes;
};
#endif
