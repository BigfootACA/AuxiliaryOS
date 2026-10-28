// SPDX-License-Identifier: GPL-2.0
#include "ufs-qcom.h"
#include <kernel/core/boot-trace.h>
#include <kernel/mm/fault.h>
#include <kernel/mm/memory.h>

static bool qcom_ufs_region_contains(size_t span, uint64_t offset, size_t size)
{
	return size <= span && offset <= span - size;
}

static int qcom_ufs_named_resource(qcom_ufs *q, const char *name, device_mem **out)
{
	device_mem *resource;
	fdt tree;
	int index;

	*out = NULL;
	if (!q->dev)
		return ENOENT;
	tree = of_node_get_fdt(&q->dev->of);
	if (!tree)
		return ENOENT;
	index = fdt_stringlist_search(tree, q->dev->of.node, "reg-names", name);
	if (index == -FDT_ERR_NOTFOUND)
		return ENOENT;
	if (index < 0)
		return EINVAL;
	resource = q->dev->res;
	while (resource && index--)
		resource = resource->next;
	if (!resource)
		return EINVAL;
	*out = resource;
	return 0;
}

static int qcom_ufs_resource_address(qcom_ufs *q, device_mem *resource,
				     uint64_t *physical)
{
	device_mem *it;
	uint64_t bus_address, span;
	int index = 0, r;

	for (it = q->dev->res; it && it != resource; it = it->next)
		index++;
	if (!it || !of_get_reg(&q->dev->of, index, &bus_address, &span))
		return EINVAL;
	if (bus_address != resource->real || resource->length > span)
		return ERANGE;
	r = of_address_to_resource(&q->dev->of, index, physical, &span);
	if (r)
		return r;
	if (!resource->length || *physical > UINT64_MAX - (resource->length - 1))
		return ERANGE;
	return 0;
}

int qcom_ufs_init_resources(qcom_ufs *q)
{
	device_mem *resource;
	fdt tree;
	int r;

	if (!q || !q->dev)
		return EINVAL;
	tree = of_node_get_fdt(&q->dev->of);
	if (!tree)
		return ENODEV;
	r = qcom_ufs_named_resource(q, "std", &resource);
	if (r == ENOENT)
		r = qcom_ufs_named_resource(q, "ufs_mem", &resource);
	if (r == ENOENT && !fdt_getprop(tree, q->dev->of.node, "reg-names", NULL))
		resource = q->dev->res;
	else if (r)
		return r;
	if (!resource || !resource->base || resource->length < 0x1000 ||
	    resource->length > SIZE_MAX ||
	    resource->base > UINTPTR_MAX - (resource->length - 1) ||
	    resource->real > UINT64_MAX - (resource->length - 1) ||
	    (resource->base & 3U) || (resource->real & 3U))
		return ERANGE;
	r = qcom_ufs_resource_address(q, resource, &q->physical);
	if (r)
		return r;
	q->base = (uint8_t *)(uintptr_t)resource->base;
	q->length = (size_t)resource->length;
	return 0;
}

static int qcom_ufs_mcq_resource_view(qcom_ufs *q, device_mem *resource,
				      uint32_t offset, size_t size,
				      struct qcom_ufs_mcq_region *region)
{
	uint64_t physical, origin, delta;
	int r;

	if (q->physical > UINT64_MAX - offset)
		return EOVERFLOW;
	physical = q->physical + offset;
	if (!size || !resource || !resource->base || !resource->length ||
	    resource->length > SIZE_MAX ||
	    resource->real > UINT64_MAX - (resource->length - 1))
		return ERANGE;
	r = qcom_ufs_resource_address(q, resource, &origin);
	if (r)
		return r;
	if (physical < origin)
		return ERANGE;
	delta = physical - origin;
	if (!qcom_ufs_region_contains((size_t)resource->length, delta, size) ||
	    resource->base > UINTPTR_MAX || delta > UINTPTR_MAX - resource->base ||
	    size - 1 > UINTPTR_MAX - resource->base - delta ||
	    ((resource->base + delta) & 3U) || (offset & 3U))
		return ERANGE;
	*region = (struct qcom_ufs_mcq_region) {
		.base = (uint8_t *)(uintptr_t)(resource->base + delta),
		.length = size,
		.offset = offset,
	};
	return 0;
}

