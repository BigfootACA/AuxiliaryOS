// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-rpmhpd-test"

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/device-sync.h>
#include<kernel/core/driver.h>
#include<kernel/soc/qcom/rpmh.h>
#include<kernel/power/power_domain.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/power/pmdomain/qcom-rpmhpd-types.h"
#include"../../drivers/soc/qcom/rpmh-rsc/rpmh-rsc.h"
#include"qcom-cmd-db-fake.h"
#include"../../drivers/power/regulator/qcom/qcom-rpmh-regulator/downstream-regulator.h"

#define PD_TEST_STORAGE 2048U
#define PD_TEST_REGS 16384U
#define PD_TEST_STRIDE 336U
#define PD_TEST_ARC_BASE 0x30000U

extern driver rpmhpd_driver;
extern void qcom_rpmhpd_test_boot_sync(bool synced);
extern void qcom_rpmhpd_test_sync_state(void);
extern void device_sync_test_counts(size_t*builds,size_t*edges,size_t*calls);
extern void device_sync_test_fail(of_node*node,unsigned stage);
extern void device_sync_test_hold(bool hold);
extern void device_sync_test_probe_complete(bool complete);
extern void device_sync_state_changed(device *dev);
extern const void *qcom_cmd_db_test_snapshot(size_t *size);
extern bool qcom_cmd_db_test_restore(
	const void *owned, const void *database, size_t size
);

typedef struct pd_test_entry {
	const char *name;
	const uint8_t *aux;
	size_t length;
	uint32_t type;
} pd_test_entry;

typedef struct pd_test_consumer {
	power_domain_handle *domain;
	uint32_t level;
} pd_test_consumer;

typedef struct pd_test_fixture {
	uint8_t db[PD_TEST_STORAGE];
	uint8_t tree_storage[2048];
	uint8_t regs[PD_TEST_REGS];
	rpmh_rsc rsc;
	device dev;
	device client[3];
	pd_test_consumer consumer[3];
	fdt tree;
	int node;
	const void *owned;
	size_t owned_size;
	bool probed;
} pd_test_fixture;

static struct rpmhpd pd_cx_ao;
static struct rpmhpd pd_cx = {
	.pd = { .name = "cx", },
	.peer = &pd_cx_ao,
	.res_name = "cx.lvl",
};
static struct rpmhpd pd_cx_ao = {
	.pd = { .name = "cx_ao", },
	.active_only = true,
	.peer = &pd_cx,
	.res_name = "cx.lvl",
};
static struct rpmhpd pd_mx = {
	.pd = { .name = "mx", },
	.res_name = "mx.lvl",
};
static struct rpmhpd pd_mxc_ao;
static struct rpmhpd pd_mxc = {
	.pd = { .name = "mxc", },
	.peer = &pd_mxc_ao,
	.res_name = "mxc.lvl",
};
static struct rpmhpd pd_mxc_ao = {
	.pd = { .name = "mxc_ao", },
	.active_only = true,
	.peer = &pd_mxc,
	.res_name = "mxc.lvl",
};

static struct rpmhpd *pd_test_domains[] = {
	[RPMHPD_CX] = &pd_cx,
	[RPMHPD_CX_AO] = &pd_cx_ao,
	[RPMHPD_MX] = &pd_mx,
	[RPMHPD_MXC] = &pd_mxc,
	[RPMHPD_MXC_AO] = &pd_mxc_ao,
};

static const struct rpmhpd_desc pd_test_desc = {
	.rpmhpds = pd_test_domains,
	.num_pds = ARRAY_SIZE(pd_test_domains),
};

static const of_match pd_test_match = {
	.compatible = "qcom,test-rpmhpd",
	.data = &pd_test_desc,
};

static const uint8_t aux_cx[] = {0, 0, 48, 0, 64, 0, 128, 0};
static const uint8_t aux_mx[] = {0, 0, 16, 0, 48, 0, 64, 0, 128, 0};
static const uint8_t aux_odd[] = {1, 0, 2};
static const uint8_t aux_empty[] = {0};

static int pd_build_db(pd_test_fixture *fixture, const pd_test_entry *entries,
		       size_t count)
{
	qcom_cmd_db_fake_entry built[QCOM_CMD_DB_FAKE_MAX_ENTRIES];

	if (!count || count > ARRAY_SIZE(built))
		return EINVAL;
	for (size_t i = 0; i < count; i++)
		built[i] = (qcom_cmd_db_fake_entry){
			.name = entries[i].name,
			.address = (entries[i].type << 16) |
				(PD_TEST_ARC_BASE + i),
			.data = entries[i].aux,
			.length = entries[i].length,
		};
	return qcom_cmd_db_fake_build(fixture->db, sizeof(fixture->db),
				      built, count);
}

static bool pd_test_vote(pd_test_fixture *fixture, rpmh_tcs_group *group,
			 uint32_t address, uint32_t data)
{
	for (unsigned int i = 0; i < group->count * group->commands_per_tcs; i++) {
		unsigned int tcs = group->offset + i / group->commands_per_tcs;
		unsigned int command = i % group->commands_per_tcs;
		uint8_t *slot = fixture->regs + fixture->rsc.tcs_stride * tcs +
			fixture->rsc.registers->command_stride * command;

		if (mmio_read32(slot + fixture->rsc.registers->command_address) ==
		    address &&
		    mmio_read32(slot + fixture->rsc.registers->command_data) ==
		    data)
			return true;
	}
	return false;
}

