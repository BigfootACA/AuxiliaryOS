// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-mdss-test"
#include <defines.h>
#include <errno.h>
#include <libfdt.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/driver.h>
#include <kernel/core/fdt.h>
#include <kernel/core/irq.h>
#include <kernel/core/log.h>
#include <kernel/power/power_domain.h>
#include <kernel/tests/selftest.h>

#define MDSS_TEST_PARENT 77U
#define MDSS_TEST_STATUS (0x10U / sizeof(uint32_t))

struct mdss_fixture;

struct mdss_child {
	struct mdss_fixture *fixture;
	unsigned int bit, hits;
	bool registered;
	bool consumed;
};

struct mdss_fixture {
	device dev;
	device_mem resource;
	const driver *driver;
	irq_chip root_chip;
	irq_domain *root, *children;
	struct mdss_child child[2];
	unsigned int parent, child_irq[2], masks, eois;
	bool probed;
	fdt tree;
	uint32_t storage[1024];
	uint32_t regs[0x200 / sizeof(uint32_t)];
};

static struct mdss_fixture *retained;
static unsigned int passed, failed;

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

static void parent_mask(irq_data *data)
{
	struct mdss_fixture *fixture = data->chip_data;

	fixture->masks++;
}

static void parent_eoi(irq_data *data, uint64_t token)
{
	struct mdss_fixture *fixture = data->chip_data;

	(void)token;
	fixture->eois++;
}

static bool child_irq(unsigned int irq, void *private)
{
	struct mdss_child *child = private;

	(void)irq;
	child->hits++;
	child->fixture->regs[MDSS_TEST_STATUS] &= ~BIT(child->bit);
	/* Model a poller that already consumed the device status. */
	if (child->consumed) {
		child->consumed = false;
		return false;
	}
	return true;
}

static int fixture_tree(struct mdss_fixture *fixture, const char *compatible)
{
	fdt tree = fixture->storage;
	int node;

	if (fdt_create_empty_tree(tree, sizeof(fixture->storage)) ||
	    fdt_add_subnode(tree, 0, "display-controller") < 0)
		return EIO;
	node = fdt_add_subnode(tree, 0, "interrupt-controller");
	if (node < 0 || fdt_setprop_u32(tree, node, "#interrupt-cells", 1) ||
	    fdt_setprop_u32(tree, node, "phandle", 0x100))
		return EIO;
	node = fdt_path_offset(tree, "/display-controller");
	if (node < 0 || fdt_setprop_string(tree, node, "compatible", compatible) ||
	    fdt_setprop_u32(tree, node, "interrupt-parent", 0x100) ||
	    fdt_setprop_u32(tree, node, "interrupts", MDSS_TEST_PARENT) ||
	    fdt_setprop_u32(tree, node, "#power-domain-cells", 0) ||
	    fdt_setprop_u32(tree, node, "phandle", 0x200))
		return EIO;
	node = fdt_add_subnode(tree, node, "rotator");
	if (node < 0 || fdt_setprop_u32(tree, node, "power-domains", 0x200))
		return EIO;
	fixture->tree = tree;
	fixture->dev.of.fdt = &fixture->tree;
	fixture->dev.of.node = fdt_path_offset(tree, "/display-controller");
	return 0;
}

static int fixture_stop(struct mdss_fixture *fixture)
{
	int error;

	for (unsigned int i = 0; i < ARRAY_SIZE(fixture->child); i++) {
		if (!fixture->child[i].registered)
			continue;
		error = irq_unregister_handler(fixture->child_irq[i], child_irq,
					       &fixture->child[i]);
		if (error)
			return error;
		fixture->child[i].registered = false;
	}
	if (fixture->probed || fixture->dev.remove_pending) {
		error = fixture->driver->remove(&fixture->dev);
		if (error)
			return error;
		fixture->probed = false;
		fixture->dev.remove_pending = false;
	}
	return 0;
}

static int fixture_cleanup(struct mdss_fixture *fixture)
{
	int error = fixture_stop(fixture);

	if (error)
		return error;
	if (fixture->root) {
		error = irq_domain_dispose_mappings(fixture->root);
		if (!error)
			error = irq_domain_remove(fixture->root);
		if (error)
			return error;
		fixture->root = NULL;
	}
	return 0;
}

