// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "pci-iommu-test"
#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <libfdt.h>
#include <kernel/core/of.h>
#include <kernel/core/driver.h>
#include <kernel/core/log.h>
#include <kernel/mm/memory.h>
#include <kernel/soc/dma.h>
#include <kernel/soc/iommu.h>
#include <kernel/pci/pci.h>
#include <kernel/tests/selftest.h>
#include "../../drivers/pci/pci-internal.h"
#include "pci-iommu-inputs.h"

#define PCI_IOMMU_VENDOR 0xfffeU
#define PCI_IOMMU_DEVICE 0x7402U
#define PCI_IOMMU_MAPS 16U

struct pci_iommu_test;
struct pci_iommu_map {
	uint64_t iova, phys;
	size_t size;
	unsigned int prot;
};

struct pci_iommu_domain {
	iommu_domain domain;
	struct pci_iommu_test *test;
	device *consumer;
	struct pci_iommu_map maps[PCI_IOMMU_MAPS];
	bool attached;
};

struct pci_iommu_host {
	struct pci_iommu_test *test;
	pci_host_bridge host;
	device *dev, *dma;
	pci_dev *endpoint;
	uint8_t config[PCI_CFG_SPACE_SIZE];
	unsigned int bus, writes;
	int node;
	bool registered;
};

struct pci_iommu_test {
	struct pci_iommu_test *next;
	const struct pci_iommu_input *input;
	uint64_t storage[1024];
	fdt tree;
	struct pci_iommu_host hosts[2];
	device *provider_dev;
	iommu_provider provider;
	device *last_consumer;
	unsigned int serial, checks, failed;
	unsigned int allocs, frees, attaches, detaches, maps, unmaps, flushes;
	unsigned int pci_probes, pci_removes;
	unsigned int msi_frees;
	uint32_t sid;
	int provider_node, function_node;
	int attach_error, detach_error, map_error;
	bool provider_probing, late_deferred, geometry;
	void *coherent, *stream;
	dma_addr_t coherent_dma, stream_dma;
	bool stream_mapped;
};

struct pci_iommu_private {
	struct pci_iommu_test *test;
};

struct pci_iommu_host_private {
	struct pci_iommu_host *host;
};

/* Generic lookups and PCI tombstones retain these backing allocations. */
static struct pci_iommu_test *pci_iommu_tests;
static unsigned int pci_iommu_serial;
static bool pci_iommu_running;

static bool pci_iommu_check(struct pci_iommu_test *test, bool passed,
			    const char *message)
{
	test->checks++;
	if (!passed) {
		test->failed++;
		log_error("PCI IOMMU %s: %s", test->input->name, message);
	}
	return passed;
}

#define require(test, condition, message) do { \
	if (!pci_iommu_check(test, condition, message)) { \
		r = EIO; \
		goto out; \
	} \
} while (0)

static iommu_domain *pci_iommu_domain_alloc(iommu_provider *provider, device *consumer,
					 const iommu_fwspec *specs,
					 unsigned int count)
{
	struct pci_iommu_test *test = provider->private;
	struct pci_iommu_domain *ram;

	(void)specs;
	(void)count;
	if (!pci_iommu_check(test, provider->dev == test->provider_dev &&
			    provider->dev->status == DEVICE_STARTED,
			    "domain allocation needs a started provider"))
		return NULL;
	ram = zalloc(sizeof(*ram));
	if (!ram)
		return NULL;
	ram->test = test;
	ram->consumer = consumer;
	ram->domain.private = ram;
	ram->domain.aperture_end = UINT64_MAX;
	test->allocs++;
	return &ram->domain;
}

static void pci_iommu_domain_free(iommu_domain *domain)
{
	struct pci_iommu_domain *ram = domain->private;

	pci_iommu_check(ram->test, !ram->attached, "free follows successful detach");
	for (unsigned int i = 0; i < PCI_IOMMU_MAPS; i++) {
		if (ram->maps[i].size && ram->maps[i].prot & IOMMU_MMIO)
			ram->test->msi_frees++;
		else
			pci_iommu_check(ram->test, !ram->maps[i].size, "free retains no RAM translation");
	}
	ram->test->frees++;
	free(ram);
}

