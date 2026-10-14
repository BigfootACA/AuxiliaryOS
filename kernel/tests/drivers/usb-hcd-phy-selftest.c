// SPDX-License-Identifier: LGPL-3.0-or-later
/* Private firmware describes only a RAM PHY, with no hardware suppliers. */

#define TAG "hcd-phy-test"
#include <libfdt.h>
#include "../../drivers/usb/host/hcd-platform.h"
#include <kernel/tests/selftest.h>

struct hcd_phy_fixture {
	uint64_t storage[512];
	fdt tree;
	device owner, consumer;
	phy lane;
	phy *lanes[1];
	phy_provider provider;
	usb_hcd_resources resources;
	unsigned int inits, unpowers;
	int init_error, power_error, exit_error, off_error;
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

	return fixture->exit_error;
}

static int fixture_off(phy *lane)
{
	struct hcd_phy_fixture *fixture = lane->private;

	fixture->unpowers++;
	return fixture->off_error;
}

static const phy_ops fixture_ops = {
	.init = fixture_init,
	.power_on = fixture_on,
	.exit_checked = fixture_exit,
	.power_off_checked = fixture_off,
};

static int prepare_fixture(struct hcd_phy_fixture *fixture)
{
	int node;

	fixture->tree = fixture->storage;
	if (fdt_create_empty_tree(fixture->tree, sizeof(fixture->storage)) ||
	    fdt_add_subnode(fixture->tree, 0, "provider") < 0 ||
	    fdt_add_subnode(fixture->tree, 0, "consumer") < 0)
		return EIO;
	node = fdt_path_offset(fixture->tree, "/provider");
	if (fdt_setprop_u32(fixture->tree, node, "phandle", 1) ||
	    fdt_setprop_u32(fixture->tree, node, "#phy-cells", 0))
		return EIO;
	node = fdt_path_offset(fixture->tree, "/consumer");
	if (fdt_setprop_u32(fixture->tree, node, "phys", 1) ||
	    fdt_setprop_string(fixture->tree, node, "phy-names", "usb"))
		return EIO;
	fixture->owner.of = (of_node) {
		.fdt = &fixture->tree,
		.node = fdt_path_offset(fixture->tree, "/provider"),
	};
	fixture->consumer.of = (of_node) {
		.fdt = &fixture->tree,
		.node = fdt_path_offset(fixture->tree, "/consumer"),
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
	return phy_provider_register(&fixture->provider);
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
	test_release(fixture);
	test_prepare_failure(fixture);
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
