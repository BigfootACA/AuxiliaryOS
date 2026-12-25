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
typedef struct iommu_domain_pin iommu_domain_pin;
typedef struct iommu_provider iommu_provider;
typedef struct iommu_domain iommu_domain;
typedef struct iommu_ops iommu_ops;
typedef struct iommu_fwspec iommu_fwspec;
union of_node;

#define IOMMU_READ       BIT(0)
#define IOMMU_WRITE      BIT(1)
#define IOMMU_CACHE      BIT(2)
#define IOMMU_NOEXEC     BIT(3)
#define IOMMU_PAGE_ONLY  BIT(4)
#define IOMMU_MMIO       BIT(5)
#define IOMMU_PRIV       BIT(6)
#define IOMMU_SYS_CACHE  BIT(7)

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

typedef struct iommu_resv_region{
	uint64_t iova,physical;
	size_t size;
}iommu_resv_region;

struct iommu_ops{
	iommu_domain*(*domain_alloc)(iommu_provider*provider,device*consumer,const iommu_fwspec*specs,unsigned int count);
	void(*domain_free)(iommu_domain*domain);
	/* Optional provider-specific stream match masks; otherwise compare specs. */
	bool(*streams_overlap)(iommu_provider*provider,const iommu_fwspec*a,const iommu_fwspec*b);
	int(*attach_dev)(
		iommu_domain*domain,device*consumer,
		const iommu_fwspec*specs,unsigned count
	);
	int(*detach_dev)(iommu_domain*domain,device*consumer);
	int(*map)(
		iommu_domain*domain,uint64_t iova,uint64_t paddr,
		size_t size,unsigned prot
	);
	/* Replace a live mapping without removing its translation. */
	int(*remap)(
		iommu_domain*domain,uint64_t iova,uint64_t paddr,size_t size,
		unsigned old_prot,unsigned new_prot
	);
	size_t(*unmap)(iommu_domain*domain,uint64_t iova,size_t size);
	/* True while an unmap transaction still awaits TLB invalidation. */
	bool(*unmap_retained)(iommu_domain*domain);
	uint64_t(*iova_to_phys)(iommu_domain*domain,uint64_t iova);
	/* Optional: 0 when the range is mapped to paddr exactly as map(prot) would. */
	int(*mapping_matches)(iommu_domain*domain,uint64_t iova,uint64_t paddr,size_t size,unsigned prot);
	/* Complete a retained provider transaction before changing ownership. */
	int(*recover)(iommu_domain*domain);
	size_t(*unmapped_span)(iommu_domain*domain,uint64_t iova,size_t max_size);
	void(*flush_all)(iommu_domain*domain);
	/* Hardware only: the consumer's streams as firmware left them. */
	int(*handoff_release)(iommu_domain*domain,device*consumer);
	/* Restore the consumer's translated streams after a reversible handoff. */
	int(*handoff_restore)(iommu_domain*domain,device*consumer);
	/* The caller frees the returned array. */
	int(*get_resv_regions)(device*consumer,iommu_resv_region**regions,size_t*count);
	int(*context_bank)(iommu_domain*domain,unsigned*bank);
	int(*report_faults)(iommu_domain*domain);
	/*
	 * Before any attach: whether the firmware left the consumer's streams
	 * on a context that translates through its own page tables, which an
	 * attach replaces under any DMA the firmware's owner still runs.
	 */
	int(*firmware_translates)(iommu_provider*provider,const iommu_fwspec*specs,unsigned count,bool*translates);
	/* See iommu_drop_previous(); with look, only whether it could, and nothing changes. */
	int(*drop_previous)(iommu_provider*provider,bool look);
};

struct iommu_provider{
	device*dev;
	const iommu_ops*ops;
	unsigned iommu_cells;
	void*private;
	iommu_provider*next;
	bool registered;
	/* It was still translating for a system that jumped here. */
	bool previous_system;
};

extern int iommu_provider_register(iommu_provider*provider);
extern int iommu_provider_unregister(iommu_provider*provider);
extern int iommu_attach_device(device*consumer);
/* Read stream specs from node; consumer keeps DMA and detach ownership. */
extern int iommu_attach_device_from_node(device*consumer,const union of_node*node);
extern int iommu_detach_device(device*consumer);
/* For a machine being handed to its next owner, after the consumer's DMA
 * has stopped: its streams return to the firmware's state, whatever is
 * still mapped. No host bookkeeping changes. */
extern int iommu_handoff_release(device*consumer);
extern int iommu_handoff_restore(device*consumer);
extern bool iommu_device_is_attached(device*consumer);
/* Whether any provider was taken over from a system that jumped here. */
extern bool iommu_previous_system(void);
/*
 * A provider keeps what a previous system left translating until a device
 * here attaches, so that a master it left running does not fault at once.
 * This ends that: every stream nobody attached faults from now on. 0 says
 * that no provider reads the previous system's tables any more, and that no
 * stream passes untranslated but for a device here. EBUSY while the boot
 * display still needs its own, or an attached stream went on untranslated;
 * EOPNOTSUPP for a provider that cannot tell. Nothing is cut unless every
 * provider can. iommu_previous_system() stays true: the next handoff owes
 * the boot disk's stream to it.
 */