static int pci_iommu_attach(iommu_domain *domain, device *consumer,
			    const iommu_fwspec *specs, unsigned int count)
{
	struct pci_iommu_domain *ram = domain->private;
	struct pci_iommu_test *test = ram->test;
	unsigned int cells = test->input->legacy ? 1U : test->input->cells;

	test->attaches++;
	if (!pci_iommu_check(test, count == 1 && specs[0].args_count == cells &&
			    consumer == ram->consumer &&
			    test->provider.iommu_cells == test->input->cells &&
			    specs[0].args[0] == test->input->sid &&
			    (test->input->cells < 2 ||
			     specs[0].args[1] == test->input->output_mask),
			    "PCI map preserves the provider's complete specifier"))
		return EINVAL;
	test->sid = specs[0].args[0];
	test->last_consumer = consumer;
	ram->attached = true;
	return test->attach_error;
}

static int pci_iommu_detach(iommu_domain *domain, device *consumer)
{
	struct pci_iommu_domain *ram = domain->private;
	struct pci_iommu_test *test = ram->test;

	test->detaches++;
	if (consumer != ram->consumer)
		return EINVAL;
	if (test->detach_error)
		return test->detach_error;
	for (unsigned int i = 0; i < PCI_IOMMU_MAPS; i++)
		if (ram->maps[i].size && !(ram->maps[i].prot & IOMMU_MMIO))
			return EBUSY;
	ram->attached = false;
	return 0;
}

static int pci_iommu_map(iommu_domain *domain, uint64_t iova, uint64_t phys,
			 size_t size, unsigned int prot)
{
	struct pci_iommu_domain *ram = domain->private;
	struct pci_iommu_test *test = ram->test;
	unsigned int free_slots = 0;
	size_t offset = 0;

	test->maps++;
	if (!ram->attached || !size || (iova | phys | size) & (PAGE_SIZE - 1) ||
	    size - 1 > UINT64_MAX - iova || size - 1 > UINT64_MAX - phys)
		return EINVAL;
	if (test->map_error)
		return test->map_error;
	if (prot & IOMMU_MMIO &&
	    !pci_iommu_check(test, prot == (IOMMU_WRITE | IOMMU_NOEXEC | IOMMU_MMIO),
			     "MSI translation is write-only uncached MMIO"))
		return EINVAL;
	for (unsigned int i = 0; i < PCI_IOMMU_MAPS; i++) {
		struct pci_iommu_map *map = &ram->maps[i];

		if (!map->size) {
			free_slots++;
			continue;
		}
		if (iova <= map->iova + map->size - 1 && map->iova <= iova + size - 1)
			return EBUSY;
	}
	if (free_slots < size / PAGE_SIZE)
		return ENOSPC;
	for (unsigned int i = 0; i < PCI_IOMMU_MAPS && offset < size; i++) {
		if (ram->maps[i].size)
			continue;
		ram->maps[i] = (struct pci_iommu_map) {
			iova + offset, phys + offset, PAGE_SIZE, prot,
		};
		offset += PAGE_SIZE;
	}
	return 0;
}

static size_t pci_iommu_unmap(iommu_domain *domain, uint64_t iova, size_t size)
{
	struct pci_iommu_domain *ram = domain->private;
	size_t done = 0;

	ram->test->unmaps++;
	if (!size || (iova | size) & (PAGE_SIZE - 1) || size - 1 > UINT64_MAX - iova)
		return 0;
	for (unsigned int i = 0; i < PCI_IOMMU_MAPS; i++) {
		struct pci_iommu_map *map = &ram->maps[i];

		if (map->size && map->iova >= iova && map->iova - iova < size) {
			done += map->size;
			memzero(map, sizeof(*map));
		}
	}
	return done;
}

static uint64_t pci_iommu_translate(iommu_domain *domain, uint64_t iova)
{
	struct pci_iommu_domain *ram = domain->private;

	for (unsigned int i = 0; i < PCI_IOMMU_MAPS; i++) {
		struct pci_iommu_map *map = &ram->maps[i];

		if (map->size && iova >= map->iova && iova - map->iova < map->size)
			return map->phys + iova - map->iova;
	}
	return UINT64_MAX;
}

static void pci_iommu_flush(iommu_domain *domain)
{
	struct pci_iommu_domain *ram = domain->private;

	ram->test->flushes++;
}

