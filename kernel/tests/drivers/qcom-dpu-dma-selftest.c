// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-dpu-dma-test"
#include "../../drivers/interaction/display/qcom/dpu/internal.h"
#include "../../drivers/interaction/display/qcom/qcom-dsi/qcom-dsi-host.h"
#include <kernel/soc/iommu.h>
#include <kernel/tests/selftest.h>
#include <libfdt.h>
#include <kernel/core/of.h>
#include <stdio.h>
#include <stdlib.h>

struct dma_fixture;

struct dma_domain {
	iommu_domain core;
	device *consumer;
	uint64_t iova[8], physical[8];
	bool mapped[8], attached, allocated, deny_unmap, fail_map;
	unsigned int maps, unmaps, sid;
};

struct dma_fixture {
	struct dma_fixture *next;
	qcom_dpu dpu;
	qcom_dsi command;
	device parent, child, *provider_dev, *context_dev;
	iommu_provider provider;
	struct dma_domain domains[3];
	fdt tree;
	uint32_t storage[1024];
	uint8_t source[2 * PAGE_SIZE];
	bool provider_registered;
	bool downstream, context_registered;
};

/* Device tombstones keep their firmware nodes and callback context. */
static struct dma_fixture *fixtures;
static unsigned int passed, failed, serial;

static bool check(bool good, const char *message)
{
	if (good)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", message);
	}
	return good;
}

static iommu_domain *domain_alloc(iommu_provider *provider, device *consumer,
				const iommu_fwspec *specs, unsigned int count)
{
	struct dma_fixture *fixture = provider->private;
	struct dma_domain *domain = consumer == fixture->context_dev ?
		&fixture->domains[2] : consumer == &fixture->parent ?
		&fixture->domains[0] : &fixture->domains[1];

	(void)specs;
	(void)count;
	if (domain->allocated ||
	    (consumer != &fixture->parent && consumer != &fixture->child &&
	     consumer != fixture->context_dev))
		return NULL;
	domain->core.private = domain;
	domain->core.aperture_end = UINT32_MAX;
	domain->consumer = consumer;
	domain->sid = consumer == &fixture->child ? 0x801 : 0x800;
	domain->allocated = true;
	return &domain->core;
}

static void domain_free(iommu_domain *core)
{
	struct dma_domain *domain = core->private;
	bool empty = !domain->attached;

	for (unsigned int i = 0; i < ARRAY_SIZE(domain->mapped); i++)
		empty &= !domain->mapped[i];
	check(empty, "domain retirement follows all DMA unmaps and detach");
	domain->allocated = false;
}

static int domain_attach(iommu_domain *core, device *consumer,
			 const iommu_fwspec *spec, unsigned int count)
{
	struct dma_domain *domain = core->private;

	if (consumer != domain->consumer || count != 1 || spec->args_count != 2 ||
	    spec->args[0] != domain->sid || spec->args[1] != 2)
		return EINVAL;
	domain->attached = true;
	return 0;
}

static int domain_detach(iommu_domain *core, device *consumer)
{
	struct dma_domain *domain = core->private;

	if (consumer != domain->consumer)
		return EINVAL;
	domain->attached = false;
	return 0;
}

static int domain_map(iommu_domain *core, uint64_t iova, uint64_t physical,
			 size_t size, unsigned int prot)
{
	struct dma_domain *domain = core->private;
	unsigned int available = 0;

	domain->maps++;
	if (domain->fail_map)
		return EIO;
	if (!size || size % PAGE_SIZE || !(prot & IOMMU_READ))
		return EINVAL;
	for (unsigned int i = 0; i < ARRAY_SIZE(domain->mapped); i++)
		if (!domain->mapped[i])
			available++;
		else if (domain->iova[i] >= iova && domain->iova[i] - iova < size)
			return EEXIST;
	if (size / PAGE_SIZE > available)
		return ENOSPC;
	for (size_t offset = 0; offset < size; offset += PAGE_SIZE)
		for (unsigned int i = 0; i < ARRAY_SIZE(domain->mapped); i++)
			if (!domain->mapped[i]) {
				domain->iova[i] = iova + offset;
				domain->physical[i] = physical + offset;
				domain->mapped[i] = true;
				break;
			}
	return 0;
}

static size_t domain_unmap(iommu_domain *core, uint64_t iova, size_t size)
{
	struct dma_domain *domain = core->private;

	domain->unmaps++;
	if (domain->deny_unmap || !size || size % PAGE_SIZE)
		return 0;
	for (size_t offset = 0; offset < size; offset += PAGE_SIZE) {
		unsigned int i;

		for (i = 0; i < ARRAY_SIZE(domain->mapped); i++)
			if (domain->mapped[i] && domain->iova[i] == iova + offset)
				break;
		if (i == ARRAY_SIZE(domain->mapped))
			return offset;
		domain->mapped[i] = false;
	}
	return size;
}

