// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "tc956x-stack-msigen"
#include <assert.h>
#include <string.h>
#include "tc956x-stack-selftest.h"
#include <kernel/core/of.h>
#include <kernel/core/device-snapshot.h>
#include "../../kernel/irq/irq-private.h"

#define MSIGEN_OUT 0x00U
#define MSIGEN_CLEAR 0x0cU
#define MSIGEN_STATUS 0x10U
#define MSIGEN_ROUTE 0x20U
#define MSIGEN_EVENT 0x68U
#define MSIGEN_ALL TC956X_IRQ_VALID_MASK

static bool tc_stack_msigen_irq(unsigned int irq, void *context)
{
	struct tc_stack_msigen_irq *source = context;
	struct tc_stack_test *test = source->test;
	uint32_t offset = 0xf000 + source->function * 0x100 + MSIGEN_STATUS;

	if (irq != source->irq)
		return false;
	source->hits++;
	if (!source->sticky)
		tc_stack_write(test, source->function, 1, offset,
			       tc_stack_read(test, source->function, 1, offset) & ~BIT(source->source));
	if (!source->handled && source->stall) {
		source->stalled = true;
		tc_stack_write(test, source->function, 1,
			       0xf000 + source->function * 0x100 + MSIGEN_EVENT, 1);
	}
	return source->handled;
}

static int tc_stack_msigen_claim(struct tc_stack_test *test, unsigned int function,
				 unsigned int source)
{
	struct tc_stack_msigen_irq *context = &test->msigen_source[function][source];
	irq_domain *domain = test->msigen_domain[function];
	unsigned int irq = irq_find_mapping(domain, source);
	irq_data *data = irq_get_data(irq);
	int r;

	if (!data || data->domain != domain || data->hwirq != source || data->parent_data)
		return EINVAL;
	*context = (struct tc_stack_msigen_irq) {
		.test = test, .irq = irq, .function = function, .source = source, .handled = true,
	};
	r = irq_register(irq, tc_stack_msigen_irq, context, "tc956x-msigen-ram");
	if (r)
		return r;
	context->registered = true;
	irq_enable(irq);
	return 0;
}

static bool tc_stack_msigen_dispatch(struct tc_stack_test *test, unsigned int function)
{
	irq_data *parent = irq_get_data(test->msi_irq[function]);

	return parent && irq_dispatch_domain(test->msi_domain, parent->hwirq, parent->hwirq);
}

