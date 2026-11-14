// SPDX-License-Identifier: LGPL-3.0-or-later
/* RAM hardware operations behind the real PCI, IRQ, IOMMU and DMA cores. */
#define TAG "tc956x-stack-ram"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <libfdt.h>
#include <kernel/core/of.h>
#include <kernel/mm/memory.h>
#include <kernel/mm/cache.h>
#include <kernel/mm/mmio.h>
#include "tc956x-stack-selftest.h"
#include "../../drivers/pci/pci-internal.h"

struct tc_stack_map {
	uint64_t iova, phys;
	size_t size;
	unsigned int prot;
};

struct tc_stack_domain {
	iommu_domain domain;
	struct tc_stack_test *test;
	device *consumer;
	struct tc_stack_map maps[TC_STACK_MAPS];
	int function;
	bool attached;
};

struct tc_stack_private {
	struct tc_stack_test *test;
};

static void *tc_stack_bar(struct tc_stack_test *test, unsigned int function,
			  unsigned int bar, uint32_t offset)
{
	uint8_t *base = test->bars[function][bar];
	size_t size = test->bar_size[function][bar];

	if (test->pci[function]) {
		struct pci_resource *resource = &test->pci[function]->resource[bar ? 4 : 0];

		base = resource->virt;
		size = resource->size;
	}
	if (!tc_stack_check(test, base && size >= 4 && offset <= size - 4,
			    "RAM register access uses the live PCI map after enumeration"))
		return NULL;
	return base + offset;
}

uint32_t tc_stack_read(struct tc_stack_test *test, unsigned int function,
		       unsigned int bar, uint32_t offset)
{
	void *address = tc_stack_bar(test, function, bar, offset);

	return address ? mmio_read32(address) : UINT32_MAX;
}

void tc_stack_write(struct tc_stack_test *test, unsigned int function,
		    unsigned int bar, uint32_t offset, uint32_t value)
{
	void *address = tc_stack_bar(test, function, bar, offset);

	if (address)
		mmio_write32(address, value);
}

static iommu_domain *tc_stack_domain_alloc(iommu_provider *provider, device *consumer,
					const iommu_fwspec *specs,
					unsigned int count)
{
	struct tc_stack_test *test = provider->private;
	struct tc_stack_domain *ram;

	(void)specs;
	(void)count;
	if (!tc_stack_check(test, provider->dev == test->provider_dev &&
			    provider->dev->status == DEVICE_STARTED,
			    "native domain allocation requires actual provider STARTED"))
		return NULL;
	ram = zalloc(sizeof(*ram));
	if (!ram)
		return NULL;
	ram->test = test;
	ram->consumer = consumer;
	ram->function = -1;
	ram->domain.private = ram;
	ram->domain.aperture_end = TC956X_DMA_MASK;
	test->allocs++;
	return &ram->domain;
}

static void tc_stack_domain_free(iommu_domain *domain)
{
	struct tc_stack_domain *ram = domain->private;

	tc_stack_check(ram->test, !ram->attached, "domain free follows checked detach");
	for (unsigned int i = 0; i < TC_STACK_MAPS; i++)
		tc_stack_check(ram->test, !ram->maps[i].size || ram->maps[i].prot & IOMMU_MMIO,
			       "domain free has no remaining RAM translations");
	ram->test->frees++;
	free(ram);
}

static int tc_stack_attach(iommu_domain *domain, device *consumer,
			   const iommu_fwspec *specs, unsigned int count)
{
	struct tc_stack_domain *ram = domain->private;
	struct tc_stack_test *test = ram->test;
	uint32_t rid = consumer->dma_requester_id;

	test->attaches++;
	if (!tc_stack_check(test, consumer == ram->consumer &&
			    consumer->dma_requester_valid && rid >= 0x500 && rid <= 0x501 &&
			    count == 1 && specs[0].args_count == 1 &&
			    specs[0].args[0] == 0x300 + rid - 0x500,
			    "real PCI requester maps to one distinct stream spec"))
		return EINVAL;
	ram->function = rid - 0x500;
	ram->attached = true;
	test->attached[ram->function]++;
	return test->attach_error;
}

