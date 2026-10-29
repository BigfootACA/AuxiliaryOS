/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * What a provider promises a VM in terms of guest-visible resources.
 *
 * The description is data owned by the provider, next to the provider
 * itself, and registered as an initdata item: the bus frontend publishes
 * it as /kernel/virt Platform and validates it, but never invents a
 * layout of its own. A provider that cannot confirm a resource leaves its
 * window zero and does not list the device types that would need it.
 */
#ifndef KERNEL_VIRT_PLATFORM_H
#define KERNEL_VIRT_PLATFORM_H

#include<kernel/core/initdata.h>

#define VIRT_PLATFORM_TIMERS 4

typedef struct virt_platform_gic{
	/* 0 when the provider guarantees no guest irqchip window. */
	unsigned version;
	uint64_t dist_base,dist_size;
	uint64_t redist_base,redist_size,redist_stride;
	uint64_t cpuif_base,cpuif_size;
}virt_platform_gic;

typedef struct virt_platform{
	const char*architecture;
	const char*provider;
	unsigned max_vcpus;
	unsigned min_ipa_bits,max_ipa_bits;
	uint64_t max_memory_size;
	const char*run_model;
	unsigned max_budget_us;
	uint64_t page_size,allocation_alignment,image_alignment;
	uint64_t dtb_capacity;
	uint64_t ram_base_min,ram_base_max,ram_base_default,ram_alignment;
	uint64_t shared_alignment,shared_min_size,shared_max_size;
	bool strict_shared_dma,dma_coherent;
	unsigned max_devices;
	uint64_t mmio_base,mmio_size,mmio_alignment;
	virt_platform_gic gic;
	unsigned spi_first,spi_count;
	const char*psci_conduit;
	/* Absolute INTIDs in secure-physical, nonsecure-physical, virtual and
	 * hyp-physical order; -1 for one the provider does not implement. */
	int32_t timer_ppis[VIRT_PLATFORM_TIMERS];
	uint8_t timer_flags[VIRT_PLATFORM_TIMERS];
	uint64_t counter_hz;
	const char*const*memory_models;
	size_t memory_models_count;
	const char*default_memory_model;
	const char*const*device_types;
	size_t device_types_count;
	const char*const*boot_formats;
	size_t boot_formats_count;
	const char*const*features;
	size_t features_count;
}virt_platform;

/*
 * Machine check of one registered description: every advertised window,
 * interval and enumeration must be self-consistent and fit the ABI the
 * frontend publishes. 0 when it may be shown to callers.
 */
extern int virt_platform_validate(const virt_platform*platform);

#define REGISTER_VIRT_PLATFORM(_name,_platform) \
	INITDATA(virt_platform_##_name,INITDATA_VIRT_PLATFORM,&(_platform))

#endif