static int tc_stack_msigen_fanin(struct tc_stack_test *test)
{
	unsigned int before[TC956X_IRQ_COUNT], eois, parent_hwirq;
	uint32_t base;
	int r = EIO;

	for (unsigned int function = 0; function < 2; function++) {
		base = 0xf000 + function * 0x100;
		for (unsigned int source = 0; source < TC956X_IRQ_COUNT; source++)
			if (MSIGEN_ALL & BIT(source))
				tc_require(test, !tc_stack_msigen_claim(test, function, source),
				   "register and enable each of23 valid source mappings");
		tc_require(test, tc_stack_read(test, function, 1, base + MSIGEN_OUT) == MSIGEN_ALL,
			   "source enable RMW preserves all23 valid output bits");
		tc_stack_write(test, function, 1, base + MSIGEN_STATUS, UINT32_MAX);
	}
	for (unsigned int function = 0; function < 2; function++) {
		base = 0xf000 + function * 0x100;
		parent_hwirq = irq_get_data(test->msi_irq[function])->hwirq;
		eois = test->msi_eois[parent_hwirq];
		tc_stack_write(test, function, 1, base + MSIGEN_CLEAR, 0xfeed0000);
		tc_require(test, tc_stack_msigen_dispatch(test, function) &&
			   test->msi_eois[parent_hwirq] == eois + 1 &&
			   tc_stack_read(test, function, 1, base + MSIGEN_CLEAR) == BIT(0) &&
			   tc_stack_read(test, function, 1, base + MSIGEN_STATUS) == ~MSIGEN_ALL,
			   "one parent EOI and vector0 flag clear follow all23 valid source handlers");
		for (unsigned int source = 0; source < TC956X_IRQ_COUNT; source++) {
			tc_require(test, test->msigen_source[function][source].hits == !!(MSIGEN_ALL & BIT(source)) &&
				   (function || !test->msigen_source[1][source].hits),
				   "equal local source numbers stay isolated between functions");
		}
	}
	base = 0xf000;
	for (unsigned int source = 0; source < TC956X_IRQ_COUNT; source++)
		before[source] = test->msigen_source[0][source].hits;
	tc_stack_write(test, 0, 1, base + MSIGEN_STATUS,
		       BIT(TC956X_IRQ_EVENT) | BIT(TC956X_IRQ_TX0) | BIT(TC956X_IRQ_RX0));
	tc_require(test, tc_stack_msigen_dispatch(test, 0), "dispatch simultaneous event, TX and RX");
	for (unsigned int source = 0; source < TC956X_IRQ_COUNT; source++) {
		bool selected = source == TC956X_IRQ_EVENT || source == TC956X_IRQ_TX0 ||
			source == TC956X_IRQ_RX0;

		tc_require(test, test->msigen_source[0][source].hits == before[source] + selected,
			   "independent source acknowledgement preserves the other pending callbacks");
	}
	tc_require(test, tc_stack_read(test, 0, 1, base + MSIGEN_OUT) == MSIGEN_ALL,
		   "simultaneous valid sources remain enabled");
	irq_disable(test->msigen_source[0][TC956X_IRQ_TX0].irq);
	tc_stack_write(test, 0, 1, base + MSIGEN_STATUS, BIT(TC956X_IRQ_TX0) | BIT(TC956X_IRQ_RX0));
	tc_require(test, tc_stack_msigen_dispatch(test, 0) &&
		   test->msigen_source[0][TC956X_IRQ_TX0].hits == before[TC956X_IRQ_TX0] + 1 &&
		   test->msigen_source[0][TC956X_IRQ_RX0].hits == before[TC956X_IRQ_RX0] + 2 &&
		   tc_stack_read(test, 0, 1, base + MSIGEN_STATUS) == BIT(TC956X_IRQ_TX0),
		   "masked TX remains pending while RX on the same vector completes");
	irq_enable(test->msigen_source[0][TC956X_IRQ_TX0].irq);
	tc_require(test, tc_stack_msigen_dispatch(test, 0) &&
		   test->msigen_source[0][TC956X_IRQ_TX0].hits == before[TC956X_IRQ_TX0] + 2 &&
		   !tc_stack_read(test, 0, 1, base + MSIGEN_STATUS),
		   "unmask permits the previously pending TX source to complete");
	test->msigen_source[0][TC956X_IRQ_MSIREQ].sticky = true;
	tc_stack_write(test, 0, 1, base + MSIGEN_STATUS, BIT(TC956X_IRQ_MSIREQ));
	tc_require(test, tc_stack_msigen_dispatch(test, 0) && tc_stack_msigen_dispatch(test, 0) &&
		   test->msigen_source[0][TC956X_IRQ_MSIREQ].hits == before[TC956X_IRQ_MSIREQ] + 2 &&
		   tc_stack_read(test, 0, 1, base + MSIGEN_STATUS) == BIT(TC956X_IRQ_MSIREQ) &&
		   tc_stack_read(test, 0, 1, base + MSIGEN_CLEAR) == BIT(0),
		   "asserted source24 survives repeated dispatch with a vector0 clear");
	test->msigen_source[0][TC956X_IRQ_MSIREQ].sticky = false;
	tc_stack_write(test, 0, 1, base + MSIGEN_STATUS, ~MSIGEN_ALL);
	tc_require(test, tc_stack_msigen_dispatch(test, 0),
		   "an endpoint event or unknown status bit cannot mask the parent MSI");
	test->msigen_source[0][TC956X_IRQ_XPCS].handled = false;
	tc_stack_write(test, 0, 1, base + MSIGEN_STATUS, BIT(TC956X_IRQ_XPCS));
	tc_require(test, tc_stack_msigen_dispatch(test, 0) &&
		   !test->msigen_domain[0]->closing &&
		   tc_stack_read(test, 0, 1, base + MSIGEN_OUT) == (MSIGEN_ALL & ~BIT(TC956X_IRQ_XPCS)),
		   "an unhandled child masks only its source and preserves the parent");
	tc_stack_write(test, 0, 1, base + MSIGEN_STATUS, BIT(TC956X_IRQ_MSIREQ));
	tc_require(test, tc_stack_msigen_dispatch(test, 0) &&
		   test->msigen_source[0][TC956X_IRQ_MSIREQ].hits == before[TC956X_IRQ_MSIREQ] + 3,
		   "other valid sources still arrive after an unhandled child");
	r = 0;
out:
	return r;
}

