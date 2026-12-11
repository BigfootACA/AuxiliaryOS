/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_MEDIA_BUFFERS_H
#define KERNEL_MEDIA_BUFFERS_H
#include<kernel/dma/buffer.h>
#include<kernel/video/pixel-format.h>

#define MEDIA_BUFFER_SLOTS 64
#define MEDIA_BUFFER_BATCH 16

typedef struct media_buffers media_buffers;
typedef struct media_buffer_item{
	int fd;
	unsigned index;
	aux_media_layout layout;
	size_t lengths[AUX_MEDIA_MAX_PLANES];
}media_buffer_item;

extern media_buffers*media_buffers_new(const dma_buf_import_ops*ops,void*device);
/* Caller serializes destruction with new table operations. Held attachments survive. */
extern void media_buffers_free(media_buffers*table);
extern int media_buffers_register(media_buffers*table,const media_buffer_item*items,
	unsigned count,uint64_t*cookies);
extern int media_buffers_unregister(media_buffers*table,unsigned index,uint64_t cookie,bool*pending);
extern int media_buffers_get(media_buffers*table,unsigned index,uint64_t cookie,dma_buf_attachment**out);
#endif
