/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
#ifndef _KERNEL_UAPI_FASTRPC_H
#define _KERNEL_UAPI_FASTRPC_H

#include<stdint.h>
#include<sys/ioctl.h>

struct fastrpc_invoke_args {
	uint64_t ptr;
	uint64_t length;
	int32_t fd;
	uint32_t attr;
};

struct fastrpc_invoke {
	uint32_t handle;
	uint32_t sc;
	uint64_t args;
};

struct fastrpc_alloc_dma_buf {
	int32_t fd;
	uint32_t flags;
	uint64_t size;
};

struct fastrpc_ioctl_capability {
	uint32_t unused;
	uint32_t attribute_id;
	uint32_t capability;
	uint32_t reserved[4];
};

/*
 * Implemented subset of the Linux FastRPC ABI. The create-process, mmap,
 * munmap, mem_map, mem_unmap and set-option requests are not implemented;
 * they and every other unknown command return ENOTTY.
 */
#define FASTRPC_IOCTL_ALLOC_DMA_BUFF \
	_IOWR('R', 1, struct fastrpc_alloc_dma_buf)
#define FASTRPC_IOCTL_FREE_DMA_BUFF _IOWR('R', 2, uint32_t)
#define FASTRPC_IOCTL_INVOKE _IOWR('R', 3, struct fastrpc_invoke)
#define FASTRPC_IOCTL_INIT_ATTACH _IO('R', 4)
#define FASTRPC_IOCTL_INIT_ATTACH_SNS _IO('R', 8)
#define FASTRPC_IOCTL_GET_DSP_INFO \
	_IOWR('R', 13, struct fastrpc_ioctl_capability)

#endif