static void pd_complete_active(pd_test_fixture *fixture)
{
	for (unsigned int tcs = 0; tcs < fixture->rsc.groups[RPMH_ACTIVE_TCS].count; tcs++)
		for (unsigned int command = 0;
		     command < fixture->rsc.groups[RPMH_ACTIVE_TCS].commands_per_tcs;
		     command++) {
			size_t offset = fixture->rsc.tcs_stride * tcs +
				fixture->rsc.registers->command_stride * command +
				fixture->rsc.registers->command_status;

			mmio_write32(fixture->regs + offset,
				     RPMH_CMD_STATUS_COMPLETE);
		}
}

static int pd_init_rsc(pd_test_fixture *fixture)
{
	fixture->rsc = (rpmh_rsc){
		.dev = &fixture->dev,
		.base = fixture->regs,
		.tcs_base = fixture->regs,
		.size = PD_TEST_REGS,
		.tcs_size = PD_TEST_REGS,
		.registers = &rpmh_layout_v3,
		.tcs_stride = PD_TEST_STRIDE,
	};
	fixture->rsc.groups[RPMH_ACTIVE_TCS] = (rpmh_tcs_group){
		.type = RPMH_ACTIVE_TCS, .offset = 0, .count = 2,
		.commands_per_tcs = RPMH_MAX_COMMANDS,
	};
	fixture->rsc.groups[RPMH_SLEEP_TCS] = (rpmh_tcs_group){
		.type = RPMH_SLEEP_TCS, .offset = 2, .count = 1,
		.commands_per_tcs = RPMH_MAX_COMMANDS,
	};
	fixture->rsc.groups[RPMH_WAKE_TCS] = (rpmh_tcs_group){
		.type = RPMH_WAKE_TCS, .offset = 3, .count = 1,
		.commands_per_tcs = RPMH_MAX_COMMANDS,
	};
	spinlock_init(&fixture->rsc.lock);
	pd_complete_active(fixture);
	return rpmh_register_controller(&fixture->rsc);
}

static int pd_probe(pd_test_fixture *fixture, const of_match *match)
{
	int r;

	fixture->dev.status = DEVICE_STOPPED;
	fixture->dev.driver = &rpmhpd_driver;
	fixture->dev.data = zalloc(rpmhpd_driver.data_size);
	if (!fixture->dev.data)
		return ENOMEM;
	fixture->dev.of = (of_node){.fdt = &fixture->tree, .node = fixture->node};
	fixture->dev.of.match = (of_match*)match;
	if ((r = device_register(drv_system, &fixture->dev)) != 0)
		goto out;
	if ((r = driver_call_probe(&fixture->dev)) != 0) {
		(void)device_unregister(&fixture->dev);
		goto out;
	}
	fixture->probed = true;
	device_sync_flush();
	return 0;
out:
	free(fixture->dev.data);
	fixture->dev.data = NULL;
	return r;
}

static int pd_remove(pd_test_fixture *fixture)
{
	int r = 0;

	if (!fixture->probed)
		return 0;
	if (!(r = driver_call_remove(&fixture->dev)))
		r = device_unregister(&fixture->dev);
	free(fixture->dev.data);
	fixture->dev.data = NULL;
	fixture->probed = false;
	return r;
}

static int pd_fixture_init(pd_test_fixture *fixture)
{
	static const pd_test_entry entries[] = {
		{"cx.lvl", aux_cx, sizeof(aux_cx), QCOM_CMD_DB_HW_ARC},
		{"mx.lvl", aux_mx, sizeof(aux_mx), QCOM_CMD_DB_HW_ARC},
		{"mxc.lvl", aux_cx, sizeof(aux_cx), QCOM_CMD_DB_HW_ARC},
		{"bad.odd", aux_odd, sizeof(aux_odd), QCOM_CMD_DB_HW_ARC},
		{"bad.type", aux_cx, sizeof(aux_cx), QCOM_CMD_DB_HW_VRM},
		{"empty", aux_empty, sizeof(aux_empty), QCOM_CMD_DB_HW_ARC},
		{"miss", aux_empty, sizeof(aux_empty), QCOM_CMD_DB_HW_ARC},
	};
	int r;

	memzero(fixture, sizeof(*fixture));
	strlcpy(fixture->dev.id, "rpmhpd-selftest", sizeof(fixture->dev.id));
	r = pd_build_db(fixture, entries, ARRAY_SIZE(entries));
	if (r)
		return r;
	fixture->owned = qcom_cmd_db_test_snapshot(&fixture->owned_size);
	if (!qcom_cmd_db_test_restore(NULL, fixture->db, sizeof(fixture->db)))
		return EINVAL;
	fixture->tree = fixture->tree_storage;
	if (fdt_create_empty_tree(fixture->tree, sizeof(fixture->tree_storage)) < 0)
		return ENOMEM;
	fixture->node = fdt_add_subnode(fixture->tree, 0, "rpmhpd");
	if (fixture->node < 0 ||
	    fdt_setprop_string(fixture->tree, fixture->node, "compatible",
			       "qcom,test-rpmhpd") < 0)
		return EINVAL;
	return 0;
}

