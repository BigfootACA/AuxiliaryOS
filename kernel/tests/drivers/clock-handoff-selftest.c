// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "clock-handoff-test"
#include <defines.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <libfdt.h>
#include <kernel/core/of.h>
#include <kernel/core/driver.h>
#include <kernel/core/log.h>
#include <kernel/soc/clock.h>
#include <kernel/tests/selftest.h>

struct clock_handoff_test {
	fdt tree;
	device consumer;
	device other;
	device supplier;
	clk_hw source;
	clk_hw leaf;
	clk_hw *parent;
	clk_hw *slot;
	clk_provider provider;
	clk *handle;
	uint64_t rate;
	unsigned int registered;
};

static const driver display_driver = { .type = DRIVER_DISPLAY };
static const driver generic_driver = { .type = DRIVER_GENERIC };

static uint64_t handoff_test_source_rate(clk_hw *hw, uint64_t parent_rate)
{
	(void)hw;
	(void)parent_rate;
	return 24000000;
}

static uint64_t handoff_test_rate(clk_hw *hw, uint64_t parent_rate)
{
	struct clock_handoff_test *test = hw->private;

	(void)parent_rate;
	return test->rate;
}

static int handoff_test_set_rate(clk_hw *hw, uint64_t rate, uint64_t parent_rate)
{
	struct clock_handoff_test *test = hw->private;

	(void)parent_rate;
	test->rate = rate;
	return 0;
}

static const clk_ops handoff_test_source_ops = {
	.recalc_rate = handoff_test_source_rate,
};

static const clk_ops handoff_test_leaf_ops = {
	.recalc_rate = handoff_test_rate,
	.set_rate = handoff_test_set_rate,
};

static int handoff_binding_count(of_node *node)
{
	return of_is_compatible(node, "test,clock-handoff") ? 1 : -ENOENT;
}

static int handoff_binding_resolve(of_node *node, const char *name, unsigned int index,
				   of_phandle_args *args)
{
	if (name || index)
		return ENOENT;
	return of_parse_phandle_with_args(node, "test,clocks", "#clock-cells", 0, args);
}

static struct clk_firmware_binding handoff_binding = {
	.count = handoff_binding_count, .resolve = handoff_binding_resolve,
};

