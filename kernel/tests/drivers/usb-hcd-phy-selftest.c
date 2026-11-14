// SPDX-License-Identifier: LGPL-3.0-or-later
/* Private firmware describes only a RAM PHY, with no hardware suppliers. */

#define TAG "hcd-phy-test"
#include <libfdt.h>
#include <kernel/core/of.h>
#include "../../drivers/usb/host/hcd-platform.h"
#include <kernel/tests/selftest.h>

struct hcd_phy_fixture {
	uint64_t storage[512];
	fdt tree;
	device owner, owner2, consumer;
	phy lane;
	phy lane2;
	phy *lanes[1];
	phy *lanes2[1];
	phy_provider provider;
	phy_provider provider2;
	reset_controller reset;
	unsigned int asserts, deasserts;
	usb_hcd_resources resources;
	unsigned int inits, unpowers;
	unsigned int inits2, unpowers2;
	unsigned int release_events, release_order[8];
	int init_error, power_error, exit_error, off_error;
	int init_error2, power_error2, exit_error2, off_error2;
};

static struct hcd_phy_fixture *retained;
static unsigned int passed, failed;
static const char *const names[] = { "usb", "usb" };

static void check(bool success, const char *description)
{
	if (success)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", description);
	}
}

static int fixture_init(phy *lane)
{
	struct hcd_phy_fixture *fixture = lane->private;

	fixture->inits++;
	if (fixture->init_error)
		(void)phy_mark_cleanup_pending(lane, PHY_CLEANUP_INIT);
	return fixture->init_error;
}

static int fixture_on(phy *lane)
{
	struct hcd_phy_fixture *fixture = lane->private;

	if (fixture->power_error)
		(void)phy_mark_cleanup_pending(lane, PHY_CLEANUP_POWER);
	return fixture->power_error;
}

static int fixture_exit(phy *lane)
{
	struct hcd_phy_fixture *fixture = lane->private;

	if (fixture->release_events < ARRAY_SIZE(fixture->release_order))
		fixture->release_order[fixture->release_events++] = 1;
	return fixture->exit_error;
}

static int fixture_off(phy *lane)
{
	struct hcd_phy_fixture *fixture = lane->private;

	fixture->unpowers++;
	if (fixture->release_events < ARRAY_SIZE(fixture->release_order))
		fixture->release_order[fixture->release_events++] = 1;
	return fixture->off_error;
}

static int fixture2_init(phy *lane)
{
	struct hcd_phy_fixture *fixture = lane->private;

	fixture->inits2++;
	if (fixture->init_error2)
		(void)phy_mark_cleanup_pending(lane, PHY_CLEANUP_INIT);
	return fixture->init_error2;
}

static int fixture2_on(phy *lane)
{
	struct hcd_phy_fixture *fixture = lane->private;

	if (fixture->power_error2)
		(void)phy_mark_cleanup_pending(lane, PHY_CLEANUP_POWER);
	return fixture->power_error2;
}

static int fixture2_exit(phy *lane)
{
	struct hcd_phy_fixture *fixture = lane->private;

	if (fixture->release_events < ARRAY_SIZE(fixture->release_order))
		fixture->release_order[fixture->release_events++] = 2;
	return fixture->exit_error2;
}

static int fixture2_off(phy *lane)
{
	struct hcd_phy_fixture *fixture = lane->private;

	fixture->unpowers2++;
	if (fixture->release_events < ARRAY_SIZE(fixture->release_order))
		fixture->release_order[fixture->release_events++] = 2;
	return fixture->off_error2;
}

static const phy_ops fixture_ops = {
	.init = fixture_init,
	.power_on = fixture_on,
	.exit_checked = fixture_exit,
	.power_off_checked = fixture_off,
};

static const phy_ops fixture_ops2 = {
	.init = fixture2_init,
	.power_on = fixture2_on,
	.exit_checked = fixture2_exit,
	.power_off_checked = fixture2_off,
};

static int fixture_assert(reset_controller *controller, uint32_t id)
{
	struct hcd_phy_fixture *fixture = controller->private;

	(void)id;
	fixture->asserts++;
	return 0;
}

static int fixture_deassert(reset_controller *controller, uint32_t id)
{
	struct hcd_phy_fixture *fixture = controller->private;

	(void)id;
	fixture->deasserts++;
	return 0;
}