static int pd_fixture_cleanup(pd_test_fixture *fixture)
{
	int r = pd_remove(fixture);

	(void)rpmh_unregister_controller(&fixture->rsc);
	(void)qcom_cmd_db_test_restore(fixture->owned, NULL, 0);
	return r;
}

static const of_match *pd_find_match(const char *compatible)
{
	for (const of_match *match = rpmhpd_driver.of; match && match->compatible;
	     match++)
		if (!strcmp(match->compatible, compatible))
			return match;
	return NULL;
}

static bool pd_bus_votes(bool present)
{
	void *reply = malloc(8192);
	size_t length;
	bool enabled = true, high = false, valid;
	int64_t active = -1;
	int r;

	if (!reply)
		return false;
	r = ipcbus_kproperty_get("/kernel/power/rpmhpd/rpmhpd-selftest/cx",
		"Votes", reply, 8192, &length, NULL);
	if (!present) {
		free(reply);
		return r == ENOENT;
	}
	ipcbus_view status = ipcbus_view_root(reply, r ? 0 : length, NULL);
	ipcbus_view history = ipcbus_view_get(status, "History");
	for (size_t i = 0; i < ipcbus_view_count(history); i++) {
		int64_t level;
		if (ipcbus_view_int(ipcbus_view_get(ipcbus_view_at(history, i),
			"ActiveLevel"), &level) && level == 128)
			high = true;
	}
	valid = !r && high &&
		ipcbus_view_bool(ipcbus_view_get(status, "Enabled"), &enabled) &&
		!enabled && ipcbus_view_int(ipcbus_view_get(status, "ActiveLevel"),
			&active) && active == 0;
	free(reply);
	return valid;
}

static int pd_client_probe(device *dev)
{
	pd_test_consumer *consumer = dev->data;
	int r;

	consumer->domain = power_domain_get_index(dev, 0);
	if (!consumer->domain)
		return errno;
	r = power_domain_set_performance_state(consumer->domain, consumer->level);
	if (!r)
		r = power_domain_power_on(consumer->domain);
	if (r) {
		power_domain_put(consumer->domain);
		consumer->domain = NULL;
	}
	return r;
}

static int pd_client_remove(device *dev)
{
	pd_test_consumer *consumer = dev->data;
	int r = power_domain_power_off(consumer->domain);

	if (r)
		return r;
	power_domain_put(consumer->domain);
	consumer->domain = NULL;
	return 0;
}

static driver pd_client_driver = {
	.id = "rpmhpd-consumer-test", .name = "RPMh power domain consumer test",
	.type = DRIVER_GENERIC, .probe = pd_client_probe, .remove = pd_client_remove,
	.features = {.manual_power = true},
};

static driver pd_leaf_driver = {
	.id = "rpmhpd-leaf-test", .name = "RPMh power domain leaf test",
	.type = DRIVER_GENERIC, .features = {.manual_power = true},
};

static unsigned int sync_notifications;
static bool sync_probe_fail;

static size_t pd_sync_index(const of_phandle_args *args, void *data)
{
	(void)data;
	return args->args_count == 1 ? args->args[0] : SIZE_MAX;
}

static void pd_sync_notify(size_t index, void *data)
{
	(void)index;
	(void)data;
	sync_notifications++;
}

static int pd_sync_probe(device *dev)
{
	(void)dev;
	return sync_probe_fail ? EPROBE_DEFER : 0;
}

static driver pd_sync_driver = {
	.id = "sync-consumer-test", .name = "Supplier synchronization test",
	.type = DRIVER_GENERIC, .probe = pd_sync_probe,
	.features = {.manual_power = true},
};

