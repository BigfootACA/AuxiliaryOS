// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "dma-coherent-free-test"
#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <libfdt.h>
#include <kernel/core/of.h>
#include <platform.h>
#include <kernel/core/driver.h>
#include <kernel/core/log.h>
#include <kernel/mm/memory.h>
#include <kernel/mm/cache.h>
#include <kernel/mm/page.h>
#include <kernel/mm/fault.h>
#include <kernel/soc/dma.h>
#include <kernel/soc/dma-buffer.h>
#include <kernel/soc/iommu.h>
#include <kernel/interaction/display/display-pipeline.h>
#include <kernel/tests/selftest.h>
#include <kernel/task/task-api.h>
#include "../../drivers/usb/dwc3/dwc3-gadget/gadget-controller.h"
#include <kernel/task/sync.h>
#include <kernel/time/timer.h>
#include "../../drivers/base/dma/dma-private.h"
#ifdef CONFIG_DISPLAY_ADRENO
#include "../../drivers/gpu/adreno/platform.h"
#endif

#define COHERENT_TEST_PAGES 16U
#define COHERENT_CACHE_SEEDS 128U

struct coherent_test;
struct coherent_page {
	uint64_t iova, physical;
	bool mapped;
};

struct coherent_domain {
	iommu_domain core;
	struct coherent_test *test;
	device *consumer;
	struct coherent_page pages[COHERENT_TEST_PAGES];
	spinlock lock;
	bool attached;
};

struct coherent_test {
	struct coherent_test *next, *peer;
	struct dma_race *racer;
	uint64_t storage[512];
	fdt tree;
	device *provider_dev, *consumer_dev;
	iommu_provider provider;
	struct coherent_domain *domain;
	void *cpu;
	void *streaming_cpu;
	dma_addr_t dma, alias, duplicate, nested, streaming_dma;
	size_t size, short_result;
	uint64_t unmap_trace[64];
	unsigned int checks, failed, unmaps, maps, fail_unmap_at, fail_map_at;
	int fail_map_error;
	unsigned int allocs, frees, attaches, detaches;
	unsigned int streaming, flushes;
	unsigned int address_mode, fragmented, fallback_alignment;
	bool top_boundary;

	bool flush_probe;
	void *stream;
	dma_addr_t probe_dma;
	bool hold_map;
	/* Stop the consumer while its next range is being mapped. */
	bool stop_on_map;
	dma_addr_t fragmented_blocks[8];
	void *fragmented_cpus[8];
	unsigned int fragmented_successes;
	unsigned int fragmented_reuses, fragmented_reservations;

	completion map_entered, map_release;
	int provider_node, provider_owner_node, consumer_node;
	bool mixed_owner_decoded;
	bool reenter, reentered, alias_live, duplicate_live, nested_live, deny_unmap, uncached;
	bool partial_unmap, retained_failure, batch_unmap;
	bool failed_cleanup_reentry;
	bool scattered;
	bool race;
	bool windowed, mixed, truncated, payload_ownership;
	bool pause_map, pending_map_entered, release_pending_map;
	bool pause_translate, translate_entered, release_translate;
	uint64_t pending_iova;
	/* Accept any number of pages, and only count the bytes mapped. */
	bool count_only;
	size_t untracked;
};

struct coherent_private {
	struct coherent_test *test;
};

/* Device tombstones retain the fixture tree and callback data. */
static struct coherent_test *coherent_tests;
static unsigned int coherent_serial;
static bool coherent_running;

static bool coherent_check(struct coherent_test *test, bool passed, const char *message)
{
	test->checks++;
	if (!passed) {
		test->failed++;
		log_error("coherent free: %s", message);
	}
	return passed;
}

#define require(test, condition, message) do { \
	if (!coherent_check(test, condition, message)) { \
		r = EIO; \
		goto out; \
	} \
} while (0)

static iommu_domain *coherent_domain_alloc(iommu_provider *provider, device *consumer,
					 const iommu_fwspec *specs,
					 unsigned int count)
{
	struct coherent_test *test = provider->private;
	struct coherent_domain *domain;

	(void)specs;
	(void)count;
	if (!coherent_check(test, provider->dev == test->provider_dev &&
			    provider->dev->status == DEVICE_STARTED,
			    "actual registered provider reached STARTED"))
		return NULL;
	domain = zalloc(sizeof(*domain));
	if (!domain)
		return NULL;
	domain->core.private = domain;
	domain->core.aperture_end = UINT64_MAX;
	if (test->streaming == 2) {
		domain->core.aperture_start = 0x40000000;
		domain->core.aperture_end = 0x4fffffff;
	}
	domain->consumer = consumer;
	domain->test = test;
	spinlock_init(&domain->lock);
	test->domain = domain;
	test->allocs++;
	return &domain->core;
}

static void coherent_domain_free(iommu_domain *core)
{
	struct coherent_domain *domain = core->private;
	struct coherent_test *test = domain->test;

	coherent_check(test, !domain->attached, "free follows actual detach");
	for (unsigned int i = 0; i < COHERENT_TEST_PAGES; i++)
		coherent_check(test, !domain->pages[i].mapped,
			       "no translation remains at domain free");
	test->domain = NULL;
	test->frees++;
	free(domain);
}

static int coherent_attach(iommu_domain *core, device *consumer,
			   const iommu_fwspec *specs, unsigned int count)
{
	struct coherent_domain *domain = core->private;
	struct coherent_test *test = domain->test;

	if (!coherent_check(test, count == 1 && specs[0].args_count == 1 &&
			    specs[0].args[0] == 7 && consumer == domain->consumer,
			    "one real parsed IOMMU stream attaches the consumer"))
		return EINVAL;
	domain->attached = true;
	test->attaches++;
	return 0;
}

static int coherent_detach(iommu_domain *core, device *consumer)
{
	struct coherent_domain *domain = core->private;

	if (domain->consumer != consumer)
		return EINVAL;
	for (unsigned int i = 0; i < COHERENT_TEST_PAGES; i++)
		coherent_check(domain->test, !domain->pages[i].mapped,
			       "translations retire before the streams detach");
	domain->attached = false;
	domain->test->detaches++;
	return 0;
}

static int coherent_map_locked(iommu_domain *core, uint64_t iova, uint64_t physical,
			size_t size, unsigned int prot)
{
	struct coherent_domain *domain = core->private;
	struct coherent_test *test = domain->test;
	unsigned int needed = size / PAGE_SIZE, free_slots = 0;

	test->maps++;
	if (test->maps == test->fail_map_at)
		return test->fail_map_error ?: EIO;
	if (!size || size % PAGE_SIZE || !(prot & (IOMMU_READ | IOMMU_WRITE)))
		return EINVAL;
	if (test->count_only) {
		test->untracked += size;
		return 0;
	}
	for (unsigned int i = 0; i < COHERENT_TEST_PAGES; i++) {
		if (!domain->pages[i].mapped)
			free_slots++;
		else if (domain->pages[i].iova >= iova && domain->pages[i].iova - iova < size)
			return EEXIST;
	}
	if (free_slots < needed)
		return ENOSPC;
	for (size_t offset = 0; offset < size; offset += PAGE_SIZE)
		for (unsigned int i = 0; i < COHERENT_TEST_PAGES; i++)
			if (!domain->pages[i].mapped) {
				domain->pages[i] = (struct coherent_page) {
					.iova = iova + offset,
					.physical = physical + offset, .mapped = true,
				};
				break;
			}
	return 0;
}

static int coherent_map(iommu_domain *core, uint64_t iova, uint64_t physical,
			size_t size, unsigned int prot)
{
	struct coherent_domain *domain = core->private;
	struct coherent_test *test = domain->test;
	int r;

	if (test->pause_map) {
		test->pending_iova = iova;
		__atomic_store_n(&test->pending_map_entered, true, __ATOMIC_RELEASE);
		while (!__atomic_load_n(&test->release_pending_map, __ATOMIC_ACQUIRE))
			task_msleep(1);
	}
	if (__atomic_exchange_n(&test->hold_map, false, __ATOMIC_ACQ_REL)) {
		complete(&test->map_entered);
		r = wait_for_completion_timeout(&test->map_release, 2000);
		if (r)
			return r;
	}
	uintn_t flags = spinlock_lock_irqsave(&domain->lock);
	r = coherent_map_locked(core, iova, physical, size, prot);
	spinlock_unlock_irqrestore(&domain->lock, flags);
	if (!r && __atomic_exchange_n(&test->stop_on_map, false, __ATOMIC_ACQ_REL))
		__atomic_store_n(&test->consumer_dev->dma_stopped, true, __ATOMIC_RELEASE);
	return r;
}

static size_t coherent_unmap_locked(iommu_domain *core, uint64_t iova, size_t size)
{
	struct coherent_domain *domain = core->private;
	struct coherent_test *test = domain->test;

	test->unmaps++;
	if (test->unmaps <= ARRAY_SIZE(test->unmap_trace))
		test->unmap_trace[test->unmaps - 1] = iova;
	if (!coherent_check(test, size && !(size % PAGE_SIZE),
			    "checked free retires an exact page range"))
		return 0;
	if (test->count_only) {
		test->untracked -= size;
		return size;
	}
	if (test->reenter && !test->reentered) {
		test->reentered = true;
		coherent_check(test, dma_free_coherent_checked(test->consumer_dev, test->size,
							    test->cpu, test->dma) == EBUSY,
			       "provider reentry keeps the busy allocation");
		coherent_check(test, dma_map_single(test->consumer_dev, test->cpu, PAGE_SIZE,
						  DMA_BIDIRECTIONAL) == UINT64_MAX,
			       "closing CPU range rejects callback alias admission");
	}
	if (test->failed_cleanup_reentry)
		coherent_check(test, dma_cleanup_failed_coherent(test->consumer_dev) == EBUSY,
			       "failed-allocation provider reentry keeps the reserved record");
	if (test->scattered || test->streaming) {
		size_t limit = test->deny_unmap || test->unmaps == test->fail_unmap_at ?
			       test->short_result : size;
		if(test->partial_unmap&&test->unmaps!=test->fail_unmap_at&&
			!test->retained_failure){
			test->retained_failure=true;
			return 0;
		}

		for (size_t offset = 0; offset < limit; offset += PAGE_SIZE) {
			unsigned int i;

			for (i = 0; i < COHERENT_TEST_PAGES; i++)
				if (domain->pages[i].mapped &&
				    domain->pages[i].iova == iova + offset)
					break;
			if (i == COHERENT_TEST_PAGES)
				return offset;
			domain->pages[i].mapped = false;
		}
		return limit;
	}
	if (test->partial_unmap) {
		if (test->unmaps == test->fail_unmap_at) {
			for (size_t offset = 0; offset < test->short_result; offset += PAGE_SIZE)
				for (unsigned int i = 0; i < COHERENT_TEST_PAGES; i++)
					if (domain->pages[i].mapped &&
					    domain->pages[i].iova == iova + offset)
						domain->pages[i].mapped = false;
			return test->short_result;
		}
		if (!test->retained_failure) {
			test->retained_failure = true;
			return 0;
		}
	}
	if (test->deny_unmap || test->unmaps == test->fail_unmap_at)
		return test->short_result;
	if (test->batch_unmap) {
		for (size_t offset = 0; offset < size; offset += PAGE_SIZE) {
			unsigned int i;

			for (i = 0; i < COHERENT_TEST_PAGES; i++)
				if (domain->pages[i].mapped &&
				    domain->pages[i].iova == iova + offset)
					break;
			if (i == COHERENT_TEST_PAGES)
				return offset;
			domain->pages[i].mapped = false;
		}
		return size;
	}
	for (unsigned int i = 0; i < COHERENT_TEST_PAGES; i++)
		if (domain->pages[i].mapped && domain->pages[i].iova == iova) {
			domain->pages[i].mapped = false;
			return PAGE_SIZE;
		}
	return 0;
}

static size_t coherent_unmap(iommu_domain *core, uint64_t iova, size_t size)
{
	struct coherent_domain *domain = core->private;
	uintn_t flags = spinlock_lock_irqsave(&domain->lock);
	size_t done = coherent_unmap_locked(core, iova, size);

	spinlock_unlock_irqrestore(&domain->lock, flags);
	return done;
}

static uint64_t coherent_translate(iommu_domain *core, uint64_t iova)
{
	struct coherent_domain *domain = core->private;
	struct coherent_test *test = domain->test;
	uint64_t physical = UINT64_MAX;
	uintn_t flags;

	if (test->pause_translate && iova == 0x65000) {
		__atomic_store_n(&test->translate_entered, true, __ATOMIC_RELEASE);
		while (!__atomic_load_n(&test->release_translate, __ATOMIC_ACQUIRE))
			task_msleep(1);
	}
	flags = spinlock_lock_irqsave(&domain->lock);

	for (unsigned int i = 0; i < COHERENT_TEST_PAGES; i++)
		if (domain->pages[i].mapped && iova >= domain->pages[i].iova &&
		    iova - domain->pages[i].iova < PAGE_SIZE) {
			physical = domain->pages[i].physical + iova - domain->pages[i].iova;
			break;
		}
	spinlock_unlock_irqrestore(&domain->lock, flags);
	return physical;
}

static void coherent_flush(iommu_domain *core)
{
	struct coherent_test *test = ((struct coherent_domain *)core->private)->test;

	__atomic_add_fetch(&test->flushes, 1, __ATOMIC_RELAXED);
	if (__atomic_exchange_n(&test->flush_probe, false, __ATOMIC_ACQ_REL))
		test->probe_dma = dma_map_single(test->consumer_dev, test->stream,
					       PAGE_SIZE, DMA_TO_DEVICE);
}

static const iommu_ops coherent_ops = {
	.domain_alloc = coherent_domain_alloc, .domain_free = coherent_domain_free,
	.attach_dev = coherent_attach, .detach_dev = coherent_detach,
	.map = coherent_map, .unmap = coherent_unmap, .iova_to_phys = coherent_translate,
	.flush_all = coherent_flush,
};

static int coherent_provider_probe(device *dev)
{
	struct coherent_test *test = ((struct coherent_private *)dev->data)->test;

	test->provider = (iommu_provider) {
		.dev = dev, .private = test, .iommu_cells = 1, .ops = &coherent_ops,
	};
	return iommu_provider_register(&test->provider);
}

static int coherent_provider_remove(device *dev)
{
	struct coherent_test *test = ((struct coherent_private *)dev->data)->test;

	return iommu_provider_unregister(&test->provider);
}

static int coherent_consumer_probe(device *dev)
{
	return iommu_attach_device(dev);
}

static int coherent_consumer_remove(device *dev)
{
	return iommu_detach_device(dev);
}

static const driver coherent_provider_driver = {
	.id = "coherent-free-provider", .name = "Coherent free RAM IOMMU provider",
	.type = DRIVER_GENERIC, .data_size = sizeof(struct coherent_private),
	.probe = coherent_provider_probe, .remove = coherent_provider_remove,
};

static const driver coherent_consumer_driver = {
	.id = "coherent-free-consumer", .name = "Coherent free RAM consumer",
	.type = DRIVER_GENERIC, .data_size = sizeof(struct coherent_private),
	.probe = coherent_consumer_probe, .remove = coherent_consumer_remove,
};

static int coherent_provider_owner_case(struct coherent_test *test)
{
	uint64_t before_address, inside_address, after_address;
	device *dev = device_create_by_driver(&coherent_consumer_driver);
	bool decoded = false, registered = false;
	int r, cleanup;

	if (!dev)
		return ENOMEM;
	test->consumer_dev = dev;
	((struct coherent_private *)dev->data)->test = test;
	dev->of.fdt = &test->tree;
	dev->of.node = test->provider_owner_node;
	snprintf(dev->id, sizeof(dev->id), "coherent-owner-%u", coherent_serial++);
	r = device_register(drv_system, dev);
	if (r)
		goto out;
	registered = true;
	r = driver_call_probe(dev);
	if (r)
		goto out;
	decoded = !iommu_find_iova_device(dev, 0xf000, 0x1ffff,
					  PAGE_SIZE, &before_address) &&
		before_address == 0xf000 &&
		!iommu_find_iova_device(dev, 0x10000, 0x1ffff,
					PAGE_SIZE, &inside_address) &&
		inside_address == 0x10000 + PAGE_SIZE &&
		!iommu_find_iova_device(dev, 0x10000 + PAGE_SIZE, 0x1ffff,
					PAGE_SIZE, &after_address) &&
		after_address == 0x10000 + PAGE_SIZE;
out:
	cleanup = registered ? device_unregister(dev) : 0;
	if (!r)
		r = cleanup;
	test->consumer_dev = NULL;
	if (r)
		return r;
	if (test->allocs != test->frees || test->attaches != test->detaches)
		return EIO;
	test->allocs = test->frees = test->attaches = test->detaches = 0;
	test->mixed_owner_decoded = decoded;
	return 0;
}

static int coherent_start_provider(struct coherent_test *test)
{
	device *dev = device_create_by_driver(&coherent_provider_driver);
	int r;

	if (!dev)
		return ENOMEM;
	test->provider_dev = dev;
	((struct coherent_private *)dev->data)->test = test;
	dev->of.fdt = &test->tree;
	dev->of.node = test->provider_node;
	snprintf(dev->id, sizeof(dev->id), "coherent-provider-%u", coherent_serial++);
	r = device_register(drv_system, dev);
	return r ? r : driver_call_probe(dev);
}