static const reset_controller_ops reset_ops = {
	.assert_reset = fixture_assert,
	.deassert_reset = fixture_deassert,
};

static int prepare_fixture(struct hcd_phy_fixture *fixture)
{
	const fdt32_t phys[] = {
		cpu_to_fdt32(1), cpu_to_fdt32(3), cpu_to_fdt32(2)
	};
	const fdt32_t resets[] = { cpu_to_fdt32(1), cpu_to_fdt32(0) };
	static const char phy_names[] = "usb\0second\0late";
	int node, r;

	fixture->tree = fixture->storage;
	if (fdt_create_empty_tree(fixture->tree, sizeof(fixture->storage)) ||
	    fdt_add_subnode(fixture->tree, 0, "late") < 0 ||
	    fdt_add_subnode(fixture->tree, 0, "second") < 0 ||
	    fdt_add_subnode(fixture->tree, 0, "provider") < 0 ||
	    fdt_add_subnode(fixture->tree, 0, "consumer") < 0)
		return EIO;
	node = of_path_offset(fixture->tree, "/provider");
	if (fdt_setprop_u32(fixture->tree, node, "phandle", 1) ||
	    fdt_setprop_u32(fixture->tree, node, "#phy-cells", 0) ||
	    fdt_setprop_u32(fixture->tree, node, "#reset-cells", 1))
		return EIO;
	node = of_path_offset(fixture->tree, "/late");
	if (fdt_setprop_u32(fixture->tree, node, "phandle", 2) ||
	    fdt_setprop_u32(fixture->tree, node, "#phy-cells", 0))
		return EIO;
	node = of_path_offset(fixture->tree, "/second");
	if (fdt_setprop_u32(fixture->tree, node, "phandle", 3) ||
	    fdt_setprop_u32(fixture->tree, node, "#phy-cells", 0))
		return EIO;
	node = of_path_offset(fixture->tree, "/consumer");
	if (fdt_setprop(fixture->tree, node, "phys", phys, sizeof(phys)) ||
	    fdt_setprop(fixture->tree, node, "resets", resets, sizeof(resets)) ||
	    fdt_setprop(fixture->tree, node, "phy-names", phy_names, sizeof(phy_names)))
		return EIO;
	fixture->owner.of = (of_node) {
		.fdt = &fixture->tree,
		.node = of_path_offset(fixture->tree, "/provider"),
	};
	fixture->consumer.of = (of_node) {
		.fdt = &fixture->tree,
		.node = of_path_offset(fixture->tree, "/consumer"),
	};
	fixture->owner.status = DEVICE_STARTED;
	fixture->consumer.status = DEVICE_PROBING;
	fixture->lane.ops = &fixture_ops;
	fixture->lane.private = fixture;
	fixture->lane.of_node_valid = true;
	fixture->lane.of_node = fixture->owner.of.node;
	fixture->lanes[0] = &fixture->lane;
	fixture->provider.dev = &fixture->owner;
	fixture->provider.phys = fixture->lanes;
	fixture->provider.count = 1;
	r = phy_provider_register(&fixture->provider);

	if (r)
		return r;
	fixture->owner2.of = (of_node) {
		.fdt = &fixture->tree,
		.node = of_path_offset(fixture->tree, "/second"),
	};
	fixture->owner2.status = DEVICE_STARTED;
	fixture->lane2.ops = &fixture_ops2;
	fixture->lane2.private = fixture;
	fixture->lane2.of_node_valid = true;
	fixture->lane2.of_node = fixture->owner2.of.node;
	fixture->lanes2[0] = &fixture->lane2;
	fixture->provider2.dev = &fixture->owner2;
	fixture->provider2.phys = fixture->lanes2;
	fixture->provider2.count = 1;
	r = phy_provider_register(&fixture->provider2);
	if (r) {
		(void)phy_provider_unregister(&fixture->provider);
		return r;
	}
	fixture->reset = (reset_controller) {
		.dev = &fixture->owner, .ops = &reset_ops, .count = 1,
		.private = fixture, .of_fdt = fixture->tree,
		.of_node = fixture->owner.of.node, .of_node_valid = true,
	};
	r = reset_controller_register(&fixture->reset);
	if (r) {
		(void)phy_provider_unregister(&fixture->provider2);
		(void)phy_provider_unregister(&fixture->provider);
	}
	return r;
}