static unsigned int pd_sync_lifecycle(void)
{
	static uint8_t storage[4096];
	static device owner, first, second;
	static fdt tree = storage;
	device_sync_provider *provider = NULL;
	unsigned int errors = 0;
	fdt32_t reference[] = {cpu_to_fdt32(1), 0};
	int node;

#define verify(condition) do { \
	if (!(condition)) { \
		log_error("FAIL: sync lifecycle line %u", __LINE__); \
		errors++; \
	} \
} while (0)
	device_sync_enable(false);
	verify(!fdt_create_empty_tree(tree, sizeof(storage)));
	node = fdt_add_subnode(tree, 0, "supplier");
	verify(node >= 0 && !fdt_setprop_u32(tree, node, "phandle", 1) &&
	       !fdt_setprop_u32(tree, node, "#power-domain-cells", 1));
	node = fdt_add_subnode(tree, 0, "first");
	verify(node >= 0 && !fdt_setprop_u32(tree, node, "phandle", 2) &&
	       !fdt_setprop_u32(tree, node, "qcom,gmu", 3) &&
	       !fdt_setprop(tree, node, "power-domains", reference, sizeof(reference)));
	node = fdt_add_subnode(tree, 0, "second");
	verify(node >= 0 && !fdt_setprop_u32(tree, node, "phandle", 3) &&
	       !fdt_setprop_u32(tree, node, "qcom,gmu", 2));
	memzero(&owner, sizeof(owner));
	memzero(&first, sizeof(first));
	memzero(&second, sizeof(second));
	owner.driver = second.driver = &pd_leaf_driver;
	first.driver = &pd_sync_driver;
	owner.of = (of_node){.fdt = &tree, .node = fdt_path_offset(tree, "/supplier")};
	first.of = (of_node){.fdt = &tree, .node = fdt_path_offset(tree, "/first")};
	second.of = (of_node){.fdt = &tree, .node = fdt_path_offset(tree, "/second")};
	strlcpy(owner.id, "sync-supplier", sizeof(owner.id));
	strlcpy(first.id, "sync-first", sizeof(first.id));
	strlcpy(second.id, "sync-second", sizeof(second.id));
	verify(!device_register(drv_system, &owner) && !driver_call_probe(&owner));
	verify(!device_register(drv_system, &first) && !device_register(drv_system, &second));
	provider = device_sync_register(&owner, &owner.of, "power-domains", 1,
					pd_sync_index, pd_sync_notify, NULL);
	verify(provider != NULL);
	sync_notifications = 0;
	device_sync_enable(true);
	device_sync_flush();
	sync_probe_fail = true;
	verify(driver_call_probe(&first) == EPROBE_DEFER && !driver_call_probe(&second));
	device_sync_flush();
	verify(sync_notifications == 0);
	verify(!driver_call_remove(&second) && !device_unregister(&second));
	verify(!device_register(drv_system, &second));
	sync_probe_fail = false;
	verify(!driver_call_probe(&first));
	device_sync_flush();
	verify(sync_notifications == 0);
	device_sync_test_hold(true);
	verify(!driver_call_probe(&second));
	device_sync_flush();
	verify(sync_notifications == 0);
	/* Cancel an already queued ready slot and remove its cycle member. */
	device_sync_enable(false);
	verify(driver_call_remove(&first) == EBUSY);
	of_node saved = second.of;
	second.of = (of_node){0};
	verify(!driver_call_remove(&second) && !device_unregister(&second));
	second.of = saved;
	device_sync_test_hold(false);
	device_sync_enable(true);
	device_sync_flush();
	verify(sync_notifications == 0);
	verify(!device_register(drv_system, &second) && !driver_call_probe(&second));
	device_sync_flush();
	verify(sync_notifications == 1);
	/* Completed slots must also be invalidated across a disabled interval. */
	device_sync_enable(false);
	second.of = (of_node){0};
	verify(!driver_call_remove(&second));
	second.of = saved;
	device_sync_enable(true);
	device_sync_flush();
	verify(sync_notifications == 1);
	verify(!driver_call_probe(&second));
	device_sync_flush();
	verify(sync_notifications == 2);
	device_sync_test_fail(&second.of, 4);
	device_sync_state_changed(&second);
	device_sync_flush();
	verify(sync_notifications == 3);
	/* Teardown must unlink queued callbacks before freeing the provider. */
	device_sync_enable(false);
	device_sync_test_hold(true);
	device_sync_enable(true);
	device_sync_flush();
	device_sync_unregister(provider);
	device_sync_test_hold(false);
	device_sync_flush();
	verify(sync_notifications == 3);
	verify(!device_sync_register(&owner, &owner.of, "power-domains", 4097,
				    pd_sync_index, pd_sync_notify, NULL) && errno == E2BIG);
	second.of = (of_node){0};
	verify(!driver_call_remove(&second) && !device_unregister(&second));
	verify(!driver_call_remove(&first) && !device_unregister(&first));
	verify(!driver_call_remove(&owner) && !device_unregister(&owner));
	device_sync_flush();
#undef verify
	return errors;
}

static int pd_consumer_nodes(pd_test_fixture *fixture)
{
	fdt tree = fixture->tree;
	fdt32_t domain[] = {cpu_to_fdt32(1), cpu_to_fdt32(RPMHPD_CX)};
	const char *names[] = {"client", "bridge", "gpu", "disabled"};
	int node = fixture->node;

	if (fdt_setprop_u32(tree, node, "phandle", 1) ||
	    fdt_setprop_u32(tree, node, "#power-domain-cells", 1))
		return EINVAL;
	for (unsigned int i = 0; i < ARRAY_SIZE(names); i++) {
		node = fdt_add_subnode(tree, 0, names[i]);
		if (node < 0)
			return EINVAL;
		if (i == 2) {
			if (fdt_setprop_u32(tree, node, "qcom,gmu", 2))
				return EINVAL;
		} else if (fdt_setprop(tree, node, "power-domains", domain, sizeof(domain))) {
			return EINVAL;
		}
		if (i == 1 && fdt_setprop_u32(tree, node, "phandle", 2))
			return EINVAL;
		if (i == 3 && fdt_setprop_string(tree, node, "status", "disabled"))
			return EINVAL;
	}
	node = fdt_path_offset(tree, "/gpu");
	if (fdt_setprop_u32(tree, node, "phandle", 3))
		return EINVAL;
	node = fdt_path_offset(tree, "/bridge");
	fdt32_t domains[] = {cpu_to_fdt32(1), cpu_to_fdt32(RPMHPD_CX),
		cpu_to_fdt32(1), cpu_to_fdt32(RPMHPD_MX)};
	if (fdt_setprop(tree, node, "power-domains", domains, sizeof(domains)) ||
	    fdt_setprop_u32(tree, node, "qcom,gmu", 3))
		return EINVAL;
	node = fdt_add_subnode(tree, fdt_path_offset(tree, "/disabled"), "child");
	if (node < 0 || fdt_setprop(tree, node, "power-domains", domain, sizeof(domain)))
		return EINVAL;
	fixture->node = fdt_path_offset(tree, "/rpmhpd");
	return fixture->node < 0 ? EINVAL : 0;
}