static int qcom_ufs_mcq_config_view(qcom_ufs *q, uint32_t offset,
				    device_mem *runtime)
{
	struct qcom_ufs_mcq_region *region = &q->mcq_regions[QCOM_UFS_MCQ_CONFIG];
	memory_map_flags flags = { .num = MEM_FLAG_RW };
	device_mem *resource;
	uint64_t physical, aligned, runtime_origin;
	size_t delta, span;
	int r;

	r = qcom_ufs_named_resource(q, "mcq", &resource);
	if (!r)
		return qcom_ufs_mcq_resource_view(q, resource, offset,
						 QCOM_UFS_MCQ_QCFG_SIZE, region);
	if (r != ENOENT)
		return r;
	if (qcom_ufs_region_contains(q->length, offset, QCOM_UFS_MCQ_QCFG_SIZE)) {
		*region = (struct qcom_ufs_mcq_region) {
			.base = q->base + offset,
			.length = QCOM_UFS_MCQ_QCFG_SIZE,
			.offset = offset,
		};
		return 0;
	}
	/* The downstream binding provides runtime windows separately. */
	if (!runtime || !q->cfg || !q->cfg->mcq_layout)
		return ENODEV;
	if (q->physical > UINT64_MAX - offset)
		return EOVERFLOW;
	physical = q->physical + offset;
	if (physical > UINT64_MAX - q->cfg->mcq_layout->offsets[0])
		return EOVERFLOW;
	r = qcom_ufs_resource_address(q, runtime, &runtime_origin);
	if (r)
		return r;
	if (runtime_origin != physical + q->cfg->mcq_layout->offsets[0])
		return ERANGE;
	delta = physical & (PAGE_SIZE - 1U);
	aligned = physical - delta;
	span = round_up(delta + QCOM_UFS_MCQ_QCFG_SIZE, PAGE_SIZE);
	if (aligned > UINTN_MAX || span - 1 > UINTN_MAX - aligned)
		return EOVERFLOW;
	q->mcq_mapping = vmap_phys((uintn_t)aligned, span, MEM_MMIO, flags);
	if (!q->mcq_mapping)
		return errno ?: ENOMEM;
	*region = (struct qcom_ufs_mcq_region) {
		.base = (uint8_t *)q->mcq_mapping + delta,
		.length = QCOM_UFS_MCQ_QCFG_SIZE,
		.offset = offset,
	};
	return 0;
}

void qcom_ufs_release_mcq(qcom_ufs *q)
{
	if (!q)
		return;
	assert(!q->mcq_enabled && !q->mcq_inflight);
	if (q->mcq_mapping)
		vfree(q->mcq_mapping);
	q->mcq_mapping = NULL;
	memzero(q->mcq_regions, sizeof(q->mcq_regions));
}

static uint8_t *qcom_ufs_mcq_reg(qcom_ufs *q, unsigned int id, unsigned int offset)
{
	struct qcom_ufs_mcq_region *region;

	assert(q && id < QCOM_UFS_MCQ_REGIONS);
	region = &q->mcq_regions[id];
	assert(region->base && !(offset & 3U) &&
	       qcom_ufs_region_contains(region->length, offset, sizeof(uint32_t)));
	return region->base + offset;
}

uint32_t qcom_ufs_mcq_read(qcom_ufs *q, unsigned int region, unsigned int offset)
{
	return mmio_read32(qcom_ufs_mcq_reg(q, region, offset));
}

void qcom_ufs_mcq_write(qcom_ufs *q, unsigned int region, unsigned int offset, uint32_t value)
{
	mmio_write32(qcom_ufs_mcq_reg(q, region, offset), value);
}