static const iommu_ops pci_iommu_ops = {
	.domain_alloc = pci_iommu_domain_alloc, .domain_free = pci_iommu_domain_free,
	.attach_dev = pci_iommu_attach, .detach_dev = pci_iommu_detach,
	.map = pci_iommu_map, .unmap = pci_iommu_unmap,
	.iova_to_phys = pci_iommu_translate, .flush_all = pci_iommu_flush,
};

static int pci_iommu_provider_probe(device *dev)
{
	struct pci_iommu_private *private = dev->data;
	struct pci_iommu_test *test = private->test;
	int r;

	test->provider = (iommu_provider) {
		.dev = dev, .ops = &pci_iommu_ops, .private = test,
		.iommu_cells = test->input->cells,
	};
	test->provider_probing = dev->status == DEVICE_PROBING;
	r = iommu_provider_register(&test->provider);
	test->late_deferred = !r && !test->hosts[0].endpoint->driver && !test->allocs;
	return r;
}

static int pci_iommu_provider_remove(device *dev)
{
	struct pci_iommu_private *private = dev->data;

	return iommu_provider_unregister(&private->test->provider);
}

static const driver pci_iommu_provider_driver = {
	.id = "pci-iommu-ram-provider", .name = "PCI IOMMU RAM provider",
	.type = DRIVER_GENERIC, .data_size = sizeof(struct pci_iommu_private),
	.probe = pci_iommu_provider_probe, .remove = pci_iommu_provider_remove,
};

static int pci_iommu_read(pci_host_bridge *host, uint8_t bus, uint8_t devfn,
			  unsigned int where, unsigned int size, uint32_t *value)
{
	struct pci_iommu_host *ram = host->sysdata;

	if (where + size > sizeof(ram->config))
		return EINVAL;
	*value = UINT32_MAX;
	if (bus != ram->bus || devfn)
		return 0;
	*value = 0;
	memcpy(value, ram->config + where, size);
	return 0;
}

static int pci_iommu_write(pci_host_bridge *host, uint8_t bus, uint8_t devfn,
			   unsigned int where, unsigned int size, uint32_t value)
{
	struct pci_iommu_host *ram = host->sysdata;

	if (where + size > sizeof(ram->config))
		return EINVAL;
	if (bus != ram->bus || devfn)
		return 0;
	ram->writes++;
	if ((where >= 0x10 && where < 0x28) || where == 0x30)
		return 0;
	memcpy(ram->config + where, &value, size);
	return 0;
}

static int pci_iommu_host_probe(device *dev)
{
	struct pci_iommu_host_private *private = dev->data;
	struct pci_iommu_host *ram = private->host;
	int r = EEXIST;

	ram->host.dev = dev;
	for (unsigned int domain = 0xff80; domain <= 0xff9f && r == EEXIST; domain++) {
		ram->host.domain.number = domain;
		r = pci_register_host_bridge(&ram->host);
	}
	ram->registered = !r || pci_host_registration_pending(&ram->host);
	if (r) {
		if (ram->registered)
			dev->remove_pending = true;
		return r;
	}
	ram->endpoint = ram->host.root_bus->devices;
	if (!ram->endpoint || ram->endpoint->next)
		return EINVAL;
	ram->dma = pci_dma_device(ram->endpoint);
	return 0;
}

static int pci_iommu_host_remove(device *dev)
{
	struct pci_iommu_host_private *private = dev->data;
	struct pci_iommu_host *ram = private->host;
	int r = ram->registered ? pci_unregister_host_bridge(&ram->host) : 0;

	if (!r)
		ram->registered = false;
	return r;
}

static const driver pci_iommu_host_driver = {
	.id = "pci-iommu-ram-host", .name = "PCI IOMMU RAM host",
	.type = DRIVER_BUS, .data_size = sizeof(struct pci_iommu_host_private),
	.probe = pci_iommu_host_probe, .remove = pci_iommu_host_remove,
};

static struct pci_iommu_host *pci_iommu_endpoint_host(pci_dev *pci)
{
	pci_host_bridge *host;
	struct pci_iommu_host *ram;

	if (!pci || !pci->bus || !pci->bus->domain)
		return NULL;
	host = pci->bus->domain->host;
	if (!host || host->ops.read != pci_iommu_read ||
	    host->ops.write != pci_iommu_write || !host->sysdata)
		return NULL;
	ram = host->sysdata;
	return &ram->host == host && ram->test ? ram : NULL;
}