static int pd_register_client(pd_test_fixture *fixture, unsigned int index,
			      const char *path)
{
	device *dev = &fixture->client[index];

	memzero(dev, sizeof(*dev));
	dev->status = DEVICE_STOPPED;
	dev->driver = index == 2 ? &pd_leaf_driver : &pd_client_driver;
	dev->data = &fixture->consumer[index];
	dev->of = (of_node){.fdt = &fixture->tree,
		.node = fdt_path_offset(fixture->tree, path)};
	strlcpy(dev->id, path + 1, sizeof(dev->id));
	return device_register(drv_system, dev);
}

static int qcom_rpmhpd_selftest(void)
{
	static pd_test_fixture fixture;
	static struct rpmhpd pd_bad_odd, pd_bad_type, pd_missing;
	static struct rpmhpd pd_empty;
	static struct rpmhpd *bad_pds[] = {&pd_bad_odd};
	static struct rpmhpd *type_pds[] = {&pd_bad_type};
	static struct rpmhpd *missing_pds[] = {&pd_missing};
	static struct rpmhpd *empty_pds[] = {&pd_empty};
	static const struct rpmhpd_desc bad_odd_desc = {
		.rpmhpds = bad_pds, .num_pds = 1,
	};
	static const struct rpmhpd_desc bad_type_desc = {
		.rpmhpds = type_pds, .num_pds = 1,
	};
	static const struct rpmhpd_desc missing_desc = {
		.rpmhpds = missing_pds, .num_pds = 1,
	};
	static const struct rpmhpd_desc empty_desc = {
		.rpmhpds = empty_pds, .num_pds = 1,
	};
	static const of_match bad_odd_match = {
		.compatible = "qcom,test-rpmhpd", .data = &bad_odd_desc,
	};
	static const of_match bad_type_match = {
		.compatible = "qcom,test-rpmhpd", .data = &bad_type_desc,
	};
	static const of_match missing_match = {
		.compatible = "qcom,test-rpmhpd", .data = &missing_desc,
	};
	static const of_match empty_match = {
		.compatible = "qcom,test-rpmhpd", .data = &empty_desc,
	};
	unsigned int passed = 0, failed = 0, platforms = 0;
	const of_match *match;
	bool all_valid = true;
	int r;

#define check(condition, what) do { \
	if (condition) \
		passed++; \
	else { \
		failed++; \
		log_error("FAIL: %s", what); \
	} \
} while (0)

	for (match = rpmhpd_driver.of; match && match->compatible; match++) {
		const struct rpmhpd_desc *desc = match->data;

		platforms++;
		if (!desc || !desc->rpmhpds || !desc->num_pds ||
		    desc->num_pds > RPMHPD_MAX_DOMAINS)
			all_valid = false;
	}
	check(platforms == 33 && all_valid,
	      "describe every RPMh power-domain platform");
	match = pd_find_match("qcom,sm8750-rpmhpd");
	check(match && ((const struct rpmhpd_desc *)match->data)->num_pds == 21,
	      "keep the SM8750 domain indexes and holes");
	match = pd_find_match("qcom,nord-rpmhpd");
	check(match && ((const struct rpmhpd_desc *)match->data)->num_pds == 25,
	      "keep the Nord domain indexes and holes");

	check(!pd_fixture_init(&fixture) && !pd_init_rsc(&fixture) &&
	      !pd_probe(&fixture, &pd_test_match),
	      "probe a controller with ARC command DB entries");
	pd_bad_odd.res_name = "bad.odd";
	pd_bad_type.res_name = "bad.type";
	pd_missing.res_name = "absent";
	pd_empty.res_name = "empty";
	check(pd_cx.dev == &fixture.dev && pd_cx.addr != 0 &&
	      pd_cx.level_count == 4 && pd_cx.level[0] == 0 &&
	      pd_cx.level[1] == 48 && pd_cx.level[2] == 64 &&
	      pd_cx.level[3] == 128 && pd_cx.enable_corner == 1,
	      "map the ARC aux table to corners");
	check(pd_mxc.level_count == 4 && pd_mxc.level[0] == 0 &&
	      pd_mxc.level[1] == 48 && pd_mxc.level[2] == 64,
	      "skip the retention level by default");
	check(!pd_cx.pd.ops->power_on(&pd_cx.pd) &&
	      pd_test_vote(&fixture, &fixture.rsc.groups[RPMH_ACTIVE_TCS],
			   pd_cx.addr, 1) &&
	      pd_test_vote(&fixture, &fixture.rsc.groups[RPMH_SLEEP_TCS],
			   pd_cx.addr, 1) &&
	      pd_test_vote(&fixture, &fixture.rsc.groups[RPMH_WAKE_TCS],
			   pd_cx.addr, 1),
	      "power on at the first operational corner");
	check(!pd_cx.pd.ops->set_performance_state(&pd_cx.pd, 64) &&
	      pd_test_vote(&fixture, &fixture.rsc.groups[RPMH_ACTIVE_TCS],
			   pd_cx.addr, 2),
	      "encode a 64 level request as corner 2");
	check(!pd_cx.pd.ops->set_performance_state(&pd_cx.pd, 1000) &&
	      pd_test_vote(&fixture, &fixture.rsc.groups[RPMH_ACTIVE_TCS],
			   pd_cx.addr, 3),
	      "clamp a level above the table to the highest corner");
	pd_complete_active(&fixture);
	check(!pd_cx_ao.pd.ops->power_on(&pd_cx_ao.pd) &&
	      pd_test_vote(&fixture, &fixture.rsc.groups[RPMH_SLEEP_TCS],
			   pd_cx.addr, 3) &&
	      pd_test_vote(&fixture, &fixture.rsc.groups[RPMH_WAKE_TCS],
			   pd_cx.addr, 3),
	      "aggregate a peer corner into wake and sleep votes");
	check(!pd_cx_ao.pd.ops->power_off(&pd_cx_ao.pd) &&
	      !pd_cx.pd.ops->power_off(&pd_cx.pd),
	      "power off both peer domains");
	check(pd_bus_votes(true),
	      "published cached votes retain startup levels and the final release");
	check(pd_remove(&fixture) == 0,
	      "remove the probed power-domain provider");
	check(pd_bus_votes(false), "retire vote properties with the provider");

	qcom_rpmhpd_test_boot_sync(false);
	check(!pd_probe(&fixture, &pd_test_match) &&
	      !pd_cx.state_synced,
	      "probe with boot synchronization still pending");
	check(!pd_cx.pd.ops->power_on(&pd_cx.pd) &&
	      pd_test_vote(&fixture, &fixture.rsc.groups[RPMH_ACTIVE_TCS],
			   pd_cx.addr, 3),
	      "hold the highest corner before sync_state");
	qcom_rpmhpd_test_sync_state();
	check(pd_cx.state_synced &&
	      pd_test_vote(&fixture, &fixture.rsc.groups[RPMH_ACTIVE_TCS],
			   pd_cx.addr, 1),
	      "drop to the requested corner after sync_state");
	check(pd_remove(&fixture) == 0, "remove the deferred provider");
	qcom_rpmhpd_test_boot_sync(true);

	fixture.consumer[0].level = 48;
	fixture.consumer[1].level = 64;
	check(!pd_consumer_nodes(&fixture) && !pd_probe(&fixture, &pd_test_match) &&
	      !pd_register_client(&fixture, 0, "/client") &&
	      !driver_call_probe(&fixture.client[0]),
	      "bind one consumer while another DT consumer has no device");
	qcom_rpmhpd_test_sync_state();
	size_t builds_before, edges_before, calls_before;
	device_sync_test_counts(&builds_before, &edges_before, &calls_before);
	check(!pd_cx.state_synced && !pd_mx.state_synced && pd_cx.active_corner == 3 &&
	      pd_test_vote(&fixture, &fixture.rsc.groups[RPMH_ACTIVE_TCS], pd_cx.addr, 3),
	      "unregistered DT consumer keeps the boot corner through peer synchronization");
	check(!pd_cx_ao.pd.ops->power_on(&pd_cx_ao.pd) && pd_cx.active_corner == 3 &&
	      !pd_cx_ao.pd.ops->power_off(&pd_cx_ao.pd) && pd_cx.active_corner == 3,
	      "a synchronized peer cannot lower an unbound consumer's rail floor");
	check(!pd_register_client(&fixture, 1, "/bridge") &&
	      !pd_register_client(&fixture, 2, "/gpu"),
	      "register consumers that have not bound yet");
	qcom_rpmhpd_test_sync_state();
	check(!pd_cx.state_synced && pd_cx.active_corner == 3,
	      "present unbound consumers keep the boot corner");
	check(!driver_call_probe(&fixture.client[1]) && !pd_cx.state_synced &&
	      pd_cx.corner == 2 && pd_cx.active_corner == 3,
	      "late consumer votes without releasing the unbound transitive consumer floor");
	check(!driver_call_remove(&fixture.client[0]),
	      "unbind a consumer while another consumer remains unbound");
	check(!driver_call_probe(&fixture.client[2]), "bind the last consumer in a cycle");
	qcom_rpmhpd_test_sync_state();
	check(!pd_cx.state_synced && pd_mx.state_synced && pd_cx.active_corner == 3,
	      "unbind keeps its domain floor while a separate domain becomes ready");
	check(!driver_call_probe(&fixture.client[0]), "rebind the direct consumer and restore its vote");
	qcom_rpmhpd_test_sync_state();
	check(pd_cx.state_synced &&
	      pd_cx.active_corner == 2 &&
	      pd_test_vote(&fixture, &fixture.rsc.groups[RPMH_ACTIVE_TCS], pd_cx.addr, 2),
	      "all enabled consumers bound releases the boot floor to their votes");
	size_t builds_after, edges_after, calls_after;
	device_sync_test_counts(&builds_after, &edges_after, &calls_after);
	check(builds_after == builds_before && calls_after == calls_before + 2 &&
	      edges_after > edges_before,
	      "binding events reuse firmware links and synchronize each ready domain once");
	check(!power_domain_set_performance_state(fixture.consumer[1].domain, 128) &&
	      pd_cx.active_corner == 3 &&
	      !power_domain_set_performance_state(fixture.consumer[1].domain, 48) &&
	      pd_cx.active_corner == 1,
	      "votes from the later bound consumer remain effective after synchronization");
	/* Cut the synthetic firmware cycle before exercising the removal gate. */
	fixture.client[2].of = (of_node){0};
	for (unsigned int i = 3; i > 0; i--)
		check(!driver_call_remove(&fixture.client[i - 1]) &&
		      !device_unregister(&fixture.client[i - 1]),
		      "remove the bound consumer and release its votes");
	check(!pd_remove(&fixture), "remove the consumer-gated provider");
	check(!pd_sync_lifecycle(),
	      "cancel queued and completed epochs, retry and tear down cycle members");
	device_sync_test_fail(&fixture.dev.of, 5);
	check(pd_probe(&fixture, &pd_test_match) == ENOMEM && !fixture.probed,
	      "reject provider registration when sync state cannot be allocated");
	for (unsigned int stage = 1; stage <= 3; stage++) {
		device_sync_enable(false);
		device_sync_test_probe_complete(false);
		check(!pd_probe(&fixture, &pd_test_match),
		      "register a provider before faulted link initialization");
		device_sync_test_fail(&fixture.dev.of, stage);
		device_sync_enable(true);
		device_sync_flush();
		check(!pd_cx.state_synced && !pd_mx.state_synced,
		      "allocation fallback retains boot floors until initial probing finishes");
		device_sync_test_probe_complete(true);
		device_sync_flush();
		check(pd_cx.state_synced && pd_mx.state_synced,
		      "allocation failure releases boot floors after initial probing");
		check(!pd_remove(&fixture), "remove a fallback provider and partial links");
	}
	device_sync_test_fail(NULL, 0);
	int malformed = fdt_path_offset(fixture.tree, "/client");
	check(!fdt_setprop_u32(fixture.tree, malformed, "power-domains", 1),
	      "create malformed consumer arguments");
	fixture.node = fdt_path_offset(fixture.tree, "/rpmhpd");
	check(!pd_probe(&fixture, &pd_test_match), "probe with malformed consumer arguments");
	device_sync_flush();
	check(pd_cx.state_synced && !pd_remove(&fixture),
	      "malformed firmware reports an error and completes bounded fallback");
	fdt32_t oversized[258];
	for (unsigned int i = 0; i < ARRAY_SIZE(oversized); i += 2) {
		oversized[i] = cpu_to_fdt32(1);
		oversized[i + 1] = cpu_to_fdt32(RPMHPD_CX);
	}
	check(!fdt_setprop(fixture.tree, malformed, "power-domains", oversized,
			   sizeof(oversized)), "create an oversized reference property");
	fixture.node = fdt_path_offset(fixture.tree, "/rpmhpd");
	device_sync_test_counts(&builds_before, &edges_before, &calls_before);
	check(!pd_probe(&fixture, &pd_test_match) && pd_cx.state_synced,
	      "limit reference parsing and release boot floors through bounded fallback");
	device_sync_test_counts(&builds_after, &edges_after, &calls_after);
	check(builds_before == builds_after && !pd_remove(&fixture),
	      "oversized firmware cannot allocate an unbounded graph");

	check(pd_probe(&fixture, &bad_odd_match) == EINVAL &&
	      pd_probe(&fixture, &bad_type_match) != 0 &&
	      pd_probe(&fixture, &missing_match) != 0 &&
	      pd_probe(&fixture, &empty_match) == EINVAL,
	      "reject odd, wrong-type, missing and empty ARC entries");
	r = pd_fixture_cleanup(&fixture);
	check(r == 0, "restore Command DB and unregister the RSC");
	log_info("Qualcomm RPMh power domain self test: %u passed, %u failed",
		 passed, failed);
