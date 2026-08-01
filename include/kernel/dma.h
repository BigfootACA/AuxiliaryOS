/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Direct-mapped DMA support
 */

#ifndef _KERNEL_DMA_H
#define _KERNEL_DMA_H
#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<kernel/driver.h>
#ifdef __cplusplus
extern "C"{
#endif

typedef struct device device;

#if defined(HAVE_uint64_t)
typedef uint64_t dma_addr_t;
#define HAVE_dma_addr_t
#endif

#if defined(UINT64_MAX)
typedef enum dma_direction{
	DMA_TO_DEVICE,
	DMA_FROM_DEVICE,
	DMA_BIDIRECTIONAL,
}dma_direction;
#define HAVE_dma_direction
#endif

#if defined(HAVE_device)&&defined(HAVE_size_t)&&defined(HAVE_dma_addr_t)&&defined(HAVE_dma_direction)
extern bool dma_is_coherent(device*dev);
extern void*dma_alloc_coherent(device*dev,size_t size,dma_addr_t*dma);
extern void dma_free_coherent(device*dev,size_t size,void*cpu,dma_addr_t dma);
extern dma_addr_t dma_map_single(device*dev,void*cpu,size_t size,dma_direction dir);
extern void dma_unmap_single(device*dev,dma_addr_t dma,size_t size,dma_direction dir);
extern void dma_sync_single_for_cpu(device*dev,dma_addr_t dma,size_t size,dma_direction dir);
extern void dma_sync_single_for_device(device*dev,dma_addr_t dma,size_t size,dma_direction dir);
#endif

#ifdef __cplusplus
}
#endif
#endif