static int pci_iommu_endpoint_probe(pci_dev *pci, const struct pci_device_id *id)
{
	struct pci_iommu_host *ram = pci_iommu_endpoint_host(pci);
	struct pci_iommu_test *test;
	device *dma;

	if (!ram)
		return ENODEV;
	test = ram->test;
	dma = pci_dma_device(pci);
	test->pci_probes++;
	if (!pci_iommu_check(test, ram->bus == 5 && iommu_device_is_attached(dma) &&
			    !iommu_device_dma_direct(dma) && test->last_consumer == dma &&
			    test->sid == test->input->sid,
			    "PCI bind owns a real translated endpoint domain"))
		return EINVAL;
	(void)id;
	return 0;
}

static void pci_iommu_endpoint_remove(pci_dev *pci)
{
	struct pci_iommu_host *ram = pci_iommu_endpoint_host(pci);

	if (ram)
		ram->test->pci_removes++;
}

static const struct pci_device_id pci_iommu_ids[] = {
	{.vendor = PCI_IOMMU_VENDOR, .device = PCI_IOMMU_DEVICE,
	 .subvendor = PCI_ANY_ID, .subdevice = PCI_ANY_ID},
	{0},
};

static pci_driver pci_iommu_driver = {
	.name = "pci-iommu-ram-endpoint", .id_table = pci_iommu_ids,
	.probe = pci_iommu_endpoint_probe, .remove = pci_iommu_endpoint_remove,
};

static int pci_iommu_tree(struct pci_iommu_test *test)
{
	fdt32_t map[OF_MAX_PHANDLE_ARGS + 3] = {0};
	unsigned map_cells;
	unsigned cells = test->input->legacy ? 1U : test->input->cells;
	int node;
	if(!test->input->cells||test->input->cells>OF_MAX_PHANDLE_ARGS)return EINVAL;
	map[0]=cpu_to_fdt32(test->input->rid);
	map[1]=cpu_to_fdt32(0x7f000010);
	map[2]=cpu_to_fdt32(test->input->sid);
	if(cells>1U)map[3]=cpu_to_fdt32(test->input->output_mask);
	map_cells=3U+cells;
	map[2+cells]=cpu_to_fdt32(test->input->count);

	test->tree = test->storage;
	if (fdt_create_empty_tree(test->tree, sizeof(test->storage)))
		return EIO;
	node = fdt_add_subnode(test->tree, 0, "iommu");
	if (node < 0 || fdt_setprop_u32(test->tree, node, "phandle", 0x7f000010) ||
	    fdt_setprop_u32(test->tree, node, "#iommu-cells", test->input->cells))
		return EIO;
	if (test->geometry) {
		fdt32_t range[] = {cpu_to_fdt32(0x18000000), cpu_to_fdt32(0x100000)};

		node = fdt_add_subnode(test->tree, 0, "dma-group");
		if (node < 0 || fdt_setprop_u32(test->tree, node, "phandle", 0x7f000011) ||
		    fdt_setprop(test->tree, node, "qcom,iommu-geometry", range, sizeof(range)))
			return EIO;
	}
	for (unsigned int i = 0; i < 2; i++) {
		const char *name = i ? "host-negative" : "host";
		fdt32_t reg[5] = {cpu_to_fdt32((5U + i) << 16)};

		node = fdt_add_subnode(test->tree, 0, name);
		if (node < 0 || fdt_setprop_u32(test->tree, node, "#address-cells", 3) ||
		    fdt_setprop_u32(test->tree, node, "#size-cells", 2) ||
		    fdt_setprop(test->tree, node, "iommu-map", map,
				(int)(map_cells*sizeof(*map))))
			return EIO;
		if (test->input->has_mask &&
		    fdt_setprop_u32(test->tree, node, "iommu-map-mask", test->input->mask))
			return EIO;
		if (test->input->coherent && fdt_setprop(test->tree, node, "dma-coherent", NULL, 0))
			return EIO;
		node = fdt_add_subnode(test->tree, node, "function@0");
		if (node < 0 || fdt_setprop(test->tree, node, "reg", reg, sizeof(reg)))
			return EIO;
		if (test->geometry &&
		    fdt_setprop_u32(test->tree, node, "qcom,iommu-group", 0x7f000011))
			return EIO;
	}
	test->provider_node = of_path_offset(test->tree, "/iommu");
	test->hosts[0].node = of_path_offset(test->tree, "/host");
	test->hosts[1].node = of_path_offset(test->tree, "/host-negative");
	test->function_node = of_path_offset(test->tree, "/host/function@0");
	return test->provider_node < 0 || test->function_node < 0 ? EIO : 0;
}