static int coherent_fixture(struct coherent_test *test)
{
	fdt32_t spec[] = {cpu_to_fdt32(1), cpu_to_fdt32(7),
			 cpu_to_fdt32(2), cpu_to_fdt32(7)};
	device *dev;
	const char *consumer_path = test->address_mode ? "/soc/consumer" :
		(test->windowed || test->streaming >= 3) ? "/usb/consumer" : "/consumer";
	int r, node, consumer_parent = 0;

	test->tree = test->storage;
	r = fdt_create_empty_tree(test->tree, sizeof(test->storage));
	if (r)
		return EINVAL;
	if (fdt_setprop_u32(test->tree, 0, "#address-cells", test->address_mode ? 2 : 1) ||
	    fdt_setprop_u32(test->tree, 0, "#size-cells", test->address_mode ? 2 : 1) ||
	    fdt_add_subnode(test->tree, 0, "provider") < 0)
		return EINVAL;
	if (test->address_mode) {
		fdt32_t ranges[] = {
			cpu_to_fdt32(test->address_mode == 3 ? 0x20000 : 0x10000),
			0, cpu_to_fdt32(0x80001000), cpu_to_fdt32(PAGE_SIZE),
		};

		consumer_parent = fdt_add_subnode(test->tree, 0, "soc");
		if (consumer_parent < 0 ||
		    fdt_setprop_u32(test->tree, consumer_parent, "#address-cells",
				    test->address_mode == 2 ? 1 : 2) ||
		    fdt_setprop_u32(test->tree, consumer_parent, "#size-cells",
				    test->address_mode == 2 ? 1 : 2))
			return EINVAL;
		node = fdt_add_subnode(test->tree, 0, "dma-parent");
		if (node < 0 ||
		    fdt_setprop_u32(test->tree, node, "phandle", 4) ||
		    fdt_setprop_u32(test->tree, node, "#address-cells", 1) ||
		    fdt_setprop_u32(test->tree, node, "#size-cells", 1) ||
		    fdt_setprop_u32(test->tree, node, "#interconnect-cells", 1) ||
		    fdt_setprop(test->tree, node, "dma-ranges", ranges, sizeof(ranges)))
			return EINVAL;
		consumer_parent = fdt_path_offset(test->tree, "/soc");
		if (consumer_parent < 0)
			return EINVAL;
	} else if (test->windowed || test->streaming >= 3) {
		consumer_parent = fdt_add_subnode(test->tree, 0, "usb");
		if (consumer_parent < 0 ||
		    fdt_setprop_u32(test->tree, consumer_parent, "#address-cells", 2) ||
		    fdt_setprop_u32(test->tree, consumer_parent, "#size-cells", 2))
			return EINVAL;
	}
	if (test->streaming == 4) {
		if (fdt_add_subnode(test->tree, 0, "provider-owner") < 0)
			return EINVAL;
		consumer_parent = fdt_path_offset(test->tree, "/usb");
		if (consumer_parent < 0)
			return EINVAL;
	}
	if (fdt_add_subnode(test->tree, consumer_parent, "consumer") < 0)
		return EINVAL;
	if (test->peer) {
		if (fdt_add_subnode(test->tree, 0, "provider-peer") < 0)
			return EINVAL;
		node = of_path_offset(test->tree, "/provider-peer");
		if (fdt_setprop_u32(test->tree, node, "phandle", 2) ||
		    fdt_setprop_u32(test->tree, node, "#iommu-cells", 1))
			return EINVAL;
	}
	node = of_path_offset(test->tree, "/provider");
	if (fdt_setprop_u32(test->tree, node, "phandle", 1) ||
	    fdt_setprop_u32(test->tree, node, "#iommu-cells", 1))
		return EINVAL;
	node = of_path_offset(test->tree, consumer_path);
	if (fdt_setprop(test->tree, node, "iommus", spec,
			test->peer ? sizeof(spec) : 2 * sizeof(*spec)) ||
	    (!test->uncached && fdt_setprop(test->tree, node, "dma-coherent", NULL, 0)))
		return EINVAL;
	if (test->address_mode) {
		fdt32_t link[] = {cpu_to_fdt32(4), cpu_to_fdt32(0)};
		fdt32_t reserved[] = {
			cpu_to_fdt32(2), cpu_to_fdt32(0x10000), cpu_to_fdt32(PAGE_SIZE),
		};
		fdt32_t reg[] = {0, cpu_to_fdt32(0x80001000), 0, cpu_to_fdt32(PAGE_SIZE)};
		const char names[] = "dma-mem";
		int parent, region;

		if (fdt_setprop_u32(test->tree, node, "phandle", 2) ||
		    fdt_setprop_u32(test->tree, node, "memory-region", 3) ||
		    fdt_setprop(test->tree, node, "interconnects", link, sizeof(link)) ||
		    fdt_setprop_string(test->tree, node, "interconnect-names",
					test->address_mode == 2 ? "cpu-mem" : names))
			return EINVAL;
		parent = fdt_add_subnode(test->tree, 0, "reserved-memory");
		if (parent < 0 || fdt_setprop_u32(test->tree, parent, "#address-cells", 2) ||
		    fdt_setprop_u32(test->tree, parent, "#size-cells", 2))
			return EINVAL;
		region = fdt_add_subnode(test->tree, parent, "dma-window");
		if (region < 0 || fdt_setprop_u32(test->tree, region, "phandle", 3) ||
		    fdt_setprop(test->tree, region, "iommu-addresses", reserved, sizeof(reserved)) ||
		    (test->address_mode == 1 && fdt_setprop(test->tree, region, "reg",
							   reg, sizeof(reg))))
			return EINVAL;
	} else if (test->streaming) {
		uint64_t base = test->streaming == 1 ? 0x100000 :
			test->streaming == 2 ? 0x40000000 : 0x90000000;
		uint64_t end = test->streaming == 1 ? 0x200000 :
			test->streaming == 2 ? 0x50000000 : 0xf0000000;
		uint64_t limit = test->streaming >= 3 ? UINT64_MAX : UINT64_C(0xffffffff);
		uint64_t upper = limit - end + 1;
		fdt32_t reserved64[] = {
			cpu_to_fdt32(2), 0, 0, 0, cpu_to_fdt32(base),
			cpu_to_fdt32(2), 0, cpu_to_fdt32(end),
			cpu_to_fdt32(upper >> 32), cpu_to_fdt32(upper),
		};
		fdt32_t reserved32[] = {
			cpu_to_fdt32(2), 0, cpu_to_fdt32(base),
			cpu_to_fdt32(2), cpu_to_fdt32(end), cpu_to_fdt32(upper),
			cpu_to_fdt32(2), cpu_to_fdt32(base + 4 * PAGE_SIZE),
			cpu_to_fdt32(2 * PAGE_SIZE),
		};
		fdt32_t mixed[] = {
			cpu_to_fdt32(3), cpu_to_fdt32(0x10000), cpu_to_fdt32(PAGE_SIZE),
			cpu_to_fdt32(2), 0, 0, 0, cpu_to_fdt32(base),
			cpu_to_fdt32(2), 0, cpu_to_fdt32(end),
			cpu_to_fdt32(upper >> 32), cpu_to_fdt32(upper),
		};
		int parent, region;

		if (fdt_setprop_u32(test->tree, node, "phandle", 2) ||
		    fdt_setprop_u32(test->tree, node, "memory-region",
				    test->streaming == 4 ? 4 : 3))
			return EINVAL;
		parent = fdt_add_subnode(test->tree, 0, "reserved-memory");
		if (parent < 0 || fdt_setprop_u32(test->tree, parent, "#address-cells", 1) ||
		    fdt_setprop_u32(test->tree, parent, "#size-cells", 1))
			return EINVAL;
		region = fdt_add_subnode(test->tree, parent, "dma-window");
		if (region < 0 || fdt_setprop_u32(test->tree, region, "phandle",
						    test->streaming == 4 ? 4 : 3) ||
		    fdt_setprop(test->tree, region, "iommu-addresses",
				test->streaming == 4 ? mixed : test->streaming == 3 ? reserved64 : reserved32,
				test->streaming == 4 ? sizeof(mixed) :
				test->streaming == 3 ? sizeof(reserved64) : sizeof(reserved32)))
			return EINVAL;
		if (test->streaming == 4) {
			node = fdt_path_offset(test->tree, "/provider-owner");
			if (node < 0 || fdt_setprop_u32(test->tree, node, "phandle", 3) ||
			    fdt_setprop_u32(test->tree, node, "memory-region", 4) ||
			    fdt_setprop(test->tree, node, "iommus", spec, 2 * sizeof(*spec)) ||
			    (!test->uncached &&
			     fdt_setprop(test->tree, node, "dma-coherent", NULL, 0)))
				return EINVAL;
		}
	} else if (test->scattered || test->windowed) {
		fdt32_t reserved[] = { cpu_to_fdt32(2), 0, cpu_to_fdt32(0x60000) };
		fdt32_t wide[] = {
			cpu_to_fdt32(2), 0, 0, 0, cpu_to_fdt32(0x10000),
			cpu_to_fdt32(2), 0, cpu_to_fdt32(0x20000),
			cpu_to_fdt32(UINT32_MAX), cpu_to_fdt32(0xfffe0000),
		};
		fdt32_t mixed[] = {
			cpu_to_fdt32(1), cpu_to_fdt32(0x1000), cpu_to_fdt32(PAGE_SIZE),
			cpu_to_fdt32(2), 0, 0, 0, cpu_to_fdt32(0x10000),
			cpu_to_fdt32(2), 0, cpu_to_fdt32(0x20000),
			cpu_to_fdt32(UINT32_MAX), cpu_to_fdt32(0xfffe0000),
		};
		const fdt32_t *property = test->mixed ? mixed : test->windowed ? wide : reserved;
		size_t length = test->mixed ? sizeof(mixed) :
			test->windowed ? sizeof(wide) : sizeof(reserved);
		int region, parent;

		if (test->truncated)
			length -= sizeof(*property);
		if (fdt_setprop_u32(test->tree, node, "phandle", 2) ||
		    fdt_setprop_u32(test->tree, node, "memory-region", 3))
			return EINVAL;
		parent = fdt_add_subnode(test->tree, 0, "reserved-memory");
		if (parent < 0 || fdt_setprop_u32(test->tree, parent, "#address-cells", 1) ||
		    fdt_setprop_u32(test->tree, parent, "#size-cells", 1))
			return EINVAL;
		region = fdt_add_subnode(test->tree, parent, "dma-window");
		if (region < 0 || fdt_setprop_u32(test->tree, region, "phandle", 3) ||
		    fdt_setprop(test->tree, region, "iommu-addresses", property, length))
			return EINVAL;
	}
	test->provider_node = of_path_offset(test->tree, "/provider");
	test->consumer_node = of_path_offset(test->tree, consumer_path);
	test->provider_owner_node = test->streaming == 4 ?
		of_path_offset(test->tree, "/provider-owner") : -1;
	r = coherent_start_provider(test);
	if (r)
		return r;
	if (test->streaming == 4) {
		r = coherent_provider_owner_case(test);
		if (r)
			return r;
	}
	if (test->peer) {
		test->peer->tree = test->tree;
		test->peer->provider_node = of_path_offset(test->tree, "/provider-peer");
		r = coherent_start_provider(test->peer);
		if (r)
			return r;
	}
	dev = device_create_by_driver(&coherent_consumer_driver);
	if (!dev)
		return ENOMEM;
	test->consumer_dev = dev;
	if (test->peer)
		test->peer->consumer_dev = dev;
	((struct coherent_private *)dev->data)->test = test;
	dev->of.fdt = &test->tree;
	dev->of.node = test->consumer_node;
	snprintf(dev->id, sizeof(dev->id), "coherent-consumer-%u", coherent_serial++);
	r = device_register(drv_system, dev);
	return r ? r : driver_call_probe(dev);
}

static int coherent_cache_aliases(struct coherent_test *test)
{
	void *seeds[COHERENT_CACHE_SEEDS] = { 0 };
	uint64_t physical[COHERENT_CACHE_SEEDS];
	unsigned int reused = 0;
	int r = EIO;

	require(test, !dma_is_coherent(test->consumer_dev),
		"cache transition fixture uses an actual noncoherent consumer");
	for (unsigned int i = 0; i < ARRAY_SIZE(seeds); i++) {
		seeds[i] = mm_mem_alloc_align(PAGE_SIZE, PAGE_SIZE);
		require(test, seeds[i], "reserve prior cached page owners");
		physical[i] = mm_virt_to_phys((uintptr_t)seeds[i]);
		memset(seeds[i], 0x11, PAGE_SIZE);
	}
	for (unsigned int i = 0; i < ARRAY_SIZE(seeds); i++) {
		mm_mem_free(seeds[i]);
		seeds[i] = NULL;
	}
	for (unsigned int i = 0; i < 8; i++) {
		test->size = i & 2U ? (i & 1U ? 2U * PAGE_SIZE : PAGE_SIZE + 257U) : PAGE_SIZE;
		size_t mapped_size = round_up(test->size, PAGE_SIZE);

		test->cpu = i & 1U ?
			dma_alloc_noncontiguous(test->consumer_dev, test->size, &test->dma) :
			dma_alloc_coherent(test->consumer_dev, test->size, &test->dma);
		require(test, test->cpu,
			"allocate a native noncacheable coherent view");
		uint64_t phys = iommu_iova_to_phys_device(test->consumer_dev,
							  test->dma);
		void *backing = (void *)mm_phys_to_virt(phys);

		require(test,
			phys != UINT64_MAX && backing && backing != test->cpu,
			"actual translated RAM has separate cached and noncacheable views");
		dma_buffer_view *view = NULL;

		r = dma_buffer_acquire(test->consumer_dev, test->cpu, test->dma,
				       test->size, &view);
		bool uncached = !r && view && view->uncached;

		dma_buffer_put(view);
		require(test, uncached, "allocation registry confirms the returned NC view");
		bool zeroed = true;

		for (size_t j = 0; j < mapped_size; j++)
			if (((volatile uint8_t *)test->cpu)[j])
				zeroed = false;
		require(test, zeroed, "coherent allocation zeros every page including padding");
		for (size_t j = 0; j < mapped_size; j++)
			((uint8_t *)test->cpu)[j] = (uint8_t)(j * 37U + i * 19U);
		for (size_t offset = 0; offset < mapped_size; offset += PAGE_SIZE) {
			phys = iommu_iova_to_phys_device(test->consumer_dev, test->dma + offset);
			backing = (void *)mm_phys_to_virt(phys);
			require(test, phys != UINT64_MAX && backing,
				"every coherent backing page has a cached linear alias");
			for (unsigned int j = 0; j < ARRAY_SIZE(physical); j++)
				if (phys == physical[j]) {
					reused++;
					break;
				}
			cache_wb_inv_data(backing, PAGE_SIZE);
		}
		bool intact = true;

		for (size_t j = 0; j < mapped_size; j++)
			if (((volatile uint8_t *)test->cpu)[j] != (uint8_t)(j * 37U + i * 19U)) {
				intact = false;
				break;
			}
		require(test, intact,
			"prior cached lines cannot overwrite current noncacheable DMA bytes");
		r = dma_free_coherent_checked(test->consumer_dev, test->size,
					      test->cpu, test->dma);
		if (r)
			log_error("DMA cache alias retirement iteration %u size %zu mapped %zu: %s",
				i,test->size,mapped_size,strerror(r));
		require(test, !r,
			"checked unmap completes before cache ownership returns");
		test->cpu = NULL;
	}
	require(test, reused > 0,
		"cache transition actually reuses a seeded prior-owner page");
	log_debug("DMA cache aliases: 8 transitions, %u seeded matches", reused);
	r = 0;
out:
	for (unsigned int i = 0; i < ARRAY_SIZE(seeds); i++)
		mm_mem_free(seeds[i]);
	return r;
}

static int coherent_payload_ownership(struct coherent_test *test)
{
	device *dev = test->consumer_dev;
	void *plain = NULL, *backing;
	dma_addr_t streaming = UINT64_MAX;
	uint64_t physical;
	bool intact;
	int r = EIO;

	test->size = PAGE_SIZE;
	require(test, !dma_is_coherent(dev),
		"payload ownership fixture uses a noncoherent consumer");
	test->cpu = dma_alloc_coherent(dev, test->size, &test->dma);
	require(test, test->cpu && test->dma != UINT64_MAX &&
		      dma_is_coherent_allocation(dev, test->dma, test->size),
		"coherent payload allocation is owned by the payload stream");
	require(test, dma_coherent_is_cpu_coherent(dev, test->cpu),
		"noncoherent payload allocation returns a CPU-coherent view");
	require(test, !dma_sync_coherent(dev, test->cpu, test->dma, test->size),
		"owned coherent payload accepts its coherent ownership barrier");
	physical = iommu_iova_to_phys_device(dev, test->dma);
	backing = physical == UINT64_MAX ? NULL : (void *)mm_phys_to_virt(physical);
	require(test, backing && backing != test->cpu,
		"coherent payload has a distinct cached backing view");
	memset(test->cpu, 0x5a, test->size);
	cache_inv_data(backing, test->size);
	intact = true;
	for (size_t i = 0; i < test->size; i++)
		if (((const uint8_t *)backing)[i] != 0x5a) {
			intact = false;
			break;
		}
	require(test, intact, "CPU writes reach backing without a streaming sync");
	memset(backing, 0xa5, test->size);
	cache_wb_data(backing, test->size);
	mem_barrier();
	intact = true;
	for (size_t i = 0; i < test->size; i++)
		if (((volatile uint8_t *)test->cpu)[i] != 0xa5) {
			intact = false;
			break;
		}
	require(test, intact,
		"device-side backing writes reach CPU without a streaming sync");
	plain = mm_mem_alloc_align(PAGE_SIZE, PAGE_SIZE);
	require(test, plain, "reserve a plain buffer for a streaming mapping");
	streaming = dma_map_single(dev, plain, test->size, DMA_BIDIRECTIONAL);
	require(test, streaming != UINT64_MAX &&
		      dma_sync_coherent(dev, plain, streaming, test->size) == EXDEV,
		"coherent ownership rejects streaming mappings");
	r = 0;
out:
	if (streaming != UINT64_MAX && plain)
		dma_unmap_single(dev, streaming, test->size, DMA_BIDIRECTIONAL);
	mm_mem_free(plain);
	if (test->cpu) {
		int cleanup = dma_free_coherent_checked(dev, test->size,
							test->cpu, test->dma);
		if (cleanup && !r)
			r = cleanup;
		test->cpu = NULL;
	}
	return r;
}

struct dma_race {
	device dev;
	void *cpu;
	bool stop;
	unsigned int loops;
	int error;
};

static int unrelated_mapper(void *arg)
{
	struct dma_race *race = arg;

	while (!__atomic_load_n(&race->stop, __ATOMIC_ACQUIRE)) {
		dma_addr_t dma = dma_map_single(&race->dev, race->cpu, PAGE_SIZE, DMA_TO_DEVICE);

		if (dma == UINT64_MAX) {
			race->error = errno ?: EIO;
			break;
		}
		dma_unmap_single(&race->dev, dma, PAGE_SIZE, DMA_TO_DEVICE);
		race->loops++;
		task_msleep(1);
	}
	return 0;
}

static int noncontiguous_race(struct coherent_test *test)
{
	struct dma_race *race;
	task *worker;
	int r = 0, joined, status;

	race = zalloc(sizeof(*race));
	if (!race)
		return ENOMEM;
	test->racer = race;
	race->cpu = malloc(PAGE_SIZE);
	if (!race->cpu) {
		free(race);
		test->racer = NULL;
		return ENOMEM;
	}
	worker = task_create_kernel_ex("dma-unrelated-map", unrelated_mapper, race,
				       TASK_PRIORITY_DEFAULT, false);
	if (!worker) {
		free(race->cpu);
		free(race);
		test->racer = NULL;
		return ENOMEM;
	}
	r = task_start(worker);
	if (r) {
		task_free(worker);
		free(race->cpu);
		free(race);
		test->racer = NULL;
		return r;
	}
	for (unsigned int i = 0; i < 32; i++) {
		test->cpu = dma_alloc_noncontiguous(test->consumer_dev, test->size, &test->dma);
		if (!test->cpu) {
			r = errno ?: ENOMEM;
			break;
		}
		task_msleep(1);
		r = dma_free_coherent_checked(test->consumer_dev, test->size, test->cpu, test->dma);
		if (r)
			break;
		test->cpu = NULL;
	}
	__atomic_store_n(&race->stop, true, __ATOMIC_RELEASE);
	joined = task_join(worker, &status);
	if (joined)
		return joined;
	if (!coherent_check(test, !r && !status && !race->error && race->loops,
			    "unrelated DMA mapping remains valid during retirement"))
		r = EIO;
	free(race->cpu);
	free(race);
	test->racer = NULL;
	return r;
}

static int top_boundary_case(struct coherent_test *test)
{
	device *dev = test->consumer_dev;
	dma_iommu_batch *batch = NULL;
	void *cpu = NULL;
	dma_addr_t first = UINT64_MAX;
	uint64_t address = UINT64_MAX;
	int r = EIO;

	require(test, !dma_set_mask_and_coherent(dev, UINT32_MAX),
		"32-bit master accepts its full mask");
	test->domain->core.aperture_start = UINT32_MAX - PAGE_SIZE + 1;
	test->domain->core.aperture_end = UINT32_MAX;
	cpu = dma_alloc_noncontiguous(dev, PAGE_SIZE, &first);
	require(test, cpu && first == UINT32_MAX - PAGE_SIZE + 1 &&
		first + PAGE_SIZE - 1 == UINT32_MAX,
		"allocation ending exactly at the 32-bit boundary succeeds");
	require(test, dma_iommu_reserve(dev, UINT32_MAX, PAGE_SIZE, PAGE_SIZE, 0,
				       PAGE_SIZE, &batch, &address) == ENOSPC,
		"an occupied top page is never reused by wraparound");
	require(test, !dma_free_coherent_checked(dev, PAGE_SIZE, cpu, first),
		"retire the successful boundary allocation");
	cpu = NULL;
	require(test, !dma_iommu_reserve(dev, UINT32_MAX, PAGE_SIZE, PAGE_SIZE, 0,
					PAGE_SIZE, &batch, &address) && address == first,
		"the freed top page is reusable without wraparound");
	dma_iommu_unreserve(batch);
	batch = NULL;
	test->domain->core.aperture_end = (uint64_t)UINT32_MAX + PAGE_SIZE;
	cpu = dma_alloc_noncontiguous(dev, PAGE_SIZE + 1, &address);
	require(test, !cpu && address == UINT64_MAX && errno == ENOSPC &&
		!dma_device_has_mappings(dev),
		"one byte beyond the 32-bit master mask returns ENOSPC");
	r = 0;
out:
	dma_iommu_unreserve(batch);
	if (cpu)
		(void)dma_free_coherent_checked(dev, PAGE_SIZE, cpu, first);
	test->domain->core.aperture_start = 0;
	test->domain->core.aperture_end = UINT64_MAX;
	(void)dma_set_mask_and_coherent(dev, UINT64_MAX);
	return r;
}

static int fragmented_progress_case(struct coherent_test *test)
{
	device *dev = test->consumer_dev;
	dma_iommu_batch *reservation = NULL;
	dma_iommu_batch *fragments[16] = {0};
	uint64_t seen[64] = {0};
	uint64_t reserved = UINT64_MAX;
	unsigned int seen_count = 0;
	uint64_t started;
	int r = EIO;

	require(test, !dma_set_mask_and_coherent(dev, 0xfffff),
		"fragmented search accepts a small coherent mask");
	test->domain->core.aperture_start = 0x10000;
	test->domain->core.aperture_end = 0x1ffff;
	for (unsigned int i = 0; i < ARRAY_SIZE(fragments); i++)
		require(test, !dma_iommu_reserve(dev, 0xfffff, PAGE_SIZE, PAGE_SIZE, 0,
			PAGE_SIZE, &fragments[i], &reserved) && reserved == 0x10000 + i * PAGE_SIZE,
			"fill the small aperture with individual reservations");
	for (unsigned int i = 1; i < ARRAY_SIZE(fragments); i += 2) {
		dma_iommu_unreserve(fragments[i]);
		fragments[i] = NULL;
	}
	require(test, dma_iommu_reserve(dev, 0xfffff, 2 * PAGE_SIZE, PAGE_SIZE, 0,
		PAGE_SIZE, &reservation, &reserved) == ENOSPC,
		"alternating holes cannot satisfy a two-page allocation");
	started = timer_read_milliseconds();
	for (unsigned int iteration = 0; iteration < 128; iteration++) {
		unsigned int slot = iteration % ARRAY_SIZE(test->fragmented_blocks);
		uint64_t reserved_address = UINT64_MAX;
		int error;

		if (reservation) {
			dma_iommu_unreserve(reservation);
			reservation = NULL;
		}
		if (!(iteration & 1U)) {
			error = dma_iommu_reserve(dev, 0xfffff, PAGE_SIZE, PAGE_SIZE, 0,
						  PAGE_SIZE, &reservation, &reserved_address);
			require(test, error == ENOSPC ||
				(error == 0 && reserved_address >= 0x10000 &&
				 reserved_address <= 0x1f000),
				"alternating fragment reservation stays inside the small aperture");
			if (!error)
				test->fragmented_reservations++;
		}
		if (test->fragmented_blocks[slot]) {
			void *cpu = test->fragmented_cpus[slot];
			dma_addr_t address = test->fragmented_blocks[slot];

			require(test, cpu && !dma_free_coherent_checked(dev, PAGE_SIZE,
								       cpu, address),
				"fragmented allocation retires deterministically");
			test->fragmented_cpus[slot] = NULL;
			test->fragmented_blocks[slot] = 0;
		}
		test->fragmented_cpus[slot] = dma_alloc_coherent(
			dev, PAGE_SIZE, &test->fragmented_blocks[slot]);
		if (!test->fragmented_cpus[slot]) {
			require(test, errno == ENOSPC,
				"fragmented allocation reports bounded exhaustion");
			continue;
		}
		test->fragmented_successes++;
		require(test, !(test->fragmented_blocks[slot] & (PAGE_SIZE - 1)) &&
			test->fragmented_blocks[slot] >= 0x10000 &&
			test->fragmented_blocks[slot] <= 0x20000 - PAGE_SIZE,
			"every fragmented allocation stays inside the aperture");
		for (unsigned int i = 0; i < ARRAY_SIZE(test->fragmented_blocks); i++)
			require(test, i == slot || !test->fragmented_cpus[i] ||
				test->fragmented_blocks[i] != test->fragmented_blocks[slot],
				"fragmented allocations never overlap another live owner");
		for (unsigned int i = 0; i < seen_count; i++)
			if (seen[i] == test->fragmented_blocks[slot]) {
				test->fragmented_reuses++;
				break;
			}
		if (seen_count < ARRAY_SIZE(seen))
			seen[seen_count++] = test->fragmented_blocks[slot];
		task_yield();
	}
	if (reservation) {
		dma_iommu_unreserve(reservation);
		reservation = NULL;
	}
	require(test, test->fragmented_successes >= 32 &&
		test->fragmented_reuses && test->fragmented_reservations &&
		timer_read_milliseconds() - started < 5000,
		"fragmented reservations make bounded progress and reuse holes");
	for (unsigned int i = 0; i < ARRAY_SIZE(test->fragmented_blocks); i++) {
		void *cpu = test->fragmented_cpus[i];
		dma_addr_t address = test->fragmented_blocks[i];

		if (cpu && address && address != UINT64_MAX)
			require(test, !dma_free_coherent_checked(dev, PAGE_SIZE, cpu, address),
				"fragmented fixture frees every remaining allocation");
		test->fragmented_cpus[i] = NULL;
		test->fragmented_blocks[i] = 0;
	}
	r = 0;
out:
	if (reservation)
		dma_iommu_unreserve(reservation);
	for (unsigned int i = 0; i < ARRAY_SIZE(fragments); i++)
		dma_iommu_unreserve(fragments[i]);
	test->domain->core.aperture_start = 0;
	test->domain->core.aperture_end = UINT64_MAX;
	(void)dma_set_mask_and_coherent(dev, UINT64_MAX);
	return r;
}