static int tc_stack_detach(iommu_domain *domain, device *consumer)
{
	struct tc_stack_domain *ram = domain->private;
	struct tc_stack_test *test = ram->test;

	test->detaches++;
	if (consumer != ram->consumer)
		return EINVAL;
	if (test->detach_error)
		return test->detach_error;
	for (unsigned int i = 0; i < TC_STACK_MAPS; i++)
		if (ram->maps[i].size && !(ram->maps[i].prot & IOMMU_MMIO))
			return EBUSY;
	if (ram->attached) {
		test->attached[ram->function]--;
		ram->attached = false;
	}
	return 0;
}

static int tc_stack_map(iommu_domain *domain, uint64_t iova, uint64_t phys,
			size_t size, unsigned int prot)
{
	struct tc_stack_domain *ram = domain->private;
	unsigned int free_slots = 0;
	size_t offset = 0;

	ram->test->maps++;
	if (!ram->attached || !size || (iova | phys | size) & (PAGE_SIZE - 1) ||
	    size - 1 > UINT64_MAX - iova || size - 1 > UINT64_MAX - phys)
		return EINVAL;
	if (ram->test->map_error && !(prot & IOMMU_MMIO))
		return ram->test->map_error;
	for (unsigned int i = 0; i < TC_STACK_MAPS; i++) {
		struct tc_stack_map *map = &ram->maps[i];

		if (!map->size) {
			free_slots++;
			continue;
		}
		if (iova <= map->iova + map->size - 1 && map->iova <= iova + size - 1)
			return EBUSY;
	}
	if (free_slots < size / PAGE_SIZE)
		return ENOSPC;
	for (unsigned int i = 0; i < TC_STACK_MAPS && offset < size; i++) {
		if (ram->maps[i].size)
			continue;
		ram->maps[i] = (struct tc_stack_map) {
			iova + offset, phys + offset, PAGE_SIZE, prot,
		};
		offset += PAGE_SIZE;
	}
	return 0;
}

static size_t tc_stack_unmap(iommu_domain *domain, uint64_t iova, size_t size)
{
	struct tc_stack_domain *ram = domain->private;
	size_t done = 0;

	ram->test->unmaps++;
	if (!size || (iova | size) & (PAGE_SIZE - 1) || size - 1 > UINT64_MAX - iova)
		return 0;
	for (unsigned int i = 0; i < TC_STACK_MAPS; i++) {
		struct tc_stack_map *map = &ram->maps[i];

		if (map->size && map->iova >= iova && map->iova - iova < size) {
			done += map->size;
			memzero(map, sizeof(*map));
		}
	}
	return done;
}

static uint64_t tc_stack_translate(iommu_domain *domain, uint64_t iova)
{
	struct tc_stack_domain *ram = domain->private;

	for (unsigned int i = 0; i < TC_STACK_MAPS; i++) {
		struct tc_stack_map *map = &ram->maps[i];

		if (map->size && iova >= map->iova && iova - map->iova < map->size)
			return map->phys + iova - map->iova;
	}
	return UINT64_MAX;
}

static void tc_stack_flush(iommu_domain *domain)
{
	struct tc_stack_domain *ram = domain->private;

	ram->test->flushes++;
}

static const iommu_ops tc_stack_iommu_ops = {
	.domain_alloc = tc_stack_domain_alloc, .domain_free = tc_stack_domain_free,
	.attach_dev = tc_stack_attach, .detach_dev = tc_stack_detach,
	.map = tc_stack_map, .unmap = tc_stack_unmap,
	.iova_to_phys = tc_stack_translate, .flush_all = tc_stack_flush,
};