static int pci_iommu_start_host(struct pci_iommu_test *test, unsigned int index)
{
	struct pci_iommu_host *ram = &test->hosts[index];
	uint32_t identity = (PCI_IOMMU_DEVICE << 16) | PCI_IOMMU_VENDOR;
	uint32_t class = 0xff000001;
	struct pci_iommu_host_private *private;
	int r;

	ram->test = test;
	ram->bus = 5 + index;
	ram->host.ops = (struct pci_ops) {.read = pci_iommu_read, .write = pci_iommu_write};
	ram->host.sysdata = ram;
	ram->host.of_fdt = test->tree;
	ram->host.of_node = ram->node;
	ram->host.bus_start = ram->bus;
	ram->host.bus_end = ram->bus;
	memcpy(ram->config, &identity, sizeof(identity));
	memcpy(ram->config + 8, &class, sizeof(class));
	ram->dev = device_create_by_driver(&pci_iommu_host_driver);
	if (!ram->dev)
		return ENOMEM;
	private = ram->dev->data;
	private->host = ram;
	snprintf(ram->dev->id, sizeof(ram->dev->id), "pci-iommu-host-%u-%u", test->serial, index);
	ram->dev->of = (of_node) {.fdt = &test->tree, .node = ram->node};
	r = device_register(drv_system, ram->dev);
	return r ? r : driver_call_probe(ram->dev);
}

static const driver pci_iommu_count_zero_driver = {
	.id = "pci-iommu-count-zero", .name = "PCI IOMMU count-zero negative",
	.type = DRIVER_GENERIC,
};

static int pci_iommu_count_zero(struct pci_iommu_test *test)
{
	device *owner = device_create_by_driver(&pci_iommu_count_zero_driver);
	int r;

	if (!owner)
		return ENOMEM;
	snprintf(owner->id, sizeof(owner->id), "pci-iommu-count-zero-%u", test->serial);
	owner->of = (of_node) {.fdt = &test->tree, .node = test->function_node};
	r = device_register(test->hosts[0].dev, owner);
	if (!r)
		r = driver_call_probe(owner);
	if (!r && !pci_iommu_check(test, owner->status == DEVICE_STARTED &&
				 iommu_attach_device(owner) == 0 &&
				 !iommu_device_is_attached(owner) &&
				 iommu_device_is_attached(test->hosts[0].dma),
				 "count-zero generic success does not replace the endpoint attachment"))
		r = EIO;
	if (owner->parent || owner->unregistering) {
		int cleanup = device_unregister(owner);

		if (cleanup)
			r = cleanup;
	}
	return r;
}

static int pci_iommu_cleanup(struct pci_iommu_test *test)
{
	int r;

	test->attach_error = 0;
	test->detach_error = 0;
	test->map_error = 0;
	if (test->coherent) {
		dma_free_coherent(test->hosts[0].dma, PAGE_SIZE + 37,
				  test->coherent, test->coherent_dma);
		test->coherent = NULL;
	}
	if (test->stream_mapped) {
		dma_unmap_single(test->hosts[0].dma, test->stream_dma, PAGE_SIZE,
				 DMA_BIDIRECTIONAL);
		test->stream_mapped = false;
	}
	if (test->stream) {
		mm_mem_free(test->stream);
		test->stream = NULL;
	}
	for (unsigned int i = 0; i < 2; i++) {
		struct pci_iommu_host *ram = &test->hosts[i];

		if (ram->registered) {
			r = pci_unregister_host_bridge(&ram->host);
			if (r)
				return r;
			ram->registered = false;
		}
		if (ram->dev && (ram->dev->parent || ram->dev->unregistering)) {
			r = device_unregister(ram->dev);
			if (r)
				return r;
		}
	}
	if (test->provider_dev && (test->provider_dev->parent || test->provider_dev->unregistering))
		return device_unregister(test->provider_dev);
	return 0;
}

