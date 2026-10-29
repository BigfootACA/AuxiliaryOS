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

#define FASTRPC_IOCTL_ALLOC_DMA_BUFF \
	_IOWR('R', 1, struct fastrpc_alloc_dma_buf)
#define FASTRPC_IOCTL_FREE_DMA_BUFF _IOWR('R', 2, uint32_t)
#define FASTRPC_IOCTL_INVOKE _IOWR('R', 3, struct fastrpc_invoke)
#define FASTRPC_IOCTL_INIT_ATTACH _IO('R', 4)
#define FASTRPC_IOCTL_INIT_ATTACH_SNS _IO('R', 8)

#endif