static int tc_stack_msi_alloc(void *context, uint32_t devid, unsigned int *irq,
			      uint64_t *address, uint32_t *message, bool *retained)
{
	struct tc_stack_test *test = context;
	unsigned int function;
	int r;

	*retained = false;
	if (!tc_stack_check(test, test->provider_dev->status == DEVICE_STARTED &&
			    (test->mode == TC_STACK_SHARED_DEVID ? devid == 0x1401 :
			     devid >= 0x500 && devid <= 0x501),
			    "MSI allocation uses the real requester and started provider"))
		return EINVAL;
	if (test->msi_alloc_error && !test->msi_retained_error)
		return test->msi_alloc_error;
	if (test->mode == TC_STACK_SHARED_DEVID)
		function = test->msi_irq[0] ? 1 : 0;
	else
		function = devid - 0x500;
	if (test->msi_irq[function])
		return EBUSY;
	r = irq_domain_create_mapping(test->msi_domain, function + 1,
				      IRQ_TYPE_EDGE_RISING, irq);
	if (r)
		return r;
	test->msi_irq[function] = *irq;
	test->msi_devid[function] = devid;
	test->msi_allocs++;
	*address = 0xfee00000;
	*message = 0x40 + function;
	*retained = true;
	return test->msi_alloc_error;
}

static int tc_stack_msi_alloc_aligned(void *context, uint32_t devid, unsigned int alignment,
									  unsigned int *irq, uint64_t *address,
									  uint32_t *message, bool *retained)
{
	int r;

	if (alignment != 32)
		return EINVAL;
	r = tc_stack_msi_alloc(context, devid, irq, address, message, retained);
	if (*retained)
		*message = 0x40 + (*message - 0x40) * 32;
	return r;
}

static int tc_stack_msi_quiesce(void *context)
{
	struct tc_stack_test *test = context;

	return test->msi_free_error;
}

static int tc_stack_msi_free(void *context, unsigned int irq)
{
	struct tc_stack_test *test = context;
	unsigned int function;
	int r;

	test->msi_free_attempts++;
	for (function = 0; function < 2; function++)
		if (test->msi_irq[function] == irq)
			break;
	if (function == 2)
		return EINVAL;
	r = irq_domain_dispose_mapping_checked(irq, tc_stack_msi_quiesce, test);
	if (r)
		return r;
	test->msi_irq[function] = 0;
	test->msi_frees++;
	return 0;
}

static int tc_stack_msi_legacy_alloc(void *context, uint32_t devid, unsigned int *irq,
				     uint64_t *address, uint32_t *message)
{
	bool retained;

	return tc_stack_msi_alloc(context, devid, irq, address, message, &retained);
}

static void tc_stack_msi_legacy_free(void *context, unsigned int irq)
{
	struct tc_stack_test *test = context;

	tc_stack_check(test, !tc_stack_msi_free(context, irq),
		       "legacy fixture free also performs checked IRQ disposal");
}

static const struct pci_msi_ops tc_stack_msi_ops = {
	.alloc = tc_stack_msi_legacy_alloc, .free = tc_stack_msi_legacy_free,
	.alloc_checked = tc_stack_msi_alloc, .free_checked = tc_stack_msi_free,
	.alloc_aligned_checked = tc_stack_msi_alloc_aligned,
};

static void tc_stack_msi_eoi(irq_data *data, uint64_t token)
{
	struct tc_stack_test *test = data->chip_data;

	(void)token;
	if (data->hwirq < ARRAY_SIZE(test->msi_eois))
		test->msi_eois[data->hwirq]++;
}

static void tc_stack_msi_disable(irq_data *data)
{
	struct tc_stack_test *test = data->chip_data;

	test->msi_disables++;
}

static int tc_stack_provider_probe(device *dev)
{
	struct tc_stack_private *private = dev->data;
	struct tc_stack_test *test = private->test;
	int r;

	test->provider_probing = dev->status == DEVICE_PROBING;
	test->provider = (iommu_provider) {
		.dev = dev, .ops = &tc_stack_iommu_ops, .private = test, .iommu_cells = 1,
	};
	r = iommu_provider_register(&test->provider);
	if (r)
		return r;
	test->provider_registered = true;
	test->msi_chip.name = "tc956x-stack-ram-msi";
	test->msi_chip.eoi = tc_stack_msi_eoi;
	test->msi_chip.disable = tc_stack_msi_disable;
	test->msi_domain = irq_domain_create("tc956x-stack-ram-msi", test->tree,
					    test->provider_node, 4, &test->msi_chip,
					    NULL, test, NULL, IRQ_DOMAIN_MSI);
	if (!test->msi_domain) {
		dev->remove_pending = true;
		return errno ? errno : ENOMEM;
	}
	r = pci_msi_controller_register(test->tree, test->provider_node,
					&tc_stack_msi_ops, test);
	if (r) {
		dev->remove_pending = true;
		return r;
	}
	test->msi_registered = true;
	return 0;
}