static uint64_t domain_translate(iommu_domain *core, uint64_t iova)
{
	struct dma_domain *domain = core->private;

	for (unsigned int i = 0; i < ARRAY_SIZE(domain->mapped); i++)
		if (domain->mapped[i] && iova >= domain->iova[i] &&
		    iova - domain->iova[i] < PAGE_SIZE)
			return domain->physical[i] + iova - domain->iova[i];
	return UINT64_MAX;
}

static const iommu_ops domain_ops = {
	.domain_alloc = domain_alloc, .domain_free = domain_free,
	.attach_dev = domain_attach, .detach_dev = domain_detach,
	.map = domain_map, .unmap = domain_unmap, .iova_to_phys = domain_translate,
};

static int provider_probe(device *dev)
{
	struct dma_fixture *fixture = *(struct dma_fixture **)dev->data;

	fixture->provider = (iommu_provider) {
		.dev = dev, .ops = &domain_ops, .iommu_cells = 2, .private = fixture,
	};
	return iommu_provider_register(&fixture->provider);
}

static int provider_remove(device *dev)
{
	struct dma_fixture *fixture = *(struct dma_fixture **)dev->data;

	return iommu_provider_unregister(&fixture->provider);
}

static const driver provider_driver = {
	.id = "dpu-dma-provider", .name = "DPU DMA RAM IOMMU provider",
	.type = DRIVER_GENERIC, .data_size = sizeof(struct dma_fixture *),
	.probe = provider_probe, .remove = provider_remove,
};

static int fixture_start(struct dma_fixture *fixture)
{
	const char * const names[] = { "mdss", "dpu", "own-dpu", "unsecure" };
	fdt32_t spec[] = { cpu_to_fdt32(1), cpu_to_fdt32(0x800), cpu_to_fdt32(2) };
	int node, r;

	fixture->tree = fixture->storage;
	if (fdt_create_empty_tree(fixture->tree, sizeof(fixture->storage)))
		return EIO;
	for (unsigned int i = 0; i < ARRAY_SIZE(names) - !fixture->downstream; i++) {
		node = fdt_add_subnode(fixture->tree, 0, names[i]);
		if (node < 0 || fdt_setprop(fixture->tree, node, "dma-coherent", NULL, 0))
			return EIO;
		spec[1] = cpu_to_fdt32(i == 2 ? 0x801 : 0x800);
		if (i != 1 && !(i == 0 && fixture->downstream) &&
		    fdt_setprop(fixture->tree, node, "iommus", spec, sizeof(spec)))
			return EIO;
		if (fixture->downstream && (i == 0 || i == 3) &&
		    fdt_setprop_string(fixture->tree, node, "compatible",
				      i == 0 ? "qcom,sde-kms" : "qcom,smmu_sde_unsec"))
			return EIO;
	}
	node = fdt_add_subnode(fixture->tree, 0, "iommu");
	if (node < 0 || fdt_setprop_u32(fixture->tree, node, "phandle", 1) ||
	    fdt_setprop_u32(fixture->tree, node, "#iommu-cells", 2))
		return EIO;
	fixture->provider_dev = device_create_by_driver(&provider_driver);
	if (!fixture->provider_dev)
		return ENOMEM;
	*(struct dma_fixture **)fixture->provider_dev->data = fixture;
	fixture->provider_dev->of = (of_node) {
		.fdt = &fixture->tree, .node = of_path_offset(fixture->tree, "/iommu"),
	};
	snprintf(fixture->provider_dev->id, sizeof(fixture->provider_dev->id),
		 "dpu-dma-provider-%u", serial++);
	r = device_register(drv_system, fixture->provider_dev);
	if (r)
		return r;
	fixture->provider_registered = true;
	r = driver_call_probe(fixture->provider_dev);
	fixture->parent.of = (of_node) {
		.fdt = &fixture->tree, .node = of_path_offset(fixture->tree, "/mdss"),
	};
	fixture->child.of = (of_node) {
		.fdt = &fixture->tree, .node = of_path_offset(fixture->tree, "/dpu"),
	};
	fixture->child.parent = &fixture->parent;
	fixture->dpu.dev = &fixture->child;
	fixture->dpu.pipes[0].dpu = &fixture->dpu;
	memset(fixture->source, 0x5a, sizeof(fixture->source));
	if (!r && fixture->downstream) {
		of_match *match = NULL;
		const driver *driver = driver_find_by_compatible("qcom,smmu_sde_unsec",
							 sizeof("qcom,smmu_sde_unsec") - 1, &match);

		if (!driver)
			return ENODEV;
		fixture->context_dev = device_create_by_driver(driver);
		if (!fixture->context_dev)
			return ENOMEM;
		fixture->context_dev->of = (of_node) {
			.fdt = &fixture->tree, .node = of_path_offset(fixture->tree, "/unsecure"),
			.match = match,
		};
		snprintf(fixture->context_dev->id, sizeof(fixture->context_dev->id),
			 "dpu-dma-context-%u", serial++);
		r = device_register(drv_system, fixture->context_dev);
		if (r)
			return r;
		fixture->context_registered = true;
		r = driver_call_probe(fixture->context_dev);
	}
	return r;
}