static void test_release(struct hcd_phy_fixture *fixture)
{
	usb_hcd_resources *resources = &fixture->resources;
	phy *lane = &fixture->lane;
	unsigned int inits, unpowers;

	check(!usb_hcd_resources_prepare(&fixture->consumer, resources, names, 1) &&
	      resources->dev == &fixture->consumer && resources->phy_count == 1 &&
	      resources->phys[0] == lane && lane->get_count == 1 &&
	      lane->init_count == 1 && lane->power_count == 1,
	      "prepare retains an initialized powered PHY connection");
	inits = fixture->inits;
	check(usb_hcd_resources_prepare(&fixture->consumer, resources, names, 1) == EBUSY &&
	      fixture->inits == inits && lane->get_count == 1,
	      "a second prepare cannot overwrite an owned resource record");
	fixture->off_error = EIO;
	check(usb_hcd_resources_release_checked(resources) == EIO &&
	      resources->releasing && resources->dev == &fixture->consumer &&
	      lane->get_count == 1 && lane->power_count == 1,
	      "failed power cleanup retains the record and its PHY reference");
	check(usb_hcd_resources_set_mode(resources, PHY_MODE_USB_HOST) == EBUSY &&
	      usb_hcd_resources_set_vbus(resources, false) == EBUSY,
	      "a partially released record rejects new controller work");
	fixture->off_error = 0;
	fixture->exit_error = ETIMEDOUT;
	check(usb_hcd_resources_release_checked(resources) == ETIMEDOUT &&
	      !lane->power_count && lane->init_count == 1 && lane->get_count == 1,
	      "failed exit preserves the remaining initialization and connection");
	unpowers = fixture->unpowers;
	check(usb_hcd_resources_release_checked(resources) == ETIMEDOUT &&
	      fixture->unpowers == unpowers,
	      "cleanup retry skips the already released power stage");
	fixture->exit_error = 0;
	check(!usb_hcd_resources_release_checked(resources) && !resources->dev &&
	      !resources->phys && !resources->phy_stages && !lane->get_count &&
	      !lane->init_count && !lane->power_count,
	      "successful cleanup retry releases every owned stage");
	check(!usb_hcd_resources_release_checked(resources),
	      "a fully released record permits repeated cleanup");
	inits = fixture->inits;
	check(!usb_hcd_resources_prepare(&fixture->consumer, resources, names, 2) &&
	      resources->phy_count == 2 && lane->get_count == 2 &&
	      lane->init_count == 2 && lane->power_count == 2 && fixture->inits == inits + 1,
	      "duplicate lane entries retain independent references");
	check(!usb_hcd_resources_release_checked(resources) && !lane->get_count &&
	      !lane->init_count && !lane->power_count,
	      "reverse cleanup balances duplicate lane entries");
}

static void test_prepare_failure(struct hcd_phy_fixture *fixture)
{
	usb_hcd_resources *resources = &fixture->resources;
	phy *lane = &fixture->lane;
	phy **saved;

	fixture->init_error = EIO;
	fixture->exit_error = EREMOTEIO;
	check(usb_hcd_resources_prepare(&fixture->consumer, resources, names, 1) == EREMOTEIO &&
	      fixture->consumer.remove_pending && resources->dev == &fixture->consumer &&
	      resources->releasing && lane->get_count == 1 && !lane->init_count &&
	      phy_cleanup_pending(lane, PHY_CLEANUP_INIT),
	      "failed prepare returns cleanup error and preserves count-zero rollback");
	saved = resources->phys;
	check(usb_hcd_resources_prepare(&fixture->consumer, resources, names, 1) == EBUSY &&
	      resources->phys == saved && lane->get_count == 1,
	      "pending preparation cannot be overwritten by a probe retry");
	fixture->exit_error = fixture->init_error = 0;
	check(!usb_hcd_resources_release_checked(resources) && !resources->dev &&
	      !lane->get_count && !phy_cleanup_pending(lane, PHY_CLEANUP_INIT),
	      "count-zero init rollback releases after dependency repair");
	fixture->consumer.remove_pending = false;
	fixture->power_error = EIO;
	fixture->off_error = EREMOTEIO;
	check(usb_hcd_resources_prepare(&fixture->consumer, resources, names, 1) == EREMOTEIO &&
	      resources->dev == &fixture->consumer && lane->get_count == 1 &&
	      lane->init_count == 1 && !lane->power_count &&
	      phy_cleanup_pending(lane, PHY_CLEANUP_POWER),
	      "failed power preparation retains its cleanup stage");
	fixture->off_error = fixture->power_error = 0;
	fixture->exit_error = ETIMEDOUT;
	check(usb_hcd_resources_release_checked(resources) == ETIMEDOUT &&
	      !phy_cleanup_pending(lane, PHY_CLEANUP_POWER) && lane->init_count == 1,
	      "power rollback may finish before initialization cleanup");
	fixture->exit_error = 0;
	check(!usb_hcd_resources_release_checked(resources) && !resources->dev &&
	      !lane->get_count && !lane->init_count && !lane->power_count,
	      "failed power preparation eventually releases all resources");
}