static int tc_stack_provider_remove(device *dev)
{
	struct tc_stack_private *private = dev->data;
	struct tc_stack_test *test = private->test;
	int r;

	if (test->msi_registered) {
		r = pci_msi_controller_unregister(test->tree, test->provider_node);
		if (r)
			return r;
		test->msi_registered = false;
	}
	if (test->msi_domain) {
		r = irq_domain_remove(test->msi_domain);
		if (r)
			return r;
		test->msi_domain = NULL;
	}
	if (test->provider_registered) {
		r = iommu_provider_unregister(&test->provider);
		if (r)
			return r;
		test->provider_registered = false;
	}
	return 0;
}

static const driver tc_stack_provider_driver = {
	.id = "tc956x-stack-ram-provider", .type = DRIVER_GENERIC,
	.data_size = sizeof(struct tc_stack_private),
	.probe = tc_stack_provider_probe, .remove = tc_stack_provider_remove,
};

static int tc_stack_config_read(pci_host_bridge *host, uint8_t bus, uint8_t devfn,
				unsigned int where, unsigned int size, uint32_t *value)
{
	struct tc_stack_test *test = host->sysdata;
	struct tc_stack_config *config;

	if (where + size > PCI_CFG_SPACE_SIZE)
		return EINVAL;
	*value = UINT32_MAX;
	if (bus != TC_STACK_BUS || devfn > 1)
		return 0;
	config = &test->config[devfn];
	if (size == 4 && where >= PCI_BASE_ADDRESS_0 && where < PCI_BASE_ADDRESS_0 + 24) {
		unsigned int bar = (where - PCI_BASE_ADDRESS_0) / 4;

		if (config->probing[bar]) {
			*value = config->masks[bar];
			return 0;
		}
	}
	*value = 0;
	memcpy(value, config->bytes + where, size);
	if (test->msi_bad_readback && where == TC_STACK_MSI_CAP + 2 && size == 2 &&
	    (*value & 1))
		*value &= ~1U;
	return 0;
}

static int tc_stack_config_write(pci_host_bridge *host, uint8_t bus, uint8_t devfn,
				 unsigned int where, unsigned int size, uint32_t value)
{
	struct tc_stack_test *test = host->sysdata;
	struct tc_stack_config *config;
	uint16_t control;

	if (where + size > PCI_CFG_SPACE_SIZE)
		return EINVAL;
	if (bus != TC_STACK_BUS || devfn > 1)
		return 0;
	config = &test->config[devfn];
	config->writes++;
	memcpy(&control, config->bytes + TC_STACK_MSI_CAP + 2, sizeof(control));
	if ((control & 0x100) && where == TC_STACK_MSI_CAP + (control & 0x80 ? 20 : 16))
		config->pending_writes++;
	if ((control & 0x100) && size == 4 &&
	    where == TC_STACK_MSI_CAP + (control & 0x80 ? 16 : 12) && test->msi_mask_error)
		return test->msi_mask_error;
	if (size == 4 && where >= PCI_BASE_ADDRESS_0 && where < PCI_BASE_ADDRESS_0 + 24) {
		unsigned int bar = (where - PCI_BASE_ADDRESS_0) / 4;

		config->probing[bar] = value == UINT32_MAX;
		if (config->probing[bar]) {
			config->probes[bar]++;
			return 0;
		}
		if (!config->masks[bar])
			return 0;
	}
	if (where == 0x30)
		return 0;
	if (where == TC_STACK_MSI_CAP + 2 && size == 2) {
		memcpy(&control, config->bytes + where, sizeof(control));
		if ((value & 1) && test->msi_program_error)
			return test->msi_program_error;
		if (!(value & 1) && (control & 1) && test->msi_disable_error)
			return test->msi_disable_error;
	}
	memcpy(config->bytes + where, &value, size);
	return 0;
}