static int stage(struct dma_fixture *fixture)
{
	display_layer_view layer = {
		.info = { .height = 2, .stride = PAGE_SIZE }, .buffer = fixture->source,
	};

	return dpu_scanout_stage(&fixture->dpu.pipes[0], &layer);
}

static int command_buffer_test(struct dma_fixture *fixture, device *owner)
{
	qcom_dsi *command = &fixture->command;
	int r, cleanup;

	*command = (qcom_dsi) { .dev = &fixture->child, .dpu = &fixture->dpu };
	r = dsi_alloc_command_buffer(command);
	if (!check(!r && command->dma_dev == owner && command->tx_dma <= UINT32_MAX &&
		   dma_is_coherent_allocation(owner, command->tx_dma, DSI_TX_BUFFER_SIZE) &&
		   iommu_iova_to_phys_device(owner, command->tx_dma) != UINT64_MAX,
		   "DSI commands use the selected display domain instead of physical addresses"))
		r = EIO;
	cleanup = dsi_release_resources(command);
	check(!cleanup && !command->tx_buffer,
	      "retire DSI command storage through the same DMA owner");
	return cleanup ?: r;
}

static int context_owner_test(void)
{
	struct dma_fixture *f = zalloc(sizeof(*f));
	int r = EIO, cleanup;

	if (!f)
		return ENOMEM;
	f->next = fixtures;
	fixtures = f;
	f->downstream = true;
	if (!check(!fixture_start(f), "probe the actual downstream display context-bank driver"))
		goto out;
	if (!check(!dpu_configure_dma(&f->dpu, &f->parent) &&
		   f->dpu.dma_dev == f->context_dev && !stage(f) &&
		   f->domains[2].maps && !f->domains[0].maps && !f->domains[1].maps,
		   "downstream scanout uses the unsecure context rather than the MDSS wrapper"))
		goto out;
	if (command_buffer_test(f, f->context_dev))
		goto out;
	if (!check(dpu_unconfigure_dma(&f->dpu) == EBUSY &&
		   !dpu_scanout_release(&f->dpu.pipes[0]) &&
		   driver_call_remove(f->context_dev) == EBUSY,
		   "the DMA owner remains leased until every frame and the DPU release it"))
		goto out;
	if (!check(!dpu_unconfigure_dma(&f->dpu), "release the downstream context lease"))
		goto out;
	r = 0;
out:
	cleanup = dpu_scanout_release(&f->dpu.pipes[0]);
	if (!cleanup)
		cleanup = dpu_unconfigure_dma(&f->dpu);
	if (!cleanup && f->context_registered)
		cleanup = device_unregister(f->context_dev);
	if (!cleanup && f->provider_registered)
		cleanup = device_unregister(f->provider_dev);
	return cleanup ?: r;
}

