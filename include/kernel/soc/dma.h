/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Direct and translated DMA support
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
#include<kernel/core/driver.h>
#include<kernel/core/spinlock.h>
#ifdef __cplusplus
extern "C"{
#endif

typedef struct device device;
typedef struct iommu_domain iommu_domain;
typedef struct dma_device dma_device;
typedef struct dma_chan dma_chan;
typedef struct dma_async_tx_descriptor dma_async_tx_descriptor;
typedef struct dma_device_ops dma_device_ops;
typedef struct dma_slave_config dma_slave_config;
typedef struct dma_sg dma_sg;
typedef struct dma_tx_state dma_tx_state;
typedef int(*dma_iova_visitor)(void*context,uint64_t start,uint64_t end);

extern int dma_iommu_visit_iova(const iommu_domain*domain,device*consumer,
	dma_iova_visitor visit,void*context,uint64_t*pages);
struct page;
typedef dma_chan*(*dma_of_xlate_fn)(
	dma_device*engine,const uint32_t*args,unsigned count
);
typedef uint64_t dma_cookie_t;

#define DMA_COOKIE_INVALID ((dma_cookie_t)0)
#define DMA_PREP_INTERRUPT  BIT(0)
#define DMA_CTRL_ACK        BIT(1)
#define DMA_PREP_FENCE      BIT(2)
#define DMA_PREP_REPEAT     BIT(3)
#define DMA_PREP_CMD        BIT(4)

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

typedef enum dma_transfer_direction{
	DMA_TRANS_NONE,
	DMA_MEM_TO_MEM,
	DMA_MEM_TO_DEV,
	DMA_DEV_TO_MEM,
	DMA_DEV_TO_DEV,
}dma_transfer_direction;

typedef enum dma_slave_buswidth{
	DMA_SLAVE_BUSWIDTH_UNDEFINED=0,
	DMA_SLAVE_BUSWIDTH_1_BYTE=1,
	DMA_SLAVE_BUSWIDTH_2_BYTES=2,
	DMA_SLAVE_BUSWIDTH_4_BYTES=4,
	DMA_SLAVE_BUSWIDTH_8_BYTES=8,
	DMA_SLAVE_BUSWIDTH_16_BYTES=16,
	DMA_SLAVE_BUSWIDTH_32_BYTES=32,
	DMA_SLAVE_BUSWIDTH_64_BYTES=64,
}dma_slave_buswidth;

typedef enum dma_status{
	DMA_TX_COMPLETE,
	DMA_TX_IN_PROGRESS,
	DMA_TX_PAUSED,
	DMA_TX_ERROR,
	DMA_TX_UNKNOWN,
}dma_status;
#endif

#if defined(HAVE_device)&&defined(HAVE_size_t)&&defined(HAVE_dma_addr_t)&&defined(HAVE_dma_direction)
extern bool dma_is_coherent(device*dev);
extern int dma_set_mask(device*dev,uint64_t mask);
extern int dma_set_coherent_mask(device*dev,uint64_t mask);
extern int dma_set_mask_and_coherent(device*dev,uint64_t mask);
/* Upper bound for the current coherent backing allocator and device mask. */
extern size_t dma_max_coherent_size(device *dev);
extern void*dma_alloc_coherent(device*dev,size_t size,dma_addr_t*dma);
/* Query once while the caller owns the allocation. */
extern bool dma_coherent_is_cpu_coherent(device*dev,const void*cpu);
/* Order CPU access to an owned coherent view; streaming mappings are rejected. */
extern int dma_sync_coherent(device*dev,const void*cpu,dma_addr_t dma,size_t size);
/* Translated devices use scattered pages; retirement uses the coherent API. */
extern void*dma_alloc_noncontiguous(device*dev,size_t size,dma_addr_t*dma);
#define DMA_ATTR_SKIP_ZEROING BIT(0)
/* SKIP_ZEROING requires the caller to initialize every requested byte before DMA. */
extern void*dma_alloc_noncontiguous_attrs(device*dev,size_t size,dma_addr_t*dma,unsigned attrs);
/* Failed retirement retains the exact allocation for a checked retry. */
extern int dma_free_coherent_checked(device *dev, size_t size, void *cpu, dma_addr_t dma);
/* Retry allocations that returned no CPU address but retained live mappings. */
extern int dma_cleanup_failed_coherent(device *dev);
extern void dma_free_coherent(device*dev,size_t size,void*cpu,dma_addr_t dma);
/* Single-buffer mappings require physically contiguous backing. */
extern dma_addr_t dma_map_single(device*dev,void*cpu,size_t size,dma_direction dir);
extern void dma_unmap_single(device*dev,dma_addr_t dma,size_t size,dma_direction dir);
extern dma_addr_t dma_map_page(device*dev,struct page*page,size_t offset,size_t size,dma_direction dir);
extern void dma_unmap_page(device*dev,dma_addr_t dma,size_t size,dma_direction dir);
/* Input entries must be unmapped. Map all cpu/len pairs or return zero after
 * rollback; mapped tracks ownership and retired addr values are UINT64_MAX. */
extern unsigned dma_map_sg(device*dev,dma_sg*sg,unsigned count,dma_direction dir);
/* Unmap only entries marked mapped; count bounds the caller's array. */
extern void dma_unmap_sg(device*dev,dma_sg*sg,unsigned count,dma_direction dir);
extern void dma_sync_sg_for_cpu(device*dev,dma_sg*sg,unsigned count,dma_direction dir);
extern void dma_sync_sg_for_device(device*dev,dma_sg*sg,unsigned count,dma_direction dir);
extern void dma_sync_single_for_cpu(device*dev,dma_addr_t dma,size_t size,dma_direction dir);
extern void dma_sync_single_for_device(device*dev,dma_addr_t dma,size_t size,dma_direction dir);
extern bool dma_device_has_mappings(device*dev);
extern int dma_iommu_reserve_range(iommu_domain*domain,uint64_t start,size_t size,
	int(*commit)(void*),void*context);
/* Hardware is already confirmed stopped; discard IOMMU translations while
 * retaining allocated buffers until the old image is no longer executing. */
extern int dma_shutdown_unmap(device*dev);
extern int dma_handoff_check_coverage(bool(*covered)(device*dev,void*context),void*context);
/* True when the DMA address belongs to an owned DMA allocation. */
extern bool dma_is_coherent_allocation(device*dev,dma_addr_t dma,size_t size);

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
struct dma_sg{
	dma_addr_t addr;
	size_t len;
	/* Streaming map input; DMAengine consumers use addr after mapping. */
	void*cpu;
	bool mapped;
};
struct dma_slave_config{
	dma_transfer_direction direction;
	dma_addr_t src_addr;
	dma_addr_t dst_addr;
	dma_slave_buswidth src_addr_width;
	dma_slave_buswidth dst_addr_width;
	unsigned src_maxburst;
	unsigned dst_maxburst;
	uint32_t slave_id;
	const void*peripheral_config;
	size_t peripheral_size;
};
struct dma_tx_state{
	size_t residue;
	size_t transferred;
	int error; /* Positive errno, zero when unspecified. */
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
	dma_async_tx_descriptor*(*prep_memcpy)(
		dma_chan*chan,dma_addr_t dst,dma_addr_t src,size_t len,
		unsigned flags
	);
	int(*config)(dma_chan*chan,const dma_slave_config*config);
	dma_async_tx_descriptor*(*prep_slave_sg)(
		dma_chan*chan,const dma_sg*sg,unsigned sg_len,
		dma_transfer_direction direction,unsigned flags
	);
	dma_async_tx_descriptor*(*prep_dma_cyclic)(
		dma_chan*chan,dma_addr_t buffer,size_t length,size_t period,
		dma_transfer_direction direction,unsigned flags
	);
	dma_cookie_t(*tx_submit)(dma_async_tx_descriptor*tx);
	void(*issue_pending)(dma_chan*chan);
	int(*terminate_all)(dma_chan*chan);
	int(*pause)(dma_chan*chan);
	int(*resume)(dma_chan*chan);
	dma_status(*tx_status)(
		dma_chan*chan,dma_cookie_t cookie,dma_tx_state*state
	);
	int(*free_descriptor)(dma_async_tx_descriptor*tx);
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
extern dma_async_tx_descriptor*dmaengine_prep_memcpy(
	dma_chan*chan,dma_addr_t dst,
	dma_addr_t src,size_t len,unsigned flags
);
extern int dmaengine_slave_config(
	dma_chan*chan,const dma_slave_config*config
);
extern dma_async_tx_descriptor*dmaengine_prep_slave_sg(
	dma_chan*chan,const dma_sg*sg,unsigned sg_len,
	dma_transfer_direction direction,unsigned flags
);
extern dma_async_tx_descriptor*dmaengine_prep_dma_cyclic(
	dma_chan*chan,dma_addr_t buffer,size_t length,size_t period,
	dma_transfer_direction direction,unsigned flags
);
extern int dmaengine_desc_free(dma_async_tx_descriptor*tx);
extern dma_cookie_t dmaengine_submit(dma_async_tx_descriptor*tx);
extern void dma_async_issue_pending(dma_chan*chan);
extern int dmaengine_terminate_all(dma_chan*chan);
extern int dmaengine_pause(dma_chan*chan);
extern int dmaengine_resume(dma_chan*chan);
extern dma_status dmaengine_tx_status(
	dma_chan*chan,dma_cookie_t cookie,dma_tx_state*state
);
#endif

#ifdef __cplusplus
}
#endif
#endif