static int tc_stack_host_probe(device *dev)
{
	struct tc_stack_private *private = dev->data;
	struct tc_stack_test *test = private->test;
	int r = EEXIST;

	test->host.dev = dev;
	for (unsigned int domain = 0xff30; domain < 0xff50 && r == EEXIST; domain++) {
		test->host.domain.number = domain;
		r = pci_register_host_bridge(&test->host);
	}
	test->host_registered = !r || pci_host_registration_pending(&test->host);
	if (r) {
		dev->remove_pending = test->host_registered;
		return r;
	}
	for (pci_dev *pci = test->host.root_bus->devices; pci; pci = pci->next) {
		if (pci->devfn > 1) {
			dev->remove_pending = true;
			return EINVAL;
		}
		test->pci[pci->devfn] = pci;
	}
	if (!test->pci[0] || !test->pci[1]) {
		dev->remove_pending = true;
		return EINVAL;
	}
	return 0;
}

static int tc_stack_host_remove(device *dev)
{
	struct tc_stack_private *private = dev->data;
	struct tc_stack_test *test = private->test;
	int r = test->host_registered ? pci_unregister_host_bridge(&test->host) : 0;

	if (!r)
		test->host_registered = false;
	return r;
}

static const driver tc_stack_host_driver = {
	.id = "tc956x-stack-ram-host", .type = DRIVER_BUS,
	.data_size = sizeof(struct tc_stack_private),
	.probe = tc_stack_host_probe, .remove = tc_stack_host_remove,
};

