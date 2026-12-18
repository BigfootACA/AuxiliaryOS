// SPDX-License-Identifier: LGPL-3.0-or-later
/* The DPU's handoff frame reservation and identity mapping through a real IOMMU attachment. */
#define TAG "qcom-dpu-handoff-iova-test"
#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <libfdt.h>
#include <kernel/core/driver.h>
#include <kernel/core/log.h>
#include <kernel/mm/pinned.h>
#include <kernel/soc/iommu.h>
#include <kernel/interaction/display/display-handoff.h>
#include <kernel/tests/selftest.h>
#include "../../drivers/interaction/display/qcom/dpu/internal.h"

#define IOVA_TEST_PAGES 16U
#define IOVA_TEST_STREAM 7U

struct iova_page {
	uint64_t iova, physical;
	unsigned int prot;
	bool mapped;
};

struct iova_domain {
	iommu_domain core;
	device *consumer;
	struct iova_page pages[IOVA_TEST_PAGES];
	bool attached;
};

struct iova_fixture {
	uint64_t storage[256];
	fdt tree;
	device *provider_dev, *consumer_dev;
	iommu_provider provider;
	struct iova_domain *domain;
	device owner;
	qcom_dpu dpu;
	unsigned int passed, failed;
};

/* Device tombstones keep their data: the fixture outlives the test run. */
static struct iova_fixture iova_fixture;

static bool check(bool success, const char *description)
{
	if (success)
		iova_fixture.passed++;
	else {
		iova_fixture.failed++;
		log_error("FAIL: %s", description);
	}
	return success;
}

static iommu_domain *iova_domain_alloc(iommu_provider *provider, device *consumer,
				       const iommu_fwspec *specs, unsigned int count)
{
	struct iova_domain *domain = zalloc(sizeof(*domain));

	(void)provider;
	(void)specs;
	(void)count;
	if (!domain)
		return NULL;
	domain->core.private = domain;
	domain->core.aperture_end = UINT32_MAX;
	domain->consumer = consumer;
	iova_fixture.domain = domain;
	return &domain->core;
}

static void iova_domain_free(iommu_domain *core)
{
	if (iova_fixture.domain == core->private)
		iova_fixture.domain = NULL;
	free(core->private);
}

static int iova_attach(iommu_domain *core, device *consumer, const iommu_fwspec *specs,
		       unsigned int count)
{
	struct iova_domain *domain = core->private;

	if (count != 1 || specs[0].args_count != 1 || specs[0].args[0] != IOVA_TEST_STREAM ||
	    consumer != domain->consumer)
		return EINVAL;
	domain->attached = true;
	return 0;
}

static int iova_detach(iommu_domain *core, device *consumer)
{
	struct iova_domain *domain = core->private;

	if (domain->consumer != consumer)
		return EINVAL;
	domain->attached = false;
	return 0;
}

static struct iova_page *iova_find(struct iova_domain *domain, uint64_t iova)
{
	for (unsigned int i = 0; i < IOVA_TEST_PAGES; i++)
		if (domain->pages[i].mapped && domain->pages[i].iova == iova)
			return &domain->pages[i];
	return NULL;
}

static int iova_map(iommu_domain *core, uint64_t iova, uint64_t physical, size_t size,
		    unsigned int prot)
{
	struct iova_domain *domain = core->private;
	unsigned int free_slots = 0;

	if (!size || size % PAGE_SIZE || !(prot & (IOMMU_READ | IOMMU_WRITE)))
		return EINVAL;
	for (size_t offset = 0; offset < size; offset += PAGE_SIZE)
		if (iova_find(domain, iova + offset))
			return EEXIST;
	for (unsigned int i = 0; i < IOVA_TEST_PAGES; i++)
		if (!domain->pages[i].mapped)
			free_slots++;
	if (free_slots < size / PAGE_SIZE)
		return ENOSPC;
	for (size_t offset = 0; offset < size; offset += PAGE_SIZE)
		for (unsigned int i = 0; i < IOVA_TEST_PAGES; i++)
			if (!domain->pages[i].mapped) {
				/* IOMMU_PAGE_ONLY is a placement hint, not an attribute. */
				domain->pages[i] = (struct iova_page) {
					.iova = iova + offset, .physical = physical + offset,
					.prot = prot & ~IOMMU_PAGE_ONLY, .mapped = true,
				};
				break;
			}
	return 0;
}

