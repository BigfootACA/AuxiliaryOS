// SPDX-License-Identifier: LGPL-3.0-or-later
/* Generic PCI cleanup must retain checked MSI even for legacy driver calls. */
#define TAG "tc956x-stack-pci"
#include <string.h>
#include "tc956x-stack-selftest.h"
#include <kernel/mm/memory.h>

struct tc_stack_pci_lease {
	pci_dev *pci;
	device *dma;
	const struct pci_device_id *id;
	struct pci_resource resources[PCI_NUM_RESOURCES];
	unsigned int *irqs, irq;
	void *controller;
};

static int tc_stack_pci_probe(pci_dev *pci, const struct pci_device_id *id)
{
	struct tc_stack_test *test = pci->bus->domain->host->sysdata;
	unsigned int function = PCI_FUNC(pci->devfn);
	int r;

	if (function > 1 || !tc_stack_generic_mode(test->mode))
		return ENODEV;
	test->generic_probes[function]++;
	if (!tc_stack_check(test, id && pci->vendor == TC_STACK_GENERIC_VENDOR &&
			    pci->device == TC_STACK_GENERIC_DEVICE &&
			    iommu_device_is_attached(pci_dma_device(pci)) &&
			    test->attached[function] == 1,
			    "real synthetic PCI driver probe follows actual IOMMU attachment"))
		return EIO;
	r = pci_alloc_irq_vectors(pci, 1, 1, PCI_IRQ_MSI);
	if (!tc_stack_check(test, r == 1 && pci->msi_checked && !pci->msi_pending &&
			    pci->msi_vectors == 1 && pci->msi_irq == test->msi_irq[function],
			    "legacy PCI allocation owns a real checked MSI lease"))
		return EIO;
	if (test->mode != TC_STACK_GENERIC_PROBE_FAIL)
		return 0;
	pci_free_irq_vectors(pci);
	tc_stack_check(test, pci->msi_checked && pci->msi_pending &&
		       pci->msi_irq == test->msi_irq[function] && irq_get_data(pci->msi_irq),
		       "legacy void free failure preserves the real IRQ lease before probe error");
	return EIO;
}

static int tc_stack_pci_quiesce(pci_dev *pci)
{
	struct tc_stack_test *test = pci->bus->domain->host->sysdata;

	test->generic_quiesces[PCI_FUNC(pci->devfn)]++;
	/* The generic PCI core must perform the checked MSI ownership gate. */
	return 0;
}

static void tc_stack_pci_remove(pci_dev *pci)
{
	struct tc_stack_test *test = pci->bus->domain->host->sysdata;
	unsigned int function = PCI_FUNC(pci->devfn);

	test->generic_removes[function]++;
	tc_stack_check(test, test->generic_removes[function] == 1 &&
		       !pci->msi_checked && !pci->msi_pending && !pci->irq_mode &&
		       !pci->msi_irqs && !pci->msi_controller && !test->msi_irq[function] &&
		       !iommu_device_is_attached(pci_dma_device(pci)),
		       "remove runs once after checked MSI release and native domain detach");
}

static const struct pci_device_id tc_stack_pci_ids[] = {
	{.vendor = TC_STACK_GENERIC_VENDOR, .device = TC_STACK_GENERIC_DEVICE,
	 .subvendor = PCI_ANY_ID, .subdevice = PCI_ANY_ID},
	{0},
};

static pci_driver tc_stack_pci_driver = {
	.name = "tc956x-stack-generic-pci", .id_table = tc_stack_pci_ids,
	.probe = tc_stack_pci_probe, .quiesce = tc_stack_pci_quiesce,
	.remove = tc_stack_pci_remove,
};

int tc_stack_generic_register(struct tc_stack_test *test)
{
	int r = pci_register_driver(&tc_stack_pci_driver);

	if (!r)
		test->generic_registered = true;
	return r;
}

int tc_stack_generic_unregister(struct tc_stack_test *test)
{
	int r = pci_try_unregister_driver(&tc_stack_pci_driver);

	if (!r)
		test->generic_registered = false;
	return r;
}