static int tc_stack_tree(struct tc_stack_test *test)
{
	fdt32_t map[] = {cpu_to_fdt32(0x500), cpu_to_fdt32(0x7f001000),
			 cpu_to_fdt32(0x300), cpu_to_fdt32(2)};
	fdt32_t gpio[] = {cpu_to_fdt32(0x7f001001), 0, 0};
	int node, host, function;

	test->tree = test->storage;
	if (fdt_create_empty_tree(test->tree, sizeof(test->storage)))
		return EIO;
	node = fdt_add_subnode(test->tree, 0, "provider");
	if (node < 0 || fdt_setprop_u32(test->tree, node, "phandle", 0x7f001000) ||
	    fdt_setprop_u32(test->tree, node, "#iommu-cells", 1) ||
	    fdt_setprop(test->tree, node, "msi-controller", NULL, 0))
		return EIO;
	node = fdt_add_subnode(test->tree, 0, "consumer");
	if (node < 0 || fdt_setprop(test->tree, node, "reset-gpios", gpio, sizeof(gpio)))
		return EIO;
	if (test->mode == TC_STACK_ALIAS) {
		int legacy, phy;

		if (fdt_setprop_u32(test->tree, node, "phy-handle", 0x7f001002))
			return EIO;
		phy = fdt_add_subnode(test->tree, node, "ethernet-phy");
		if (phy < 0 || fdt_setprop_u32(test->tree, phy, "phandle", 0x7f001002) ||
		    fdt_setprop(test->tree, phy, "reset-gpios", gpio, sizeof(gpio)))
			return EIO;
		legacy = fdt_add_subnode(test->tree, 0, "consumer-legacy");
		if (legacy < 0 || fdt_setprop_u32(test->tree, legacy, "phy", 0x7f001003))
			return EIO;
		phy = fdt_add_subnode(test->tree, 0, "ethernet-phy-legacy");
		if (phy < 0 || fdt_setprop_u32(test->tree, phy, "phandle", 0x7f001003) ||
		    fdt_setprop(test->tree, phy, "reset-gpios", gpio, sizeof(gpio)))
			return EIO;
	}
	host = fdt_add_subnode(test->tree, 0, "host");
	if (host < 0 || fdt_setprop_u32(test->tree, host, "#address-cells", 3) ||
	    fdt_setprop_u32(test->tree, host, "#size-cells", 2) ||
	    fdt_setprop(test->tree, host, "iommu-map", map, sizeof(map)) ||
	    fdt_setprop_u32(test->tree, host, "msi-parent", 0x7f001000) ||
	    fdt_setprop(test->tree, host, "dma-coherent", NULL, 0))
		return EIO;
	if (test->mode == TC_STACK_SHARED_DEVID) {
		fdt32_t msi_map[] = {cpu_to_fdt32(0x500), cpu_to_fdt32(0x7f001000),
				     cpu_to_fdt32(0x1401), cpu_to_fdt32(1)};

		if (fdt_setprop(test->tree, host, "msi-map", msi_map, sizeof(msi_map)) ||
		    fdt_setprop_u32(test->tree, host, "msi-map-mask", 0xff00))
			return EIO;
	}
	for (unsigned int i = 0; i < 2; i++) {
		fdt32_t reg[5] = {cpu_to_fdt32((TC_STACK_BUS << 16) | (i << 8))};
		const char *name = i ? "ethernet@0,1" : "ethernet@0";
		bool disabled = test->mode == TC_STACK_BOTH_DISABLED ||
			(i ? test->mode == TC_STACK_FN1_DISABLED :
			 test->mode == TC_STACK_FN0_DISABLED);

		if (test->mode == TC_STACK_MSIGEN_ANONYMOUS)
			break;

		function = fdt_add_subnode(test->tree, host, name);
		if (function < 0 || fdt_setprop(test->tree, function, "reg", reg, sizeof(reg)) ||
		    fdt_setprop_string(test->tree, function, "compatible",
				       tc_stack_generic_mode(test->mode) ?
				       "pcifffe,7410" : "pci1179,0220"))
			return EIO;
		if (disabled && fdt_setprop_string(test->tree, function, "status", "disabled"))
			return EIO;
		if (i || test->mode == TC_STACK_DOWNSTREAM || tc_stack_generic_mode(test->mode))
			continue;
		node = function;
		if (test->mode == TC_STACK_CHILD || test->mode == TC_STACK_GPIO_DISABLED) {
			node = fdt_add_subnode(test->tree, function, "gpio");
			if (node < 0)
				return EIO;
		}
		if (fdt_setprop(test->tree, node, "gpio-controller", NULL, 0) ||
		    fdt_setprop_u32(test->tree, node, "phandle", 0x7f001001) ||
		    fdt_setprop_u32(test->tree, node, "#gpio-cells",
				 test->mode == TC_STACK_BAD_GPIO ? 1 : 2))
			return EIO;
		if (test->mode == TC_STACK_GPIO_DISABLED &&
		    fdt_setprop_string(test->tree, node, "status", "disabled"))
			return EIO;
	}
	test->host_node = of_path_offset(test->tree, "/host");
	test->provider_node = of_path_offset(test->tree, "/provider");
	test->function_node[0] = of_path_offset(test->tree, "/host/ethernet@0");
	test->function_node[1] = of_path_offset(test->tree, "/host/ethernet@0,1");
	test->gpio_node = of_node_offset_by_phandle(test->tree, 0x7f001001);
	test->consumer.of = (of_node) {
		.fdt = &test->tree, .node = of_path_offset(test->tree, "/consumer"),
	};
	return test->host_node < 0 || test->provider_node < 0 ||
		(test->mode != TC_STACK_MSIGEN_ANONYMOUS &&
		 (test->function_node[0] < 0 || test->function_node[1] < 0)) ? EIO : 0;
}

