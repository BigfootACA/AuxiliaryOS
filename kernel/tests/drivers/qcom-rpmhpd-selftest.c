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
#include<kernel/core/driver.h>
#include<kernel/soc/qcom/rpmh.h>
#include<kernel/power/power_domain.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/power/pmdomain/qcom-rpmhpd-types.h"
#include"../../drivers/soc/qcom/rpmh-rsc/rpmh-rsc.h"

#define PD_TEST_STORAGE 2048U
#define PD_TEST_REGS 16384U
#define PD_TEST_STRIDE 336U
#define PD_TEST_ARC_BASE 0x30000U
#define PD_TEST_ENTRIES 8U
#define PD_TEST_FIXED (8U+8U*16U+8U)
#define PD_TEST_ENTRY 24U

extern driver rpmhpd_driver;
extern void qcom_rpmhpd_test_boot_sync(bool synced);
extern void qcom_rpmhpd_test_sync_state(void);
extern const void *qcom_cmd_db_test_snapshot(size_t *size);
extern bool qcom_cmd_db_test_restore(
	const void *owned, const void *database, size_t size
);

typedef struct __attribute__((packed)) pd_resource_header {
	uint8_t slave_id[2];
	uint8_t header_offset[2];
	uint8_t data_offset[2];
	uint8_t count[2];
	uint8_t version[2];
	uint8_t reserved[6];
} pd_resource_header;

typedef struct __attribute__((packed)) pd_entry {
	uint8_t id[8];
	uint8_t priority[8];
	uint8_t address[4];
	uint8_t length[2];
	uint8_t offset[2];
} pd_entry;

typedef struct __attribute__((packed)) pd_header {
	uint8_t version[4];
	uint8_t magic[4];
	pd_resource_header resources[8];
	uint8_t checksum[4];
	uint8_t reserved[4];
	uint8_t data[];
} pd_header;

typedef struct pd_test_entry {
	const char *name;
	const uint8_t *aux;
	size_t length;
	uint32_t type;
} pd_test_entry;

typedef struct pd_test_fixture {
	uint8_t db[PD_TEST_STORAGE];
	uint8_t tree_storage[512];
	uint8_t regs[PD_TEST_REGS];
	rpmh_rsc rsc;
	device dev;
	device client[3];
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

static void pd_put16(uint8_t value[2], uint16_t number)
{
	value[0] = (uint8_t)number;
	value[1] = (uint8_t)(number >> 8);
}

static void pd_put32(uint8_t value[4], uint32_t number)
{
	value[0] = (uint8_t)number;
	value[1] = (uint8_t)(number >> 8);
	value[2] = (uint8_t)(number >> 16);
	value[3] = (uint8_t)(number >> 24);
}

static int pd_build_db(pd_test_fixture *fixture, const pd_test_entry *entries,
		       size_t count)
{
	static const uint8_t magic[4] = {0xdb, 0x30, 0x03, 0x0c};
	pd_header *header = (pd_header *)fixture->db;
	pd_resource_header *resource = &header->resources[0];
	pd_entry *table = (pd_entry *)(header->data + PD_TEST_ENTRY * 0);
	size_t data_offset = PD_TEST_ENTRY * count;
	size_t used = 0;

	if (!count || count > PD_TEST_ENTRIES)
		return EINVAL;
	memset(fixture->db, 0, sizeof(fixture->db));
	memcpy(header->magic, magic, sizeof(magic));
	pd_put32(header->version, 1);
	memset(resource, 0, sizeof(*resource));
	pd_put16(resource->slave_id, 3);
	pd_put16(resource->header_offset, 0);
	pd_put16(resource->data_offset, (uint16_t)data_offset);
	pd_put16(resource->count, (uint16_t)count);
	pd_put16(resource->version, 1);
	for (size_t i = 0; i < count; i++) {
		pd_entry *entry = &table[i];

		if (strlen(entries[i].name) > 8 ||
		    data_offset + used + entries[i].length >
		    sizeof(fixture->db) - PD_TEST_FIXED)
			return EOVERFLOW;
		memcpy(entry->id, entries[i].name, strlen(entries[i].name));
		pd_put32(entry->address,
			 (entries[i].type << 16) | (PD_TEST_ARC_BASE + i));
		pd_put16(entry->length, (uint16_t)entries[i].length);
		pd_put16(entry->offset, (uint16_t)used);
		memcpy(header->data + data_offset + used, entries[i].aux,
		       entries[i].length);
		used += entries[i].length;
	}
	return 0;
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
	if (fdt_create_empty_tree(fixture->tree, 512) < 0)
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
	check(pd_remove(&fixture) == 0,
	      "remove the probed power-domain provider");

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