static int tc_stack_pci_capture(struct tc_stack_test *test, struct tc_stack_pci_lease *leases)
{
	int r = EIO;

	for (unsigned int function = 0; function < 2; function++) {
		pci_dev *pci = test->pci[function];
		struct tc_stack_pci_lease *lease = &leases[function];

		tc_require(test, pci && pci->driver == &tc_stack_pci_driver &&
			   pci->id == tc_stack_pci_ids && test->generic_probes[function] == 1 &&
			   !test->generic_removes[function] && !pci->removed &&
			   pci->function_of_state == PCI_FUNCTION_OF_AVAILABLE &&
			   pci->function_of_fdt == test->tree &&
			   pci->function_of_node == test->function_node[function] &&
			   !device_find_by_node(test->tree, test->function_node[function]),
			   "actual synthetic PCI binding has no TC956x common owner substitute");
		tc_require(test, pci->msi_checked && pci->msi_vectors == 1 &&
			   pci->irq_mode == PCI_IRQ_MSI && pci->msi_irqs && pci->msi_controller &&
			   pci->msi_irq == test->msi_irq[function] &&
			   pci->msi_pending == (test->mode == TC_STACK_GENERIC_PROBE_FAIL) &&
			   iommu_device_is_attached(pci_dma_device(pci)) &&
			   test->attached[function] == 1,
			   "probe result retains checked MSI and the original domain");
		for (unsigned int bar = 0; bar < 2; bar++) {
			unsigned int index = bar ? 4 : 0;
			struct pci_resource *resource = &pci->resource[index];

			tc_require(test, test->config[function].probes[index] &&
				   resource->assigned && resource->virt &&
				   resource->size == test->bar_size[function][bar] &&
				   resource->cpu_addr == test->bar_phys[function][bar] &&
				   mm_virt_to_phys((uintn_t)resource->virt) == resource->cpu_addr,
				   "generic PCI driver uses real probed and mapped RAM BARs");
		}
		*lease = (struct tc_stack_pci_lease) {
			.pci = pci, .dma = pci_dma_device(pci), .id = pci->id,
			.irqs = pci->msi_irqs, .irq = pci->msi_irq,
			.controller = pci->msi_controller,
		};
		memcpy(lease->resources, pci->resource, sizeof(lease->resources));
	}
	r = 0;
out:
	return r;
}

static int tc_stack_pci_retained(struct tc_stack_test *test,
				 const struct tc_stack_pci_lease *leases,
				 unsigned int detaches, unsigned int free_attempts)
{
	unsigned int pending = 0, quiesces = 0;
	int r = EIO;

	for (unsigned int function = 0; function < 2; function++) {
		const struct tc_stack_pci_lease *lease = &leases[function];
		pci_dev *pci = test->pci[function];

		tc_require(test, pci == lease->pci && pci_dma_device(pci) == lease->dma &&
			   pci->driver == &tc_stack_pci_driver && pci->id == lease->id &&
			   !pci->removed && !test->generic_removes[function] &&
			   !memcmp(pci->resource, lease->resources, sizeof(lease->resources)) &&
			   iommu_device_is_attached(lease->dma) && test->attached[function] == 1 &&
			   !dma_device_has_mappings(lease->dma),
			   "checked-free rejection retains exact PCI, BARs, binding and domain");
		tc_require(test, pci->msi_checked && pci->irq_mode == PCI_IRQ_MSI &&
			   pci->msi_irqs == lease->irqs && pci->msi_irq == lease->irq &&
			   pci->msi_controller == lease->controller &&
			   test->msi_irq[function] == lease->irq && irq_get_data(lease->irq) &&
			   irq_get_data(lease->irq)->domain == test->msi_domain,
			   "checked-free rejection preserves controller, array and IRQ mapping");
		if (pci->msi_pending) {
			pending++;
			tc_require(test, pci_irq_vector(pci, 0) < 0,
				   "retained pending lease closes vector lookup");
		}
		quiesces += test->generic_quiesces[function];
	}
	tc_require(test, pending && quiesces && test->detaches == detaches &&
		   test->allocs == 2 && !test->frees &&
		   test->msi_free_attempts > free_attempts &&
		   pci_msi_controller_unregister(test->tree, test->provider_node) == EBUSY &&
		   iommu_provider_unregister(&test->provider) == EBUSY,
		   "zero-returning driver quiesce reaches the core gate before any native detach");
	r = 0;
out:
	return r;
}

