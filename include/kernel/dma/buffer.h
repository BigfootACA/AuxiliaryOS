/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DMA_BUFFER_H
#define KERNEL_DMA_BUFFER_H
#include<string.h>
#include<kernel/fs/filesystem.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/dma-buffer.h>

typedef struct dma_buf dma_buf;
typedef struct dma_buf_attachment dma_buf_attachment;
struct cgroup;
typedef void(*dma_buf_charge_release_fn)(void*context,size_t bytes);

#define DMA_HEAP_MAX_PAGES 1024U

typedef struct dma_buf_import_ops{
	/* Each attachment has its own mapping, even in the same DMA domain. */
	int(*map)(void*device,const dma_sg*physical,unsigned count,dma_direction dir,void**mapping);
	void(*unmap)(void*device,void*mapping,dma_direction dir);
	void(*sync_cpu)(void*device,void*mapping,dma_direction dir);
	void(*sync_device)(void*device,void*mapping,dma_direction dir);
	/* Table and mapped attachments each own a reference to the importer. */
	void(*get)(void*device);
	void(*put)(void*device);
}dma_buf_import_ops;

/* A NULL owner charges the current memory cgroup. An explicit owner must
 * already have been authorized by the caller. */
extern int dma_heap_alloc(size_t size,bool contiguous,struct cgroup*owner,file**out);
extern int dma_heap_alloc_access(size_t size,bool contiguous,struct cgroup*owner,
	file_flag access,file**out);
extern int dma_heap_alloc_accounted(size_t size,bool contiguous,struct cgroup*owner,
	file_flag access,void*charge_context,
	dma_buf_charge_release_fn charge_release,file**out);
extern int dma_buf_get_file(file*fo,bool write,dma_buf**out);
extern int dma_buf_get(int fd,bool write,dma_buf**out);
extern void dma_buf_put(dma_buf*buf);
extern size_t dma_buf_size(const dma_buf*buf);
extern int dma_buf_attach(dma_buf*buf,const dma_buf_import_ops*ops,void*device,
	dma_direction dir,dma_buf_attachment**out);
extern void dma_buf_detach(dma_buf_attachment*attach);
extern dma_buf_attachment*dma_buf_attachment_get(dma_buf_attachment*attach);
extern bool dma_buf_attachment_busy(dma_buf_attachment*attach);
extern int dma_buf_begin_cpu(dma_buf*buf,const void*owner,dma_direction dir);
extern int dma_buf_begin_cpu_mm(dma_buf*buf,const void*owner,dma_direction dir,struct mm_struct*mm);
extern int dma_buf_end_cpu(dma_buf*buf,const void*owner,dma_direction dir);
extern void dma_buf_cpu_owner_dead(dma_buf*buf,const void*owner);
#endif