static int fallback_alignment_case(struct coherent_test *test)
{
	device *dev = test->consumer_dev;
	uint64_t alignment, offset;
	dma_iommu_batch *reservation = NULL;
	void *mapped;
	dma_addr_t address = UINT64_MAX;
	int r = EIO;

	require(test, !dma_set_mask_and_coherent(dev, UINT64_MAX),
		"fallback order probe accepts the full aperture");
	test->domain->core.aperture_start = 0x10000;
	test->domain->core.aperture_end = 0x3fffff;
	if (test->fallback_alignment == 1) {
		dma_noncontiguous_reserve_policy(PAGE_SIZE, 0x3000, false, &alignment, &offset);
		require(test, !dma_iommu_reserve(dev, UINT64_MAX, PAGE_SIZE, alignment, offset,
			PAGE_SIZE, &reservation, &address) && address == 0x10000,
			"explicit noncontiguous IOVA uses the first free page regardless of color");
	} else {
		dma_noncontiguous_reserve_policy(4 * PAGE_SIZE, 0x3000, true, &alignment, &offset);
		require(test, !dma_iommu_reserve(dev, UINT64_MAX, 3 * PAGE_SIZE, alignment, offset,
			4 * PAGE_SIZE, &reservation, &address) && !(address & (4 * PAGE_SIZE - 1)),
			"coherent fallback drops a color that violates allocation order");
		dma_iommu_unreserve(reservation);
		reservation = NULL;
		dma_noncontiguous_reserve_policy(PAGE_SIZE, 0x3000, true, &alignment, &offset);
		require(test, !dma_iommu_reserve(dev, UINT64_MAX, PAGE_SIZE, alignment, offset,
			PAGE_SIZE, &reservation, &address) && address == 0x203000,
			"coherent fallback preserves a color compatible with allocation order");
	}
	dma_iommu_unreserve(reservation);
	reservation = NULL;
	test->size = PAGE_SIZE;
	mapped = dma_alloc_coherent(dev, test->size, &address);
	require(test, mapped && address >= 0x10000 &&
		      address <= 0x3fffff - (PAGE_SIZE - 1),
		"coherent fallback receives an in-aperture IOVA");
	test->cpu = mapped;
	test->dma = address;
	require(test, !dma_free_coherent_checked(dev, test->size, mapped, address),
		"retire the coherent fallback probe");
	test->cpu = NULL;
	test->domain->core.aperture_start = 0;
	test->domain->core.aperture_end = UINT64_MAX;
	r = 0;
out:
	dma_iommu_unreserve(reservation);
	test->domain->core.aperture_start = 0;
	test->domain->core.aperture_end = UINT64_MAX;
	(void)dma_set_mask_and_coherent(dev, UINT64_MAX);
	return r;
}

static int noncontiguous_case(struct coherent_test *test)
{
	device *dev = test->consumer_dev;
	uint64_t probe = UINT64_MAX;
	unsigned int before;
	int r = EIO;

	if (test->fallback_alignment)
		return fallback_alignment_case(test);
	test->size = 3 * PAGE_SIZE;
	require(test, !dma_set_mask_and_coherent(dev, 0xfffff), "accept a small IOVA aperture");
	test->domain->core.aperture_start = 0x61000;
	test->domain->core.aperture_end = 0x63fff;
	test->cpu = dma_alloc_coherent(dev, test->size, &test->dma);
	require(test, !test->cpu && test->dma == UINT64_MAX && !dma_device_has_mappings(dev),
		"coherent allocation cannot relax its order to fit an unaligned aperture");
	r = iommu_find_iova_device(dev, PAGE_SIZE, dev->dma_mask,
				   test->size, &probe);
	require(test, !r && probe == 0x61000,
		"the complete scattered allocation is available in the page-aligned aperture");
	test->cpu = dma_alloc_noncontiguous(dev, test->size, &test->dma);
	require(test, test->cpu && test->dma == 0x61000 &&
		      test->dma + test->size - 1 <= 0xfffff,
		"explicit scattered buffers fit a page-aligned aperture without order padding");
	for (size_t i = 0; i < test->size; i += PAGE_SIZE)
		require(test, iommu_iova_to_phys_device(dev, test->dma + i) ==
			      mm_virt_to_phys((uintn_t)test->cpu + i) &&
			      mm_virt_to_phys((uintn_t)test->cpu + i) > dev->coherent_dma_mask,
			"every IOVA page translates to the owned backing above the DMA mask");
	test->alias = dma_map_single(dev, (uint8_t *)test->cpu + PAGE_SIZE / 2,
				     PAGE_SIZE, DMA_BIDIRECTIONAL);
	test->alias_live = test->alias != UINT64_MAX;
	require(test, test->alias == test->dma + PAGE_SIZE / 2 &&
		      dma_free_coherent_checked(dev, test->size, test->cpu, test->dma) == EBUSY,
		"an alias spanning backing pages pins the entire translated allocation");
	dma_unmap_single(dev, test->alias, PAGE_SIZE, DMA_BIDIRECTIONAL);
	test->alias_live = false;
	test->fail_unmap_at = test->unmaps + 1;
	test->short_result = PAGE_SIZE;
	test->partial_unmap = true,test->reenter = true;
	require(test, dma_free_coherent_checked(dev, test->size, test->cpu, test->dma) == EIO &&
		      iommu_iova_to_phys_device(dev, test->dma) == UINT64_MAX &&
		      iommu_iova_to_phys_device(dev, test->dma + PAGE_SIZE) != UINT64_MAX &&
		      dma_is_coherent_allocation(dev, test->dma, test->size) &&
		      iommu_detach_device(dev) == EBUSY,
		"partial unmap retains pages and blocks domain retirement");
	before = test->unmaps;
	require(test, !dma_free_coherent_checked(dev, test->size, test->cpu, test->dma),
		"checked retry finishes retirement of scattered backing");
	test->cpu = NULL;
	require(test, test->unmap_trace[before] == test->dma + PAGE_SIZE &&
		      !dma_device_has_mappings(dev),
		"retirement resumes after the confirmed prefix and releases all reservations");
	test->domain->core.aperture_start = 0;
	test->domain->core.aperture_end = UINT64_MAX;
	r = test->race ? noncontiguous_race(test) : 0;
out:
	return r;
}

/*
 * A long-lived buffer view only pins CPU pages.  The EFI handoff must still be
 * able to tear the device translations down, as dma_handoff_stop() does, while
 * a scanout buffer's view is held.
 */
static int buffer_view_case(struct coherent_test *test)
{
	device *dev = test->consumer_dev;
	dma_buffer_view *view = NULL;
	int r = EIO;

	test->size = 3 * PAGE_SIZE;
	test->cpu = dma_alloc_noncontiguous(dev, test->size, &test->dma);
	require(test, test->cpu && test->dma != UINT64_MAX &&
		      dma_is_coherent_allocation(dev, test->dma, test->size),
		"scattered buffer owns an IOMMU translation for the view fixture");
	memset(test->cpu, 0x6b, test->size);
	require(test, !dma_buffer_acquire(dev, test->cpu, test->dma, test->size, &view) && view,
		"a buffer view pins the exact owned allocation");
	require(test, dma_free_coherent_checked(dev, test->size, test->cpu, test->dma) == EBUSY &&
		      dma_is_coherent_allocation(dev, test->dma, test->size),
		"a live buffer view still refuses retirement of the allocation");
	__atomic_store_n(&dev->dma_stopped, true, __ATOMIC_RELEASE);
	require(test, !dma_shutdown_unmap(dev),
		"a live buffer view does not block the handoff DMA shutdown");
	require(test, iommu_iova_to_phys_device(dev, test->dma) == UINT64_MAX,
		"handoff shutdown removed the IOMMU translations under the live view");
	require(test, ((uint8_t *)view->cpu)[0] == 0x6b &&
		      ((uint8_t *)view->cpu)[test->size - 1] == 0x6b,
		"the view keeps the CPU pages after the translations are gone");
	require(test, dma_free_coherent_checked(dev, test->size, test->cpu, test->dma) == EBUSY,
		"the allocation is still pinned by the view after shutdown");
	dma_buffer_put(view);
	view = NULL;
	require(test, !dma_free_coherent_checked(dev, test->size, test->cpu, test->dma),
		"the allocation retires once the last view is dropped");
	test->cpu = NULL;
	require(test, !dma_device_has_mappings(dev) && !dma_cleanup_failed_coherent(dev),
		"no native DMA ownership remains after the view and allocation are gone");
	r = 0;
out:
	if (view)
		dma_buffer_put(view);
	__atomic_store_n(&dev->dma_stopped, false, __ATOMIC_RELEASE);
	return r;
}

static int pending_mapper(void *arg)
{
	struct coherent_test *test = arg;

	test->cpu = dma_alloc_noncontiguous(test->consumer_dev, test->size, &test->dma);
	return test->cpu ? 0 : (errno ?: EIO);
}

struct detach_race {
	struct coherent_test *test;
	bool ready, go;
};

static int pending_detacher(void *arg)
{
	struct detach_race *race = arg;

	__atomic_store_n(&race->ready, true, __ATOMIC_RELEASE);
	while (!__atomic_load_n(&race->go, __ATOMIC_ACQUIRE))
		task_yield();
	return iommu_detach_device(race->test->consumer_dev);
}

static int pending_reservation_race(struct coherent_test *test)
{
	task *worker, *detacher = NULL;
	struct detach_race race = { .test = test };
	int r, joined, status, detach_status = 0;
	bool entered = false, rejected = false, detach_started = false;

	test->pause_map = true;
	worker = task_create_kernel_ex("dma-pending-map", pending_mapper, test,
				       TASK_PRIORITY_DEFAULT, false);
	if (!worker)
		return ENOMEM;
	r = task_start(worker);
	if (r) {
		task_free(worker);
		return r;
	}
	for (unsigned int i = 0; i < 2000; i++) {
			if (__atomic_load_n(&test->pending_map_entered, __ATOMIC_ACQUIRE)) {
			entered = true;
			break;
		}
		task_msleep(1);
	}
	if (entered) {
		detacher = task_create_kernel_ex("dma-pending-detach", pending_detacher, &race,
					       TASK_PRIORITY_DEFAULT, false);
		if (detacher && !task_start(detacher)) {
			detach_started = true;
			for (unsigned int i = 0; i < 2000; i++) {
				if (__atomic_load_n(&race.ready, __ATOMIC_ACQUIRE))
					break;
				task_msleep(1);
			}
			__atomic_store_n(&race.go, true, __ATOMIC_RELEASE);
		} else if (detacher) task_free(detacher);
		rejected = iommu_iova_to_phys_device(test->consumer_dev, test->pending_iova) ==
			   UINT64_MAX && iommu_reserve_iova_device(test->consumer_dev,
							     test->pending_iova, PAGE_SIZE) == EBUSY;
		if (detach_started && task_join(detacher, &detach_status))
			detach_status = EIO;
	}
	__atomic_store_n(&test->release_pending_map, true, __ATOMIC_RELEASE);
	joined = task_join(worker, &status);
	test->pause_map = false;
	if (joined)
		return joined;
	if (!coherent_check(test, entered && rejected && !status && detach_started &&
			    detach_status == EBUSY,
			    "pending DMA claim serializes reservation and detach"))
		return EIO;
	r = dma_free_coherent_checked(test->consumer_dev, test->size, test->cpu, test->dma);
	if (!r)
		test->cpu = NULL;
	return r;
}

static int pending_direct_mapper(void *arg)
{
	struct coherent_test *test = arg;

	return iommu_map_device(test->consumer_dev, 0x64000, 0x100000,
				PAGE_SIZE, IOMMU_READ);
}

static int direct_reservation_race(struct coherent_test *test)
{
	task *worker;
	int r, joined, status;
	bool entered = false, rejected = false;

	test->pause_map = true;
	__atomic_store_n(&test->pending_map_entered, false, __ATOMIC_RELEASE);
	__atomic_store_n(&test->release_pending_map, false, __ATOMIC_RELEASE);
	worker = task_create_kernel_ex("iommu-pending-map", pending_direct_mapper, test,
				       TASK_PRIORITY_DEFAULT, false);
	if (!worker)
		return ENOMEM;
	r = task_start(worker);
	if (r) {
		task_free(worker);
		return r;
	}
	for (unsigned int i = 0; i < 2000; i++) {
		if (__atomic_load_n(&test->pending_map_entered, __ATOMIC_ACQUIRE)) {
			entered = true;
			break;
		}
		task_msleep(1);
	}
	if (entered)
		rejected = iommu_iova_to_phys_device(test->consumer_dev, 0x64000) ==
			   UINT64_MAX && iommu_reserve_iova_device(test->consumer_dev,
							     0x64000, PAGE_SIZE) == EBUSY;
	__atomic_store_n(&test->release_pending_map, true, __ATOMIC_RELEASE);
	joined = task_join(worker, &status);
	test->pause_map = false;
	if (joined)
		return joined;
	if (!status && iommu_unmap_device(test->consumer_dev, 0x64000, PAGE_SIZE) != PAGE_SIZE)
		return EIO;
	return coherent_check(test, entered && rejected && !status,
			      "pending direct map rejects an overlapping reservation") ? 0 : EIO;
}

static int pending_reserver(void *arg)
{
	struct coherent_test *test = arg;

	return iommu_reserve_iova_device(test->consumer_dev, 0x65000, PAGE_SIZE);
}

static int reservation_first_race(struct coherent_test *test)
{
	task *worker;
	int r, joined, status;
	bool entered = false, rejected = false;

	test->pause_translate = true;
	worker = task_create_kernel_ex("iommu-pending-reserve", pending_reserver, test,
				       TASK_PRIORITY_DEFAULT, false);
	if (!worker)
		return ENOMEM;
	r = task_start(worker);
	if (r) {
		task_free(worker);
		return r;
	}
	for (unsigned int i = 0; i < 2000; i++) {
		if (__atomic_load_n(&test->translate_entered, __ATOMIC_ACQUIRE)) {
			entered = true;
			break;
		}
		task_msleep(1);
	}
	if (entered)
		rejected = iommu_map_device(test->consumer_dev, 0x65000, 0x100000,
					    PAGE_SIZE, IOMMU_READ) == EBUSY;
	__atomic_store_n(&test->release_translate, true, __ATOMIC_RELEASE);
	joined = task_join(worker, &status);
	test->pause_translate = false;
	if (joined)
		return joined;
	if (!coherent_check(test, entered && rejected && !status,
			    "pending reservation rejects a concurrent direct map"))
		return EIO;
	if (iommu_map_device(test->consumer_dev, 0x65000, 0x100000, PAGE_SIZE, IOMMU_READ))
		return EIO;
	return iommu_unmap_device(test->consumer_dev, 0x65000, PAGE_SIZE) == PAGE_SIZE ? 0 : EIO;
}

static int reservation_detach_race(struct coherent_test *test)
{
	struct detach_race race = { .test = test };
	iommu_domain *domain = &test->domain->core;
	task *reserver, *detacher = NULL;
	uint64_t next = 0;
	int r, reserve_status = EIO, detach_status = EIO;
	bool entered = false, detach_started = false, unpublished = false, visible = false;

	test->pause_translate = true;
	__atomic_store_n(&test->translate_entered, false, __ATOMIC_RELEASE);
	__atomic_store_n(&test->release_translate, false, __ATOMIC_RELEASE);
	reserver = task_create_kernel_ex("iommu-reserve-detach", pending_reserver, test,
					 TASK_PRIORITY_DEFAULT, false);
	if (!reserver)
		return ENOMEM;
	if ((r = task_start(reserver))) {
		task_free(reserver);
		return r;
	}
	for (unsigned int i = 0; i < 2000; i++) {
		if (__atomic_load_n(&test->translate_entered, __ATOMIC_ACQUIRE)) {
			entered = true;
			break;
		}
		task_msleep(1);
	}
	if (entered) {
		detacher = task_create_kernel_ex("iommu-drain-detach", pending_detacher, &race,
					       TASK_PRIORITY_DEFAULT, false);
		if (detacher && !task_start(detacher)) {
			detach_started = true;
			__atomic_store_n(&race.go, true, __ATOMIC_RELEASE);
			for (unsigned int i = 0; i < 2000; i++) {
				if (!iommu_device_is_attached(test->consumer_dev)) {
					unpublished = true;
					break;
				}
				task_msleep(1);
			}
			if (unpublished)
				visible = !iommu_reserved_iova_next(domain, 0x65000, PAGE_SIZE, &next) &&
					  next == 0x66000;
		} else if (detacher) task_free(detacher);
	}
	__atomic_store_n(&test->release_translate, true, __ATOMIC_RELEASE);
	if (task_join(reserver, &reserve_status)) reserve_status = EIO;
	if (detach_started && task_join(detacher, &detach_status)) detach_status = EIO;
	test->pause_translate = false;
	if (!coherent_check(test, entered && unpublished && visible && !reserve_status &&
			    detach_started && !detach_status,
			    "reservation remains visible while detach drains its owner"))
		return EIO;
	return iommu_attach_device(test->consumer_dev);
}

static int reserved_iova_case(struct coherent_test *test)
{
	device *dev = test->consumer_dev;
	uint64_t address;
	dma_addr_t oversized_dma;
	void *oversized;
	bool fixed_mapped = false;
	int r = EIO;

	test->size = PAGE_SIZE;
	require(test, !dma_set_mask_and_coherent(dev, 0x100ffff), "constrain low IOVA allocation");
	test->domain->core.aperture_start = 0;
	test->domain->core.aperture_end = 0x100ffff;
	require(test, !iommu_reserve_iova_device(dev, 0, 0x1000000),
		"reserve the low 16 MiB including the GMEM aperture");
	require(test, iommu_find_iova_device(dev, 0, 0xffffff, PAGE_SIZE, &address) == ENOSPC &&
		      !iommu_find_iova_device(dev, 0, 0x100ffff, PAGE_SIZE, &address) &&
		      address == 0x1000000,
		"IOVA search excludes all of the low 16 MiB");
	require(test, !iommu_reserve_iova_device(dev, 0x1000000, PAGE_SIZE) &&
		      !iommu_find_iova_device(dev, 0, 0x100ffff, PAGE_SIZE, &address) &&
		      address == 0x1001000,
		"ordinary IOVA search also skips the fixed firmware alias");
	test->cpu = dma_alloc_coherent(dev, test->size, &test->dma);
	require(test, test->cpu && test->dma >= 0x1001000,
		"coherent fallback excludes the low 16 MiB and fixed alias");
	require(test, !iommu_map_device(dev, 0x1000000,
					iommu_iova_to_phys_device(dev, test->dma), PAGE_SIZE, IOMMU_READ),
		"the owner can deliberately map its reserved fixed alias");
	fixed_mapped = true;
	require(test, iommu_reserve_iova_device(dev, 0x1000000, PAGE_SIZE) == EBUSY,
		"a repeated reservation detects an already mapped owner alias");
	require(test, iommu_unmap_device(dev, 0x1000000, PAGE_SIZE) == PAGE_SIZE,
		"retire the fixed alias before its coherent backing");
	fixed_mapped = false;
	require(test, !dma_free_coherent_checked(dev, test->size, test->cpu, test->dma),
		"retire the coherent allocation above the low reservation");
	test->cpu = NULL;
	test->cpu = dma_alloc_noncontiguous(dev, test->size, &test->dma);
	require(test, test->cpu && test->dma >= 0x1001000,
		"noncontiguous allocation excludes the low 16 MiB and fixed alias");
	require(test, !dma_free_coherent_checked(dev, test->size, test->cpu, test->dma),
		"retire the noncontiguous allocation above the low reservation");
	test->cpu = NULL;
	require(test, iommu_unreserve_iova_device(dev, 0x1000000, 2 * PAGE_SIZE) == ENOENT &&
		      !iommu_unreserve_iova_device(dev, 0x1000000, PAGE_SIZE) &&
		      iommu_unreserve_iova_device(dev, 0x1000000, PAGE_SIZE) == ENOENT,
		"unreserve gives back exactly one earlier reservation, once");
	require(test, !iommu_find_iova_device(dev, 0, 0x100ffff, PAGE_SIZE, &address) &&
		      address == 0x1000000,
		"IOVA search uses an address again once its reservation is given back");
	require(test, iommu_find_iova_device(dev, 0, 0xffffff, PAGE_SIZE, &address) == ENOSPC,
		"the low 16 MiB reservation is untouched by the other unreserve");
	require(test, !iommu_detach_device(dev) && !iommu_attach_device(dev),
		"detach releases the low reservation before the aperture test");
	require(test, !dma_set_mask_and_coherent(dev, 0xfffff), "constrain reserved IOVA allocation");
	test->domain->core.aperture_start = 0x61000;
	test->domain->core.aperture_end = 0x65fff;
	require(test, !pending_reservation_race(test),
		"reservation and pending DMA map are serialized");
	require(test, !direct_reservation_race(test),
		"reservation and pending direct map are serialized");
	require(test, !reservation_first_race(test),
		"pending reservation blocks maps until the owner can use it");
	require(test, !iommu_detach_device(dev) && !iommu_attach_device(dev),
		"detach releases the reservation-first test range");
	test->domain->core.aperture_start = 0x61000;
	test->domain->core.aperture_end = 0x65fff;
	require(test, !reservation_detach_race(test),
		"reservation remains excluded throughout detach");
	test->domain->core.aperture_start = 0x61000;
	test->domain->core.aperture_end = 0x65fff;
	require(test, iommu_reserve_iova_device(dev, 0x61001, PAGE_SIZE) == EINVAL &&
		      iommu_reserve_iova_device(dev, 0x61000, 0) == EINVAL &&
		      iommu_reserve_iova_device(dev, UINT64_MAX - PAGE_SIZE + 1, 2 * PAGE_SIZE) == EINVAL &&
		      iommu_reserve_iova_device(dev, 0x60000, PAGE_SIZE) == ERANGE,
		"reserved holes reject invalid alignment, size, overflow and aperture");
	require(test, !iommu_reserve_iova_device(dev, 0x61000, 2 * PAGE_SIZE) &&
		      !iommu_reserve_iova_device(dev, 0x61000, 2 * PAGE_SIZE) &&
		      !iommu_reserve_iova_device(dev, 0x62000, PAGE_SIZE),
		"device-local reservation is idempotent for repeated and contained holes");
	require(test, !iommu_find_iova_device(dev, 0x61000, 0x65fff, PAGE_SIZE, &address) &&
		      address == 0x63000 && iommu_iova_to_phys_device(dev, 0x61000) == UINT64_MAX,
		"unmapped device-local memory is excluded from the ordinary IOVA search");
	test->cpu = dma_alloc_coherent(dev, test->size, &test->dma);
	require(test, test->cpu && test->dma >= 0x63000 && test->dma <= 0x65000 &&
		      iommu_reserve_iova_device(dev, test->dma, PAGE_SIZE) == EBUSY,
		"coherent fallback skips the hole and reservation refuses an occupied IOVA");
	memset(test->cpu, 0x5a, test->size);
	oversized = dma_alloc_noncontiguous(dev, 3 * PAGE_SIZE, &oversized_dma);
	if (oversized)
		(void)dma_free_coherent_checked(dev, 3 * PAGE_SIZE, oversized, oversized_dma);
	require(test, !oversized && oversized_dma == UINT64_MAX &&
		      *(volatile uint8_t *)test->cpu == 0x5a &&
		      iommu_iova_to_phys_device(dev, test->dma) != UINT64_MAX,
		"allocation cannot consume a reserved hole when ordinary space is exhausted");
	require(test, !dma_free_coherent_checked(dev, test->size, test->cpu, test->dma),
		"retire the allocation beside device-local memory");
	test->cpu = NULL;
	require(test, iommu_find_iova_device(dev, 0x61000, 0x62fff, PAGE_SIZE, &address) == ENOSPC,
		"freeing an ordinary allocation keeps the device-local reservation");
	require(test, !iommu_detach_device(dev) && !iommu_attach_device(dev),
		"detach and recreate the consumer domain after all DMA retires");
	test->domain->core.aperture_start = 0x61000;
	test->domain->core.aperture_end = 0x65fff;
	require(test, !iommu_find_iova_device(dev, 0x61000, 0x62fff, PAGE_SIZE, &address) &&
		      address == 0x61000,
		"consumer detach releases its device-local reservation");
	r = 0;
out:
	if (fixed_mapped)
		(void)iommu_unmap_device(dev, 0x1000000, PAGE_SIZE);
	return r;
}