static int qcom_dpu_dma_selftest(void)
{
	struct dma_fixture *fixture = zalloc(sizeof(*fixture));
	qcom_dpu_pipe *pipe;
	struct qcom_dpu_buffer *slot;
	void *saved;
	dma_addr_t dma;
	unsigned int maps;
	int r = EIO, cleanup;

#define require(condition, message) do { \
	if (!check(condition, message)) \
		goto out; \
} while (0)
	if (!fixture)
		return ENOMEM;
	fixture->next = fixtures;
	fixtures = fixture;
	passed = failed = 0;
	pipe = &fixture->dpu.pipes[0];
	pipe->dpu = &fixture->dpu;
	slot = &pipe->scanout[0].buffers[0];
	require(!fixture_start(fixture), "start a real registered RAM IOMMU provider");
	require(!dpu_configure_dma(&fixture->dpu, &fixture->parent) &&
		fixture->dpu.dma_dev == &fixture->child && !stage(fixture) &&
		dma_is_coherent_allocation(&fixture->child, slot->dma, slot->size) &&
		!fixture->domains[0].maps && !fixture->domains[1].maps,
		"legacy unattached scanout keeps its own direct DMA ownership");
	require(!dpu_scanout_release(pipe), "release the legacy direct allocation");
	require(!iommu_attach_device(&fixture->parent) &&
		!iommu_device_is_attached(&fixture->child) &&
		!dpu_configure_dma(&fixture->dpu, &fixture->parent) &&
		fixture->dpu.dma_dev == &fixture->parent && fixture->dpu.dev == &fixture->child &&
		fixture->parent.dma_mask == UINT32_MAX &&
		fixture->parent.coherent_dma_mask == UINT32_MAX,
		"select the attached parent while preserving the DPU resource device");
	require(!stage(fixture) && fixture->domains[0].maps && !fixture->domains[1].maps &&
		iommu_iova_to_phys_device(&fixture->parent, slot->dma) != UINT64_MAX &&
		iommu_iova_to_phys_device(&fixture->child, slot->dma) == UINT64_MAX &&
		dma_is_coherent_allocation(&fixture->parent, slot->dma, slot->size) &&
		!dma_device_has_mappings(&fixture->child),
		"install the real scanout translation in the parent domain only");
	require(!command_buffer_test(fixture, &fixture->parent),
		"DSI commands preserve the attached parent domain");
	saved = slot->cpu;
	dma = slot->dma;
	fixture->domains[0].deny_unmap = true;
	require(dpu_scanout_release(pipe) == EIO && slot->cpu == saved && slot->dma == dma &&
		slot->retiring && fixture->dpu.dma_dev == &fixture->parent &&
		dma_is_coherent_allocation(&fixture->parent, dma, slot->size) &&
		iommu_detach_device(&fixture->parent) == EBUSY,
		"failed checked retirement retains the allocation and its parent attachment");
	maps = fixture->domains[0].maps;
	require(stage(fixture) == EIO && slot->cpu == saved && fixture->domains[0].maps == maps,
		"a retained slot cannot be replaced while its unmap still fails");
	fixture->domains[0].deny_unmap = false;
	require(!dpu_scanout_release(pipe) && !slot->cpu &&
		!dma_device_has_mappings(&fixture->parent) &&
		iommu_iova_to_phys_device(&fixture->parent, dma) == UINT64_MAX,
		"retry retires the same parent translation before releasing storage");
	fixture->domains[0].fail_map = true;
	require(stage(fixture) && !slot->cpu && !pipe->scanout_cleanup_pending &&
		!dma_device_has_mappings(&fixture->parent),
		"failed allocation cleanup uses the selected parent DMA owner");
	fixture->domains[0].fail_map = false;
	fixture->dpu.dev = &fixture->parent;
	require(!dpu_configure_dma(&fixture->dpu, &fixture->parent) &&
		fixture->dpu.dma_dev == &fixture->parent && !stage(fixture) &&
		!dpu_scanout_release(pipe), "embedded DPU uses the same MDSS DMA device");
	fixture->dpu.dev = &fixture->child;
	fixture->child.of.node = of_path_offset(fixture->tree, "/own-dpu");
	maps = fixture->domains[0].maps;
	require(!iommu_attach_device(&fixture->child) &&
		!dpu_configure_dma(&fixture->dpu, &fixture->parent) &&
		fixture->dpu.dma_dev == &fixture->child && !stage(fixture) &&
		fixture->child.dma_mask == UINT32_MAX &&
		fixture->child.coherent_dma_mask == UINT32_MAX &&
		fixture->domains[1].maps && fixture->domains[0].maps == maps &&
		iommu_iova_to_phys_device(&fixture->child, slot->dma) != UINT64_MAX &&
		iommu_iova_to_phys_device(&fixture->parent, slot->dma) == UINT64_MAX,
		"an attached downstream DPU takes precedence over an attached MDSS parent");
	require(!command_buffer_test(fixture, &fixture->child),
		"DSI commands preserve their own attached domain");
	require(!dpu_scanout_release(pipe) && !dma_device_has_mappings(&fixture->child),
		"retire downstream allocations through the same child owner");
	r = 0;
out:
	fixture->domains[0].deny_unmap = false;
	fixture->domains[0].fail_map = false;
	cleanup = dpu_scanout_release(pipe);
	if (!cleanup)
		cleanup = iommu_detach_device(&fixture->child);
	if (!cleanup)
		cleanup = iommu_detach_device(&fixture->parent);
	if (!cleanup && fixture->provider_registered)
		cleanup = device_unregister(fixture->provider_dev);
	check(!cleanup, "retire the actual domains and registered provider without DMA leaks");
	if (!cleanup && !r && !failed)
		r = context_owner_test();
	log_info("DPU DMA owner self test done: %u passed, %u failed", passed, failed);
	return cleanup ?: r ?: (failed ? EIO : 0);
#undef require
}

REGISTER_DRIVER_SELFTEST(qcom_dpu_dma, "qcom-dpu-dma", "DPU attached DMA owner and retention",
			 qcom_dpu_dma_selftest, SELFTEST_DEFAULT);