static int clock_handoff_selftest(void)
{
	struct clock_handoff_test *test;
	clk_hw *hws[2];
	clk borrowed;
	fdt32_t spec[] = { cpu_to_fdt32(1), cpu_to_fdt32(0) };
	int supplier, consumer, other, r = EIO, cleanup;

	test = zalloc(sizeof(*test));
	if (!test)
		return ENOMEM;
	test->tree = malloc(2048);
	if (!test->tree) {
		free(test);
		return ENOMEM;
	}
#define check(expr) do { \
	if (!(expr)) { \
		log_error("failed: %s", #expr); \
		goto out; \
	} \
} while (0)
	check(!fdt_create_empty_tree(test->tree, 2048));
	other = fdt_add_subnode(test->tree, 0, "other");
	check(other >= 0);
	check(!fdt_setprop(test->tree, other, "test,clocks", spec, sizeof(spec)));
	check(!fdt_setprop_string(test->tree, other, "compatible", "test,clock-handoff"));
	supplier = fdt_add_subnode(test->tree, 0, "clock-provider");
	check(supplier >= 0);
	check(!fdt_setprop_u32(test->tree, supplier, "#clock-cells", 1));
	check(!fdt_setprop_u32(test->tree, supplier, "phandle", 1));
	consumer = fdt_add_subnode(test->tree, 0, "console");
	check(consumer >= 0);
	check(!fdt_setprop(test->tree, consumer, "test,clocks", spec, sizeof(spec)));
	check(!fdt_setprop_string(test->tree, consumer, "compatible", "test,clock-handoff"));
	r = clk_firmware_binding_register(&handoff_binding);
	check(!r || r == EEXIST);
	r = EIO;
	supplier = of_path_offset(test->tree, "/clock-provider");
	consumer = of_path_offset(test->tree, "/console");
	other = of_path_offset(test->tree, "/other");
	check(supplier >= 0 && consumer >= 0 && other >= 0);
	strlcpy(test->supplier.id, "clock-handoff-supplier",
		sizeof(test->supplier.id));
	test->supplier.status = DEVICE_STARTED;
	test->supplier.of = (of_node) { .fdt = &test->tree, .node = supplier };
	test->consumer.status = DEVICE_STARTED;
	test->consumer.features.early = true;
	test->consumer.features.logger = true;
	test->consumer.of = (of_node) { .fdt = &test->tree, .node = consumer };
	test->source = (clk_hw){
		.name = "test-handoff-source",
		.ops = &handoff_test_source_ops,
	};
	test->parent = &test->source;
	test->rate = 6000000;
	test->leaf = (clk_hw){
		.name = "test-handoff-leaf",
		.ops = &handoff_test_leaf_ops,
		.parents = &test->parent,
		.num_parents = 1,
		.private = test,
	};
	test->slot = &test->leaf;
	test->provider = (clk_provider){
		.dev = &test->supplier,
		.of_fdt = test->tree,
		.of_node = supplier,
		.of_node_valid = true,
		.clocks = &test->slot,
		.num_clocks = 1,
		.clock_cells = 1,
	};
	hws[0] = &test->source;
	hws[1] = &test->leaf;
	check(!clk_hw_register(hws[0]));
	test->registered++;
	check(!clk_hw_register(hws[1]));
	test->registered++;
	check(!clk_boot_handoff_register(&test->consumer));
	check(!clk_provider_boot_handoff(&test->provider));
	check(!clk_provider_register(&test->provider));
	test->handle = clk_get_index(&test->consumer, 0);
	check(test->handle);
	check(clk_boot_handoff_complete(&test->consumer) == EBUSY);
	check(clk_set_rate(test->handle, 12000000) == EBUSY);
	check(clk_set_parent(test->handle, &test->source) == EBUSY);
	check(!clk_set_rate(test->handle, 6000000));
	check(!clk_prepare_enable(test->handle));
	check(!clk_boot_handoff_complete(&test->consumer));
	check(!clk_set_rate(test->handle, 12000000));
	check(clk_get_rate(test->handle) == 12000000);
	clk_disable_unprepare(test->handle);

	check(!clk_boot_handoff_register(&test->consumer));
	check(!clk_provider_boot_handoff(&test->provider));
	check(!clk_prepare_enable(test->handle));
	borrowed = (clk){ .hw = &test->leaf };
	clk_disable_unprepare(&borrowed);
	check(test->leaf.enable_count == 1 && test->leaf.prepare_count == 1);
	check(test->handle->enable_count == 1 && test->handle->prepare_count == 1);
	check(!borrowed.enable_count && !borrowed.prepare_count);
	check(!clk_boot_handoff_complete(&test->consumer));
	check(!clk_set_rate(test->handle, 6000000));
	clk_disable_unprepare(test->handle);

	test->consumer.driver = &display_driver;
	test->other.status = DEVICE_STARTED;
	test->other.features.early = true;
	test->other.features.console = true;
	test->other.of = (of_node) { .fdt = &test->tree, .node = other };
	test->other.driver = &generic_driver;
	check(!clk_boot_handoff_register(&test->consumer));
	check(!clk_boot_handoff_register(&test->other));
	check(!clk_provider_boot_handoff(&test->provider));
	check(clk_hw_boot_protected(&test->leaf));
	clk_boot_handoff_cancel_type(DRIVER_DISPLAY);
	check(clk_hw_boot_protected(&test->leaf));
	check(clk_set_rate(test->handle, 12000000) == EBUSY);
	clk_boot_handoff_cancel(&test->other);
	check(!clk_hw_boot_protected(&test->leaf));
	check(!clk_set_rate(test->handle, 12000000));
	r = 0;
out:
	clk_boot_handoff_cancel(&test->consumer);
	clk_boot_handoff_cancel(&test->other);
	for (unsigned int i = test->registered; i > 0; i--) {
		borrowed = (clk){ .hw = hws[i - 1] };
		while (borrowed.hw->enable_count)
			clk_disable(&borrowed);
		while (borrowed.hw->prepare_count)
			clk_unprepare(&borrowed);
	}
	clk_put(test->handle);
	if (test->provider.registered) {
		cleanup = clk_provider_unregister(&test->provider);
		if (cleanup)
			return cleanup;
	}
	cleanup = clk_hw_bulk_unregister(hws, test->registered);
	if (cleanup)
		return cleanup;
	free(test->tree);
	free(test);
	return r;
#undef check
}

REGISTER_DRIVER_SELFTEST(clock_handoff, "clock-handoff", "clock handoff self test",
			 clock_handoff_selftest, SELFTEST_DEFAULT);