static int qcom_ufs_mcq_runtime_views(qcom_ufs *q, uint32_t config_offset,
				     device_mem *runtime)
{
	static const char * const names[] = {
		"mcq_sqd", "mcq_sqis", "mcq_cqd", "mcq_cqis",
	};
	static const uint32_t registers[] = {
		UFS_MCQ_REG_SQDAO, UFS_MCQ_REG_SQISAO,
		UFS_MCQ_REG_CQDAO, UFS_MCQ_REG_CQISAO,
	};
	const struct qcom_ufs_mcq_layout *layout = q->cfg ? q->cfg->mcq_layout : NULL;
	device_mem *resource;
	uint64_t offset, origin;
	size_t size;
	int r;

	for (unsigned int i = 0; i < ARRAY_SIZE(names); i++) {
		size = (i & 1U ? 3U : 2U) * sizeof(uint32_t);
		r = qcom_ufs_named_resource(q, names[i], &resource);
		if (!r) {
			r = qcom_ufs_resource_address(q, resource, &origin);
			if (r)
				return r;
			if (origin < q->physical)
				return ERANGE;
			offset = origin - q->physical;
		} else if (r != ENOENT) {
			return r;
		} else if (layout) {
			if (runtime) {
				r = qcom_ufs_resource_address(q, runtime, &origin);
				if (r)
					return r;
				if (origin < q->physical ||
				    layout->offsets[i] < layout->offsets[0])
					return ERANGE;
				offset = origin - q->physical;
				if (offset > UINT32_MAX -
				    (layout->offsets[i] - layout->offsets[0]))
					return EOVERFLOW;
				offset += layout->offsets[i] - layout->offsets[0];
				resource = runtime;
			} else {
				offset = (uint64_t)config_offset + layout->offsets[i];
				r = qcom_ufs_named_resource(q, "mcq", &resource);
				if (r != 0 && r != ENOENT)
					return r;
			}
		} else {
			offset = qcom_ufs_mcq_read(q, QCOM_UFS_MCQ_CONFIG, registers[i]);
			resource = NULL;
		}
		if (offset > UINT32_MAX)
			return EOVERFLOW;
		if (resource) {
			r = qcom_ufs_mcq_resource_view(q, resource, (uint32_t)offset,
						     size, &q->mcq_regions[i + 1]);
			if (r)
				return r;
		} else {
			if ((offset & 3U) || !qcom_ufs_region_contains(q->length, offset, size))
				return ERANGE;
			q->mcq_regions[i + 1] = (struct qcom_ufs_mcq_region) {
				.base = q->base + offset,
				.length = size,
				.offset = (uint32_t)offset,
			};
		}
	}
	return 0;
}

static int qcom_ufs_mcq_validate_regions(qcom_ufs *q)
{
	for (unsigned int i = 0; i < QCOM_UFS_MCQ_REGIONS; i++) {
		struct qcom_ufs_mcq_region *region = &q->mcq_regions[i];
		uint64_t end = (uint64_t)region->offset + region->length;

		if (region->offset < UFS_REG_MCQ_CFG + sizeof(uint32_t))
			return ERANGE;
		for (unsigned int j = 0; j < i; j++) {
			struct qcom_ufs_mcq_region *other = &q->mcq_regions[j];
			uint64_t other_end = (uint64_t)other->offset + other->length;

			if (region->offset < other_end && other->offset < end)
				return ERANGE;
		}
	}
	return 0;
}