static size_t iova_unmap(iommu_domain *core, uint64_t iova, size_t size)
{
	struct iova_domain *domain = core->private;
	size_t offset;

	for (offset = 0; offset < size; offset += PAGE_SIZE) {
		struct iova_page *page = iova_find(domain, iova + offset);

		if (!page)
			break;
		page->mapped = false;
	}
	return offset;
}

static uint64_t iova_translate(iommu_domain *core, uint64_t iova)
{
	struct iova_page *page = iova_find(core->private, iova & ~(uint64_t)(PAGE_SIZE - 1));

	return page ? page->physical + (iova & (PAGE_SIZE - 1)) : UINT64_MAX;
}

static int iova_matches(iommu_domain *core, uint64_t iova, uint64_t physical, size_t size,
			unsigned int prot)
{
	for (size_t offset = 0; offset < size; offset += PAGE_SIZE) {
		struct iova_page *page = iova_find(core->private, iova + offset);

		if (!page)
			return ENOENT;
		if (page->physical != physical + offset || page->prot != prot)
			return EEXIST;
	}
	return 0;
}

static const iommu_ops iova_ops = {
	.domain_alloc = iova_domain_alloc, .domain_free = iova_domain_free,
	.attach_dev = iova_attach, .detach_dev = iova_detach,
	.map = iova_map, .unmap = iova_unmap, .iova_to_phys = iova_translate,
	.mapping_matches = iova_matches,
};

/* The same provider without the attribute query, as most providers are. */
static const iommu_ops iova_ops_unconfirmed = {
	.domain_alloc = iova_domain_alloc, .domain_free = iova_domain_free,
	.attach_dev = iova_attach, .detach_dev = iova_detach,
	.map = iova_map, .unmap = iova_unmap, .iova_to_phys = iova_translate,
};

static int iova_provider_probe(device *dev)
{
	iova_fixture.provider = (iommu_provider) {
		.dev = dev, .iommu_cells = 1, .ops = &iova_ops,
	};
	return iommu_provider_register(&iova_fixture.provider);
}

static int iova_provider_remove(device *dev)
{
	(void)dev;
	return iommu_provider_unregister(&iova_fixture.provider);
}

static int iova_consumer_probe(device *dev)
{
	return iommu_attach_device(dev);
}

static int iova_consumer_remove(device *dev)
{
	return iommu_detach_device(dev);
}

static const driver iova_provider_driver = {
	.id = "dpu-handoff-iova-provider", .name = "DPU handoff IOVA test IOMMU",
	.type = DRIVER_GENERIC, .probe = iova_provider_probe, .remove = iova_provider_remove,
};

static const driver iova_consumer_driver = {
	.id = "dpu-handoff-iova-consumer", .name = "DPU handoff IOVA test DMA device",
	.type = DRIVER_GENERIC, .probe = iova_consumer_probe, .remove = iova_consumer_remove,
};

static int start_device(const driver *drv, const char *id, int node, device **out)
{
	device *dev = device_create_by_driver(drv);
	int r;

	if (!dev)
		return ENOMEM;
	*out = dev;
	dev->of.fdt = &iova_fixture.tree;
	dev->of.node = node;
	strlcpy(dev->id, id, sizeof(dev->id));
	r = device_register(drv_system, dev);
	return r ? r : driver_call_probe(dev);
}

static int build_tree(void)
{
	fdt32_t spec[] = { cpu_to_fdt32(1), cpu_to_fdt32(IOVA_TEST_STREAM) };
	fdt tree = iova_fixture.storage;
	int node;

	iova_fixture.tree = tree;
	if (fdt_create_empty_tree(tree, sizeof(iova_fixture.storage)) ||
	    fdt_setprop_u32(tree, 0, "#address-cells", 1) ||
	    fdt_setprop_u32(tree, 0, "#size-cells", 1))
		return EINVAL;
	node = fdt_add_subnode(tree, 0, "provider");
	if (node < 0 || fdt_setprop_u32(tree, node, "phandle", 1) ||
	    fdt_setprop_u32(tree, node, "#iommu-cells", 1))
		return EINVAL;
	node = fdt_add_subnode(tree, 0, "dpu-dma");
	if (node < 0 || fdt_setprop(tree, node, "iommus", spec, sizeof(spec)))
		return EINVAL;
	return 0;
}