int tc_stack_generic_test(struct tc_stack_test *test)
{
	struct tc_stack_pci_lease leases[2] = {0};
	unsigned int detaches = test->detaches, free_attempts;
	int r = EIO;

	tc_require(test, !tc_stack_pci_capture(test, leases),
		   "capture actual generic PCI ownership before cleanup attempts");
	tc_require(test, !irq_register(leases[0].irq, tc_stack_irq, test, "tc956x-stack-pci"),
		   "install an actual IRQ action before checking PCI cleanup");
	test->action_registered = true;
	tc_require(test, !irq_unregister_handler(leases[0].irq, tc_stack_irq, test),
		   "unregister the actual action before provider-free failure injection");
	test->action_registered = false;
	test->msi_free_error = EIO;
	free_attempts = test->msi_free_attempts;
	tc_require(test, pci_unregister_host_bridge(&test->host) == EIO &&
		   test->host_registered && test->host.root_bus &&
		   !tc_stack_pci_retained(test, leases, detaches, free_attempts),
		   "host unregister refuses checked-free failure without dismantling endpoints");
	free_attempts = test->msi_free_attempts;
	tc_require(test, tc_stack_generic_unregister(test) == EIO && test->generic_registered &&
		   !tc_stack_pci_retained(test, leases, detaches, free_attempts),
		   "driver unregister also retains every exact endpoint lease on rejection");
	test->msi_free_error = 0;
	if (test->mode == TC_STACK_GENERIC_PROBE_FAIL) {
		tc_require(test, !tc_stack_generic_unregister(test) && !test->generic_registered,
			   "same driver retries after failed legacy free and probe error");
		for (unsigned int function = 0; function < 2; function++)
			tc_require(test, test->generic_removes[function] == 1 &&
				   !test->pci[function]->driver && !test->pci[function]->id &&
				   !test->pci[function]->removed &&
				   !memcmp(test->pci[function]->resource,
					   leases[function].resources,
					   sizeof(leases[function].resources)),
				   "driver retry removes once and leaves BARs until host cleanup");
	}
	tc_require(test, !pci_unregister_host_bridge(&test->host),
		   "same host pointer completes cleanup after checked release becomes possible");
	test->host_registered = false;
	if (test->generic_registered)
		tc_require(test, !tc_stack_generic_unregister(test),
			   "retire the real synthetic PCI driver after host cleanup");
	for (unsigned int function = 0; function < 2; function++) {
		pci_dev *pci = leases[function].pci;
		const struct pci_resource zero[PCI_NUM_RESOURCES] = {0};

		tc_require(test, test->generic_probes[function] == 1 &&
			   test->generic_removes[function] == 1 && pci->removed &&
			   !pci->driver && !pci->id && !pci->msi_checked && !pci->msi_pending &&
			   !pci->msi_irqs && !pci->msi_controller && !pci->irq_mode &&
			   irq_find_mapping(test->msi_domain, function + 1) == IRQ_SPURIOUS &&
			   !test->attached[function] &&
			   !memcmp(pci->resource, zero, sizeof(zero)),
			   "native retry removes once and retires resources, IRQ and domain");
	}
	tc_require(test, test->msi_allocs == 2 && test->msi_frees == 2 &&
		   test->allocs == 2 && test->frees == 2 && !test->msi_domain->map_count,
		   "both real checked MSI and IOMMU lifetimes balance after generic cleanup");
	r = 0;
out:
	return r;
}