static int tc_stack_msigen_retain(struct tc_stack_test *test)
{
	pci_dev *pci = test->pci[0];
	irq_domain *domain = test->msigen_domain[0];
	regmap *map = regmap_lookup_by_device(test->owner[0]);
	unsigned int irq = irq_find_mapping(domain, TC956X_IRQ_RX0);
	unsigned int *vectors = pci->msi_irqs;
	void *controller = pci->msi_controller;
	unsigned int scratch;
	int r = EIO;

	if (test->mode == TC_STACK_MSIGEN_SUBDOMAIN) {
		test->msigen_child_chip.name = "tc956x-msigen-ram-child";
		test->msigen_child = irq_domain_create_cascade("tc956x-msigen-ram-child", 8,
							     &test->msigen_child_chip, NULL, test, irq);
		tc_require(test, test->msigen_child &&
			   !irq_domain_create_mapping(test->msigen_child, 3, IRQ_TYPE_LEVEL_HIGH,
						       &test->msigen_child_irq),
			   "nested private cascade owns a source mapping before provider removal");
	} else {
		tc_require(test, !tc_stack_msigen_claim(test, 0, TC956X_IRQ_RX0),
			   "install a live action on a real MSIGEN child mapping");
	}
	tc_require(test, driver_call_remove(test->owner[0]) == EBUSY &&
		   regmap_lookup_by_device(test->owner[0]) == map && domain->registered &&
		   domain->closing && domain->map_count == TC956X_IRQ_SOURCES - TC956X_IRQ_RX0 &&
		   irq_find_mapping(domain, TC956X_IRQ_RX0) == irq && irq_get_data(irq) &&
		   irq_get_data(pci->msi_irq) && pci->msi_irqs == vectors &&
		   pci->msi_controller == controller && test->attached[0] &&
		   tc_stack_read(test, 0, 1, 0xf000 + MSIGEN_OUT) == 0 &&
		   tc_stack_read(test, 0, 0, 0x800) == 0x47,
		   "source cleanup refusal retains the same domain, MSI, map, TAMAP and IOMMU");
	tc_require(test, irq_domain_dispose_mapping(pci->msi_irq) == EBUSY &&
		   irq_domain_remove(domain) == EBUSY &&
		   irq_register(irq, tc_stack_irq, test, "closed-source") == ENXIO &&
		   irq_domain_create_mapping(domain, 0, IRQ_TYPE_LEVEL_HIGH, &scratch) == EBUSY,
		   "closed provider rejects new sources and actions and pins the parent IRQ");
	irq_enable(irq);
	tc_require(test, !tc_stack_read(test, 0, 1, 0xf000 + MSIGEN_OUT) &&
		   driver_call_remove(test->owner[0]) == EBUSY &&
		   domain->map_count == TC956X_IRQ_SOURCES - TC956X_IRQ_RX0 &&
		   irq_find_mapping(domain, TC956X_IRQ_RX0) == irq && pci->msi_irqs == vectors,
		   "repeat cleanup and late enable cannot reopen or replace retained resources");
	if (test->msigen_child)
		tc_require(test, irq_domain_create_mapping(test->msigen_child, 4, IRQ_TYPE_LEVEL_HIGH,
							  &scratch) == EBUSY &&
			   irq_register(test->msigen_child_irq, tc_stack_irq, test, "closed-nested") == ENXIO,
			   "ancestor closure also rejects nested mapping and action admission");
	r = 0;
out:
	return r;
}