struct streaming_race {
	device *dev;
	void *cpu;
	dma_addr_t address;
	completion done, release;
};

static int streaming_mapper(void *argument)
{
	struct streaming_race *race = argument;

	race->address = dma_map_single(race->dev, race->cpu, PAGE_SIZE, DMA_TO_DEVICE);
	complete(&race->done);
	(void)wait_for_completion_uninterruptible(&race->release);
	if (race->address != UINT64_MAX)
		dma_unmap_single(race->dev, race->address, PAGE_SIZE, DMA_TO_DEVICE);
	return 0;
}

static int streaming_concurrent(struct coherent_test *test, bool stop)
{
	struct streaming_race race = {.dev = test->consumer_dev, .cpu = test->stream,
		.address = UINT64_MAX};
	dma_addr_t address = UINT64_MAX;
	task *worker;
	bool entered;
	int joined, r;

	completion_init(&race.done, "streaming-map-done");
	completion_init(&race.release, "streaming-map-release");
	completion_init(&test->map_entered, "streaming-provider-entered");
	completion_init(&test->map_release, "streaming-provider-release");
	test->hold_map = true;
	worker = task_create_kernel_ex("streaming-mapper", streaming_mapper, &race,
				       TASK_PRIORITY_DEFAULT, false);
	if (!worker)
		return ENOMEM;
	r = task_start(worker);
	if (r) {
		task_free(worker);
		return r;
	}
	entered = !wait_for_completion_timeout(&test->map_entered, 1000);
	if (entered && stop) {
		__atomic_store_n(&test->consumer_dev->dma_stopped, true, __ATOMIC_RELEASE);
		coherent_check(test, dma_shutdown_unmap(test->consumer_dev) == EBUSY &&
			iommu_detach_device(test->consumer_dev) == EBUSY,
			"an in-flight provider map blocks shutdown and domain retirement");
	} else if (entered)
		address = dma_map_single(test->consumer_dev, (uint8_t *)test->stream + PAGE_SIZE,
					 PAGE_SIZE, DMA_TO_DEVICE);
	complete_all(&test->map_release);
	r = wait_for_completion_timeout(&race.done, 2000);
	if (stop)
		coherent_check(test, entered && !r && race.address == UINT64_MAX &&
			!dma_device_has_mappings(test->consumer_dev),
			"a concurrent stop rolls back the map before returning a DMA address");
	else
		coherent_check(test, entered && !r && address != UINT64_MAX &&
			race.address != UINT64_MAX && address != race.address,
			"a second mapper skips the reservation before the first provider map completes");
	if (address != UINT64_MAX)
		dma_unmap_single(test->consumer_dev, address, PAGE_SIZE, DMA_TO_DEVICE);
	complete_all(&race.release);
	joined = task_join(worker, NULL);
	if (stop)
		__atomic_store_n(&test->consumer_dev->dma_stopped, false, __ATOMIC_RELEASE);
	return r ? r : joined;
}

static int streaming_small_ranges(struct coherent_test *test, uint64_t physical)
{
	static const size_t lengths[] = {1, 8, 64};
	static const size_t offsets[] = {0, 3, PAGE_SIZE - 4};
	device *dev = test->consumer_dev;
	dma_addr_t address = UINT64_MAX;
	dma_direction direction = DMA_TO_DEVICE;
	dma_sg sg[3] = {0};
	size_t length = 0;
	unsigned int mapped = 0;
	int r = EIO;

	for (unsigned int d = 0; d <= DMA_BIDIRECTIONAL; d++) {
		direction = (dma_direction)d;
		for (unsigned int o = 0; o < ARRAY_SIZE(offsets); o++)
			for (unsigned int l = 0; l < ARRAY_SIZE(lengths); l++) {
				size_t offset = offsets[o];
				unsigned int maps = test->maps, unmaps = test->unmaps;
				size_t span;
				uint64_t first;

				length = lengths[l];
				span = round_up(offset + length, PAGE_SIZE);
				address = dma_map_single(dev, (uint8_t *)test->stream + offset,
							length, direction);
				require(test, address != UINT64_MAX &&
					(address & (PAGE_SIZE - 1)) == offset,
					"sub-page streaming map preserves its physical byte offset");
				first = round_down(address, PAGE_SIZE);
				require(test, test->maps - maps == span / PAGE_SIZE &&
					iommu_iova_to_phys_device(dev, address) == physical + offset &&
					iommu_iova_to_phys_device(dev, address + length - 1) ==
					physical + offset + length - 1 &&
					iommu_iova_to_phys_device(dev, first + span) == UINT64_MAX,
					"map only the containing granules including a crossing buffer");
				dma_sync_single_for_cpu(dev, address, length, direction);
				dma_sync_single_for_device(dev, address, length, direction);
				dma_sync_single_for_cpu(dev, address + length - 1, 1, direction);
				dma_sync_single_for_device(dev, address + length - 1, 1, direction);
				dma_unmap_single(dev, address, length, direction);
				address = UINT64_MAX;
				require(test, test->unmaps == unmaps + 1 &&
					!dma_device_has_mappings(dev) &&
					iommu_iova_to_phys_device(dev, first) == UINT64_MAX &&
					iommu_iova_to_phys_device(dev, first + span - 1) == UINT64_MAX,
					"exact sub-page unmap retires the original rounded span");
			}
		for (unsigned int i = 0; i < ARRAY_SIZE(sg); i++)
			sg[i] = (dma_sg) {.cpu = (uint8_t *)test->stream + offsets[i],
				.len = lengths[i], .addr = UINT64_MAX};
		mapped = dma_map_sg(dev, sg, ARRAY_SIZE(sg), direction);
		require(test, mapped == ARRAY_SIZE(sg), "map unaligned sub-page and crossing SG entries");
		for (unsigned int i = 0; i < mapped; i++)
			require(test, sg[i].mapped && sg[i].addr != UINT64_MAX,
				"successful SG map marks every mapped entry");
		for (unsigned int i = 0; i < mapped; i++) {
			require(test, iommu_iova_to_phys_device(dev, sg[i].addr) == physical + offsets[i] &&
				iommu_iova_to_phys_device(dev, sg[i].addr + sg[i].len - 1) ==
				physical + offsets[i] + lengths[i] - 1,
				"every unaligned SG entry retains both boundary translations");
			dma_sync_single_for_cpu(dev, sg[i].addr, sg[i].len, direction);
			dma_sync_single_for_device(dev, sg[i].addr, sg[i].len, direction);
		}
		dma_sync_sg_for_cpu(dev, sg, mapped, direction);
		dma_sync_sg_for_device(dev, sg, mapped, direction);
		dma_unmap_sg(dev, sg, mapped, direction);
		mapped = 0;
		require(test, !dma_device_has_mappings(dev), "unaligned SG unmap releases every entry");
	}
	r = 0;
out:
	if (address != UINT64_MAX)
		dma_unmap_single(dev, address, length, direction);
	if (mapped)
		dma_unmap_sg(dev, sg, mapped, direction);
	return r;
}

static int streaming_write(device *dev, dma_addr_t address, size_t size,
			   uint64_t physical, volatile uint8_t *alias, uint8_t value)
{
	for (size_t i = 0; i < size; i++) {
		uint64_t at = !iommu_device_is_attached(dev) || iommu_device_dma_direct(dev) ?
			address + i : iommu_iova_to_phys_device(dev, address + i);

		if (at < physical || at - physical >= 4 * PAGE_SIZE)
			return EFAULT;
		alias[at - physical] = value;
	}
	mem_barrier();
	return 0;
}

static int streaming_cache_ranges(struct coherent_test *test, device *dev,
				 volatile uint8_t *alias, uint64_t physical)
{
	static const size_t offsets[] = {3, 129, PAGE_SIZE - 4};
	static const size_t lengths[] = {1, 64, 128};
	volatile uint8_t *cpu = test->stream;
	dma_sg sg[ARRAY_SIZE(offsets)] = {0};
	dma_addr_t address = UINT64_MAX;
	size_t length = 0;
	unsigned int mapped = 0, stale = 0;
	struct page *owner = virt_to_page(test->stream);
	uint32_t owner_flags = owner->flags;
	int32_t owner_refs = owner->refcount;
	int r = EIO;

	for (unsigned int o = 0; o < ARRAY_SIZE(offsets); o++)
		for (unsigned int l = 0; l < ARRAY_SIZE(lengths); l++) {
			size_t offset = offsets[o];

			length = lengths[l];
			memset(test->stream, 0x11, 4 * PAGE_SIZE);
			address = dma_map_single(dev, (void *)(cpu + offset),
						length, DMA_FROM_DEVICE);
			require(test, address != UINT64_MAX, "map noncoherent receive bytes");
			/* Model clean cache lines refilled speculatively while DMA owns RAM. */
			for (size_t i = 0; i < length; i++)
				require(test, cpu[offset + i] == 0x11,
					"seed clean stale receive lines");
			require(test, !streaming_write(dev, address, length, physical, alias, 0x66),
				"device writes through the current DMA translation into uncached RAM");
			stale += cpu[offset] == 0x11;
			if (l & 1)
				dma_sync_single_for_cpu(dev, address, length, DMA_FROM_DEVICE);
			else {
				dma_unmap_single(dev, address, length, DMA_FROM_DEVICE);
				address = UINT64_MAX;
			}
			for (size_t i = 0; i < length; i++)
				require(test, cpu[offset + i] == 0x66,
					"CPU reads every device byte after receive sync or unmap");
			require(test, cpu[offset - 1] == 0x11 && cpu[offset + length] == 0x11,
				"sub-page cache maintenance preserves the surrounding bytes");
			if (address != UINT64_MAX)
				dma_unmap_single(dev, address, length, DMA_FROM_DEVICE);
			address = UINT64_MAX;
		}
	memset(test->stream, 0x22, 4 * PAGE_SIZE);
	for (unsigned int i = 0; i < ARRAY_SIZE(sg); i++)
		sg[i] = (dma_sg) {.cpu = (void *)(cpu + offsets[i]), .len = lengths[i]};
	mapped = dma_map_sg(dev, sg, ARRAY_SIZE(sg), DMA_FROM_DEVICE);
	require(test, mapped == ARRAY_SIZE(sg), "map disjoint receive entries sharing a page");
	for (unsigned int i = 0; i < mapped; i++)
		require(test, sg[i].mapped && sg[i].addr != UINT64_MAX,
			"mixed-length SG entries record their mapped state");
	for (unsigned int i = 0; i < mapped; i++) {
		require(test, cpu[offsets[i]] == 0x22, "seed each SG receive cache line");
		require(test, !streaming_write(dev, sg[i].addr, sg[i].len, physical, alias, 0x77),
			"device writes unaligned and crossing SG receive entries");
	}
	dma_sync_sg_for_cpu(dev, sg, mapped, DMA_FROM_DEVICE);
	for (unsigned int i = 0; i < mapped; i++)
		for (size_t j = 0; j < sg[i].len; j++)
			require(test, cpu[offsets[i] + j] == 0x77,
				"SG receive sync exposes device data");
	dma_sync_sg_for_device(dev, sg, mapped, DMA_FROM_DEVICE);
	for (unsigned int i = 0; i < mapped; i++)
		require(test, !streaming_write(dev, sg[i].addr, sg[i].len, physical, alias, 0x88),
			"return SG ownership for a second device completion");
	dma_unmap_sg(dev, sg, mapped, DMA_FROM_DEVICE);
	mapped = 0;
	for (unsigned int i = 0; i < ARRAY_SIZE(sg); i++)
		for (size_t j = 0; j < sg[i].len; j++)
			require(test, cpu[offsets[i] + j] == 0x88,
				"SG unmap exposes the final completion");
	require(test, !dma_device_has_mappings(dev), "receive unmap releases mappings only");
	require(test, owner->flags == owner_flags && owner->refcount == owner_refs,
		"map, sync and unmap preserve the caller's physical page ownership");
	if (iommu_device_is_attached(dev) && !iommu_device_dma_direct(dev)) {
		cpu[offsets[0]] = 0x99;
		require(test,
			streaming_write(dev, sg[0].addr, 1, physical, alias, 0xaa) == EFAULT &&
			cpu[offsets[0]] == 0x99,
			"a retired translation rejects a delayed write to caller-owned memory");
	}
	log_debug("DMA receive cache ranges: 9 singles, 3 SG entries, %u stale observations", stale);
	r = 0;
out:
	if (address != UINT64_MAX)
		dma_unmap_single(dev, address, length, DMA_FROM_DEVICE);
	if (mapped)
		dma_unmap_sg(dev, sg, mapped, DMA_FROM_DEVICE);
	return r;
}

static int streaming_cache(struct coherent_test *test, uint64_t physical)
{
	struct page *pages[4];
	memory_map_flags flags = {.num = MEM_FLAG_RW | MEM_FLAG_UNCACHED};
	device direct = {.dma_mask = UINT64_MAX};
	uint64_t mask = test->consumer_dev->dma_mask;
	void *alias;
	int r;

	for (unsigned int i = 0; i < ARRAY_SIZE(pages); i++)
		pages[i] = virt_to_page((uint8_t *)test->stream + i * PAGE_SIZE);
	cache_wb_inv_data(test->stream, 4 * PAGE_SIZE);
	alias = vmap_pages(pages, ARRAY_SIZE(pages), flags);
	if (!alias)
		return ENOMEM;
	r = streaming_cache_ranges(test, test->consumer_dev, alias, physical);
	if (!r) {
		test->domain->core.dma_direct = true;
		test->consumer_dev->dma_mask = UINT64_MAX;
		r = streaming_cache_ranges(test, test->consumer_dev, alias, physical);
		test->domain->core.dma_direct = false;
		test->consumer_dev->dma_mask = mask;
	}
	if (!r)
		r = streaming_cache_ranges(test, &direct, alias, physical);
	vfree(alias);
	return r;
}

static int streaming_discontiguous(struct coherent_test *test)
{
	struct page *pages[] = {virt_to_page(test->stream),
		virt_to_page((uint8_t *)test->stream + 2 * PAGE_SIZE)};
	memory_map_flags flags = {.num = MEM_FLAG_RW};
	device direct = {.dma_mask = UINT64_MAX};
	device *dev = test->consumer_dev;
	uint64_t mask = dev->dma_mask;
	void *view = vmap_pages(pages, ARRAY_SIZE(pages), flags);
	int r = EIO;

	require(test, view, "create a virtually contiguous view of nonadjacent physical pages");
	for (unsigned int kind = 0; kind < 3; kind++) {
		dma_addr_t address;
		int error;
		bool rejected;

		dev = kind == 2 ? &direct : test->consumer_dev;
		test->domain->core.dma_direct = kind == 1;
		dev->dma_mask = UINT64_MAX;
		address = dma_map_single(dev, view, 2 * PAGE_SIZE, DMA_FROM_DEVICE);
		error = errno;
		rejected = address == UINT64_MAX;
		if (!rejected)
			dma_unmap_single(dev, address, 2 * PAGE_SIZE, DMA_FROM_DEVICE);
		require(test, rejected && error == EINVAL && !dma_device_has_mappings(dev),
			"a single DMA range cannot include another physical page's owner");
		dma_sg sg[] = {{.cpu = test->stream, .len = 16},
			{.cpu = view, .len = 2 * PAGE_SIZE}};
		unsigned int mapped = dma_map_sg(dev, sg, ARRAY_SIZE(sg), DMA_FROM_DEVICE);

		if (mapped)
			dma_unmap_sg(dev, sg, mapped, DMA_FROM_DEVICE);
		require(test, !mapped && errno == EINVAL && !dma_device_has_mappings(dev),
			"SG rejection rolls back entries before a discontiguous CPU range");
	}
	r = 0;
out:
	test->domain->core.dma_direct = false;
	test->consumer_dev->dma_mask = mask;
	if (view)
		vfree(view);
	return r;
}

/* A bounce page the device can still reach stays with its mapping until that is gone. */
static int streaming_retained_case(struct coherent_test *test)
{
	struct page *pages[] = {virt_to_page(test->stream),
		virt_to_page((uint8_t *)test->stream + 2 * PAGE_SIZE)};
	memory_map_flags flags = {.num = MEM_FLAG_RW};
	device *dev = test->consumer_dev;
	void *view = vmap_pages(pages, ARRAY_SIZE(pages), flags);
	uint8_t *buffer, *copy;
	dma_addr_t address;
	unsigned int freed, syncs;
	uint64_t physical;
	int r = EIO;

	require(test, view, "view two nonadjacent pages for a buffer that crosses them");
	buffer = (uint8_t *)view + PAGE_SIZE - 32;
	dma_test_watched = dev;
	/* First a second unmap retires the mapping, then shutdown does. */
	for (unsigned int pass = 0; pass < 2; pass++) {
		memset(buffer, 0x11, 64);
		address = dma_map_single(dev, buffer, 64, DMA_FROM_DEVICE);
		require(test, address != UINT64_MAX, "map a buffer that needs a bounce page");
		physical = iommu_iova_to_phys_device(dev, address);
		require(test, physical != UINT64_MAX &&
			physical != mm_virt_to_phys((uintn_t)buffer),
			"the device is given the bounce page");
		copy = (uint8_t *)mm_phys_to_virt(physical);
		memset(copy, 0x5a, 64);
		cache_wb_data(copy, 64);
		freed = dma_bounce_test_freed;
		syncs = dma_stream_test_syncs;
		test->deny_unmap = true;
		test->short_result = 0;
		dma_unmap_single(dev, address, 64, DMA_FROM_DEVICE);
		require(test, dma_device_has_mappings(dev) &&
			iommu_iova_to_phys_device(dev, address) == physical &&
			dma_bounce_test_freed == freed,
			"a failed unmap keeps the bounce page the device can reach");
		require(test, dma_stream_test_syncs == syncs + 1 &&
			buffer[0] == 0x5a && buffer[63] == 0x5a,
			"a failed unmap still hands the received data to the caller");
		/* The caller reuses its buffer, and the device writes late. */
		memset(buffer, 0x77, 64);
		memset(copy, 0x33, 64);
		if (pass) {
			__atomic_store_n(&dev->dma_stopped, true, __ATOMIC_RELEASE);
			require(test, dma_shutdown_unmap(dev) && dma_bounce_test_freed == freed,
				"a shutdown that cannot unmap keeps the bounce page");
			test->deny_unmap = false;
			require(test, !dma_shutdown_unmap(dev), "shutdown retires the mapping");
			__atomic_store_n(&dev->dma_stopped, false, __ATOMIC_RELEASE);
		} else {
			test->deny_unmap = false;
			dma_unmap_single(dev, address, 64, DMA_FROM_DEVICE);
		}
		require(test, !dma_device_has_mappings(dev) &&
			dma_bounce_test_freed == freed + 1,
			"the retired mapping gives its bounce page back once");
		require(test, dma_stream_test_syncs == syncs + 1 &&
			buffer[0] == 0x77 && buffer[63] == 0x77,
			"the retry leaves the caller's buffer alone");
	}
	freed = dma_bounce_test_freed;
	test->stop_on_map = test->deny_unmap = true;
	require(test, dma_map_single(dev, buffer, 64, DMA_FROM_DEVICE) == UINT64_MAX &&
		dma_device_has_mappings(dev) && dma_bounce_test_freed == freed,
		"a retained rollback of a failed map keeps the bounce page");
	test->deny_unmap = false;
	require(test, !dma_shutdown_unmap(dev) && !dma_device_has_mappings(dev) &&
		dma_bounce_test_freed == freed + 1,
		"shutdown gives back the bounce page of a failed map once");
	r = 0;
out:
	test->deny_unmap = test->stop_on_map = false;
	if (dma_device_has_mappings(dev)) {
		__atomic_store_n(&dev->dma_stopped, true, __ATOMIC_RELEASE);
		if (dma_shutdown_unmap(dev))
			r = EIO;
	}
	__atomic_store_n(&dev->dma_stopped, false, __ATOMIC_RELEASE);
	dma_test_watched = NULL;
	if (view)
		vfree(view);
	return r;
}