#undef check
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(qcom_rpmhpd, "qcom-rpmhpd",
	"Qualcomm RPMh power domain mapping and power votes",
	qcom_rpmhpd_selftest, SELFTEST_DEFAULT);

static int qcom_arc_selftest(void)
{
	static pd_test_fixture fixture;
	static rpmh_downstream_data data;
	of_node empty = {0};
	regulator *camera = NULL, *display = NULL;
	regulator_dev *rdev = NULL;
	rpmh_downstream_rail *rail = &data.rails[0];
	regulator_config config = {
		.dev = &fixture.dev, .driver_data = rail, .of_node = &empty,
		.supply_of_node = &empty,
	};
	unsigned int passed = 0, failed = 0;
	bool camera_on = false, display_on = false;
	int r;

#define arc_check(ok, what) do { \
	if (ok) passed++; \
	else { failed++; log_error("FAIL: %s", what); } \
} while (0)
	memzero(&data, sizeof(data));
	r = pd_fixture_init(&fixture);
	if (r)
		return r;
	r = pd_init_rsc(&fixture);
	if (r)
		goto out;
	data.dev = &fixture.dev;
	data.type = RPMH_DOWNSTREAM_ARC;
	data.address = 0x300ab;
	data.level_count = 5;
	data.count = 1;
	data.levels[0] = 1;
	data.levels[1] = 49;
	data.levels[2] = 65;
	data.levels[3] = 129;
	data.levels[4] = 385;
	data.state_synced = true;
	mutex_init(&data.lock, "arc-test");
	rail->data = &data;
	rail->set = 3;
	rail->selector = 4;
	rail->valid = BIT(0);
	rail->desc = (regulator_desc){
		.name = "arc-vote-test", .ops = &rpmh_downstream_arc_ops,
		.n_voltages = data.level_count,
	};
	rdev = regulator_register(&rail->desc, &config);
	if (!rdev) { r = errno ? errno : ENOMEM; goto out; }
	camera = regulator_get(NULL, rail->desc.name);
	display = regulator_get(NULL, rail->desc.name);
	if (!camera || !display) { r = ENOMEM; goto out; }
	r = regulator_set_voltage(camera, 385, INT_MAX);
	arc_check(!r && !pd_test_vote(&fixture,
		&fixture.rsc.groups[RPMH_ACTIVE_TCS], data.address, 0),
		"setting ARC voltage before enable must not send OFF");
	log_debug("ARC trace: pre-enable corner zero %s",
		pd_test_vote(&fixture, &fixture.rsc.groups[RPMH_ACTIVE_TCS],
			data.address, 0) ? "sent" : "absent");
	data.state_synced = false;
	r = regulator_set_voltage(camera, 65, INT_MAX);
	arc_check(!r && pd_test_vote(&fixture,
		&fixture.rsc.groups[RPMH_ACTIVE_TCS], data.address, 4),
		"retain max boot corner while an enable vote is still absent");
	arc_check(rpmh_downstream_sync(&data) == EAGAIN && !data.state_synced &&
		pd_test_vote(&fixture, &fixture.rsc.groups[RPMH_ACTIVE_TCS], data.address, 4),
		"sync cannot release a boot hold with an unknown enable state");
	r = regulator_enable(camera);
	camera_on = !r;
	arc_check(!r && pd_test_vote(&fixture,
		&fixture.rsc.groups[RPMH_ACTIVE_TCS], data.address, 4),
		"camera LOW_SVS request cannot lower the pre-sync boot hold");
	r = regulator_set_voltage(display, 129, INT_MAX);
	if (!r) r = regulator_enable(display);
	display_on = !r;
	arc_check(!r && !rpmh_downstream_sync(&data) &&
		pd_test_vote(&fixture, &fixture.rsc.groups[RPMH_ACTIVE_TCS],
			data.address, 3),
		"sync drops to the maximum of camera and display consumer votes");
	r = regulator_set_voltage(camera, 49, INT_MAX);
	arc_check(!r && pd_test_vote(&fixture,
		&fixture.rsc.groups[RPMH_ACTIVE_TCS], data.address, 3),
		"a later lower camera floor preserves the display vote");
	if (camera_on && !regulator_disable(camera)) camera_on = false;
	r = camera_on ? EBUSY : regulator_put_checked(camera);
	arc_check(!r,
		"release the camera vote while display remains enabled");
	if (!r) camera = NULL;
	arc_check(pd_test_vote(&fixture, &fixture.rsc.groups[RPMH_ACTIVE_TCS],
		data.address, 3), "camera release leaves display at its own corner");
	if (display_on && !regulator_disable(display)) display_on = false;
	arc_check(!display_on && pd_test_vote(&fixture,
		&fixture.rsc.groups[RPMH_ACTIVE_TCS], data.address, 0),
		"only the final explicit disable sends an OFF corner");
	log_info("ARC trace: boot 4, synced display 3, final disable 0");
out:
	if (camera_on) (void)regulator_disable(camera);
	if (display_on) (void)regulator_disable(display);
	regulator_put(camera);
	regulator_put(display);
	if (rdev && regulator_unregister(rdev)) failed++;
	if (pd_fixture_cleanup(&fixture)) failed++;
	log_info("Qualcomm ARC boot vote self test: %u passed, %u failed",
		passed, failed);
#undef arc_check
	return r ? r : (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(qcom_arc, "qcom-rpmh-arc",
	"Qualcomm ARC boot retention and independent regulator votes",
	qcom_arc_selftest, SELFTEST_DEFAULT);