static int tc_stack_msigen_wait_test(struct tc_stack_test *test)
{
	device_snapshot *snapshot = device_snapshot_take();
	tc956x_function *function = NULL;
	irq_domain *domain = test->msigen_domain[0];
	int r = EIO;

	tc_require(test, snapshot && !tc956x_function_get_ready(test->owner[0], &function) &&
			   !tc_stack_msigen_claim(test, 0, TC956X_IRQ_MSIREQ),
			   "hold the real function and subscribe to software source24");
	tc_stack_write(test, 0, 1, 0xf068, 1);
	tc_stack_write(test, 0, 1, 0xf010, BIT(TC956X_IRQ_MSIREQ));
	tc_require(test, tc_stack_msigen_dispatch(test, 0) &&
			   tc956x_irq_status(function) == ETIMEDOUT && domain->closing &&
			   !test->msigen_source[0][TC956X_IRQ_MSIREQ].hits &&
			   domain->map_count == TC956X_IRQ_SOURCES,
			   "ACK timeout masks the parent without dispatching or retiring pending sources");
	tc956x_function_put(function);
	function = NULL;
	device_snapshot_release(snapshot);
	snapshot = NULL;
	tc_require(test, driver_call_remove(test->owner[0]) == ETIMEDOUT &&
		   domain->registered && domain->map_count == TC956X_IRQ_SOURCES &&
		   test->pci[0]->msi_irqs && test->attached[0] &&
		   tc_stack_read(test, 0, 0, 0x800) == 0x47,
			   "stuck PCIe ACK retains MSI, translations, clocked BARs and all pending mappings");
	r = 0;
out:
	tc_stack_write(test, 0, 1, 0xf068, 0);
	tc956x_function_put(function);
	device_snapshot_release(snapshot);
	return r;
}

static int tc_stack_msigen_mask_fail(struct tc_stack_test *test)
{
	device_snapshot *snapshot = device_snapshot_take();
	tc956x_function *function = NULL;
	irq_domain *domain = test->msigen_domain[0];
	struct tc_stack_msigen_irq *source = &test->msigen_source[0][TC956X_IRQ_XPCS];
	unsigned int disables, hits;
	uint32_t base = 0xf000, enabled;
	int r = EIO;

	tc_require(test, snapshot && !tc956x_function_get_ready(test->owner[0], &function) &&
		   !tc_stack_msigen_claim(test, 0, TC956X_IRQ_XPCS),
		   "hold the real function and subscribe to a source whose mask will fail");
	source->handled = false;
	source->stall = true;
	hits = source->hits;
	disables = test->msi_disables;
	enabled = tc_stack_read(test, 0, 1, base + MSIGEN_OUT);
	tc_stack_write(test, 0, 1, base + MSIGEN_STATUS, BIT(TC956X_IRQ_XPCS));
	tc_require(test, tc_stack_msigen_dispatch(test, 0) && source->hits == hits + 1 &&
		   source->stalled && tc956x_irq_status(function) == ETIMEDOUT &&
		   domain->closing && test->msi_disables == disables + 1 &&
		   domain->map_count == TC956X_IRQ_SOURCES &&
		   tc_stack_read(test, 0, 1, base + MSIGEN_OUT) == enabled,
		   "child mask timeout closes and disables the parent exactly once");
	tc_require(test, !tc_stack_msigen_dispatch(test, 0) && source->hits == hits + 1 &&
		   domain->closing && domain->map_count == TC956X_IRQ_SOURCES,
		   "closed source domain retains mappings and refuses further dispatch");
	tc956x_function_put(function);
	function = NULL;
	device_snapshot_release(snapshot);
	snapshot = NULL;
	tc_require(test, driver_call_remove(test->owner[0]) == ETIMEDOUT &&
		   domain->registered && domain->map_count == TC956X_IRQ_SOURCES &&
		   test->pci[0]->msi_irqs && test->attached[0] &&
		   tc_stack_read(test, 0, 0, 0x800) == 0x47,
		   "failed child mask retains MSI, translations and all source mappings");
	r = 0;
out:
	tc_stack_write(test, 0, 1, base + MSIGEN_EVENT, 0);
	tc956x_function_put(function);
	device_snapshot_release(snapshot);
	return r;
}