static void test_deferred_supplier(struct hcd_phy_fixture *fixture)
{
	const char *const late_names[] = { "usb", "late" };
	unsigned int asserts = fixture->asserts, deasserts = fixture->deasserts;
	unsigned int inits = fixture->inits;

	fixture->consumer.probe_running = true;
	check(usb_hcd_resources_prepare(&fixture->consumer, &fixture->resources,
				       late_names, ARRAY_SIZE(late_names)) == EPROBE_DEFER,
	      "a declared PHY without a published provider defers preparation");
	check(fixture->consumer.defer_reason &&
	      !strcmp(fixture->consumer.defer_reason, "phys") &&
	      of_node_get_fdt(&fixture->consumer.defer_node) == fixture->tree &&
	      fixture->consumer.defer_node.node == of_path_offset(fixture->tree, "/late"),
	      "deferred PHY discovery records its actual firmware supplier");
	fixture->consumer.probe_running = false;
	check(fixture->asserts == asserts && fixture->deasserts == deasserts &&
	      fixture->inits == inits,
	      "deferred PHY discovery leaves controller reset and earlier PHYs untouched");
	check(!fixture->resources.dev && !fixture->lane.get_count &&
	      !fixture->lane.init_count && !fixture->lane.power_count &&
	      !fixture->consumer.remove_pending,
	      "supplier defer releases acquired PHY pins without retained hardware state");
}

static void test_last_phy_unwind(struct hcd_phy_fixture *fixture)
{
	const char *const two_names[] = { "usb", "second" };
	usb_hcd_resources *resources = &fixture->resources;
	unsigned int inits = fixture->inits;

	fixture->consumer.remove_pending = false;
	fixture->init_error2 = EIO;
	fixture->release_events = 0;
	check(usb_hcd_resources_prepare(&fixture->consumer, resources,
				       two_names, ARRAY_SIZE(two_names)) == EIO &&
	      !resources->dev && !resources->phys && !resources->phy_stages &&
	      fixture->inits == inits + 1 &&
	      !fixture->lane.get_count && !fixture->lane.init_count &&
	      !fixture->lane.power_count && !fixture->lane2.get_count &&
	      !fixture->lane2.init_count && !fixture->lane2.power_count,
	      "a failing last PHY unwinds every earlier PHY stage");
	check(fixture->release_events == 3 &&
	      fixture->release_order[0] == 2 &&
	      fixture->release_order[1] == 1 &&
	      fixture->release_order[2] == 1,
	      "unwind releases the failing PHY before the earlier PHY in reverse order");
	fixture->init_error2 = 0;
}

static int hcd_phy_selftest(void)
{
	struct hcd_phy_fixture *fixture;
	int r;

	if (retained)
		return EBUSY;
	fixture = zalloc(sizeof(*fixture));
	if (!fixture)
		return ENOMEM;
	passed = failed = 0;
	r = prepare_fixture(fixture);
	if (r) {
		free(fixture);
		return r;
	}
	test_deferred_supplier(fixture);
	test_release(fixture);
	test_prepare_failure(fixture);
	test_last_phy_unwind(fixture);
	r = reset_controller_unregister(&fixture->reset);
	if (!r)
		r = phy_provider_unregister(&fixture->provider2);
	if (!r)
		r = phy_provider_unregister(&fixture->provider);
	check(!r, "complete HCD cleanup releases the provider lifetime pin");
	if (r)
		retained = fixture;
	else
		free(fixture);
	log_info("USB HCD PHY self test done: %u passed, %u failed", passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(usb_hcd_phy, "hcd", "USB HCD PHY resource self test",
			 hcd_phy_selftest, SELFTEST_DEFAULT);