static int streaming_case(struct coherent_test *test)
{
	device *dev = test->consumer_dev;
	uint64_t base = test->streaming == 1 ? 0x100000 :
		test->streaming == 2 ? 0x40000000 : 0x90000000;
	uint64_t end = test->streaming == 1 ? 0x200000 :
		test->streaming == 2 ? 0x50000000 : 0xf0000000;
	dma_addr_t first = UINT64_MAX, second = UINT64_MAX;
	dma_sg sg[3] = {0};
	unsigned int mapped = 0, before;
	uint64_t physical;
	uint64_t aperture_start, aperture_end;
	int r = EIO;

	if (test->streaming == 4) {
		require(test, dev->of.node == test->consumer_node &&
			test->mixed_owner_decoded,
			"temporary owner lookup decodes 1/1 cells before foreign 2/2 cells");
	}
	test->stream = mm_mem_alloc_align(PAGE_SIZE, 4 * PAGE_SIZE);
	require(test, test->stream, "allocate contiguous streaming backing");
	physical = mm_virt_to_phys((uintn_t)test->stream);
	require(test, !dma_set_mask(dev, end - 1), "use the finite streaming DMA mask");
	r = streaming_small_ranges(test, physical);
	require(test, !r, "sub-page mappings and sync/unmap complete before larger transfers");
	if (test->uncached) {
		r = streaming_discontiguous(test);
		require(test, !r, "streaming APIs reject discontiguous single-buffer backing");
		r = streaming_cache(test, physical);
		require(test, !r,
			"translated, bypass and direct receive patterns survive cache transitions");
	}
	first = dma_map_single(dev, (uint8_t *)test->stream + 31,
			       2 * PAGE_SIZE, DMA_BIDIRECTIONAL);
	require(test, !iommu_device_aperture(dev, &aperture_start, &aperture_end) &&
		first >= aperture_start && first <= aperture_end - (2 * PAGE_SIZE - 1),
		"the diagnostic aperture contains the complete streaming mapping");
	require(test, first == base + 31 && first != physical + 31 &&
		iommu_iova_to_phys_device(dev, first) == physical + 31 &&
		iommu_iova_to_phys_device(dev, first + PAGE_SIZE) == physical + 31 + PAGE_SIZE,
		"backing outside the IOVA window maps inside it with the original byte offset");
	if (test->streaming == 1)
		require(test, physical > dev->dma_mask,
			"a physical address above the DMA mask succeeds through a low IOVA");
	second = dma_map_single(dev, test->stream, 3 * PAGE_SIZE, DMA_TO_DEVICE);
	require(test, second == base + (test->streaming >= 3 ? 3 : 6) * PAGE_SIZE,
		"overlapping buffers get independent IOVAs outside reserved holes");
	before = test->unmaps;
	dma_unmap_single(dev, first, PAGE_SIZE, DMA_BIDIRECTIONAL);
	dma_unmap_single(dev, first, 2 * PAGE_SIZE, DMA_TO_DEVICE);
	require(test, test->unmaps == before && iommu_detach_device(dev) == EBUSY,
		"wrong size or direction cannot release a streaming reservation or its domain");
	dma_sync_single_for_cpu(dev, first + 1, 16, DMA_BIDIRECTIONAL);
	dma_sync_single_for_device(dev, first + 1, 16, DMA_BIDIRECTIONAL);
	test->fail_unmap_at = test->unmaps + 1;
	test->short_result = PAGE_SIZE;
	test->partial_unmap = true;
	test->retained_failure = false;
	dma_unmap_single(dev, first, 2 * PAGE_SIZE, DMA_BIDIRECTIONAL);
	require(test, dma_device_has_mappings(dev) &&
		iommu_iova_to_phys_device(dev, first) == UINT64_MAX &&
		iommu_iova_to_phys_device(dev, first + PAGE_SIZE) == physical + 31 + PAGE_SIZE,
		"short unmap preserves the remaining translation and full IOVA reservation");
	test->fail_unmap_at = 0;
	before = test->unmaps;
	test->flush_probe = true;
	dma_unmap_single(dev, first, 2 * PAGE_SIZE, DMA_BIDIRECTIONAL);
	test->partial_unmap = false;
	test->retained_failure = false;
	require(test, test->unmap_trace[before] == base + PAGE_SIZE &&
		test->probe_dma != UINT64_MAX && test->probe_dma != base,
		"retry starts at the remaining prefix and nested flush cannot reuse retiring IOVA");
	first = UINT64_MAX;
	dma_unmap_single(dev, test->probe_dma, PAGE_SIZE, DMA_TO_DEVICE);
	test->probe_dma = UINT64_MAX;
	dma_unmap_single(dev, second, 3 * PAGE_SIZE, DMA_TO_DEVICE);
	second = UINT64_MAX;
	require(test, !dma_device_has_mappings(dev), "successful unmaps balance all streaming ownership");
	first = dma_map_page(dev, virt_to_page(test->stream), 7, PAGE_SIZE, DMA_FROM_DEVICE);
	require(test, first == base + 7 && iommu_iova_to_phys_device(dev, first) == physical + 7,
		"page mapping reuses retired IOVA and preserves the page offset");
	dma_unmap_page(dev, first, PAGE_SIZE, DMA_FROM_DEVICE);
	first = UINT64_MAX;
	static const size_t sg_lengths[] = {17, 64, 3};

	for (unsigned int i = 0; i < ARRAY_SIZE(sg); i++)
		sg[i] = (dma_sg) {.cpu = (uint8_t *)test->stream + i * PAGE_SIZE + i,
			.len = sg_lengths[i], .addr = UINT64_MAX};
	mapped = dma_map_sg(dev, sg, ARRAY_SIZE(sg), DMA_FROM_DEVICE);
	require(test, mapped == ARRAY_SIZE(sg), "map a scatterlist of CPU ranges");
	for (unsigned int i = 0; i < mapped; i++)
		require(test, sg[i].mapped && sg[i].addr != UINT64_MAX,
			"scatterlist mapping state is explicit per entry");
	for (unsigned int i = 0; i < mapped; i++)
		require(test, iommu_iova_to_phys_device(dev, sg[i].addr) == physical + i * PAGE_SIZE + i,
			"each scatterlist entry translates to its original CPU range");
	dma_sync_sg_for_cpu(dev, sg, mapped, DMA_FROM_DEVICE);
	dma_sync_sg_for_device(dev, sg, mapped, DMA_FROM_DEVICE);
	dma_unmap_sg(dev, sg, 2, DMA_FROM_DEVICE);
	for (unsigned int i = 0; i < 2; i++)
		require(test, !sg[i].mapped && sg[i].addr == UINT64_MAX,
			"partial unmap normalizes the selected mixed-length entries");
	require(test, sg[2].mapped && sg[2].addr != UINT64_MAX &&
		iommu_iova_to_phys_device(dev, sg[2].addr) == physical + 2 * PAGE_SIZE + 2,
		"partial unmap leaves the unselected entry mapped");
	/* Unselected and stale entries are ignored by synchronization too. */
	dma_sync_sg_for_cpu(dev, sg, ARRAY_SIZE(sg), DMA_FROM_DEVICE);
	dma_sync_sg_for_device(dev, sg, ARRAY_SIZE(sg), DMA_FROM_DEVICE);
	dma_unmap_sg(dev, &sg[2], 1, DMA_FROM_DEVICE);
	require(test, !sg[2].mapped && sg[2].addr == UINT64_MAX,
		"unmapping the remaining entry by pointer balances the SG");
	for (unsigned int i = 0; i < ARRAY_SIZE(sg); i++)
		require(test, !sg[i].mapped && sg[i].addr == UINT64_MAX,
			"successful unmap normalizes every SG entry");
	mapped = 0;
	test->fail_map_at = test->maps + 2;
	require(test, !dma_map_sg(dev, sg, ARRAY_SIZE(sg), DMA_TO_DEVICE) &&
		!dma_device_has_mappings(dev), "scatterlist failure rolls back all earlier entries");
	before = test->unmaps;
	dma_unmap_sg(dev, sg, ARRAY_SIZE(sg), DMA_TO_DEVICE);
	require(test, test->unmaps == before && !dma_device_has_mappings(dev),
		"stale count after a failed map cannot retire normalized entries");
	for (unsigned int i = 0; i < ARRAY_SIZE(sg); i++)
		require(test, !sg[i].mapped && sg[i].addr == UINT64_MAX,
			"failed SG map leaves no entry marked or addressable");
	test->fail_map_at = 0;
	first = dma_map_single(dev, test->stream, PAGE_SIZE, DMA_FROM_DEVICE);
	require(test, first != UINT64_MAX, "map an independent owner for stale SG addresses");
	for (unsigned int i = 0; i < ARRAY_SIZE(sg); i++)
		sg[i].addr = first;
	before = test->unmaps;
	dma_unmap_sg(dev, sg, ARRAY_SIZE(sg), DMA_FROM_DEVICE);
	require(test, test->unmaps == before &&
		iommu_iova_to_phys_device(dev, first) == physical,
		"stale unmapped SG entries cannot retire an independent live owner");
	sg[1].len = 0;
	require(test, !dma_map_sg(dev, sg, ARRAY_SIZE(sg), DMA_TO_DEVICE) && errno == EINVAL,
		"invalid mixed-length SG input fails before mapping");
	for (unsigned int i = 0; i < ARRAY_SIZE(sg); i++)
		require(test, !sg[i].mapped && sg[i].addr == UINT64_MAX,
			"invalid SG input clears all stale addresses including later entries");
	sg[1].len = sg_lengths[1];
	dma_unmap_single(dev, first, PAGE_SIZE, DMA_FROM_DEVICE);
	first = UINT64_MAX;
	test->fail_map_at = test->maps + 2;
	test->deny_unmap = true;
	test->short_result = 0;
	require(test, dma_map_single(dev, test->stream, 3 * PAGE_SIZE, DMA_TO_DEVICE) == UINT64_MAX &&
		dma_device_has_mappings(dev) && iommu_detach_device(dev) == EBUSY,
		"failed-map rollback with live translations remains quarantined");
	test->deny_unmap = false;
	test->fail_map_at = 0;
	__atomic_store_n(&dev->dma_stopped, true, __ATOMIC_RELEASE);
	require(test, !dma_shutdown_unmap(dev) && !dma_device_has_mappings(dev),
		"quiesced shutdown retires failed streaming allocations");
	__atomic_store_n(&dev->dma_stopped, false, __ATOMIC_RELEASE);
	require(test, !dma_set_mask(dev, base + 2 * PAGE_SIZE - 1), "constrain allocation to two pages");
	before = test->maps;
	require(test, dma_map_single(dev, test->stream, 3 * PAGE_SIZE, DMA_TO_DEVICE) == UINT64_MAX &&
		test->maps == before && !dma_device_has_mappings(dev),
		"aperture exhaustion leaves no reservation or provider mapping");
	(void)dma_set_mask(dev, end - 1);
	r = streaming_concurrent(test, false);
	require(test, !r && !dma_device_has_mappings(dev), "concurrent streaming map lifetimes balance");
	r = streaming_concurrent(test, true);
	require(test, !r && !dma_device_has_mappings(dev), "map versus shutdown lifetimes balance");
	r = streaming_retained_case(test);
	require(test, !r, "bounce pages outlive mappings that would not go away");
	r = 0;
out:
	test->fail_map_at = test->fail_unmap_at = 0;
	test->deny_unmap = test->flush_probe = false;
	test->partial_unmap = test->retained_failure = false;
	if (first != UINT64_MAX)
		dma_unmap_single(dev, first, 2 * PAGE_SIZE, DMA_BIDIRECTIONAL);
	if (second != UINT64_MAX)
		dma_unmap_single(dev, second, 3 * PAGE_SIZE, DMA_TO_DEVICE);
	if (mapped)
		dma_unmap_sg(dev, sg, mapped, DMA_FROM_DEVICE);
	for (unsigned int i = 0; i < ARRAY_SIZE(sg); i++)
		if (sg[i].mapped)
			dma_unmap_sg(dev, &sg[i], 1, DMA_FROM_DEVICE);
	if (dma_device_has_mappings(dev)) {
		__atomic_store_n(&dev->dma_stopped, true, __ATOMIC_RELEASE);
		if (dma_shutdown_unmap(dev))
			return EIO;
	}
	mm_mem_free(test->stream);
	test->stream = NULL;
	return r;
}

static int reserved_identity_backing_case(struct coherent_test *test)
{
	device *dev = test->consumer_dev;
	page *backing = NULL;
	void *coherent = NULL;
	dma_addr_t coherent_dma = UINT64_MAX;
	uint64_t physical = UINT64_MAX, address = UINT64_MAX, next;
	bool mapped = false;
	int r = EIO;

	test->size = 3 * PAGE_SIZE;
	test->domain->core.aperture_start = PAGE_SIZE;
	test->domain->core.aperture_end = UINT64_MAX;
	require(test, !dma_set_mask_and_coherent(dev, UINT64_MAX),
		"allow alternate IOVA allocation for reserved physical backing");
	coherent = dma_alloc_coherent(dev, PAGE_SIZE, &coherent_dma);
	require(test, coherent && coherent_dma != UINT64_MAX,
		"coherent allocation reaches the reserved-backing mapper");
	if (coherent)
		require(test, !dma_free_coherent_checked(dev, PAGE_SIZE, coherent, coherent_dma),
			"retire the coherent mapper allocation");
	backing = alloc_pages(2);
	require(test, backing, "allocate a real backing page for the fake IOMMU");
	physical = page_to_phys(backing);
	require(test, !iommu_reserve_iova_device(dev, physical, test->size),
		"reserve the identity IOVAs containing the backing pages");
	require(test, !dma_iommu_map_test_range(dev, physical, test->size, UINT64_MAX,
		4 * PAGE_SIZE, __func__, &address),
		"map reserved physical backing through an alternate IOVA");
	mapped = true;
	require(test, !iommu_reserved_iova_warn_once(dev),
		"reserved backing warning is emitted once per device");
	require(test, address != physical && !(address & (4 * PAGE_SIZE - 1U)),
		"alternate IOVA preserves the coherent allocation alignment");
	for (size_t offset = 0; offset < test->size; offset += PAGE_SIZE)
		require(test, iommu_iova_to_phys_device(dev, address + offset) ==
			      physical + offset,
		"alternate IOVA resolves to the reserved physical backing page");
	require(test, iommu_iova_to_phys_device(dev, physical) == UINT64_MAX &&
		      !iommu_reserved_iova_next(&test->domain->core, physical, test->size, &next) &&
		      next != physical,
		"reserved identity hole remains unmapped while the backing is live");
	require(test, !iommu_reserved_iova_next(&test->domain->core, address, test->size, &next) &&
		      next == address,
		"allocated IOVA remains outside the reserved range");
	dma_iommu_unmap_range(dev, address, test->size);
	mapped = false;
	require(test, iommu_iova_to_phys_device(dev, address) == UINT64_MAX &&
		      iommu_iova_to_phys_device(dev, physical) == UINT64_MAX,
		"unmap alternate IOVA without weakening the reserved hole");
	r = 0;
out:
	if (mapped)
		dma_iommu_unmap_range(dev, address, test->size);
	if (backing)
		free_pages(backing, 2);
	return r;
}

static int streaming_batch_case(struct coherent_test *test, bool failure)
{
	device *dev = test->consumer_dev;
	uint64_t base;
	size_t span;
	unsigned int before;
	bool complete = false, retained = false;

	test->size = 3 * PAGE_SIZE;
	test->batch_unmap = true;
	test->streaming_dma = UINT64_MAX;
	test->streaming_cpu = malloc(test->size);
	if (!test->streaming_cpu)
		return ENOMEM;
	test->streaming_dma = dma_map_single(dev, test->streaming_cpu, test->size,
					    DMA_BIDIRECTIONAL);
	if (!coherent_check(test, test->streaming_dma != UINT64_MAX,
			    "streaming range maps as one IOMMU batch"))
		goto out;
	if (failure) {
		test->fail_unmap_at = test->unmaps + 1;
		test->short_result = PAGE_SIZE;
		test->partial_unmap = true;
	}
	before = test->unmaps;
	dma_unmap_single(dev, test->streaming_dma, test->size, DMA_BIDIRECTIONAL);
	base = round_down(test->streaming_dma, PAGE_SIZE);
	if (failure) {
		retained = test->unmaps - before == 2 &&
			   dma_device_has_mappings(dev) &&
			   iommu_iova_to_phys_device(dev, base) == UINT64_MAX &&
			   iommu_iova_to_phys_device(dev, base + PAGE_SIZE) != UINT64_MAX;
		coherent_check(test, retained,
			       "streaming batch retains unfinished pages after a TLB failure");
		test->fail_unmap_at = 0;
		test->retained_failure = true;
		dma_unmap_single(dev, test->streaming_dma, test->size, DMA_BIDIRECTIONAL);
	}
	span = (size_t)(round_down(test->streaming_dma + test->size - 1, PAGE_SIZE) -
			base) + PAGE_SIZE;
	complete = test->unmaps - before == (failure ? 3 : 1) &&
		   !dma_device_has_mappings(dev);
	for (size_t offset = 0; complete && offset < span; offset += PAGE_SIZE)
		complete = iommu_iova_to_phys_device(dev, base + offset) == UINT64_MAX;

	coherent_check(test, complete,
		       failure ?
		       "streaming batch continues after a provider returns a partial prefix" :
		       "streaming batch frees all pages and its batch object");
out:
	test->fail_unmap_at = 0;
	test->partial_unmap = false;
	test->retained_failure = false;
	test->batch_unmap = false;
	free(test->streaming_cpu);
	test->streaming_cpu = NULL;
	return complete ? 0 : EIO;
}

/* A streaming buffer whose identity IOVA lies outside the aperture gets one inside it. */
static int streaming_aperture_case(struct coherent_test *test)
{
	device *dev = test->consumer_dev;
	uint64_t physical, base;
	uint8_t *cpu;
	int r = EIO;

	test->size = PAGE_SIZE + PAGE_SIZE / 2;
	test->streaming_dma = UINT64_MAX;
	test->streaming_cpu = malloc(3 * PAGE_SIZE);
	if (!test->streaming_cpu)
		return ENOMEM;
	cpu = (uint8_t *)test->streaming_cpu + PAGE_SIZE / 4;
	physical = mm_virt_to_phys((uintn_t)cpu);
	test->domain->core.aperture_start = 0x40000;
	test->domain->core.aperture_end = 0x4ffff;
	require(test, physical > test->domain->core.aperture_end,
		"the streaming buffer lies above the aperture");
	test->streaming_dma = dma_map_single(dev, cpu, test->size, DMA_TO_DEVICE);
	require(test, test->streaming_dma != UINT64_MAX &&
		      test->streaming_dma >= 0x40000 &&
		      test->streaming_dma + test->size - 1 <= 0x4ffff,
		"a buffer outside the aperture maps at an IOVA inside it");
	base = round_down(test->streaming_dma, PAGE_SIZE);
	require(test, (test->streaming_dma & (PAGE_SIZE - 1)) == (physical & (PAGE_SIZE - 1)) &&
		      iommu_iova_to_phys_device(dev, test->streaming_dma) == physical &&
		      iommu_iova_to_phys_device(dev, base + PAGE_SIZE) ==
		      round_down(physical, PAGE_SIZE) + PAGE_SIZE,
		"both pages of the translated mapping reach the buffer");
	dma_unmap_single(dev, test->streaming_dma, test->size, DMA_TO_DEVICE);
	test->streaming_dma = UINT64_MAX;
	require(test, iommu_iova_to_phys_device(dev, base) == UINT64_MAX &&
		      iommu_iova_to_phys_device(dev, base + PAGE_SIZE) == UINT64_MAX &&
		      !dma_device_has_mappings(dev),
		"unmapping releases the translated IOVA");
	test->domain->core.aperture_end = 0x40fff;
	test->streaming_dma = dma_map_single(dev, cpu, test->size, DMA_TO_DEVICE);
	require(test, test->streaming_dma == UINT64_MAX && !dma_device_has_mappings(dev),
		"an aperture without room fails the mapping instead of falling back");
	r = 0;
out:
	if (test->streaming_dma != UINT64_MAX)
		dma_unmap_single(dev, test->streaming_dma, test->size, DMA_TO_DEVICE);
	free(test->streaming_cpu);
	test->streaming_cpu = NULL;
	test->domain->core.aperture_start = 0;
	test->domain->core.aperture_end = UINT64_MAX;
	return r;
}

extern void dma_iommu_test_set_map_hook(int (*hook)(device *dev, uint64_t iova, size_t size));

#define COLLIDE_MAX 32
static struct {
	uint64_t target;
	uint64_t taken[COLLIDE_MAX];
	uint64_t observed;
	unsigned int calls, collisions, taken_count;
	int refusal, mapping_result;
} collide;

/*
 * Between the DMA layer's claim and its map: take the range as a mapping
 * from outside would (collisions times) and refuse it, or refuse it without
 * taking anything.
 */
static int collide_hook(device *dev, uint64_t iova, size_t size)
{
	(void)size;
	collide.calls++;
	if (collide.collisions && collide.taken_count < COLLIDE_MAX) {
		collide.mapping_result = iommu_map_device(
			dev, iova, collide.target, PAGE_SIZE, IOMMU_READ);
		if (!collide.mapping_result) {
			collide.collisions--;
			collide.taken[collide.taken_count++] = iova;
			collide.observed = iommu_iova_to_phys_device(dev, iova);
			return EBUSY;
		}
	}
	return collide.refusal;
}

static void collide_reset(void *target)
{
	collide = (typeof(collide)){0};
	collide.target = mm_virt_to_phys((uintn_t)target);
}

static void collide_release(device *dev)
{
	for (unsigned int i = 0; i < collide.taken_count; i++)
		(void)iommu_unmap_device(dev, collide.taken[i], PAGE_SIZE);
	collide.taken_count = 0;
}