static int mdss_cascade_case(const char *compatible)
{
	struct mdss_fixture *fixture = zalloc(sizeof(*fixture));
	unsigned int before;
	int error = EIO, cleanup, node;

#define require(condition, message) do { \
	if (!check(condition, message)) \
		goto out; \
} while (0)
	if (!fixture)
		return ENOMEM;
	memcpy(fixture->dev.id, "mdss-irq-fixture", sizeof("mdss-irq-fixture"));
	fixture->dev.status = DEVICE_PROBING;
	require(!fixture_tree(fixture, compatible), "build a private MDSS interrupt tree");
	fixture->driver = driver_find_by_compatible(compatible, strlen(compatible),
						  &fixture->dev.of.match);
	require(fixture->driver && fixture->driver->probe && fixture->driver->remove,
		"resolve the real MDSS driver for this binding");
	fixture->dev.driver = fixture->driver;
	fixture->dev.data = zalloc(fixture->driver->data_size);
	require(fixture->dev.data, "allocate the real MDSS driver state");
	fixture->resource = (device_mem) {
		.base = (uintptr_t)fixture->regs, .length = sizeof(fixture->regs),
	};
	fixture->dev.res = &fixture->resource;
	fixture->root_chip = (irq_chip) {
		.name = "mdss-test-parent", .disable = parent_mask, .eoi = parent_eoi,
	};
	node = fdt_path_offset(fixture->tree, "/interrupt-controller");
	fixture->root = irq_domain_create("mdss-test-parent", fixture->tree, node, 128,
					  &fixture->root_chip, NULL, fixture, NULL, 0);
	require(fixture->root, "register a private parent interrupt domain");
	require(!fixture->driver->probe(&fixture->dev), "probe MDSS against RAM registers");
	fixture->probed = true;
	{
		device consumer = {0};
		power_domain_handle *domain;

		consumer.of.fdt = &fixture->tree;
		consumer.of.node = fdt_path_offset(fixture->tree,
						   "/display-controller/rotator");
		domain = power_domain_get_index(&consumer, 0);
		require(domain, "publish the MDSS power domain");
		require(!power_domain_power_on(domain),
			"power on a consumer of the MDSS power domain");
		power_domain_put(domain);
	}
	fixture->parent = irq_find_mapping(fixture->root, MDSS_TEST_PARENT);
	fixture->children = irq_domain_find(fixture->tree, fixture->dev.of.node);
	require(fixture->parent != IRQ_SPURIOUS && fixture->children,
		"publish the parent action and MDSS child mappings");
	for (unsigned int i = 0; i < ARRAY_SIZE(fixture->child); i++) {
		fixture->child[i].fixture = fixture;
		fixture->child[i].bit = 2 + i * 3;
		fixture->child_irq[i] = irq_find_mapping(fixture->children, fixture->child[i].bit);
		require(fixture->child_irq[i] != IRQ_SPURIOUS &&
			!irq_register(fixture->child_irq[i], child_irq,
				      &fixture->child[i], "mdss-child"),
			"register a local child that deasserts its pending status");
		fixture->child[i].registered = true;
		irq_enable(fixture->child_irq[i]);
	}
	fixture->regs[MDSS_TEST_STATUS] = BIT(2) | BIT(5);
	require(irq_dispatch_domain(fixture->root, MDSS_TEST_PARENT, MDSS_TEST_PARENT) &&
		fixture->child[0].hits == 1 && fixture->child[1].hits == 1 &&
		!fixture->regs[MDSS_TEST_STATUS] && fixture->eois == 1 && !fixture->masks,
		"dispatch and clear both child sources while acknowledging the parent once");
	for (unsigned int i = 0; i < 3; i++)
		require(irq_dispatch_domain(fixture->root, MDSS_TEST_PARENT, MDSS_TEST_PARENT) &&
			fixture->child[0].hits == 1 && fixture->child[1].hits == 1 &&
			fixture->eois == i + 2 && !fixture->masks,
			"claim a cleared-status follow-up without masking or redispatching children");
	fixture->regs[MDSS_TEST_STATUS] = BIT(5);
	require(irq_dispatch_domain(fixture->root, MDSS_TEST_PARENT, MDSS_TEST_PARENT) &&
		fixture->child[1].hits == 2 && fixture->eois == 5 && !fixture->masks,
		"service the next real child interrupt after empty parent deliveries");
	fixture->child[0].consumed = true;
	fixture->regs[MDSS_TEST_STATUS] = BIT(2);
	require(irq_dispatch_domain(fixture->root, MDSS_TEST_PARENT, MDSS_TEST_PARENT) &&
		fixture->child[0].hits == 2 && !fixture->masks,
		"tolerate one child delivery whose status a poller already consumed");
	fixture->regs[MDSS_TEST_STATUS] = BIT(2);
	require(irq_dispatch_domain(fixture->root, MDSS_TEST_PARENT, MDSS_TEST_PARENT) &&
		fixture->child[0].hits == 3 && !fixture->masks,
		"keep delivering a child after an isolated unclaimed interrupt");
	irq_disable(fixture->child_irq[0]);
	fixture->regs[MDSS_TEST_STATUS] = BIT(2);
	require(!irq_dispatch_domain(fixture->root, MDSS_TEST_PARENT, MDSS_TEST_PARENT) &&
		fixture->child[0].hits == 3 && !fixture->masks,
		"leave a masked child undispatched and report only the parent miss");
	fixture->regs[MDSS_TEST_STATUS] = 0;
	irq_enable(fixture->child_irq[0]);
	before = fixture->masks;
	require(!fixture_stop(fixture) && fixture->masks == before + 1 &&
		!irq_domain_find(fixture->tree, fixture->dev.of.node),
		"remove the exact parent action and mask its line during teardown");
	before = fixture->masks;
	require(!fixture_cleanup(fixture) && fixture->masks == before + 1,
		"dispose the quiesced parent mapping with exactly one final mask");
	error = 0;
out:
	cleanup = fixture_cleanup(fixture);
	check(!cleanup, "retire every child action, parent action and private domain");
	if (cleanup) {
		retained = fixture;
		return cleanup;
	}
	free(fixture->dev.data);
	free(fixture);
	return error;
#undef require
}

static int qcom_mdss_selftest(void)
{
	int error;

	if (retained)
		return EBUSY;
	passed = failed = 0;
	error = mdss_cascade_case("qcom,sm8750-mdss");
	if (!error)
		error = mdss_cascade_case("qcom,mdss");
	log_info("MDSS cascade self test done: %u passed, %u failed", passed, failed);
	return error ?: (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(qcom_mdss, "qcom-mdss", "MDSS chained-parent IRQ ownership",
			 qcom_mdss_selftest, SELFTEST_DEFAULT);