extern int iommu_drop_previous(void);
/*
 * For a driver that finds its master running though the system that started
 * it is gone: iommu_drop_previous() gives EIO from then on.
 */
extern void iommu_previous_left_running(void);
/*
 * Whether attaching the consumer would replace the tables of a context the
 * firmware left translating its streams. EPROBE_DEFER while a provider of
 * them is not registered; false for streams the firmware did not set up.
 */
extern int iommu_firmware_translates(device*consumer,bool*translates);
/* The IOMMU device translating for a consumer, or NULL when it has none. */
extern device*iommu_device_provider(device*consumer);
extern const iommu_domain*iommu_device_domain(device*consumer);
extern int iommu_device_aperture(device*consumer,uint64_t*start,uint64_t*end);
/* A pin keeps its attachment and domain alive while detach drains operations. */
extern int iommu_device_domain_pin(
	device*consumer,const iommu_domain**domain,iommu_domain_pin**pin
);
extern void iommu_domain_pin_put(iommu_domain_pin*pin);
extern int iommu_mapping_guard_lock(iommu_domain_pin*pin);
extern void iommu_mapping_guard_unlock(iommu_domain_pin*pin);
extern int iommu_remap_guarded(iommu_domain_pin*pin,uint64_t iova,uint64_t paddr,
	size_t size,unsigned old_prot,unsigned new_prot);
extern int iommu_owned_get_guarded(iommu_domain_pin*pin,uint64_t iova,uint64_t paddr);
extern bool iommu_device_dma_direct(device*consumer);
/*
 * 0 when the consumer's domain maps [iova, iova + size) to paddr with exactly
 * the attributes prot gives; ENOENT for an unmapped page, EEXIST for another
 * translation or other attributes, ENOTSUP when this cannot be confirmed,
 * EINVAL or ERANGE for arguments iommu_map_device would refuse.
 */
extern int iommu_mapping_matches_device(device*consumer,uint64_t iova,uint64_t paddr,size_t size,unsigned prot);
/* MSI pages remain mapped until the domain's last consumer detaches. */
extern int iommu_map_msi(device*consumer,uint64_t physical,uint64_t mask,uint64_t*address);
extern int iommu_map_device(
	device*consumer,uint64_t iova,uint64_t paddr,size_t size,unsigned prot
);
/* The caller holds a domain pin for the lifetime of this mapping operation. */
extern int iommu_map_pinned_device(
	device*consumer,const iommu_domain*domain,iommu_domain_pin*pin,
	uint64_t iova,uint64_t paddr,
	size_t size,unsigned prot
);
extern size_t iommu_unmap_pinned_device(
	device*consumer,const iommu_domain*domain,iommu_domain_pin*pin,
	uint64_t iova,size_t size
);
extern int iommu_remap_device(
	device*consumer,uint64_t iova,uint64_t paddr,size_t size,
	unsigned old_prot,unsigned new_prot
);
struct dma_sg;
typedef struct iommu_map_stats{
	uint64_t validate_us,snapshot_us,map_us,flush_us,release_us;
}iommu_map_stats;
extern int iommu_find_iova_device(
	device*consumer,uint64_t minimum,uint64_t limit,size_t size,uint64_t*iova
);
/* Search while an admitted DMA operation holds a pin across detach. */
extern int iommu_find_iova_pinned(
	const iommu_domain*domain,iommu_domain_pin*pin,
	uint64_t minimum,uint64_t limit,size_t size,uint64_t*iova
);
extern int iommu_find_iova_aligned_device(
	device*consumer,uint64_t minimum,uint64_t limit,size_t size,uint64_t align,uint64_t*iova
);
extern int iommu_reserved_iova_next(const iommu_domain*domain,uint64_t start,size_t size,uint64_t*next);
extern int iommu_reserved_iova_next_pinned(
	const iommu_domain*domain,iommu_domain_pin*pin,
	uint64_t start,size_t size,uint64_t*next
);
/* Exclude device-local addresses before DMA starts; released at detach. */
extern int iommu_reserve_iova_device(device*consumer,uint64_t start,size_t size);
/* Gives back exactly what iommu_reserve_iova_device reserved; ENOENT if not reserved. */
extern int iommu_unreserve_iova_device(device*consumer,uint64_t start,size_t size);
/* On error, mapped reports the prefix which the caller must retire. */
extern int iommu_map_sg_device(
	device*consumer,uint64_t iova,const struct dma_sg*sg,unsigned count,
	unsigned prot,size_t*mapped,iommu_map_stats*stats
);
extern size_t iommu_unmap_device(device*consumer,uint64_t iova,size_t size);
extern uint64_t iommu_iova_to_phys_device(device*consumer,uint64_t iova);
extern int iommu_device_context_bank(device*consumer,unsigned*bank);
/* The caller keeps the consumer's translation hardware powered. */
extern int iommu_report_faults(device*consumer);
#endif

#ifdef __cplusplus
}
#endif
#endif