/* A range taken between the search and the map is searched past; other refusals fail. */
static int streaming_collision_case(struct coherent_test *test)
{
	device *dev = test->consumer_dev;
	void *target = NULL;
	uint8_t *cpu;
	uint64_t physical;
	int r = EIO;

	test->size = PAGE_SIZE + PAGE_SIZE / 2;
	test->streaming_dma = UINT64_MAX;
	test->streaming_cpu = malloc(3 * PAGE_SIZE);
	target = malloc(2 * PAGE_SIZE);
	if (!test->streaming_cpu || !target) {
		r = ENOMEM;
		goto out;
	}
	cpu = (uint8_t *)test->streaming_cpu + PAGE_SIZE / 4;
	physical = mm_virt_to_phys((uintn_t)cpu);
	test->domain->core.aperture_start = 0x40000;
	test->domain->core.aperture_end = 0x13ffff;
	require(test, physical > test->domain->core.aperture_end,
		"the colliding buffer lies above the aperture");
	dma_iommu_test_set_map_hook(collide_hook);

	collide_reset((void *)round_up((uintptr_t)target, PAGE_SIZE));
	collide.collisions = 1;
	test->streaming_dma = UINT64_MAX;
	r = dma_iommu_test_map_translated(dev, physical, test->size,
					  &test->streaming_dma);
	if(collide.calls!=2||collide.taken_count!=1||collide.mapping_result)
		log_error("DMA map collision hook calls=%u mapped=%u map errno=%d",
			  collide.calls,collide.taken_count,collide.mapping_result);
	require(test, collide.taken_count == 1 && collide.mapping_result == 0,
		"inject one competing IOMMU mapping after the search");
	require(test, collide.observed == collide.target,
		"the competing IOMMU mapping remains visible");
	require(test, !r && test->streaming_dma != UINT64_MAX && collide.calls == 2,
		"retry the DMA map after one range collision");
	require(test, round_down(test->streaming_dma, PAGE_SIZE) >=
		      collide.taken[0] + PAGE_SIZE,
		"search past the IOVA range taken between search and map");
	require(test, iommu_iova_to_phys_device(dev, test->streaming_dma) == physical,
		"the retried DMA mapping reaches its physical buffer");
	require(test, iommu_iova_to_phys_device(dev, collide.taken[0]) == collide.target,
		"the range taken meanwhile keeps its own mapping");
	dma_iommu_unmap_range(dev, test->streaming_dma, test->size);
	test->streaming_dma = UINT64_MAX;
	collide_release(dev);

	collide.calls = 0;
	collide.refusal = EBUSY;
	test->streaming_dma = UINT64_MAX;
	r = dma_iommu_test_map_translated(dev, physical, test->size,
					  &test->streaming_dma);
	require(test, r == EBUSY && test->streaming_dma == UINT64_MAX && collide.calls == 1 &&
		      !dma_device_has_mappings(dev),
		"a refusal the range still looks free for fails without a retry");

	collide.calls = 0;
	collide.refusal = 0;
	collide.collisions = COLLIDE_MAX;
	test->streaming_dma = UINT64_MAX;
	r = dma_iommu_test_map_translated(dev, physical, test->size,
					  &test->streaming_dma);
	require(test, r == EBUSY && test->streaming_dma == UINT64_MAX && collide.calls == 16 &&
		      !dma_device_has_mappings(dev),
		"a range that keeps being taken fails after a bounded number of tries");
	collide_release(dev);
	r = 0;
out:
	dma_iommu_test_set_map_hook(NULL);
	collide_release(dev);
	if (test->streaming_dma != UINT64_MAX)
		dma_iommu_unmap_range(dev, test->streaming_dma, test->size);
	free(test->streaming_cpu);
	test->streaming_cpu = NULL;
	free(target);
	test->domain->core.aperture_start = 0;
	test->domain->core.aperture_end = UINT64_MAX;
	return r;
}

/* Another consumer's domain holds a coherent buffer at the IOVA the remap picks. */
static int streaming_shared_base_case(struct coherent_test *test)
{
	struct coherent_test *other = zalloc(sizeof(*other));
	device *dev = test->consumer_dev;
	uint64_t physical, base = UINT64_MAX;
	uint8_t *cpu;
	int r = EIO, cleanup;

	if (!other)
		return ENOMEM;
	other->next = coherent_tests;
	coherent_tests = other;
	test->size = PAGE_SIZE;
	test->streaming_dma = UINT64_MAX;
	test->streaming_cpu = malloc(2 * PAGE_SIZE);
	if (!test->streaming_cpu)
		return ENOMEM;
	cpu = (uint8_t *)round_up((uintptr_t)test->streaming_cpu, PAGE_SIZE);
	physical = mm_virt_to_phys((uintn_t)cpu);
	require(test, !coherent_fixture(other) && iommu_device_is_attached(other->consumer_dev),
		"a second consumer attaches its own domain");
	other->domain->core.aperture_start = 0x40000;
	other->domain->core.aperture_end = 0x4ffff;
	other->size = PAGE_SIZE;
	other->cpu = dma_alloc_coherent(other->consumer_dev, other->size, &other->dma);
	require(test, other->cpu && other->dma >= 0x40000 && other->dma <= 0x4ffff,
		"the second domain holds a coherent buffer in the aperture");
	/* Start this aperture at that IOVA so the remap picks the same one. */
	test->domain->core.aperture_start = round_down(other->dma, PAGE_SIZE);
	test->domain->core.aperture_end = 0x4ffff;
	require(test, physical > test->domain->core.aperture_end,
		"the streaming buffer lies above the aperture");
	test->streaming_dma = dma_map_single(dev, cpu, test->size, DMA_FROM_DEVICE);
	base = round_down(test->streaming_dma, PAGE_SIZE);
	require(test, test->streaming_dma == other->dma,
		"the remapped streaming IOVA equals the other domain's coherent handle");
	dma_unmap_single(dev, test->streaming_dma, test->size, DMA_FROM_DEVICE);
	test->streaming_dma = UINT64_MAX;
	require(test, iommu_iova_to_phys_device(dev, base) == UINT64_MAX &&
		      !dma_device_has_mappings(dev),
		"unmapping ignores another domain's buffer at the same IOVA");
	require(test, iommu_iova_to_phys_device(other->consumer_dev, other->dma) != UINT64_MAX,
		"the other domain keeps its coherent buffer");
	r = 0;
out:
	if (test->streaming_dma != UINT64_MAX)
		dma_unmap_single(dev, test->streaming_dma, test->size, DMA_FROM_DEVICE);
	free(test->streaming_cpu);
	test->streaming_cpu = NULL;
	test->domain->core.aperture_start = 0;
	test->domain->core.aperture_end = UINT64_MAX;
	if (other->cpu) {
		cleanup = dma_free_coherent_checked(other->consumer_dev, other->size,
						    other->cpu, other->dma);
		if (cleanup && !r)
			r = cleanup;
		if (!cleanup)
			other->cpu = NULL;
	}
	if (other->consumer_dev && !other->cpu) {
		cleanup = device_unregister(other->consumer_dev);
		if (cleanup && !r)
			r = cleanup;
	}
	if (other->provider_dev && !other->cpu) {
		cleanup = device_unregister(other->provider_dev);
		if (cleanup && !r)
			r = cleanup;
	}
	test->checks += other->checks;
	test->failed += other->failed;
	return r;
}

static int dwc3_bounce_case(struct coherent_test *test)
{
	device *dev = test->consumer_dev;
	dwc3_gadget *gadget = zalloc(sizeof(*gadget));
	void *registers = zalloc(DWC3_DCTL + sizeof(uint32_t));
	uint8_t *buffer = mm_mem_alloc_align(PAGE_SIZE, 2 * PAGE_SIZE);
	dwc3_ep *ep = NULL;
	dwc3_request *retained = NULL;
	dwc3_request *failed = NULL;
	usb_request *request = NULL;
	dma_addr_t dma, alias_dma, held_dma;
	void *alias = NULL, *held_cpu = NULL;
	unsigned int maps, unmaps;
	int r = ENOMEM;

	if (!gadget || !registers || !buffer)
		goto out;
	gadget->dma_dev = dev;
	gadget->dev = dev;
	gadget->base = registers;
	gadget->length = DWC3_DCTL + sizeof(uint32_t);
	gadget->address_width = 32;
	gadget->active = true;
	gadget->num_eps = 2;
	gadget->ep0_state = DWC3_EP0_SETUP;
	gadget->eps[0].transfer_started = true;
	spinlock_init(&gadget->lock);
	spinlock_init(&gadget->gadget.state_lock);
	ep = &gadget->eps[2];
	ep->gadget = gadget;
	ep->physical = 2;
	request = dwc3_ep_alloc_request_op(&ep->ep);
	if (!request)
		goto out;
	request->buf = buffer;
	request->length = 24;
	{
		uint64_t physical = mm_virt_to_phys((uintptr_t)buffer);
		dma_addr_t translated = dma_map_single(dev, buffer, request->length,
			DMA_TO_DEVICE);

		require(test, physical > test->domain->core.aperture_end,
			"the request buffer lies outside the consumer aperture");
		require(test, translated != UINT64_MAX && translated != physical &&
			translated >= test->domain->core.aperture_start &&
			translated + request->length - 1 <= test->domain->core.aperture_end,
			"a buffer outside the aperture maps at an IOVA inside it");
		if (translated != UINT64_MAX)
			dma_unmap_single(dev, translated, request->length, DMA_TO_DEVICE);
		test->maps = 0;
		test->unmaps = 0;
	}
	memset(buffer, 0x36, PAGE_SIZE);
	maps = test->maps;
	test->fail_map_at = maps + 1;
	test->fail_map_error = EBUSY;
	r = dwc3_map_request(ep, dwc3_request_from_usb(request), true);
	test->fail_map_at = 0;
	test->fail_map_error = 0;
	require(test, !r &&
		dwc3_request_from_usb(request)->using_bounce &&
		dwc3_request_from_usb(request)->dma_bounce && test->maps > maps,
		"DWC3 bounces after its streaming map returns busy");
	dma = request->dma;
	maps = test->maps;
	unmaps = test->unmaps;
	dwc3_unmap_request(gadget, dwc3_request_from_usb(request));
	for (unsigned int i = 0; i < 32; i++) {
		dwc3_request *dwc3 = dwc3_request_from_usb(request);
		uint8_t marker = (uint8_t)i + 1;
		bool in = i % 2;

		request->length = in ? 24 : PAGE_SIZE;
		request->actual = 0;
		buffer[0] = marker;
		buffer[1] = 0x36;
		require(test, !dwc3_map_request(ep, dwc3, in) && request->dma == dma &&
			dwc3->using_bounce && dwc3->dma_bounce,
			"requeue reuses the same bounce IOVA across transfer lengths");
		if (in && dwc3->dma_bounce)
			require(test, *(uint8_t *)dwc3->dma_bounce == marker,
				"IN submits the current payload from the retained buffer");
		else if (!in && dwc3->dma_bounce) {
			memset(dwc3->dma_bounce, 0x52, 2);
			request->actual = 1;
		}
		dwc3_unmap_request(gadget, dwc3);
		require(test, !request->dma_mapped && !dwc3->mapped_owned,
			"completion clears DWC3 transfer ownership");
		if(!in)
			require(test, buffer[0] == 0x52 && buffer[1] == 0x36,
				"completion copies only the received DWC3 bytes");
	}
	require(test, test->maps == maps && test->unmaps == unmaps,
		"requeue leaves the allocator and provider mappings unchanged");
	alias = dma_alloc_coherent(dev, PAGE_SIZE, &alias_dma);
	require(test, alias, "allocate a directly addressable IN payload");
	request->buf = alias;
	request->length = PAGE_SIZE;
	require(test, !dwc3_map_request(ep, dwc3_request_from_usb(request), true) &&
		request->dma == alias_dma && !dwc3_request_from_usb(request)->using_bounce,
		"reuse the IN request without copying a directly mappable payload");
	dwc3_unmap_request(gadget, dwc3_request_from_usb(request));
	require(test, !dma_free_coherent_checked(dev, PAGE_SIZE, alias, alias_dma),
		"release the substituted IN payload after its giveback");
	alias = NULL;
	request->buf = buffer;
	unmaps = test->unmaps;
	held_cpu = dma_alloc_coherent(dev, PAGE_SIZE, &held_dma);
	require(test, held_cpu && held_dma != UINT64_MAX,
		"reserve an adjacent IOVA before growing the retained bounce buffer");
	request->length = 2 * PAGE_SIZE;
	request->actual = 0;
	test->fail_unmap_at = test->unmaps + 1;
	test->short_result = 0;
	test->partial_unmap = true;
	test->retained_failure = false;
	coherent_check(test, dwc3_map_request(ep, dwc3_request_from_usb(request), false) == EIO &&
		dwc3_request_from_usb(request)->retiring_bounce &&
		!dwc3_request_from_usb(request)->dma_deferred,
		"a failed growth unmap retains a caller-owned bounce allocation");
	test->fail_unmap_at = 0;
	test->short_result = 0;
	test->partial_unmap = false;
	test->retained_failure = false;
	test->fail_map_at = 0;
	test->fail_map_error = 0;
	require(test, !dwc3_map_request(ep, dwc3_request_from_usb(request), false) &&
		test->unmaps == unmaps + 2 &&
		iommu_iova_to_phys_device(dev, request->dma + PAGE_SIZE) != UINT64_MAX,
		"a retryable growth failure recovers and maps both pages");
	dma = request->dma;
	dwc3_unmap_request(gadget, dwc3_request_from_usb(request));
	require(test, !dma_free_coherent_checked(dev, PAGE_SIZE, held_cpu, held_dma),
		"release the IOVA perturbation before deferred retirement");
	held_cpu = NULL;
	test->fail_unmap_at = test->unmaps + 1;
	test->short_result = PAGE_SIZE;
	test->partial_unmap = true;
	retained = dwc3_request_from_usb(request);
	dwc3_ep_free_request_op(&ep->ep, request);
	request = NULL;
	coherent_check(test, gadget->dma_deferred == retained &&
		retained->dma_bounce && retained->bounce_size == 2 * PAGE_SIZE &&
		dma_is_coherent_allocation(dev, retained->bounce_dma, 2 * PAGE_SIZE) &&
		iommu_iova_to_phys_device(dev, retained->bounce_dma + PAGE_SIZE) !=
		UINT64_MAX,
		"a short unmap retains the request and full bounce allocation");
	for (unsigned int i = 0; i < 50; i++) {
		retained->request.length = 2 * PAGE_SIZE;
		retained->request.actual = 0;
		coherent_check(test, dwc3_map_request(ep, retained, false) == EBUSY &&
			!retained->request.dma_mapped,
			"deferred retirement never reuses a partially unmapped bounce buffer");
	}
	test->fail_unmap_at = 0;
	test->short_result = 0;
	test->partial_unmap = false;
	test->retained_failure = false;
	dwc3_device_event(gadget, DWC3_DEVICE_EVENT_DISCONNECT, 0);
	require(test, !gadget->connected && !gadget->dma_deferred &&
		!dma_device_has_mappings(dev) &&
		!iommu_find_iova_device(dev, 0x10000, 0x1ffff, 0x10000, &dma) &&
		dma == 0x10000,
		"hardware disconnect retires deferred bounce mappings");
	{
		usb_request *failed_usb = dwc3_ep_alloc_request_op(&ep->ep);

		if (!failed_usb)
			goto out;
		failed = dwc3_request_from_usb(failed_usb);
		failed_usb->buf = buffer;
		failed_usb->length = 24;
		maps = test->maps;
		test->fail_map_at = maps + 1;
		test->fail_map_error = EBUSY;
		r = dwc3_map_request(ep, failed, true);
		test->fail_map_at = 0;
		test->fail_map_error = 0;
		require(test, !r && failed->using_bounce && failed->dma_bounce,
			"allocate a second bounce request for free retry coverage");
		dwc3_unmap_request(gadget, failed);
		failed->request.length = 2 * PAGE_SIZE;
		test->fail_unmap_at = test->unmaps + 1;
		test->short_result = 0;
		test->partial_unmap = true;
		test->retained_failure = false;
		coherent_check(test, dwc3_map_request(ep, failed, false) == EIO &&
			failed->retiring_bounce && !failed->dma_deferred,
			"growth failure leaves the request owned by its caller");
		dwc3_ep_free_request_op(&ep->ep, failed_usb);
		coherent_check(test, gadget->dma_deferred == failed,
			"free request defers a retryable bounce retirement");
		test->fail_unmap_at = 0;
		test->short_result = 0;
		test->partial_unmap = false;
		test->retained_failure = false;
		dwc3_device_event(gadget, DWC3_DEVICE_EVENT_DISCONNECT, 0);
		require(test, !gadget->dma_deferred && !dma_device_has_mappings(dev),
			"disconnect drains a request deferred after growth failure");
		failed = NULL;
	}
	r = 0;
out:
	dma_iommu_test_set_map_hook(NULL);
	test->fail_unmap_at = 0;
	test->short_result = 0;
	test->partial_unmap = false;
	test->retained_failure = false;
	test->fail_map_at = 0;
	test->fail_map_error = 0;
	if (request) {
		dwc3_unmap_request(gadget, dwc3_request_from_usb(request));
		dwc3_ep_free_request_op(&ep->ep, request);
	}
	if (alias)
		(void)dma_free_coherent_checked(dev, PAGE_SIZE, alias, alias_dma);
	if (failed)
		(void)dwc3_retry_deferred_dma(gadget);
	if (held_cpu)
		(void)dma_free_coherent_checked(dev, PAGE_SIZE, held_cpu, held_dma);
	if (gadget)
		(void)dwc3_retry_deferred_dma(gadget);
	if (buffer)
		mm_mem_free(buffer);
	free(registers);
	free(gadget);
	return r;
}

#ifdef CONFIG_FULL_SELFTEST
extern bool dma_test_no_contiguous;
extern device *display_test_output_dma_device(device *dev, display_plane *plane);

static device *fragmented_scanner;

static device *fragmented_plane_device(display_plane *plane)
{
	(void)plane;
	return fragmented_scanner;
}

/* Without a free contiguous run, a translated device takes scattered pages. */
static int fragmented_case(struct coherent_test *test)
{
	static const display_plane_ops scanner_ops = { .dma_device = fragmented_plane_device };
	static const display_plane_ops plain_ops = { 0 };
	device *dev = test->consumer_dev;
	device output = { .id = "dma-scanout-output" }, untranslated = { .id = "dma-scanout-plain" };
	display_plane plane = { .ops = &scanner_ops };
	int r = EIO;

	fragmented_scanner = dev;
	require(test, display_test_output_dma_device(&output, &plane) == dev,
		"an output takes its scanout from the translated device that scans it out");
	fragmented_scanner = &untranslated;
	require(test, display_test_output_dma_device(&output, &plane) == &output,
		"an untranslated scanning device keeps the output's own device");
	plane.ops = &plain_ops;
	require(test, display_test_output_dma_device(&output, &plane) == &output &&
		      display_test_output_dma_device(&output, NULL) == &output,
		"a plane without a scanning device keeps the output's own device");
	fragmented_scanner = NULL;
	test->size = 3 * PAGE_SIZE;
	dma_test_no_contiguous = true;
	test->cpu = dma_alloc_coherent(dev, test->size, &test->dma);
	dma_test_no_contiguous = false;
	require(test, test->cpu && test->dma != UINT64_MAX,
		"a translated device gets a buffer when no contiguous run is free");
	for (size_t i = 0; i < test->size; i += PAGE_SIZE)
		require(test, iommu_iova_to_phys_device(dev, test->dma + i) ==
			      mm_virt_to_phys((uintn_t)test->cpu + i),
			"every IOVA page of the scattered buffer translates to its CPU page");
	require(test, !dma_free_coherent_checked(dev, test->size, test->cpu, test->dma) &&
		      !dma_device_has_mappings(dev),
		"the scattered buffer retires with all of its mappings");
	test->cpu = NULL;
	r = 0;
out:
	return r;
}
#endif

static int iommu_address_case(struct coherent_test *test)
{
	device *dev = test->consumer_dev;
	uint64_t iova = UINT64_MAX;
	int r = EIO;

	if (test->address_mode == 1) {
		require(test, iommu_iova_to_phys_device(test->consumer_dev, 0x80001000) ==
			0x80001000,
			"DMA-parent cells and dma-ranges translate a direct reservation");
		require(test, !iommu_find_iova_device(dev, 0x80001000, UINT64_MAX,
					      PAGE_SIZE, &iova) && iova == 0x80002000,
			"the translated DMA reservation starts at the CPU physical address");
		require(test, !iommu_find_iova_device(dev, 0x10000, UINT64_MAX,
					      PAGE_SIZE, &iova) && iova == 0x10000,
			"the untranslated child address does not reserve an unrelated IOVA");
		require(test, iommu_unmap_device(test->consumer_dev, 0x80001000, PAGE_SIZE) ==
			0 && iommu_iova_to_phys_device(test->consumer_dev, 0x80001000) ==
			0x80001000,
			"an untracked unmap preserves the attachment-owned direct region");
	} else if (test->address_mode == 2) {
		require(test, !iommu_find_iova_device(dev, 0x10000, UINT64_MAX,
					      PAGE_SIZE, &iova) && iova == 0x11000,
			"a non-dma-mem interconnect falls back to identity translation");
		require(test, !iommu_find_iova_device(dev, 0x80001000, UINT64_MAX,
					      PAGE_SIZE, &iova) && iova == 0x80001000,
			"the linked non-DMA parent does not translate the reservation");
	} else {
		require(test, iommu_find_iova_device(dev, 0x80001000, UINT64_MAX,
					     PAGE_SIZE, &iova) == EINVAL,
			"a DMA address outside dma-ranges is rejected");
	}
	r = 0;
out:
	return r;
}

#define LEDGER_BASE 0x10000U
#define LEDGER_PAGES 64U
#define LEDGER_SLOTS 48U
#define LEDGER_ALIASES 8U

static uint32_t ledger_random(uint32_t *state)
{
	*state = *state * UINT32_C(1664525) + UINT32_C(1013904223);
	return *state >> 16;
}

/* The first place the bitmap has for the pages, or LEDGER_PAGES. */
static unsigned int ledger_first_fit(uint64_t used, unsigned int pages,
				     unsigned int alignment, unsigned int offset)
{
	uint64_t mask = (UINT64_C(1) << pages) - 1;

	for (unsigned int i = 0; i + pages <= LEDGER_PAGES; i++)
		if ((LEDGER_BASE / PAGE_SIZE + i) % alignment == offset && !(used & mask << i))
			return i;
	return LEDGER_PAGES;
}

