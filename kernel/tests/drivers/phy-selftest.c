// SPDX-License-Identifier: LGPL-3.0-or-later
/* Exercise registered RAM providers without touching physical PHYs. */

#define TAG "phy-test"
#include <defines.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <libfdt.h>
#include <kernel/core/of-tree.h>
#include <kernel/soc/phy.h>
#include <kernel/tests/selftest.h>

struct phy_fixture {
	uint64_t storage[512];
	fdt tree;
	device owner, consumer, other;
	phy lane;
	phy *lanes[1];
	phy_provider provider;
	unsigned int inits, exits, powers, unpowers, modes, configs;
	int init_error, power_error, exit_error, off_error;
	int callback_unregister;
	bool pending_init, pending_power;
};

static struct phy_fixture *retained;
static unsigned int passed, failed;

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
	struct phy_fixture *fixture = lane->private;

	fixture->inits++;
	fixture->callback_unregister = phy_provider_unregister(&fixture->provider);
	if (fixture->pending_init)
		(void)phy_mark_cleanup_pending(lane, PHY_CLEANUP_INIT);
	return fixture->init_error;
}

static int fixture_exit(phy *lane)
{
	struct phy_fixture *fixture = lane->private;

	fixture->exits++;
	return fixture->exit_error;
}

static int fixture_on(phy *lane)
{
	struct phy_fixture *fixture = lane->private;

	fixture->powers++;
	if (fixture->pending_power)
		(void)phy_mark_cleanup_pending(lane, PHY_CLEANUP_POWER);
	return fixture->power_error;
}

static int fixture_off(phy *lane)
{
	struct phy_fixture *fixture = lane->private;

	fixture->unpowers++;
	return fixture->off_error;
}

static int fixture_mode(phy *lane, phy_mode mode, unsigned int submode)
{
	struct phy_fixture *fixture = lane->private;

	(void)mode;
	(void)submode;
	fixture->modes++;
	return 0;
}

static int fixture_configure(phy *lane, const void *options)
{
	struct phy_fixture *fixture = lane->private;

	(void)options;
	fixture->configs++;
	return 0;
}

static const phy_ops fixture_ops = {
	.init = fixture_init,
	.power_on = fixture_on,
	.exit_checked = fixture_exit,
	.power_off_checked = fixture_off,
	.set_mode = fixture_mode,
	.configure = fixture_configure,
};