static int pci_iommu_run(const struct pci_iommu_input *input, bool retain_attach,
			 bool geometry)
{
	struct pci_iommu_test *test = zalloc(sizeof(*test));
	struct pci_iommu_private *private;
	struct pci_iommu_host *host;
	device *dma;
	unsigned int writes, allocs, frees;
	uint64_t iova = geometry ? 0x18000000 : 0x200000;
	uint64_t msi, reused, physical = (1ULL << 36) | 0x40;
	int r = 0, cleanup;

	if (!test)
		return ENOMEM;
	test->input = input;
	test->geometry = geometry;
	test->serial = ++pci_iommu_serial;
	test->next = pci_iommu_tests;
	pci_iommu_tests = test;
	host = &test->hosts[0];
	require(test, !pci_iommu_tree(test), "build the captured-map private FDT");
	test->provider_dev = device_create_by_driver(&pci_iommu_provider_driver);
	require(test, test->provider_dev, "allocate a real generic RAM provider");
	private = test->provider_dev->data;
	private->test = test;
	snprintf(test->provider_dev->id, sizeof(test->provider_dev->id),
		 "pci-iommu-provider-%u", test->serial);
	test->provider_dev->of = (of_node) {.fdt = &test->tree, .node = test->provider_node};
	require(test, !device_register(drv_system, test->provider_dev),
		"register the stopped provider");
	require(test, !pci_iommu_start_host(test, 0), "enumerate a private bus-five endpoint");
	dma = host->dma;
	require(test, host->endpoint->bus->number == 5 && dma && !host->endpoint->driver &&
		dma->dma_requester_valid && dma->dma_requester_id == 0x500 &&
		!iommu_device_is_attached(dma) && !test->allocs,
		"missing provider keeps natural RID500 unbound without a domain");
	require(test, !driver_call_probe(test->provider_dev) && test->provider_probing &&
		test->late_deferred && test->provider_dev->status == DEVICE_STARTED,
		"register during PROBING defers until actual provider success");
	test->attach_error = EIO;
	test->detach_error = retain_attach ? EIO : 0;
	pci_retry_deferred_devices();
	require(test, !host->endpoint->driver && test->allocs == 1 && test->attaches == 1,
		"real native attach executes the failing RAM hardware operation");
	if (retain_attach) {
		writes = host->writes;
		require(test, iommu_device_is_attached(dma) && test->frees == 0 &&
			iommu_attach_device(dma) == EBUSY &&
			pci_unregister_host_bridge(&host->host) == EIO && host->registered &&
			!host->endpoint->removed && host->writes == writes,
			"rollback detach refusal publishes retained ownership and blocks cleanup");
	} else {
		require(test, !iommu_device_is_attached(dma) && test->frees == 1,
			"successful rollback frees the unsuccessful domain");
	}
	test->attach_error = 0;
	test->detach_error = 0;
	require(test, !iommu_detach_device(dma), "drain any retained rollback attachment");
	pci_retry_deferred_devices();
	require(test, host->endpoint->driver == &pci_iommu_driver && test->pci_probes == 1 &&
		iommu_device_is_attached(dma) && !iommu_device_dma_direct(dma) &&
		test->last_consumer == dma && test->sid == input->sid,
		"ready native provider attaches the original endpoint with captured SID");
	require(test, dma == pci_dma_device(host->endpoint) && dma != test->provider_dev &&
		dma->of.fdt == host->dev->of.fdt && dma->of.node == host->node &&
		dma->dma_requester_id == 0x500, "host OF and requester ID stay unchanged");
	if (geometry) {
		const iommu_domain *domain = iommu_device_domain(dma);

		require(test, domain && domain->aperture_start == 0x18000000 &&
			domain->aperture_end == 0x180fffff,
			"function group constrains the endpoint IOVA aperture");
	}
	require(test, !pci_iommu_count_zero(test), "separate generic count-zero negative");
	require(test, !pci_iommu_start_host(test, 1) &&
		test->hosts[1].dma->dma_requester_id == 0x600 &&
		!test->hosts[1].endpoint->driver && !iommu_device_is_attached(test->hosts[1].dma) &&
		iommu_attach_device(test->hosts[1].dma) == ENODEV && test->pci_probes == 1,
		"natural RID600 has no map entry or fabricated alias");
	require(test, !iommu_map_device(dma, iova, 0x300000, PAGE_SIZE,
				      IOMMU_READ | IOMMU_WRITE) &&
		iommu_iova_to_phys_device(dma, iova + 53) == 0x300035 &&
		iommu_unmap_device(dma, iova, PAGE_SIZE) == PAGE_SIZE &&
		iommu_iova_to_phys_device(dma, iova + 53) == UINT64_MAX,
		"native map translate and full unmap use the RAM domain");
	require(test, !dma_set_mask_and_coherent(dma, UINT64_MAX), "set real endpoint DMA masks");
	test->map_error = EIO;
	require(test, iommu_map_msi(dma, physical, UINT32_MAX, &msi) == EIO &&
		msi == UINT64_MAX, "failed MSI map publishes no IOVA");
	test->coherent = dma_alloc_coherent(dma, PAGE_SIZE, &test->coherent_dma);
	require(test, !test->coherent && test->coherent_dma == UINT64_MAX &&
		!dma_device_has_mappings(dma),
		"failed native DMA map leaves no tracked allocation");
	test->map_error = 0;
	require(test, iommu_map_msi(dma, physical, PAGE_SIZE - 1, &msi) == ENOSPC &&
		msi == UINT64_MAX, "MSI cannot exceed the message address mask");
	require(test, !iommu_map_msi(dma, physical, UINT32_MAX, &msi) &&
		msi <= UINT32_MAX && (msi & (PAGE_SIZE - 1)) == 0x40 &&
		iommu_iova_to_phys_device(dma, msi) == physical,
		"MSI maps a high physical doorbell into the endpoint aperture");
	writes = test->maps;
	require(test, !iommu_map_msi(dma, physical + 0x20, UINT32_MAX, &reused) &&
		reused == msi + 0x20 && test->maps == writes,
		"MSI messages on the same page reuse their translation");
	test->coherent = dma_alloc_coherent(dma, PAGE_SIZE + 37, &test->coherent_dma);
	require(test, test->coherent && !(test->coherent_dma & (2U * PAGE_SIZE - 1)),
		"coherent DMA addresses preserve allocation-order alignment");
	require(test, test->coherent && dma_device_has_mappings(dma) &&
		dma_is_coherent_allocation(dma, test->coherent_dma, PAGE_SIZE + 37) &&
		iommu_iova_to_phys_device(dma, test->coherent_dma + 53) ==
			mm_virt_to_phys((uintn_t)test->coherent + 53),
		"coherent allocation creates native DMA ownership and real translations");
	memset(test->coherent, 0xa5, PAGE_SIZE + 37);
	require(test, ((uint8_t *)test->coherent)[PAGE_SIZE + 36] == 0xa5 &&
		(geometry ? test->coherent_dma >= 0x18000000 &&
			    test->coherent_dma + PAGE_SIZE + 36 <= 0x180fffff &&
			    mm_virt_to_phys((uintn_t)test->coherent) != test->coherent_dma :
			    mm_virt_to_phys((uintn_t)test->coherent) == test->coherent_dma),
		"coherent bytes and translated physical address agree");
	writes = host->writes;
	require(test, iommu_detach_device(dma) == EBUSY &&
		iommu_provider_unregister(&test->provider) == EBUSY &&
		pci_unregister_host_bridge(&host->host) == EBUSY && host->writes == writes &&
		host->endpoint->driver == &pci_iommu_driver && !test->pci_removes,
		"live coherent DMA blocks detach and checked PCI cleanup before writes");
	dma_free_coherent(dma, PAGE_SIZE + 37, test->coherent, test->coherent_dma);
	require(test, !dma_device_has_mappings(dma) &&
		!dma_is_coherent_allocation(dma, test->coherent_dma, 1),
		"full coherent free removes actual mapping ownership");
	test->coherent = NULL;
	test->stream = mm_mem_alloc_align(PAGE_SIZE, PAGE_SIZE);
	require(test, test->stream, "allocate streaming backing pages");
	test->stream_dma = dma_map_single(dma, test->stream, PAGE_SIZE, DMA_BIDIRECTIONAL);
	test->stream_mapped = test->stream_dma != UINT64_MAX;
	if (geometry) {
		/* Like dma-iommu, a buffer outside the aperture gets an IOVA inside it. */
		require(test, test->stream_mapped && test->stream_dma >= 0x18000000 &&
			test->stream_dma + PAGE_SIZE - 1 <= 0x180fffff &&
			iommu_iova_to_phys_device(dma, test->stream_dma + 53) ==
				mm_virt_to_phys((uintn_t)test->stream + 53) &&
			dma_device_has_mappings(dma) && iommu_detach_device(dma) == EBUSY,
			"streaming maps outside the aperture remap inside it and pin DMA lifetime");
		dma_unmap_single(dma, test->stream_dma, PAGE_SIZE, DMA_BIDIRECTIONAL);
		test->stream_mapped = false;
		require(test, iommu_iova_to_phys_device(dma, test->stream_dma + 53) == UINT64_MAX,
			"unmapping releases the remapped IOVA");
	} else {
		require(test, test->stream_mapped && dma_device_has_mappings(dma) &&
			iommu_detach_device(dma) == EBUSY, "streaming maps also pin native DMA lifetime");
		dma_unmap_single(dma, test->stream_dma, PAGE_SIZE, DMA_BIDIRECTIONAL);
	}
	test->stream_mapped = false;
	mm_mem_free(test->stream);
	test->stream = NULL;
	require(test, !dma_device_has_mappings(dma),
		"full streaming unmap releases its registry entry");
	require(test, device_unregister(test->provider_dev) == EBUSY &&
		test->provider.registered && test->provider_dev->unregistering &&
		device_find_by_id(test->provider_dev->id) != test->provider_dev,
		"generic provider unregister keeps an unpublished attached provider for retry");
	test->detach_error = EIO;
	writes = host->writes;
	allocs = test->allocs;
	frees = test->frees;
	require(test, pci_unregister_host_bridge(&host->host) == EIO &&
		iommu_device_is_attached(dma) && host->endpoint->driver == &pci_iommu_driver &&
		!host->endpoint->removed && host->writes == writes &&
		test->allocs == allocs && test->frees == frees,
		"native detach error republishes the domain and preserves PCI ownership");
	require(test, iommu_iova_to_phys_device(dma, msi) == physical && !test->msi_frees,
		"failed detach retains the MSI translation");
	test->detach_error = 0;
	require(test, !pci_unregister_host_bridge(&host->host),
		"checked detach retry completes host cleanup");
	host->registered = false;
	require(test, !iommu_device_is_attached(dma) && host->endpoint->removed &&
		!host->endpoint->driver && test->pci_removes == 1 && test->allocs == test->frees &&
		test->maps && test->unmaps && test->flushes && test->msi_frees == 1,
		"all real domains are detached and freed exactly after DMA retirement");
out:
	cleanup = pci_iommu_cleanup(test);
	if (!r)
		r = cleanup ? cleanup : test->failed ? EIO : 0;
	log_debug("PCI IOMMU %s geometry=%u: checks=%u failed=%u alloc/free=%u/%u attach/detach=%u/%u map/unmap=%u/%u result=%d",
		 input->name, geometry, test->checks, test->failed, test->allocs, test->frees,
		 test->attaches, test->detaches, test->maps, test->unmaps, r);
	return r;
}

int pci_iommu_selftest(void)
{
	bool expected = false;
	int r;

	if (!__atomic_compare_exchange_n(&pci_iommu_running, &expected, true, false,
					 __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
		return EBUSY;
	r = pci_register_driver(&pci_iommu_driver);
	if (r)
		goto out;
	for (unsigned int i = 0; i < ARRAY_SIZE(pci_iommu_inputs); i++) {
		r = pci_iommu_run(&pci_iommu_inputs[i], i != 0, false);
		if (r)
			break;
	}
	if (!r)
		r = pci_iommu_run(&pci_iommu_inputs[1], true, true);
	{
		int cleanup = pci_try_unregister_driver(&pci_iommu_driver);

		if (cleanup)
			r = cleanup;
	}
out:
	__atomic_store_n(&pci_iommu_running, false, __ATOMIC_RELEASE);
	return r;
}

REGISTER_DRIVER_SELFTEST(pci_iommu, "pci-iommu", "Native PCI IOMMU and DMA ownership",
			 pci_iommu_selftest, SELFTEST_DEFAULT);