static int ledger_first_fit_case(struct coherent_test *test)
{
	device *dev = test->consumer_dev;
	struct {
		dma_iommu_batch *batch;
		uint64_t used;
	} slots[LEDGER_SLOTS] = {0};
	uint64_t used = 0, aliases = 0, limit = LEDGER_BASE + LEDGER_PAGES * PAGE_SIZE - 1;
	uint32_t random = UINT32_C(0x5eed156);
	unsigned int full = 0, taken = 0;
	int r = EIO;

	test->domain->core.aperture_start = LEDGER_BASE;
	test->domain->core.aperture_end = limit;
	for (unsigned int round = 0; round < 8192; round++) {
		unsigned int i = ledger_random(&random) % LEDGER_SLOTS;
		unsigned int pages = 1 + ledger_random(&random) % 5;
		unsigned int required = 1U << ledger_random(&random) % 3;
		unsigned int alignment = required << ledger_random(&random) % 2;
		unsigned int offset = alignment > required ? required : 0, want;
		uint64_t address = UINT64_MAX;
		int error;

		if (i < LEDGER_ALIASES) {
			i = ledger_random(&random) % LEDGER_PAGES;
			address = LEDGER_BASE + i * PAGE_SIZE;
			if (aliases & UINT64_C(1) << i) {
				dma_iommu_unmap_range(dev, address, PAGE_SIZE);
				aliases &= ~(UINT64_C(1) << i);
				used &= ~(UINT64_C(1) << i);
			} else if (used & UINT64_C(1) << i) {
				require(test, dma_iommu_test_reserved_map(dev, address, false) == EBUSY,
					"no page of a reserved range can be mapped as an alias");
				taken++;
			} else if (__builtin_popcountll(aliases) < (int)LEDGER_ALIASES) {
				require(test, !dma_iommu_test_reserved_map(dev, address, round & 1),
					"a free page of the aperture can be mapped as an alias");
				aliases |= UINT64_C(1) << i;
				used |= UINT64_C(1) << i;
			}
			continue;
		}
		if (slots[i].batch) {
			dma_iommu_unreserve(slots[i].batch);
			slots[i].batch = NULL;
			used &= ~slots[i].used;
			continue;
		}
		want = ledger_first_fit(used, pages, alignment, offset);
		if (want == LEDGER_PAGES && alignment != required)
			want = ledger_first_fit(used, pages, required, 0);
		error = dma_iommu_reserve(dev, limit, pages * PAGE_SIZE, alignment * PAGE_SIZE,
					  offset * PAGE_SIZE, required * PAGE_SIZE,
					  &slots[i].batch, &address);
		if (want == LEDGER_PAGES) {
			require(test, error == ENOSPC, "no address is given out when none fits");
			full++;
			continue;
		}
		require(test, !error && address == LEDGER_BASE + want * PAGE_SIZE,
			"a reservation gets the first address that fits");
		slots[i].used = ((UINT64_C(1) << pages) - 1) << want;
		used |= slots[i].used;
	}
	require(test, full && taken, "the aperture was both full and shared with aliases");
	r = 0;
out:
	for (unsigned int i = 0; i < LEDGER_SLOTS; i++)
		dma_iommu_unreserve(slots[i].batch);
	for (unsigned int i = 0; i < LEDGER_PAGES; i++)
		if (aliases & UINT64_C(1) << i)
			dma_iommu_unmap_range(dev, LEDGER_BASE + i * PAGE_SIZE, PAGE_SIZE);
	coherent_check(test, !dma_device_has_mappings(dev), "the ledger is empty again");
	test->domain->core.aperture_start = 0;
	test->domain->core.aperture_end = UINT64_MAX;
	return r;
}

/* Steps to map and unmap a buffer of two pages when count others leave one-page holes. */
static int ledger_steps(struct coherent_test *test, void *cpu, unsigned int count,
			unsigned long *steps)
{
	device *dev = test->consumer_dev;
	dma_iommu_batch **others = calloc(count, sizeof(*others));
	uint64_t address, end = PAGE_SIZE;
	dma_addr_t dma;
	int r = EIO;

	if (!others)
		return ENOMEM;
	for (unsigned int i = 0; i < count; i++) {
		require(test, !dma_iommu_reserve(dev, UINT64_MAX, (1 + i % 3) * PAGE_SIZE,
						 PAGE_SIZE, 0, PAGE_SIZE, &others[i], &address) &&
			address == end, "buffers are placed one after another");
		end = address + (1 + i % 3) * PAGE_SIZE;
	}
	for (unsigned int i = 0; i + 1 < count; i += 3) {
		dma_iommu_unreserve(others[i]);
		others[i] = NULL;
	}
	*steps = dma_iommu_test_steps;
	dma = dma_map_single(dev, cpu, 2 * PAGE_SIZE, DMA_TO_DEVICE);
	if (dma != UINT64_MAX)
		dma_unmap_single(dev, dma, 2 * PAGE_SIZE, DMA_TO_DEVICE);
	*steps = dma_iommu_test_steps - *steps;
	require(test, dma == end, "a buffer larger than every hole goes past the last one");
	r = 0;
out:
	for (unsigned int i = 0; i < count; i++)
		dma_iommu_unreserve(others[i]);
	free(others);
	return r;
}

static int ledger_scaling_case(struct coherent_test *test)
{
	void *cpu = mm_mem_alloc_align(PAGE_SIZE, 2 * PAGE_SIZE);
	unsigned long few = 0, many = 0;
	int r = EIO;

	if (!cpu)
		return ENOMEM;
	r = ledger_steps(test, cpu, 64, &few);
	if (!r)
		r = ledger_steps(test, cpu, 2048, &many);
	if (r)
		goto out;
	log_debug("DMA map and unmap: %lu steps beside 64 buffers, %lu beside 2048", few, many);
	require(test, few && many < 3 * few,
		"mapping a buffer does not slow down with the number of others");
out:
	mm_mem_free(cpu);
	return r;
}

/* Steps to take the oldest of count streaming buffers back and map it again. */
static int stream_steps(struct coherent_test *test, uint8_t *cpu, unsigned int count,
			unsigned long *steps)
{
	device *dev = test->consumer_dev;
	dma_addr_t *buffers = calloc(count, sizeof(*buffers));
	unsigned int mapped = 0;
	int r = EIO;

	if (!buffers)
		return ENOMEM;
	for (; mapped < count; mapped++) {
		buffers[mapped] = dma_map_single(dev, cpu + mapped % 64 * 64, 64,
						 DMA_FROM_DEVICE);
		require(test, buffers[mapped] != UINT64_MAX, "map a streaming buffer");
	}
	*steps = dma_iommu_test_steps;
	dma_sync_single_for_cpu(dev, buffers[0], 64, DMA_FROM_DEVICE);
	dma_unmap_single(dev, buffers[0], 64, DMA_FROM_DEVICE);
	buffers[0] = dma_map_single(dev, cpu, 64, DMA_FROM_DEVICE);
	*steps = dma_iommu_test_steps - *steps;
	require(test, buffers[0] == PAGE_SIZE && test->untracked == count * PAGE_SIZE,
		"the oldest buffer is unmapped and its address used again");
	r = 0;
out:
	for (unsigned int i = 0; i < mapped; i++)
		if (buffers[i] != UINT64_MAX)
			dma_unmap_single(dev, buffers[i], 64, DMA_FROM_DEVICE);
	coherent_check(test, !test->untracked && !dma_device_has_mappings(dev),
		       "every streaming buffer is unmapped");
	free(buffers);
	return r;
}

struct stream_reuse {
	struct coherent_test *test;
	uint8_t *cpu;
	dma_addr_t address;
	unsigned int reused;
	bool armed;
};

/* Uses an address again before the mapping that had it is quite gone. */
static void stream_reuse_address(device *dev, dma_iommu_test_event event, void *data)
{
	struct stream_reuse *reuse = data;
	size_t before = reuse->test->untracked;
	dma_addr_t address;

	if (event != DMA_IOMMU_TEST_RESERVATION_UNLINKED || dev != reuse->test->consumer_dev ||
	    !reuse->armed)
		return;
	reuse->armed = false;
	address = dma_map_single(dev, reuse->cpu, 64, DMA_FROM_DEVICE);
	if (address == UINT64_MAX)
		return;
	dma_unmap_single(dev, address, 64, DMA_FROM_DEVICE);
	if (address == reuse->address && reuse->test->untracked == before)
		reuse->reused++;
}

static int stream_reuse_case(struct coherent_test *test, uint8_t *cpu)
{
	device *dev = test->consumer_dev;
	struct stream_reuse reuse = {.test = test, .cpu = cpu};
	dma_addr_t first, second;
	int r = EIO;

	dma_iommu_test_set_hook(stream_reuse_address, &reuse);
	/* Freed in either order, so that the new mapping is put on both sides of the old. */
	for (unsigned int round = 0; round < 8; round++) {
		first = dma_map_single(dev, cpu, 64, DMA_FROM_DEVICE);
		second = dma_map_single(dev, cpu, 64, DMA_FROM_DEVICE);
		dma_unmap_single(dev, round & 1 ? first : second, 64, DMA_FROM_DEVICE);
		dma_unmap_single(dev, round & 1 ? second : first, 64, DMA_FROM_DEVICE);
		reuse.address = dma_map_single(dev, cpu, 64, DMA_FROM_DEVICE);
		reuse.armed = true;
		dma_unmap_single(dev, reuse.address, 64, DMA_FROM_DEVICE);
		require(test, reuse.reused == round + 1 && !test->untracked,
			"an address used again at once belongs to its new mapping");
	}
	r = 0;
out:
	dma_iommu_test_set_hook(NULL, NULL);
	return r;
}

static int stream_scaling_case(struct coherent_test *test)
{
	uint8_t *cpu = mm_mem_alloc_align(PAGE_SIZE, PAGE_SIZE);
	unsigned long few = 0, many = 0;
	int r = EIO;

	if (!cpu)
		return ENOMEM;
	test->count_only = true;
	r = stream_reuse_case(test, cpu);
	if (!r)
		r = stream_steps(test, cpu, 64, &few);
	if (!r)
		r = stream_steps(test, cpu, 2048, &many);
	test->count_only = false;
	if (r)
		goto out;
	log_debug("DMA streaming buffer: %lu steps beside 64 others, %lu beside 2048", few, many);
	require(test, few && many < 3 * few,
		"a streaming buffer is found as fast beside many others");
out:
	mm_mem_free(cpu);
	return r;
}

struct alias_claim {
	device *dev;
	dma_addr_t address;
	unsigned int claimed;
};

/* Unmaps an equal alias while the unmaps around it each hold one. */
static void alias_claim_unmap(device *dev, dma_iommu_test_event event, void *data)
{
	struct alias_claim *claim = data;

	if (event != DMA_IOMMU_TEST_ALIAS_CLAIMED || dev != claim->dev || claim->claimed >= 2)
		return;
	claim->claimed++;
	dma_unmap_single(dev, claim->address, 64, DMA_FROM_DEVICE);
}

static int equal_alias_unmap_case(struct coherent_test *test, device *dev)
{
	struct alias_claim claim = {.dev = dev};
	dma_addr_t dma, second;
	uint8_t *cpu = dma_alloc_coherent(dev, PAGE_SIZE, &dma);
	int r = EIO;

	require(test, cpu, "allocate a buffer to map twice");
	claim.address = dma_map_single(dev, cpu, 64, DMA_FROM_DEVICE);
	second = dma_map_single(dev, cpu, 64, DMA_FROM_DEVICE);
	require(test, claim.address != UINT64_MAX && second == claim.address,
		"two equal aliases of one buffer");
	/* The third unmap finds both taken and must leave the buffer alone. */
	dma_iommu_test_set_hook(alias_claim_unmap, &claim);
	dma_unmap_single(dev, claim.address, 64, DMA_FROM_DEVICE);
	dma_iommu_test_set_hook(NULL, NULL);
	require(test, claim.claimed == 2 && dma_is_coherent_allocation(dev, dma, PAGE_SIZE),
		"unmaps at the same time each take one of equal aliases");
	require(test, !dma_free_coherent_checked(dev, PAGE_SIZE, cpu, dma),
		"no alias is left behind");
	cpu = NULL;
	r = 0;
out:
	dma_iommu_test_set_hook(NULL, NULL);
	if (cpu) {
		dma_unmap_single(dev, claim.address, 64, DMA_FROM_DEVICE);
		(void)dma_free_coherent_checked(dev, PAGE_SIZE, cpu, dma);
	}
	return r;
}

static bool streaming_refused(device *dev, void *cpu, size_t size, int error)
{
	dma_addr_t address = dma_map_single(dev, cpu, size, DMA_FROM_DEVICE);
	int got = errno;

	if (address != UINT64_MAX) {
		dma_unmap_single(dev, address, size, DMA_FROM_DEVICE);
		return false;
	}
	return got == error;
}

/* What may not be streamed of the memory of a coherent buffer. */
static int coherent_overlap_case(struct coherent_test *test)
{
	static device direct = {.dma_mask = UINT64_MAX};
	device *dev = test->consumer_dev;
	dma_addr_t dma, scattered_dma;
	uint8_t *cpu = dma_alloc_coherent(dev, 2 * PAGE_SIZE, &dma);
	uint8_t *scattered = dma_alloc_noncontiguous(dev, 2 * PAGE_SIZE, &scattered_dma);
	uint8_t *linear;
	int r = EIO;

	require(test, cpu && scattered, "allocate coherent buffers of both kinds");
	require(test, streaming_refused(&direct, cpu + 64, 64, EBUSY),
		"another device may not stream a coherent buffer");
	require(test, streaming_refused(dev, cpu + PAGE_SIZE, 2 * PAGE_SIZE, EINVAL),
		"a streaming buffer may not run past a coherent one");
	linear = (uint8_t *)mm_phys_to_virt(mm_virt_to_phys((uintptr_t)scattered));
	require(test, linear != scattered && streaming_refused(&direct, linear, 64, EBUSY) &&
		streaming_refused(dev, linear, 64, EINVAL),
		"a page behind a noncontiguous buffer is still part of it");
	r = 0;
out:
	if (cpu)
		dma_free_coherent(dev, 2 * PAGE_SIZE, cpu, dma);
	if (scattered)
		dma_free_coherent(dev, 2 * PAGE_SIZE, scattered, scattered_dma);
	return r;
}

#ifdef CONFIG_FULL_SELFTEST
#define INDEX_BUFFERS 6U
#define INDEX_ALIASES 24U

struct index_buffer {
	device *dev;
	uint8_t *cpu;
	dma_addr_t dma;
	size_t size;
};

struct index_alias {
	unsigned int buffer;
	dma_addr_t dma;
	size_t size;
	dma_direction direction;
};

static unsigned int index_random(uint32_t *seed, unsigned int below)
{
	*seed = *seed * 1664525U + 1013904223U;
	return (*seed >> 8) % below;
}

/* One question about an address in, around or behind a buffer. */
static unsigned int index_probe(struct index_buffer *buffers, struct index_alias *aliases,
				uint32_t *seed)
{
	struct index_alias *alias = &aliases[index_random(seed, INDEX_ALIASES)];
	struct index_buffer *buffer = &buffers[alias->size && index_random(seed, 2) ?
		alias->buffer : index_random(seed, INDEX_BUFFERS)];
	device *dev = buffers[index_random(seed, INDEX_BUFFERS)].dev;
	dma_direction direction = (dma_direction)index_random(seed, 3);
	ssize_t offset;
	size_t size;
	dma_addr_t dma;
	uint8_t *cpu;
	uint64_t physical = UINT64_MAX;

	if (!buffer->cpu)
		return 0;
	offset = (ssize_t)index_random(seed, buffer->size + 2 * PAGE_SIZE) - (ssize_t)PAGE_SIZE;
	size = 1 + index_random(seed, index_random(seed, 2) ? 64 : 2 * PAGE_SIZE);
	cpu = buffer->cpu;
	/* The linear address of its first page, which may be a second view. */
	if (!index_random(seed, 4))
		cpu = (uint8_t *)mm_phys_to_virt(mm_virt_to_phys((uintptr_t)cpu));
	cpu += offset;
	dma = buffer->dma + offset;
	if (alias->size && buffer == &buffers[alias->buffer]) {
		dma = alias->dma;
		if (index_random(seed, 2)) {
			size = alias->size;
			direction = alias->direction;
		} else {
			dma += index_random(seed, alias->size);
		}
	}
	if (index_random(seed, 2))
		physical = mm_virt_to_phys((uintptr_t)cpu);
	return dma_coherent_test_compare(dev, cpu, physical, dma, size, direction);
}

/* Random buffers and aliases: the trees must answer as the list of mappings does. */
static int coherent_compare_case(struct coherent_test *test)
{
	static device direct = {.dma_mask = UINT64_MAX};
	struct index_buffer buffers[INDEX_BUFFERS] = {0};
	struct index_alias aliases[INDEX_ALIASES] = {0};
	unsigned int differences = 0, mapped = 0;
	uint32_t seed = 1;
	int r = EIO;

	for (unsigned int i = 0; i < INDEX_BUFFERS; i++)
		buffers[i].dev = i & 1 ? &direct : test->consumer_dev;
	for (unsigned int round = 0; round < 2000 && !differences; round++) {
		unsigned int b = index_random(&seed, INDEX_BUFFERS);
		unsigned int a = index_random(&seed, INDEX_ALIASES);
		struct index_buffer *buffer = &buffers[b];
		struct index_alias *alias = &aliases[a];
		unsigned int action = index_random(&seed, 8);
		bool used = false;

		for (unsigned int i = 0; i < INDEX_ALIASES; i++)
			used |= aliases[i].size && aliases[i].buffer == b;
		if (action < 2 && !buffer->cpu) {
			buffer->size = (1 + index_random(&seed, 3)) * PAGE_SIZE;
			buffer->cpu = b < 2 ?
				dma_alloc_noncontiguous(buffer->dev, buffer->size, &buffer->dma) :
				dma_alloc_coherent(buffer->dev, buffer->size, &buffer->dma);
			require(test, buffer->cpu, "allocate a random coherent buffer");
		} else if (action == 2 && buffer->cpu && !used) {
			require(test, !dma_free_coherent_checked(buffer->dev, buffer->size,
								 buffer->cpu, buffer->dma),
				"free a random coherent buffer");
			buffer->cpu = NULL;
		} else if (action < 6 && buffer->cpu && !alias->size) {
			size_t offset = index_random(&seed, buffer->size);
			size_t size = 1 + index_random(&seed, buffer->size - offset);

			alias->direction = (dma_direction)index_random(&seed, 3);
			alias->dma = dma_map_single(buffer->dev, buffer->cpu + offset, size,
						    alias->direction);
			require(test, alias->dma != UINT64_MAX, "stream part of a random buffer");
			alias->buffer = b;
			alias->size = size;
			mapped++;
		} else if (action >= 6 && alias->size) {
			dma_unmap_single(buffers[alias->buffer].dev, alias->dma, alias->size,
					 alias->direction);
			alias->size = 0;
		}
		for (unsigned int i = 0; i < 16; i++)
			differences |= index_probe(buffers, aliases, &seed);
	}
	if (differences)
		log_error("DMA coherent index differs from the list: %#x", differences);
	require(test, !differences && mapped > 100,
		"the trees answer as a walk of every mapping does");
	r = 0;
out:
	for (unsigned int i = 0; i < INDEX_ALIASES; i++)
		if (aliases[i].size)
			dma_unmap_single(buffers[aliases[i].buffer].dev, aliases[i].dma,
					 aliases[i].size, aliases[i].direction);
	for (unsigned int i = 0; i < INDEX_BUFFERS; i++)
		if (buffers[i].cpu)
			dma_free_coherent(buffers[i].dev, buffers[i].size, buffers[i].cpu,
					  buffers[i].dma);
	return r;
}
#endif

/* The steps to map, sync both ways and unmap one streaming buffer; zero if it failed. */
static unsigned long streaming_life_steps(device *dev, void *cpu)
{
	unsigned long before = dma_iommu_test_steps;
	dma_addr_t address = dma_map_single(dev, cpu, 64, DMA_FROM_DEVICE);

	if (address == UINT64_MAX)
		return 0;
	dma_sync_single_for_cpu(dev, address, 64, DMA_FROM_DEVICE);
	dma_sync_single_for_device(dev, address, 64, DMA_FROM_DEVICE);
	dma_unmap_single(dev, address, 64, DMA_FROM_DEVICE);
	return dma_iommu_test_steps - before;
}

struct coherent_steps {
	/* A buffer of a device without an IOMMU, and one inside a coherent buffer. */
	unsigned long direct, alias;
	/* Freeing a coherent buffer. */
	unsigned long release;
};

static int coherent_scaling_steps(struct coherent_test *test, uint8_t *cpu, unsigned int count,
				  struct coherent_steps *steps)
{
	static device direct = {.dma_mask = UINT64_MAX};
	device *dev = test->consumer_dev;
	void **buffers = calloc(count, sizeof(*buffers));
	dma_addr_t *addresses = calloc(count, sizeof(*addresses));
	unsigned int made = 0;
	int r = EIO;

	require(test, buffers && addresses, "allocate the coherent buffer ledger");
	for (; made < count; made++) {
		buffers[made] = dma_alloc_coherent(dev, PAGE_SIZE, &addresses[made]);
		require(test, buffers[made], "allocate coherent buffers beside the streaming one");
	}
	steps->direct = streaming_life_steps(&direct, cpu);
	/* The oldest one, which a walk from the newest reaches last. */
	steps->alias = streaming_life_steps(dev, buffers[0]);
	steps->release = dma_iommu_test_steps;
	require(test, !dma_free_coherent_checked(dev, PAGE_SIZE, buffers[0], addresses[0]),
		"free the oldest coherent buffer");
	steps->release = dma_iommu_test_steps - steps->release;
	buffers[0] = NULL;
	r = 0;
out:
	for (unsigned int i = 0; i < made; i++)
		dma_free_coherent(dev, PAGE_SIZE, buffers[i], addresses[i]);
	free(buffers);
	free(addresses);
	return r;
}

static int coherent_index_case(struct coherent_test *test)
{
	static device direct = {.dma_mask = UINT64_MAX};
	uint8_t *cpu = mm_mem_alloc_align(PAGE_SIZE, PAGE_SIZE);
	struct coherent_steps few = {0}, many = {0};
	int r;

	if (!cpu)
		return ENOMEM;
	test->count_only = true;
	r = equal_alias_unmap_case(test, test->consumer_dev);
	if (!r)
		r = equal_alias_unmap_case(test, &direct);
	if (!r)
		r = coherent_overlap_case(test);
#ifdef CONFIG_FULL_SELFTEST
	if (!r)
		r = coherent_compare_case(test);
#endif
	if (!r)
		r = coherent_scaling_steps(test, cpu, 64, &few);
	if (!r)
		r = coherent_scaling_steps(test, cpu, 2048, &many);
	test->count_only = false;
	if (r)
		goto out;
	log_debug("DMA streaming: direct %lu steps beside 64 coherent buffers, %lu beside 2048",
		  few.direct, many.direct);
	log_debug("DMA streaming: coherent alias %lu steps beside 64 buffers, %lu beside 2048",
		  few.alias, many.alias);
	log_debug("DMA coherent free: %lu steps beside 64 buffers, %lu beside 2048",
		  few.release, many.release);
	r = EIO;
	require(test, few.direct && many.direct < 3 * few.direct &&
		few.alias && many.alias < 3 * few.alias &&
		few.release && many.release < 3 * few.release,
		"DMA addresses are found as fast beside many coherent buffers");
	r = 0;
out:
	mm_mem_free(cpu);
	return r;
}