int tc_stack_prepare(struct tc_stack_test *test)
{
	struct tc_stack_private *private;
	int r = tc_stack_tree(test);

	if (r)
		return r;
	test->host = (pci_host_bridge) {
		.ops = {.read = tc_stack_config_read, .write = tc_stack_config_write},
		.sysdata = test, .of_fdt = test->tree, .of_node = test->host_node,
		.bus_start = TC_STACK_BUS, .bus_end = TC_STACK_BUS,
	};
	for (unsigned int function = 0; function < 2; function++) {
		struct tc_stack_config *config = &test->config[function];
		uint32_t identity = 0x02201179, class = 0x02000007;
		uint16_t status = PCI_STATUS_CAP_LIST, msi = 0x80;

		if (tc_stack_generic_mode(test->mode))
			identity = TC_STACK_GENERIC_DEVICE << 16 | TC_STACK_GENERIC_VENDOR;
		if (test->mode == TC_STACK_PVM64 || test->mode == TC_STACK_PVM_MASK_FAIL)
			msi = 0x18a;
		else if (test->mode == TC_STACK_PVM32)
			msi = 0x10a;
		else if (test->mode == TC_STACK_ALIAS)
			msi = 0x180;
		else if (test->mode == TC_STACK_CHILD)
			msi = 0;
		else if (test->mode == TC_STACK_PROVIDER_LATE)
			msi = 0x100;
		memcpy(config->bytes, &identity, sizeof(identity));
		memcpy(config->bytes + PCI_CLASS_REVISION, &class, sizeof(class));
		memcpy(config->bytes + PCI_STATUS, &status, sizeof(status));
		config->bytes[PCI_HEADER_TYPE] = function ? 0 : PCI_HEADER_TYPE_MULTI;
		config->bytes[PCI_CAPABILITY_LIST] = TC_STACK_MSI_CAP;
		config->bytes[TC_STACK_MSI_CAP] = PCI_CAP_ID_MSI;
		memcpy(config->bytes + TC_STACK_MSI_CAP + 2, &msi, sizeof(msi));
		if (msi & 0x100) {
			uint32_t mask = 0xa5a50001, pending = 0xdeadbeef;
			unsigned int offset = TC_STACK_MSI_CAP + (msi & 0x80 ? 16 : 12);

			memcpy(config->bytes + offset, &mask, sizeof(mask));
			memcpy(config->bytes + offset + 4, &pending, sizeof(pending));
		}
		for (unsigned int bar = 0; bar < 2; bar++) {
			unsigned int index = bar ? 4 : 0;
			size_t size = bar ? TC_STACK_BAR4_SIZE : TC_STACK_BAR0_SIZE;
			uint32_t bus = 0x10000000 + function * 0x01000000 + bar * 0x00100000;
			struct pci_window *window = &test->host.windows[test->host.window_count++];

			if (!function && test->mode == TC_STACK_SHORT_BAR0 && !bar)
				size = 0x800;
			if (!function && test->mode == TC_STACK_SHORT_BAR4 && bar)
				size = 0x8000;
			test->bar_size[function][bar] = size;
			test->bars[function][bar] = mm_mem_alloc_align_below(
				PAGE_SIZE, MAX(size, PAGE_SIZE), UINT32_MAX);
			if (!test->bars[function][bar])
				return ENOMEM;
			memzero(test->bars[function][bar], MAX(size, PAGE_SIZE));
			test->bar_phys[function][bar] =
				mm_virt_to_phys((uintn_t)test->bars[function][bar]);
			*window = (struct pci_window) {
				.bus_start = bus, .cpu_start = test->bar_phys[function][bar],
				.size = size, .flags = PCI_RESOURCE_MEM,
			};
			config->masks[index] = ~(uint32_t)(size - 1) & ~15U;
			memcpy(config->bytes + PCI_BASE_ADDRESS_0 + index * 4, &bus, sizeof(bus));
		}
		tc_stack_write(test, function, 1, 0, 0x12340007);
		tc_stack_write(test, function, 1, 0x1004, 0x04000000);
		tc_stack_write(test, function, 1, 0x1008, 0x00040003);
		tc_stack_write(test, function, 1, 0x1208, UINT32_MAX);
		tc_stack_write(test, function, 1, 0x120c, UINT32_MAX);
		if (test->mode >= TC_STACK_MSIGEN_DISPATCH || test->mode == TC_STACK_DOWNSTREAM)
			for (unsigned int source = 0; source < TC956X_IRQ_COUNT; source += 4)
				tc_stack_write(test, function, 1, 0xf020 + function * 0x100 + source,
					       0xa5e3c1ff);
		/* No consumer owns these private pages yet. Retire the normal
		 * alias before BAR assignment publishes device attributes. */
		for (unsigned int bar = 0; bar < 2; bar++) {
			size_t bytes = round_up(test->bar_size[function][bar], PAGE_SIZE);
			memory_map_flags flags = {.num = MEM_FLAG_RW};

			cache_wb_inv_data(test->bars[function][bar],
					  MAX(test->bar_size[function][bar], PAGE_SIZE));
			if (mm_unmap_virt((uintn_t)test->bars[function][bar], bytes) ||
			    !mm_map_kernel_phy_block(test->bar_phys[function][bar], bytes, MEM_MMIO, flags))
				return EIO;
		}
	}
	test->provider_dev = device_create_by_driver(&tc_stack_provider_driver);
	test->host_dev = device_create_by_driver(&tc_stack_host_driver);
	if (!test->provider_dev || !test->host_dev)
		return ENOMEM;
	private = test->provider_dev->data;
	private->test = test;
	private = test->host_dev->data;
	private->test = test;
	snprintf(test->provider_dev->id, sizeof(test->provider_dev->id),
		 "tc956x-ram-provider-%u", test->serial);
	snprintf(test->host_dev->id, sizeof(test->host_dev->id),
		 "tc956x-ram-host-%u", test->serial);
	test->provider_dev->of = (of_node) {.fdt = &test->tree, .node = test->provider_node};
	test->host_dev->of = (of_node) {.fdt = &test->tree, .node = test->host_node};
	r = device_register(drv_system, test->provider_dev);
	return r ? r : device_register(drv_system, test->host_dev);
}