static int prepare_fixture(struct phy_fixture *fixture)
{
	int node;

	fixture->tree = fixture->storage;
	if (fdt_create_empty_tree(fixture->tree, sizeof(fixture->storage)) ||
	    fdt_add_subnode(fixture->tree, 0, "provider") < 0 ||
	    fdt_add_subnode(fixture->tree, 0, "consumer") < 0 ||
	    fdt_add_subnode(fixture->tree, 0, "other") < 0)
		return EIO;
	node = fdt_path_offset(fixture->tree, "/provider");
	if (fdt_setprop_u32(fixture->tree, node, "phandle", 1) ||
	    fdt_setprop_u32(fixture->tree, node, "#phy-cells", 0))
		return EIO;
	node = fdt_path_offset(fixture->tree, "/consumer");
	if (fdt_setprop_u32(fixture->tree, node, "phys", 1))
		return EIO;
	node = fdt_path_offset(fixture->tree, "/other");
	if (fdt_setprop_u32(fixture->tree, node, "phys", 1))
		return EIO;
	fixture->owner.of = (of_node) {
		.fdt = &fixture->tree,
		.node = fdt_path_offset(fixture->tree, "/provider"),
	};
	fixture->consumer.of = (of_node) {
		.fdt = &fixture->tree,
		.node = fdt_path_offset(fixture->tree, "/consumer"),
	};
	fixture->other.of = (of_node) {
		.fdt = &fixture->tree,
		.node = fdt_path_offset(fixture->tree, "/other"),
	};
	fixture->owner.status = DEVICE_PROBING;
	fixture->consumer.status = DEVICE_PROBING;
	fixture->other.status = DEVICE_PROBING;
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

static void test_owner(struct phy_fixture *fixture)
{
	phy *lane = &fixture->lane;
	unsigned int options = 1;

	errno = 0;
	spinlock_init(&fixture->consumer.lock);
	fixture->consumer.probe_running = true;
	check(!phy_get(&fixture->consumer, NULL) && errno == EPROBE_DEFER,
	      "an external consumer waits while its provider owner is probing");
	check(of_node_equal(&fixture->consumer.defer_node, &fixture->owner.of) &&
	      fixture->consumer.defer_reason &&
	      !strcmp(fixture->consumer.defer_reason, "phys"),
	      "a deferred consumer identifies its PHY supplier");
	fixture->consumer.probe_running = false;
	check(!phy_init(lane) && lane->init_count == 1 && !lane->get_count,
	      "a registered canonical owner may initialize during probe");
	check(fixture->callback_unregister == EBUSY && fixture->provider.registered,
	      "a callback pins its provider against unregister");
	check(!phy_set_mode(lane, PHY_MODE_USB_HOST, 0) && fixture->modes == 1,
	      "a probing canonical owner may set its mode");
	check(!phy_configure(lane, &options) && fixture->configs == 1,
	      "a probing canonical owner may configure its lane");
	check(!phy_power_on(lane) && lane->power_count == 1,
	      "a probing canonical owner may power its lane");
	check(phy_exit_checked(lane) == EBUSY && lane->init_count == 1,
	      "the last init reference remains while the lane is powered");
	check(phy_provider_unregister(&fixture->provider) == EBUSY,
	      "an active canonical lane retains its provider");
	check(!phy_power_off_checked(lane) && !phy_exit_checked(lane) &&
	      !lane->power_count && !lane->init_count,
	      "canonical cleanup balances the active lane");
}

static void test_missing_provider(struct phy_fixture *fixture)
{
	char path[64];

	check(!phy_provider_unregister(&fixture->provider),
	      "remove the provider before its consumer probes");
	fixture->consumer.defer_node = (of_node) {0};
	fixture->consumer.defer_reason = NULL;
	fixture->consumer.probe_running = true;
	errno = 0;
	check(!phy_get(&fixture->consumer, NULL) && errno == EPROBE_DEFER,
	      "a consumer defers when the referenced provider is absent");
	check(of_node_equal(&fixture->consumer.defer_node, &fixture->owner.of) &&
	      !of_node_full_name(&fixture->consumer.defer_node, path, sizeof(path)) &&
	      !strcmp(path, "/provider") && fixture->consumer.defer_reason &&
	      !strcmp(fixture->consumer.defer_reason, "phys"),
	      "an absent PHY is reported by its exact firmware path");
	fixture->consumer.probe_running = false;
	check(!phy_provider_register(&fixture->provider),
	      "restore the provider for the lifetime tests");
}

static phy *fixture_defer_xlate(phy_provider *provider, const uint32_t *args,
			       unsigned int count)
{
	(void)provider;
	(void)args;
	(void)count;
	errno = EPROBE_DEFER;
	return NULL;
}

static void test_xlate_defer(struct phy_fixture *fixture)
{
	fixture->consumer.defer_node = (of_node) {0};
	fixture->consumer.defer_reason = NULL;
	fixture->consumer.probe_running = true;
	fixture->lane.of_node_valid = false;
	fixture->provider.xlate = fixture_defer_xlate;
	errno = 0;
	check(!phy_get(&fixture->consumer, NULL) && errno == EPROBE_DEFER,
	      "a consumer defers when a present provider cannot translate the request");
	check(of_node_equal(&fixture->consumer.defer_node, &fixture->owner.of) &&
	      fixture->consumer.defer_reason &&
	      !strcmp(fixture->consumer.defer_reason, "phys"),
	      "a translation defer records the PHY supplier");
	fixture->provider.xlate = NULL;
	fixture->lane.of_node_valid = true;
	fixture->consumer.probe_running = false;
}

static void test_references(struct phy_fixture *fixture)
{
	phy *lane = &fixture->lane;
	unsigned int inits = fixture->inits, powers = fixture->powers;

	fixture->owner.status = DEVICE_STARTED;
	check(phy_get(&fixture->consumer, NULL) == lane && lane->get_count == 1,
	      "a ready provider publishes a counted consumer connection");
	check(phy_get(&fixture->consumer, NULL) == lane && lane->get_count == 2,
	      "the same consumer may retain another connection");
	errno = 0;
	check(!phy_get(&fixture->other, NULL) && errno == EBUSY &&
	      lane->get_count == 2 && lane->consumer == &fixture->consumer,
	      "a second consumer cannot replace the live consumer identity");
	check(!phy_init(lane) && !phy_init(lane) && lane->init_count == 2 &&
	      fixture->inits == inits + 1,
	      "nested init calls share one hardware activation");
	check(!phy_power_on(lane) && !phy_power_on(lane) && lane->power_count == 2 &&
	      fixture->powers == powers + 1,
	      "nested power references share one hardware activation");
	check(!phy_put_checked(lane) && lane->get_count == 1,
	      "a nonfinal connection may be released while the lane remains active");
	check(phy_put_checked(lane) == EBUSY && lane->get_count == 1,
	      "the last consumer connection cannot escape active ownership");
	check(!phy_exit_checked(lane) && lane->init_count == 1 && lane->power_count == 2,
	      "a nonfinal init reference may be released while powered");
	check(!phy_power_off_checked(lane) && !phy_power_off_checked(lane) &&
	      !phy_exit_checked(lane) && !phy_put_checked(lane) && !lane->consumer,
	      "nested cleanup releases the final consumer identity");
}

static void test_pending(struct phy_fixture *fixture)
{
	phy *lane = &fixture->lane;

	check(phy_get(&fixture->consumer, NULL) == lane, "acquire for init rollback");
	fixture->init_error = EIO;
	fixture->pending_init = true;
	check(phy_init(lane) == EIO && !lane->init_count &&
	      phy_cleanup_pending(lane, PHY_CLEANUP_INIT),
	      "failed init can retain cleanup without a successful init count");
	check(phy_put_checked(lane) == EBUSY && phy_init(lane) == EBUSY,
	      "pending rollback prevents release and reactivation");
	fixture->exit_error = EIO;
	check(phy_exit_checked(lane) == EIO &&
	      phy_cleanup_pending(lane, PHY_CLEANUP_INIT),
	      "failed cleanup retains its pending state");
	fixture->exit_error = fixture->init_error = 0;
	fixture->pending_init = false;
	check(!phy_exit_checked(lane) && !phy_cleanup_pending(lane, PHY_CLEANUP_INIT) &&
	      !phy_put_checked(lane), "init cleanup retry releases the connection");
	check(phy_get(&fixture->consumer, NULL) == lane && !phy_init(lane),
	      "acquire an initialized lane for power rollback");
	fixture->power_error = EIO;
	fixture->pending_power = true;
	check(phy_power_on(lane) == EIO && !lane->power_count &&
	      phy_cleanup_pending(lane, PHY_CLEANUP_POWER),
	      "failed power activation can retain cleanup without a power count");
	check(phy_exit_checked(lane) == EBUSY && lane->init_count == 1,
	      "power rollback retains the final initialization reference");
	fixture->off_error = EIO;
	check(phy_power_off_checked(lane) == EIO &&
	      phy_cleanup_pending(lane, PHY_CLEANUP_POWER),
	      "power cleanup failure remains retryable");
	fixture->off_error = fixture->power_error = 0;
	fixture->pending_power = false;
	check(!phy_power_off_checked(lane) && !phy_exit_checked(lane) &&
	      !phy_put_checked(lane), "power cleanup retry releases the connection");
}

static int phy_selftest(void)
{
	struct phy_fixture *fixture;
	phy *lane;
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
	lane = &fixture->lane;
	test_missing_provider(fixture);
	test_owner(fixture);
	test_references(fixture);
	test_xlate_defer(fixture);
	test_pending(fixture);
	check(phy_get(&fixture->consumer, NULL) == lane && !phy_init(lane) &&
	      !phy_power_on(lane), "acquire an active lane before owner removal");
	fixture->owner.status = DEVICE_FAILED;
	fixture->owner.unregistering = true;
	check(phy_set_mode(lane, PHY_MODE_USB_HOST, 0) == ENODEV,
	      "an unavailable owner rejects new activation");
	check(!phy_power_off_checked(lane) && !phy_exit_checked(lane) &&
	      !phy_put_checked(lane), "owner failure still permits owned cleanup");
	r = phy_provider_unregister(&fixture->provider);
	check(!r, "a quiescent provider unregisters after cleanup");
	if (r)
		retained = fixture;
	else
		free(fixture);
	log_info("PHY lifetime self test done: %u passed, %u failed", passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(phy, "phy", "PHY lifetime self test", phy_selftest,
			 SELFTEST_DEFAULT);