static int mapping_batch_alloc_failure_case(struct coherent_test *test)
{
	device *dev = test->consumer_dev;
	dma_addr_t address;
	unsigned int before;
	int error, r = EIO;

	test->size = PAGE_SIZE;
	test->cpu = dma_alloc_coherent(dev, test->size, &test->dma);
	require(test, test->cpu, "allocate coherent backing before batch allocation failure");
	before = test->maps;
	dma_iommu_test_fail_batch_alloc(dev);
	address = dma_map_single(dev, test->cpu, 32, DMA_TO_DEVICE);
	error = errno;
	if (address != UINT64_MAX)
		dma_unmap_single(dev, address, 32, DMA_TO_DEVICE);
	require(test, address == UINT64_MAX && error == ENOMEM && test->maps == before,
		"batch allocation failure returns ENOMEM without publishing an alias");
	require(test, !dma_free_coherent_checked(dev, test->size, test->cpu, test->dma),
		"failed batch allocation releases coherent backing without an extra reference");
	test->cpu = NULL;
	require(test, !dma_device_has_mappings(dev) &&
		iommu_iova_to_phys_device(dev, test->dma) == UINT64_MAX,
		"batch allocation failure leaves no mapping or domain pin");
	r = 0;
out:
	dma_iommu_test_fail_batch_alloc(NULL);
	return r;
}
#ifdef CONFIG_DISPLAY_ADRENO
static bool adreno_reservation_log(log_level level, const char *line, size_t len, void *data)
{
	bool *named = data;

	(void)len;
	if (level == LOG_ERROR && strstr(line, "DMA SQE IOVA reservation:"))
		*named = true;
	return true;
}

static int adreno_reservation_case(struct coherent_test *test)
{
	const adreno_info *a630 = adreno_info_lookup(0x06030001U);
	const firmware sqe = { .size = PAGE_SIZE + 8U };
	adreno_platform *gpu = zalloc(sizeof(*gpu));
	device *dev = test->consumer_dev;
	bool named = false;
	uint64_t next;
	int r = EIO;

	require(test, gpu && a630, "allocate the A630 reservation fixture");
	adreno_info gmem_only = *a630;
	gmem_only.iova_reserved_low = 0;
	gpu->dev = dev;
	gpu->fw[1] = &sqe;
	gpu->config.info = &gmem_only;
	int error = adreno_a6xx_reserve_iovas(gpu);
	coherent_check(test, !error &&
		iommu_find_iova_device(dev, a630->gmem_base, UINT32_MAX, PAGE_SIZE, &next) == 0 &&
		next == a630->gmem_base + a630->gmem,
		"A630 reserves GMEM independently of the low IOVA window");
	require(test, !iommu_detach_device(dev) && !iommu_attach_device(dev),
		"reset the A630 fixture domain before testing the whole aperture");

	gpu->config.info = a630;
	error = adreno_a6xx_reserve_iovas(gpu);
	coherent_check(test, !error &&
		iommu_find_iova_device(dev, 0, a630->iova_reserved_low - 1U, PAGE_SIZE, &next) == ENOSPC,
		"A630 excludes the entire low IOVA window from normal allocations");
	coherent_check(test, !error &&
		iommu_find_iova_device(dev, a630->iova_reserved_low, UINT32_MAX, PAGE_SIZE, &next) == 0 &&
		next == 0x1000000U + 2U * PAGE_SIZE,
		"A630 excludes the fixed SQE alias after rounding the payload up");
	require(test, !iommu_detach_device(dev) && !iommu_attach_device(dev),
		"reset the A630 fixture domain before testing an out-of-range alias");

	test->domain->core.aperture_end = 0xffffffU;
	log_backend *capture = log_register_flush_cb_no_replay("adreno-iova-test", LOG_ERROR,
		adreno_reservation_log, &named);
	require(test, capture != NULL, "observe the real Adreno reservation diagnostic");
	error = adreno_a6xx_reserve_iovas(gpu);
	log_flush_sync();
	coherent_check(test, !log_unregister_flush_cb(capture), "unregister the Adreno diagnostic observer");
	coherent_check(test, error == ERANGE && named,
		"A630 reports the failing SQE reservation by name and preserves ERANGE");
	r = test->failed ? EIO : 0;
out:
	free(gpu);
	return r;
}
#endif

static int coherent_run(unsigned int mode)
{
	struct coherent_test *test = zalloc(sizeof(*test));
	unsigned int failed_page = mode == 2 ? 2 : 1, before;
	device *dev;
	int r, cleanup;

	if (!test)
		return ENOMEM;
	test->next = coherent_tests;
	coherent_tests = test;
	test->uncached = mode == 6 || mode == 8 || mode == 14 || mode == 25;
	test->scattered = mode >= 7 && mode < 10;
	test->race = mode == 9;
	test->windowed = (mode >= 11 && mode <= 13) || mode == 17 || mode == 20;
	test->mixed = mode == 12 || mode == 17;
	test->truncated = mode == 13;
	test->payload_ownership = mode == 14;
	test->streaming = mode >= 23 && mode <= 26 ? mode - 22 : 0;
	test->address_mode = mode >= 27 && mode <= 29 ? mode - 26 : 0;
	test->fragmented = mode == 30;
	test->fallback_alignment = mode >= 31 && mode <= 32 ? mode - 30 : 0;
	test->top_boundary = mode == 33;
	if (test->address_mode)
		test->streaming = 0;
	if (test->fallback_alignment)
		test->scattered = false;
	test->probe_dma = UINT64_MAX;
	if (mode == 5) {
		test->peer = zalloc(sizeof(*test->peer));
		if (!test->peer)
			return ENOMEM;
	}
	r = coherent_fixture(test);
	if (r)
		goto out;
	dev = test->consumer_dev;
	require(test, test->provider_dev->status == DEVICE_STARTED &&
		dev->status == DEVICE_STARTED &&
		iommu_device_is_attached(dev) && test->attaches == 1 && test->allocs == 1,
		"actual generic lifecycle attached one positive-count RAM domain");
	require(test, !dma_set_mask_and_coherent(dev, UINT64_MAX), "consumer DMA masks accepted");
	if (mode == 17) {
		int region = fdt_path_offset(test->tree, "/reserved-memory/dma-window");
		uint64_t found;

		require(test, region >= 0 && !fdt_delprop(test->tree, region, "iommu-addresses"),
			"drop the reservations from the device tree after attach");
		require(test, !iommu_find_iova_device(dev, 0, UINT32_MAX, PAGE_SIZE, &found) &&
			      found == 0x10000,
			"IOVA search uses the reservations parsed at attach");
		require(test, iommu_find_iova_device(dev, 0x20000, UINT64_MAX,
						     PAGE_SIZE, &found) == ENOSPC,
			"the open-ended reservation still ends the search");
		r = 0;
		goto out;
	}
	if (test->address_mode) {
		r = iommu_address_case(test);
		goto out;
	}
	if (!mode) {
		r = mapping_batch_alloc_failure_case(test);
		require(test, !r, "mapping batch allocation failure is propagated and rolled back");
		test->maps = test->unmaps = test->flushes = 0;
	}
	if (test->windowed) {
		uint64_t physical;

		test->domain->core.aperture_start = 0x10000;
		test->domain->core.aperture_end = 0x1ffff;
		test->size = PAGE_SIZE;
		require(test, !dma_set_mask_and_coherent(dev, UINT32_MAX),
			"nested consumer has a 32-bit coherent mask");
		if (mode == 20) {
			require(test, !dma_set_coherent_mask(dev, UINT32_MAX),
				"consumer coherent aperture fits the controller");
			r = dwc3_bounce_case(test);
			goto out;
		}
		if (test->truncated) {
			uint64_t next;

			require(test, iommu_find_iova_device(dev, 0x10000, 0x1ffff,
				PAGE_SIZE, &next) == EINVAL && !test->maps,
				"truncated consumer reservation fails before mapping");
			r = 0;
			goto out;
		}
		test->cpu = dma_alloc_coherent(dev, test->size, &test->dma);
		require(test, test->cpu && test->dma != UINT64_MAX,
			"coherent fallback decodes reservation cells from the nested consumer bus");
		require(test, test->dma >= 0x10000 && test->dma <= 0x20000 - test->size,
			"coherent fallback stays inside the consumer reservation window");
		physical = iommu_iova_to_phys_device(dev, test->dma);
		require(test, physical != UINT64_MAX && physical != test->dma,
			"controller IOVA resolves to the distinct backing page");
		require(test, physical == mm_virt_to_phys((uintptr_t)test->cpu),
			"CPU buffer and controller IOVA resolve to the same page");
		r = 0;
		goto out;
	}
	if (test->payload_ownership) {
		r = coherent_payload_ownership(test);
		goto out;
	}
	if (mode == 34) {
		r = reserved_identity_backing_case(test);
		goto out;
	}
	if (test->top_boundary) {
		r = top_boundary_case(test);
		goto out;
	}
	if (mode == 15) {
		r = reserved_iova_case(test);
		goto out;
	}
	if (mode == 16) {
		r = streaming_aperture_case(test);
		goto out;
	}
	if (mode == 19) {
		r = streaming_collision_case(test);
		goto out;
	}
	if (mode == 18) {
		r = streaming_shared_base_case(test);
		goto out;
	}
#ifdef CONFIG_FULL_SELFTEST
	if (mode == 21) {
		r = fragmented_case(test);
		goto out;
	}
#endif
	if (mode == 22) {
		r = buffer_view_case(test);
		goto out;
	}
#ifdef CONFIG_DISPLAY_ADRENO
	if (mode == 35) {
		r = adreno_reservation_case(test);
		goto out;
	}
#endif
	if (test->fragmented) {
		r = fragmented_progress_case(test);
		if (!r)
			r = ledger_first_fit_case(test);
		if (!r)
			r = ledger_scaling_case(test);
		if (!r)
			r = stream_scaling_case(test);
		if (!r)
			r = coherent_index_case(test);
		goto out;
	}
	if (mode == 10) {
		r = streaming_batch_case(test, false);
		if (!r)
			r = streaming_batch_case(test, true);
		goto out;
	}
	if (test->streaming) {
		r = streaming_case(test);
		goto out;
	}
	if (test->scattered || test->fallback_alignment) {
		r = noncontiguous_case(test);
		goto out;
	}
	if (mode == 6) {
		r = coherent_cache_aliases(test);
		goto out;
	}
	test->size = (mode == 2 ? 4 : mode == 3 ? 2 : 3) * PAGE_SIZE;
	if (mode == 5) {
		require(test, test->peer->provider_dev->status == DEVICE_STARTED &&
			test->peer->allocs == 1 && test->peer->attaches == 1,
			"two real providers attach before unsupported mapping is attempted");
		require(test, iommu_map_device(dev, 0x20000000, 0x20000000, PAGE_SIZE,
					     IOMMU_READ | IOMMU_WRITE) == ENOTSUP &&
			!iommu_unmap_device(dev, 0x20000000, PAGE_SIZE),
			"multi-provider map and unmap reject before any provider callback");
		test->cpu = dma_alloc_coherent(dev, test->size, &test->dma);
		require(test, !test->cpu && test->dma == UINT64_MAX &&
			!dma_device_has_mappings(dev) && !dma_cleanup_failed_coherent(dev),
			"unsupported allocation returns no CPU and leaves no native DMA ownership");
		require(test, !test->maps && !test->unmaps && !test->peer->maps &&
			!test->peer->unmaps &&
			iommu_iova_to_phys_device(dev, 0x20000000) == UINT64_MAX,
			"both actual provider map/unmap callback counts remain zero");
		r = 0;
		goto out;
	}
	test->cpu = dma_alloc_coherent(dev, test->size, &test->dma);
	require(test, test->cpu && dma_device_has_mappings(dev) &&
		dma_is_coherent_allocation(dev, test->dma, test->size) && test->maps,
		"positive-sized allocation owns native coherent registry and RAM translations");
	memset(test->cpu, 0x5a, test->size);
	if (mode >= 3) {
		test->alias = dma_map_single(dev, (uint8_t *)test->cpu + PAGE_SIZE / 2,
					   PAGE_SIZE, DMA_BIDIRECTIONAL);
		test->alias_live = test->alias != UINT64_MAX;
		require(test, test->alias_live,
			"same-consumer streaming alias retains two page refs");
		if (mode == 4) {
			test->duplicate = dma_map_single(dev, (uint8_t *)test->cpu + PAGE_SIZE / 2,
							PAGE_SIZE, DMA_BIDIRECTIONAL);
			test->duplicate_live = test->duplicate != UINT64_MAX;
			test->nested = dma_map_single(dev, (uint8_t *)test->cpu + PAGE_SIZE / 4,
						     PAGE_SIZE / 4, DMA_TO_DEVICE);
			test->nested_live = test->nested != UINT64_MAX;
			require(test, test->duplicate_live && test->nested_live,
				"duplicate and nested alias identities are independently owned");
			dma_unmap_single(dev, test->alias, PAGE_SIZE + 1, DMA_BIDIRECTIONAL);
			dma_unmap_single(test->provider_dev, test->alias, PAGE_SIZE,
					 DMA_BIDIRECTIONAL);
			dma_unmap_single(dev, test->alias, PAGE_SIZE, DMA_TO_DEVICE);
		}
		require(test, dma_free_coherent_checked(dev, 1, test->cpu, test->dma) == EBUSY &&
			!test->unmaps,
			"coherent retirement refuses alias refs before any page callback");
		require(test, dma_map_single(dev, test->cpu, 1, DMA_TO_DEVICE) == UINT64_MAX,
			"closing remains permanent after alias rejection");
		dma_unmap_single(dev, test->alias, PAGE_SIZE, DMA_BIDIRECTIONAL);
		test->alias_live = false;
		if (mode == 4) {
			require(test, dma_free_coherent_checked(dev, 1, test->cpu, test->dma) ==
				EBUSY,
				"one matched unmap leaves the duplicate and nested aliases intact");
			dma_unmap_single(dev, test->duplicate, PAGE_SIZE, DMA_BIDIRECTIONAL);
			test->duplicate_live = false;
			require(test, dma_free_coherent_checked(dev, 1, test->cpu, test->dma) ==
				EBUSY,
				"nested alias outlives both exact duplicate tuples");
			dma_unmap_single(dev, test->nested, PAGE_SIZE / 4, DMA_TO_DEVICE);
			test->nested_live = false;
		}
		require(test, !test->unmaps,
			"ordinary streaming unmap releases only its alias refs");
	} else {
		test->fail_unmap_at = failed_page + 1;
		test->short_result = mode == 1 ? PAGE_SIZE / 2 : 0;
		test->reenter = true;
		if (mode == 2) {
			dma_free_coherent(dev, test->size, test->cpu, test->dma);
			r = EIO;
		} else {
			r = dma_free_coherent_checked(dev, 1, test->cpu, test->dma);
		}
		require(test, r == EIO && test->unmaps == failed_page + 1 && test->reentered,
			"short unmap stops at the exact failed page with checked reentry");
		require(test, dma_device_has_mappings(dev) &&
			dma_is_coherent_allocation(dev, test->dma, test->size) &&
			((uint8_t *)test->cpu)[0] == 0x5a &&
			((uint8_t *)test->cpu)[test->size - 1] == 0x5a,
			"failed checked or legacy free retains CPU bytes and full allocation metadata");
		require(test, iommu_iova_to_phys_device(dev, test->dma) == UINT64_MAX &&
			iommu_iova_to_phys_device(dev, test->dma + failed_page * PAGE_SIZE) !=
			UINT64_MAX,
			"only the successful prefix is translated away");
		require(test, dma_map_single(dev, test->cpu, PAGE_SIZE, DMA_TO_DEVICE) ==
			UINT64_MAX &&
			dma_map_single(test->provider_dev, test->cpu, PAGE_SIZE,
				       DMA_BIDIRECTIONAL) == UINT64_MAX,
			"closing prefix refuses same and different-consumer aliases");
		require(test, iommu_detach_device(dev) == EBUSY,
			"retained coherent metadata blocks actual domain detach");
		test->fail_unmap_at = 0;
	}
	before = test->unmaps;
	require(test, !dma_free_coherent_checked(dev, SIZE_MAX, test->cpu, test->dma),
		"same-pointer checked retry uses the tracked span despite caller size mismatch");
	test->cpu = NULL;
	require(test, test->unmaps - before ==
		test->size / PAGE_SIZE - (mode >= 3 ? 0 : failed_page),
		"retry visits only pages not already successfully retired");
	if (mode < 3)
		require(test, test->unmap_trace[before] == test->dma + failed_page * PAGE_SIZE,
			"retry begins at the failed page rather than the unmapped prefix");
	require(test, !dma_device_has_mappings(dev) &&
		!dma_is_coherent_allocation(dev, test->dma, 1) &&
		iommu_iova_to_phys_device(dev, test->dma) == UINT64_MAX &&
		!dma_cleanup_failed_coherent(dev),
		"successful retirement removes all native ownership");
	r = 0;
out:
	test->fail_unmap_at = 0;
	if (test->duplicate_live) {
		dma_unmap_single(test->consumer_dev, test->duplicate, PAGE_SIZE, DMA_BIDIRECTIONAL);
		test->duplicate_live = false;
	}
	if (test->nested_live) {
		dma_unmap_single(test->consumer_dev, test->nested, PAGE_SIZE / 4, DMA_TO_DEVICE);
		test->nested_live = false;
	}
	if (test->alias_live) {
		dma_unmap_single(test->consumer_dev, test->alias, PAGE_SIZE, DMA_BIDIRECTIONAL);
		test->alias_live = false;
	}
	if (test->streaming_cpu) {
		free(test->streaming_cpu);
		test->streaming_cpu = NULL;
	}
	for (unsigned int i = 0; i < ARRAY_SIZE(test->fragmented_blocks); i++) {
		void *cpu = __atomic_exchange_n(&test->fragmented_cpus[i], NULL,
						__ATOMIC_ACQ_REL);
		dma_addr_t address = __atomic_exchange_n(
			&test->fragmented_blocks[i], 0, __ATOMIC_ACQ_REL);

		if (cpu && address && address != UINT64_MAX)
			(void)dma_free_coherent_checked(test->consumer_dev, PAGE_SIZE,
							cpu, address);
	}
	if (test->cpu) {
		cleanup = dma_free_coherent_checked(test->consumer_dev, test->size,
						    test->cpu, test->dma);
		if (cleanup) {
			r = cleanup;
			goto retained;
		}
		test->cpu = NULL;
	}
	if (test->consumer_dev) {
		cleanup = dma_cleanup_failed_coherent(test->consumer_dev);
		if (cleanup) {
			r = cleanup;
			goto retained;
		}
		cleanup = device_unregister(test->consumer_dev);
		if (cleanup) {
			r = cleanup;
			goto retained;
		}
	}
	if (test->peer && test->peer->provider_dev) {
		cleanup = device_unregister(test->peer->provider_dev);
		if (cleanup) {
			r = cleanup;
			goto retained;
		}
	}
	if (test->provider_dev) {
		cleanup = device_unregister(test->provider_dev);
		if (cleanup)
			r = cleanup;
	}
	coherent_check(test, test->allocs == test->frees && test->attaches == test->detaches,
		       "native domain allocation and attachment lifetimes balance");
retained:
	if (test->peer) {
		coherent_check(test->peer, test->peer->allocs == test->peer->frees &&
			       test->peer->attaches == test->peer->detaches,
			       "second provider domain and attachment lifetimes balance");
		test->checks += test->peer->checks;
		test->failed += test->peer->failed;
	}
	log_debug("DMA coherent free RAM mode %u: %u checks, %u failures, result %d",
		 mode, test->checks, test->failed, r);
	return r ? r : test->failed ? EIO : 0;
}

static int streaming_direct(void)
{
	device dev = {.dma_mask = UINT64_MAX};
	void *cpu = mm_mem_alloc_align(PAGE_SIZE, 2 * PAGE_SIZE);
	dma_addr_t address;
	uint64_t physical;
	bool good;

	if (!cpu)
		return ENOMEM;
	physical = mm_virt_to_phys((uintn_t)cpu);
	address = dma_map_single(&dev, (uint8_t *)cpu + 31, PAGE_SIZE, DMA_BIDIRECTIONAL);
	good = address == physical + 31 && !dma_device_has_mappings(&dev);
	dma_unmap_single(&dev, address, PAGE_SIZE, DMA_BIDIRECTIONAL);
	dev.dma_mask = physical - 1;
	good = good && dma_map_single(&dev, cpu, PAGE_SIZE, DMA_TO_DEVICE) == UINT64_MAX &&
		errno == EOVERFLOW;
	mm_mem_free(cpu);
	if (!good)
		log_error("FAIL: direct streaming DMA must retain physical addresses and mask checks");
	return good ? 0 : EIO;
}

static int dma_coherent_free_selftest(void)
{
	bool expected = false;
	int r = 0;

	if (!__atomic_compare_exchange_n(&coherent_running, &expected, true, false,
					 __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
		return EBUSY;
	for (unsigned int mode = 0; mode <= 34; mode++) {
		r = coherent_run(mode);
		if (r)
			break;
	}
	if (!r)
		r = streaming_direct();
	__atomic_store_n(&coherent_running, false, __ATOMIC_RELEASE);
	return r;
}

REGISTER_DRIVER_SELFTEST(dma_coherent_free, "dma-coherent-free",
			 "Checked coherent DMA retirement with real RAM providers",
			 dma_coherent_free_selftest, SELFTEST_DEFAULT);
#ifdef CONFIG_DISPLAY_ADRENO
static int adreno_iova_selftest(void)
{
	return coherent_run(35);
}

REGISTER_DRIVER_SELFTEST(adreno_iova, "adreno-iova", "Adreno A630 IOVA reservations",
			 adreno_iova_selftest, SELFTEST_DEFAULT);
#endif