static void identity_cases(qcom_dpu_pipe *pipe, mm_pinned_region *memory)
{
	const display_crtc_handoff_ops *ops = &dpu_crtc_handoff_ops;
	device *dma = iova_fixture.consumer_dev;
	uint64_t address = mm_pinned_phys(memory);
	display_handoff_frame frame = {
		.memory = memory,
		.mode = { .width = 4, .height = 4, .stride = 16, .format = FORMAT_BGRA8888 },
	};
	void *prepared = NULL;
	int r;

	r = ops->prepare(&pipe->crtc, &pipe->timing, &frame, &prepared);
	check(!r && prepared && iommu_mapping_matches_device(dma, address, address, PAGE_SIZE,
							      IOMMU_READ) == 0,
	      "prepare maps the frame at its physical address");
	if (prepared)
		ops->release(&pipe->crtc, prepared);
	check(iommu_iova_to_phys_device(dma, address) == UINT64_MAX,
	      "releasing a mapping the DPU made removes it");

	check(!iommu_map_device(dma, address, address, PAGE_SIZE, IOMMU_READ),
	      "an identity mapping exactly as the DPU would make it");
	prepared = NULL;
	r = ops->prepare(&pipe->crtc, &pipe->timing, &frame, &prepared);
	check(!r && prepared, "EEXIST on the same identity mapping and attributes is used as is");
	if (prepared)
		ops->release(&pipe->crtc, prepared);
	check(iommu_iova_to_phys_device(dma, address) == address,
	      "a reused identity mapping is not unmapped on release");
	check(iommu_unmap_device(dma, address, PAGE_SIZE) == PAGE_SIZE, "remove the reused mapping");

	check(!iommu_map_device(dma, address, address, PAGE_SIZE, IOMMU_READ | IOMMU_WRITE),
	      "an identity mapping with other attributes");
	prepared = NULL;
	r = ops->prepare(&pipe->crtc, &pipe->timing, &frame, &prepared);
	check(r == EEXIST, "an identity mapping with other attributes is rejected");
	if (prepared)
		ops->release(&pipe->crtc, prepared);
	check(iommu_mapping_matches_device(dma, address, address, PAGE_SIZE,
					   IOMMU_READ | IOMMU_WRITE) == 0,
	      "the rejected identity mapping is kept as it was");
	check(iommu_unmap_device(dma, address, PAGE_SIZE) == PAGE_SIZE,
	      "remove the identity mapping with other attributes");

	/* A provider that cannot confirm attributes never confirms a match. */
	check(!iommu_map_device(dma, address, address, PAGE_SIZE, IOMMU_READ),
	      "an identity mapping on a provider without the attribute query");
	iova_fixture.provider.ops = &iova_ops_unconfirmed;
	check(iommu_mapping_matches_device(dma, address, address, PAGE_SIZE, IOMMU_READ) == ENOTSUP,
	      "a provider without the attribute query reports ENOTSUP, not a match");
	prepared = NULL;
	r = ops->prepare(&pipe->crtc, &pipe->timing, &frame, &prepared);
	check(r == EEXIST, "an identity mapping whose attributes cannot be confirmed is rejected");
	if (prepared)
		ops->release(&pipe->crtc, prepared);
	iova_fixture.provider.ops = &iova_ops;
	check(iommu_iova_to_phys_device(dma, address) == address,
	      "the unconfirmed identity mapping is kept as it was");
	check(iommu_unmap_device(dma, address, PAGE_SIZE) == PAGE_SIZE,
	      "remove the unconfirmed identity mapping");

	check(!iommu_map_device(dma, address, address + PAGE_SIZE, PAGE_SIZE, IOMMU_READ),
	      "a mapping of the frame's addresses to other memory");
	prepared = NULL;
	r = ops->prepare(&pipe->crtc, &pipe->timing, &frame, &prepared);
	check(r == EEXIST, "a non-identity mapping over the frame is rejected");
	if (prepared)
		ops->release(&pipe->crtc, prepared);
	check(iommu_iova_to_phys_device(dma, address) == address + PAGE_SIZE,
	      "the rejected foreign mapping is kept as it was");
	check(iommu_unmap_device(dma, address, PAGE_SIZE) == PAGE_SIZE,
	      "remove the foreign mapping");
}