int tc_stack_msigen_test(struct tc_stack_test *test, struct tc956x_resources resources[2])
{
	unsigned int scratch;
	int r = EIO;

	for (unsigned int function = 0; function < 2; function++) {
		irq_domain *domain = resources[function].msigen_domain;
		uint32_t base = resources[function].msigen_offset;

		test->msigen_domain[function] = domain;
		tc_require(test, domain && (domain->flags & IRQ_DOMAIN_CASCADE) &&
			   !domain->fdt && domain->node == -1 &&
			   domain->parent_irq == test->msi_irq[function] &&
			   irq_find_mapping_hierarchy(test->msi_domain,
					      irq_get_data(test->msi_irq[function])->hwirq) ==
						 test->msi_irq[function],
			   "MSI demultiplexer is retained without inventing a firmware identity");
		for (unsigned int source = 0; source < TC956X_IRQ_COUNT; source += 4) {
			uint32_t mask = source < 20 ? 0x1f1f1f1f : source == 20 ? 0x1f1f : 0x1f;

			tc_require(test, tc_stack_read(test, function, 1, base + MSIGEN_ROUTE + source) ==
					   (0xa5e3c1ff & ~mask),
				   "all valid route lanes use vector0 and preserve reserved fields");
		}
		tc_require(test, irq_domain_create_mapping(domain, 22, IRQ_TYPE_LEVEL_HIGH, &scratch) == EINVAL &&
			   irq_domain_create_mapping(domain, 23, IRQ_TYPE_LEVEL_HIGH, &scratch) == EINVAL &&
			   irq_domain_create_mapping(domain, TC956X_IRQ_COUNT,
							 IRQ_TYPE_LEVEL_HIGH, &scratch) == EINVAL &&
			   irq_set_type(irq_find_mapping(domain, TC956X_IRQ_TX0),
					IRQ_TYPE_EDGE_RISING) == ENOTSUP &&
			   !irq_set_type(irq_find_mapping(domain, TC956X_IRQ_TX0), IRQ_TYPE_LEVEL_HIGH),
			   "source namespace and fixed high-level type cannot be silently changed");
	}
	if (test->mode == TC_STACK_MSIGEN_ANONYMOUS)
		tc_require(test, !of_node_get_fdt(&test->owner[0]->of) &&
			   !of_node_get_fdt(&test->owner[1]->of),
			   "hardware-discovered functions need no fabricated endpoint firmware nodes");
	if (test->mode == TC_STACK_MSIGEN_RETAIN || test->mode == TC_STACK_MSIGEN_SUBDOMAIN ||
	    test->mode == TC_STACK_MSIGEN_WAIT || test->mode == TC_STACK_MSIGEN_MASK_FAIL) {
		if (test->child_dev)
			tc_require(test, !device_unregister(test->child_dev),
				   "drain GPIO before testing primary MSIGEN retirement");
		tc_require(test, !driver_call_remove(test->owner[1]) &&
			   !regmap_lookup_by_device(test->owner[1]),
			   "drain the secondary before testing primary MSIGEN refusal");
	}
	if (test->mode == TC_STACK_MSIGEN_WAIT) {
		r = tc_stack_msigen_wait_test(test);
		goto out;
	}
	if (test->mode == TC_STACK_MSIGEN_MASK_FAIL) {
		r = tc_stack_msigen_mask_fail(test);
		goto out;
	}
	r = test->mode == TC_STACK_MSIGEN_RETAIN || test->mode == TC_STACK_MSIGEN_SUBDOMAIN ?
		tc_stack_msigen_retain(test) : tc_stack_msigen_fanin(test);
out:
	return r;
}

int tc_stack_msigen_cleanup(struct tc_stack_test *test)
{
	int r;

	for (unsigned int function = 0; function < 2; function++) {
		for (unsigned int source = 0; source < TC956X_IRQ_COUNT; source++) {
			struct tc_stack_msigen_irq *context = &test->msigen_source[function][source];

			if (!context->registered)
				continue;
			r = irq_unregister_handler(context->irq, tc_stack_msigen_irq, context);
			if (r)
				return r;
			context->registered = false;
		}
	}
	if (test->msigen_child) {
		r = irq_domain_dispose_mappings(test->msigen_child);
		if (!r)
			r = irq_domain_remove(test->msigen_child);
		if (r)
			return r;
		test->msigen_child = NULL;
	}
	return 0;
}