int qcom_ufs_setup_mcq(qcom_ufs *q)
{
	uint32_t config_offset, qsize, config, active;
	device_mem *runtime;
	dma_addr_t sq_dma, cq_dma;
	size_t bytes;
	int r;

	if (!q || !q->base || !q->mcq_sq || !q->mcq_cq)
		return EINVAL;
	if (q->mcq_enabled || q->mcq_inflight)
		return EBUSY;
	if (!(q->capabilities & UFS_CAP_MCQ))
		return ENOTSUP;
	if (q->length < UFS_REG_MCQ_CFG + sizeof(uint32_t))
		return ERANGE;
	qcom_ufs_release_mcq(q);
	q->mcq_capabilities = qcom_ufs_read(q, UFS_REG_MCQ_CAPABILITIES);
	config_offset = ((q->mcq_capabilities >> 16) & 0xffU) * 0x200U;
	r = qcom_ufs_named_resource(q, "mcq_sqd", &runtime);
	if (r != 0 && r != ENOENT)
		goto fail;
	r = qcom_ufs_mcq_config_view(q, config_offset, runtime);
	if (r)
		goto fail;
	r = qcom_ufs_mcq_runtime_views(q, config_offset, runtime);
	if (r)
		goto fail;
	r = qcom_ufs_mcq_validate_regions(q);
	if (r)
		goto fail;
	q->mcq_depth = QCOM_UFS_MCQ_DEPTH;
	active = MIN(q->mcq_depth, (q->capabilities & 0xffU) + 1U);
	bytes = q->mcq_depth * sizeof(*q->mcq_sq);
	sq_dma = q->mcq_sq_dma;
	cq_dma = q->mcq_cq_dma;
	if ((sq_dma | cq_dma) & 0x7fU) {
		r = EINVAL;
		goto fail;
	}
	if (sq_dma > UINT64_MAX - (bytes - 1) || cq_dma > UINT64_MAX - (bytes - 1) ||
	    (!(q->capabilities & UFS_CAP_64_ADDRESSING) &&
	     (sq_dma + bytes - 1 > UINT32_MAX || cq_dma + bytes - 1 > UINT32_MAX))) {
		r = EOVERFLOW;
		goto fail;
	}
	qsize = q->mcq_depth * QCOM_UFS_MCQ_ENTRY_DWORDS - 1U;
	if (qsize > UFS_MCQ_QUEUE_SIZE_MASK) {
		r = ERANGE;
		goto fail;
	}
	memzero(q->mcq_sq, bytes);
	memzero(q->mcq_cq, bytes);
	q->mcq_sq_tail = 0;
	q->mcq_cq_head = 0;
	q->mcq_cq_tail = 0;
	qcom_ufs_mcq_write(q, QCOM_UFS_MCQ_CONFIG, UFS_MCQ_REG_SQLBA, (uint32_t)sq_dma);
	qcom_ufs_mcq_write(q, QCOM_UFS_MCQ_CONFIG, UFS_MCQ_REG_SQUBA, (uint32_t)(sq_dma >> 32));
	qcom_ufs_mcq_write(q, QCOM_UFS_MCQ_CONFIG, UFS_MCQ_REG_CQLBA, (uint32_t)cq_dma);
	qcom_ufs_mcq_write(q, QCOM_UFS_MCQ_CONFIG, UFS_MCQ_REG_CQUBA, (uint32_t)(cq_dma >> 32));
	qcom_ufs_mcq_write(q, QCOM_UFS_MCQ_CONFIG, UFS_MCQ_REG_SQDAO,
			    q->mcq_regions[QCOM_UFS_MCQ_SQD].offset);
	qcom_ufs_mcq_write(q, QCOM_UFS_MCQ_CONFIG, UFS_MCQ_REG_SQISAO,
			    q->mcq_regions[QCOM_UFS_MCQ_SQIS].offset);
	qcom_ufs_mcq_write(q, QCOM_UFS_MCQ_CONFIG, UFS_MCQ_REG_CQDAO,
			    q->mcq_regions[QCOM_UFS_MCQ_CQD].offset);
	qcom_ufs_mcq_write(q, QCOM_UFS_MCQ_CONFIG, UFS_MCQ_REG_CQISAO,
			    q->mcq_regions[QCOM_UFS_MCQ_CQIS].offset);
	for (unsigned int id = QCOM_UFS_MCQ_SQD; id <= QCOM_UFS_MCQ_CQD; id += 2) {
		qcom_ufs_mcq_write(q, id, 0, 0);
		qcom_ufs_mcq_write(q, id, sizeof(uint32_t), 0);
	}
	qcom_ufs_mcq_write(q, QCOM_UFS_MCQ_CONFIG, UFS_MCQ_REG_CQATTR,
			    UFS_MCQ_QUEUE_ENABLE | qsize);
	qcom_ufs_mcq_write(q, QCOM_UFS_MCQ_CONFIG, UFS_MCQ_REG_SQATTR,
			    UFS_MCQ_QUEUE_ENABLE | qsize);
	config = qcom_ufs_read(q, UFS_REG_MCQ_CFG);
	config = (config & ~UFS_MCQ_CFG_MAC_MASK) | ((active - 1U) << 8);
	qcom_ufs_write(q, UFS_REG_MCQ_CFG, config);
	qcom_ufs_write(q, UFS_REG_MEM_CFG,
		       qcom_ufs_read(q, UFS_REG_MEM_CFG) | UFS_MEM_CFG_MCQ_ENABLE);
	qcom_ufs_write(q, UFS_REG_INTERRUPT_ENABLE, 0);
	mem_barrier();
	q->mcq_enabled = true;
	if (q->dev) {
		uintptr_t trace_base;
		size_t trace_size;

		if (boot_trace_get_range(&trace_base, &trace_size))
			dev_info(q->dev,
				 "MCQ DMA HCI %#x descriptors %#" FMT_H64
				 " bounce %#" FMT_H64 " SQ %#" FMT_H64
				 " CQ %#" FMT_H64,
				 q->hci_version, q->descriptors_dma, q->bounce_dma,
				 q->mcq_sq_dma, q->mcq_cq_dma);
	}
	if (q->dev)
		dev_verb(q->dev,
			 "MCQ CAP %#x MCQCAP %#x depth %u HCI %#" FMT_H64
			 " config %#x SQD %#x CQD %#x",
			 q->capabilities, q->mcq_capabilities, q->mcq_depth, q->physical,
			 config_offset, q->mcq_regions[QCOM_UFS_MCQ_SQD].offset,
			 q->mcq_regions[QCOM_UFS_MCQ_CQD].offset);
	return 0;
fail:
	if (q->dev)
		dev_error(q->dev,
			  "MCQ setup failed: CAP %#x MCQCAP %#x HCI %#" FMT_H64
			  " span %#zx config %#x: %s",
			  q->capabilities, q->mcq_capabilities, q->physical, q->length,
			  config_offset, strerror(r));
	qcom_ufs_release_mcq(q);
	return r;
}