static void reserve_cases(qcom_dpu_pipe *pipe, mm_pinned_region *memory)
{
	const display_crtc_handoff_ops *ops = &dpu_crtc_handoff_ops;
	device *dma = iova_fixture.consumer_dev;
	uint64_t address = mm_pinned_phys(memory), found = 0;

	check(!ops->reserve(&pipe->crtc, memory), "reserve the frame's addresses in the DPU domain");
	check(iommu_find_iova_device(dma, address, address + PAGE_SIZE - 1, PAGE_SIZE, &found) ==
		      ENOSPC,
	      "the reserved frame addresses are not handed out");
	check(!ops->reserve(&pipe->crtc, memory), "reserving the same frame again adds nothing");
	check(!ops->unreserve(&pipe->crtc, memory), "give back the frame's addresses");
	check(!iommu_find_iova_device(dma, address, address + PAGE_SIZE - 1, PAGE_SIZE, &found) &&
		      found == address,
	      "one give-back frees the frame's addresses again");
	check(!ops->unreserve(&pipe->crtc, memory), "giving back an absent reservation is not an error");

	check(!iommu_map_device(dma, address, address + PAGE_SIZE, PAGE_SIZE, IOMMU_READ),
	      "a mapping already over the frame's addresses");
	check(ops->reserve(&pipe->crtc, memory) == EBUSY,
	      "a frame whose addresses are mapped cannot be reserved");
	check(iommu_iova_to_phys_device(dma, address) == address + PAGE_SIZE,
	      "a refused reservation leaves the mapping in place");
	check(iommu_unmap_device(dma, address, PAGE_SIZE) == PAGE_SIZE, "remove the mapping");

	/* Arguments iommu_map_device refuses are refused here too, never reported as a match. */
	check(iommu_mapping_matches_device(dma, address, address, PAGE_SIZE, 0) == EINVAL &&
		      iommu_mapping_matches_device(dma, address, address, PAGE_SIZE, IOMMU_NOEXEC) ==
			      EINVAL,
	      "a query without read or write permission is EINVAL");
	check(iommu_mapping_matches_device(dma, address, UINT64_MAX & ~(uint64_t)(PAGE_SIZE - 1),
					   2 * PAGE_SIZE, IOMMU_READ) == ERANGE,
	      "a physical range that overflows is ERANGE");
	check(iommu_mapping_matches_device(dma, (uint64_t)UINT32_MAX + 1, address, PAGE_SIZE,
					   IOMMU_READ) == ERANGE,
	      "an IOVA outside the domain aperture is ERANGE");

	check(!ops->reserve(&pipe->crtc, memory), "reserve the frame again before handoff");
	identity_cases(pipe, memory);
	check(!ops->unreserve(&pipe->crtc, memory), "give back the frame after the handoff cases");
}

static int selftest(void)
{
	mm_pinned_region *memory = NULL;
	qcom_dpu_pipe *pipe;
	int r;

	memset(&iova_fixture, 0, sizeof(iova_fixture));
	r = build_tree();
	if (!check(!r, "build the IOMMU fixture tree"))
		return EIO;
	r = start_device(&iova_provider_driver, "dpu-handoff-iova-provider",
			 fdt_path_offset(iova_fixture.tree, "/provider"), &iova_fixture.provider_dev);
	if (!check(!r, "register the test IOMMU"))
		return EIO;
	r = start_device(&iova_consumer_driver, "dpu-handoff-iova-dma",
			 fdt_path_offset(iova_fixture.tree, "/dpu-dma"), &iova_fixture.consumer_dev);
	if (!check(!r && iommu_device_is_attached(iova_fixture.consumer_dev),
		   "attach the DPU DMA device to the test IOMMU"))
		goto out;
	memory = mm_pinned_alloc(0);
	if (!check(memory && mm_pinned_phys(memory) <= UINT32_MAX - PAGE_SIZE,
		   "allocate a frame below 4 GiB"))
		goto out;
	strlcpy(iova_fixture.owner.id, "dpu-handoff-iova", sizeof(iova_fixture.owner.id));
	iova_fixture.dpu.dev = &iova_fixture.owner;
	iova_fixture.dpu.dma_dev = iova_fixture.consumer_dev;
	pipe = &iova_fixture.dpu.pipes[0];
	pipe->dpu = &iova_fixture.dpu;
	pipe->crtc.private = pipe;
	pipe->bound = true;
	pipe->mode_on = true;
	pipe->video_mode = true;
	pipe->timing.hdisplay = 4;
	pipe->timing.vdisplay = 4;
	reserve_cases(pipe, memory);
out:
	if (memory)
		mm_pinned_unref(memory);
	if (iova_fixture.consumer_dev)
		check(!device_unregister(iova_fixture.consumer_dev), "detach the DPU DMA device");
	if (iova_fixture.provider_dev)
		check(!device_unregister(iova_fixture.provider_dev), "remove the test IOMMU");
	log_info("dpu handoff iova self test done: %u passed, %u failed", iova_fixture.passed,
		 iova_fixture.failed);
	return iova_fixture.failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(qcom_dpu_handoff_iova, "qcom-dpu-handoff-iova",
			 "DPU handoff frame reservation and identity mapping", selftest,
			 SELFTEST_DEFAULT);
