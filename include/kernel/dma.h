/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Direct-mapped DMA support
 */

#ifndef _KERNEL_DMA_H
#define _KERNEL_DMA_H
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<kernel/driver.h>
#include<kernel/spinlock.h>
#ifdef __cplusplus
extern "C"{
#endif

typedef struct device device;
typedef struct dma_device dma_device;
typedef struct dma_chan dma_chan;
typedef struct dma_async_tx_descriptor dma_async_tx_descriptor;
typedef struct dma_device_ops dma_device_ops;
typedef dma_chan*(*dma_of_xlate_fn)(dma_device*engine,
	const uint32_t*args,unsigned count);
typedef uint64_t dma_cookie_t;

#define DMA_COOKIE_INVALID ((dma_cookie_t)0)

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

/* Minimal DMAengine-style provider interface.  Mapping helpers above remain
 * valid for devices which do not expose a channel engine. */
typedef void(*dma_async_callback)(void*arg);
struct dma_async_tx_descriptor{
	dma_chan*chan;
	dma_cookie_t cookie;
	dma_async_callback callback;
	void*callback_param;
	void*private;
};
struct dma_chan{
	dma_device*device;
	device*dev;
	const char*name;
	unsigned id;
	uint32_t request;
	bool allocated;
	void*private;
};
struct dma_device_ops{
	int(*alloc_chan_resources)(dma_chan*chan);
	void(*free_chan_resources)(dma_chan*chan);
	dma_async_tx_descriptor*(*prep_memcpy)(dma_chan*chan,
		dma_addr_t dst,dma_addr_t src,size_t len,unsigned flags);
	dma_cookie_t(*tx_submit)(dma_async_tx_descriptor*tx);
	void(*issue_pending)(dma_chan*chan);
	int(*terminate_all)(dma_chan*chan);
};
struct dma_device{
	const char*name;
	device*dev;
	dma_chan*channels;
	unsigned channel_count;
	const dma_device_ops*ops;
	dma_of_xlate_fn of_xlate;
	spinlock lock;
	dma_cookie_t next_cookie;
	dma_device*next;
	bool registered;
};
extern int dma_register_device(dma_device*dev);
extern int dma_unregister_device(dma_device*dev);
extern dma_chan*dma_request_chan(device*consumer,const char*name);
extern void dma_release_chan(dma_chan*chan);
extern dma_async_tx_descriptor*dmaengine_prep_memcpy(dma_chan*chan,
	 dma_addr_t dst,dma_addr_t src,size_t len,unsigned flags);
extern dma_cookie_t dmaengine_submit(dma_async_tx_descriptor*tx);
extern void dma_async_issue_pending(dma_chan*chan);
extern int dmaengine_terminate_all(dma_chan*chan);
#endif

#ifdef __cplusplus
}
#endif
#endif