int tc_stack_start_provider(struct tc_stack_test *test)
{
	return driver_call_probe(test->provider_dev);
}

int tc_stack_start_host(struct tc_stack_test *test)
{
	return driver_call_probe(test->host_dev);
}

bool tc_stack_irq(unsigned int irq, void *context)
{
	(void)irq;
	(void)context;
	return true;
}

int tc_stack_cleanup(struct tc_stack_test *test)
{
	int r;

	test->attach_error = 0;
	test->detach_error = 0;
	test->map_error = 0;
	test->msi_alloc_error = 0;
	test->msi_free_error = 0;
	test->msi_program_error = 0;
	test->msi_disable_error = 0;
	test->msi_mask_error = 0;
	test->msi_bad_readback = false;
	r = tc_stack_msigen_cleanup(test);
	if (r)
		return r;
	if (test->action_registered) {
		r = irq_unregister_handler(test->msi_irq[0], tc_stack_irq, test);
		if (r)
			return r;
		test->action_registered = false;
	}
	if (test->coherent) {
		dma_free_coherent(pci_dma_device(test->pci[0]), PAGE_SIZE + 37,
				  test->coherent, test->coherent_dma);
		test->coherent = NULL;
	}
	if (test->stream_mapped) {
		dma_unmap_single(pci_dma_device(test->pci[0]), test->stream_dma, PAGE_SIZE,
				 DMA_BIDIRECTIONAL);
		test->stream_mapped = false;
	}
	if (test->stream) {
		mm_mem_free(test->stream);
		test->stream = NULL;
	}
	if (test->generic_registered) {
		r = tc_stack_generic_unregister(test);
		if (r)
			return r;
	}
	if (test->host_registered) {
		r = pci_unregister_host_bridge(&test->host);
		if (r)
			return r;
		test->host_registered = false;
	}
	if (test->host_dev && (test->host_dev->parent || test->host_dev->unregistering)) {
		r = device_unregister(test->host_dev);
		if (r)
			return r;
	}
	if (test->provider_dev &&
	    (test->provider_dev->parent || test->provider_dev->unregistering)) {
		r = device_unregister(test->provider_dev);
		if (r)
			return r;
	}
	/* PCI tombstones retain raw resource pointers; keep their private RAM alive. */
	return 0;
}
