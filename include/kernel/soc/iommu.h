/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * IOMMU provider and per-device domain interfaces.
 */

#ifndef _KERNEL_IOMMU_H
#define _KERNEL_IOMMU_H
#ifdef __cplusplus
extern "C"{
#endif

typedef struct device device;
typedef struct iommu_provider iommu_provider;
typedef struct iommu_domain iommu_domain;
typedef struct iommu_ops iommu_ops;
typedef struct iommu_fwspec iommu_fwspec;

#define IOMMU_READ       BIT(0)
#define IOMMU_WRITE      BIT(1)
#define IOMMU_CACHE      BIT(2)
#define IOMMU_NOEXEC     BIT(3)

#if defined(HAVE_device)&&defined(HAVE_uint32_t)&&defined(HAVE_uint64_t)&&\
	defined(HAVE_size_t)&&defined(HAVE_bool)
struct iommu_fwspec{
	unsigned args_count;
	uint32_t args[OF_MAX_PHANDLE_ARGS];
};

struct iommu_domain{
	iommu_provider*provider;
	void*private;
	uint64_t aperture_start;
	uint64_t aperture_end;
	bool dma_direct;
};

struct iommu_ops{
	iommu_domain*(*domain_alloc)(iommu_provider*provider,device*consumer);
	void(*domain_free)(iommu_domain*domain);
	int(*attach_dev)(
		iommu_domain*domain,device*consumer,
		const iommu_fwspec*specs,unsigned count
	);
	int(*detach_dev)(iommu_domain*domain,device*consumer);
	int(*map)(
		iommu_domain*domain,uint64_t iova,uint64_t paddr,
		size_t size,unsigned prot
	);
	size_t(*unmap)(iommu_domain*domain,uint64_t iova,size_t size);
	uint64_t(*iova_to_phys)(iommu_domain*domain,uint64_t iova);
	void(*flush_all)(iommu_domain*domain);
	/* Hardware only: the consumer's streams as firmware left them. */
	int(*handoff_release)(iommu_domain*domain,device*consumer);
};

struct iommu_provider{
	device*dev;
	const iommu_ops*ops;
	unsigned iommu_cells;
	void*private;
	iommu_provider*next;
	bool registered;
};

extern int iommu_provider_register(iommu_provider*provider);
extern int iommu_provider_unregister(iommu_provider*provider);
extern int iommu_attach_device(device*consumer);
extern int iommu_detach_device(device*consumer);
/* For a machine being handed to its next owner, after the consumer's DMA
 * has stopped: its streams return to the firmware's state, whatever is
 * still mapped. No host bookkeeping changes. */
extern int iommu_handoff_release(device*consumer);
extern bool iommu_device_is_attached(device*consumer);
/* The IOMMU device translating for a consumer, or NULL when it has none. */
extern device*iommu_device_provider(device*consumer);
extern bool iommu_device_dma_direct(device*consumer);
extern int iommu_map_device(
	device*consumer,uint64_t iova,uint64_t paddr,size_t size,unsigned prot
);
extern size_t iommu_unmap_device(device*consumer,uint64_t iova,size_t size);
extern uint64_t iommu_iova_to_phys_device(device*consumer,uint64_t iova);
#endif

#ifdef __cplusplus
}
#endif
#endif
