/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DMA_SYNC_FILE_H
#define KERNEL_DMA_SYNC_FILE_H
#include<kernel/dma/fence.h>
#include<kernel/fs/filesystem.h>

/* The file owns a new fence reference; fd_install() consumes the file on
 * success. Merged files retain a flat set of leaf fences, without cycles. */
extern file*sync_file_create(dma_fence*fence);
extern bool sync_file_is_file(const file*fo);
#endif
