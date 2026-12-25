// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-rpmh-regulator-test"

#include<defines.h>
#include<errno.h>
#include<limits.h>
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
#include<kernel/power/regulator.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/power/regulator/qcom/qcom-rpmh-regulator/qcom-rpmh-regulator-hw.h"
#include"../../drivers/power/regulator/qcom/qcom-rpmh-regulator/qcom-rpmh-regulator-legacy.h"
#include"../../drivers/power/regulator/qcom/qcom-rpmh-regulator/qcom-rpmh-regulator-pm8150.h"
#include"../../drivers/power/regulator/qcom/qcom-rpmh-regulator/qcom-rpmh-regulator-pm8350.h"
#include"../../drivers/power/regulator/qcom/qcom-rpmh-regulator/qcom-rpmh-regulator-pmc.h"
#include"../../drivers/power/regulator/qcom/qcom-rpmh-regulator/qcom-rpmh-regulator-pmx.h"
#include"../../drivers/power/regulator/qcom/qcom-rpmh-regulator/qcom-rpmh-regulator-pm7.h"
#include"../../drivers/power/regulator/qcom/qcom-rpmh-regulator/qcom-rpmh-regulator-pm660.h"
#include"../../drivers/power/regulator/qcom/qcom-rpmh-regulator/downstream-regulator.h"
#include"../../drivers/power/regulator/core/regulator-private.h"
#include"../../drivers/soc/qcom/rpmh-rsc/rpmh-rsc.h"
#include"qcom-cmd-db-fake.h"

#define REG_TEST_STORAGE 4096U
#define REG_TEST_TREE 8192U
#define REG_TEST_REGS 16384U
#define REG_TEST_STRIDE 336U
#define REG_TEST_ARC_BASE 0x40000U

extern driver rpmh_regulator_driver;
extern driver rpmh_downstream_driver;
extern void rpmh_downstream_test_fail_supply_alloc(bool fail);
extern bool qcom_rpmh_regulator_test_last_wait(void);
extern unsigned qcom_rpmh_regulator_test_writes(void);
extern void qcom_rpmh_regulator_test_reset(void);
extern const void *qcom_cmd_db_test_snapshot(size_t *size);
extern bool qcom_cmd_db_test_restore(
	const void *owned, const void *database, size_t size
);

typedef struct reg_test_fixture {
	uint8_t db[REG_TEST_STORAGE];
	uint8_t tree_storage[REG_TEST_TREE];
	uint8_t regs[REG_TEST_REGS];
	rpmh_rsc rsc;
	device dev;
	fdt tree;
	int parent;
	const void *owned;
	size_t owned_size;
	bool probed;
} reg_test_fixture;

static const struct rpmh_vreg_init_data reg_test_vregs[] = {
	RPMH_VREG("smps1", SMPS, 1, &pmic5_ftsmps525, "vdd-s1"),
	RPMH_VREG("ldo1",  LDO,  1, &pmic5_pldo502ln,  "vdd-l1"),
	RPMH_VREG("bob1",  BOB,  1, &pmic4_bob,        "vdd-bob1"),
	RPMH_VREG("lvs1",  VS,   1, &pmic4_lvs,        "vin-lvs"),
	{}
};

static const of_match reg_test_match = {
	.compatible = "qcom,test-rpmh-regulators",
	.data = &reg_test_vregs,
};

static unsigned int reg_table_count(const struct rpmh_vreg_init_data *table)
{
	unsigned int count = 0;

	while (table[count].name)
		count++;
	return count;
}

static bool reg_hw_is(const struct rpmh_vreg_hw_data *hw, uint32_t min,
		      uint32_t step, int voltages)
{
	return hw && hw->voltage_ranges && hw->n_linear_ranges == 1 &&
		hw->voltage_ranges[0].min == min &&
		hw->voltage_ranges[0].step == step &&
		hw->n_voltages == voltages;
}

static rpmh_vreg *reg_find_vreg(reg_test_fixture *fixture, const char *name)
{
	rpmh_regulator_data *data = fixture->dev.data;
	rpmh_vreg *vreg;

	for (vreg = data ? data->regulators : NULL; vreg; vreg = vreg->next)
		if (!strcmp(vreg->desc.name, name))
			return vreg;
	return NULL;
}

static bool reg_test_vote(reg_test_fixture *fixture, uint32_t address,
			  uint32_t data)
{
	rpmh_tcs_group *group = &fixture->rsc.groups[RPMH_ACTIVE_TCS];

	for (unsigned int i = 0; i < group->count * group->commands_per_tcs; i++) {
		unsigned int tcs = group->offset + i / group->commands_per_tcs;
		unsigned int command = i % group->commands_per_tcs;
		uint8_t *slot = fixture->regs + fixture->rsc.tcs_stride * tcs +
			fixture->rsc.registers->command_stride * command;

		if (mmio_read32(slot + fixture->rsc.registers->command_address) ==
		    address &&
		    mmio_read32(slot + fixture->rsc.registers->command_data) == data)
			return true;
	}
	return false;
}

static void reg_complete_active(reg_test_fixture *fixture)
{
	for (unsigned int tcs = 0;
	     tcs < fixture->rsc.groups[RPMH_ACTIVE_TCS].count; tcs++)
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

static int reg_init_rsc(reg_test_fixture *fixture)
{
	fixture->rsc = (rpmh_rsc){
		.dev = &fixture->dev,
		.base = fixture->regs,
		.tcs_base = fixture->regs,
		.size = REG_TEST_REGS,
		.tcs_size = REG_TEST_REGS,
		.registers = &rpmh_layout_v3,
		.tcs_stride = REG_TEST_STRIDE,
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
	reg_complete_active(fixture);
	return rpmh_register_controller(&fixture->rsc);
}

static int reg_probe(reg_test_fixture *fixture, int node)
{
	int r;

	fixture->dev.status = DEVICE_STOPPED;
	fixture->dev.driver = &rpmh_regulator_driver;
	fixture->dev.data = zalloc(rpmh_regulator_driver.data_size);
	if (!fixture->dev.data)
		return ENOMEM;
	fixture->dev.of = (of_node){.fdt = &fixture->tree, .node = node};
	fixture->dev.of.match = (of_match *)&reg_test_match;
	if ((r = device_register(drv_system, &fixture->dev)) != 0)
		goto fail;
	if ((r = driver_call_probe(&fixture->dev)) != 0) {
		(void)device_unregister(&fixture->dev);
		goto fail;
	}
	fixture->probed = true;
	return 0;
fail:
	free(fixture->dev.data);
	fixture->dev.data = NULL;
	return r;
}

static int reg_remove(reg_test_fixture *fixture)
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

static int reg_add_child(reg_test_fixture *fixture, int parent, const char *name)
{
	return fdt_add_subnode(fixture->tree, parent, name) < 0 ? EINVAL : 0;
}

static int reg_build_tree(reg_test_fixture *fixture)
{
	int node, bad, longid, rollback, empty;

	fixture->tree = fixture->tree_storage;
	if (fdt_create_empty_tree(fixture->tree, REG_TEST_TREE) < 0)
		return ENOMEM;
	fixture->parent = fdt_add_subnode(fixture->tree, 0, "regulators");
	if (fixture->parent < 0 ||
	    fdt_setprop_string(fixture->tree, fixture->parent, "compatible",
			       "qcom,test-rpmh-regulators") < 0 ||
	    fdt_setprop_string(fixture->tree, fixture->parent, "qcom,pmic-id",
			       "a") < 0 ||
	    reg_add_child(fixture, fixture->parent, "smps1") ||
	    reg_add_child(fixture, fixture->parent, "ldo1") ||
	    reg_add_child(fixture, fixture->parent, "bob1") ||
	    reg_add_child(fixture, fixture->parent, "lvs1"))
		return EINVAL;
	node = of_path_offset(fixture->tree, "/regulators/bob1");
	if (node < 0 ||
	    fdt_setprop(fixture->tree, node, "qcom,always-wait-for-ack",
			NULL, 0) < 0)
		return EINVAL;

	bad = fdt_add_subnode(fixture->tree, 0, "bad-id");
	if (bad < 0 || reg_add_child(fixture, bad, "smps1"))
		return EINVAL;
	longid = fdt_add_subnode(fixture->tree, 0, "long-id");
	if (longid < 0 || reg_add_child(fixture, longid, "smps1") ||
	    fdt_setprop_string(fixture->tree, longid, "qcom,pmic-id",
			       "abcdefghi") < 0)
		return EINVAL;
	rollback = fdt_add_subnode(fixture->tree, 0, "rollback");
	if (rollback < 0 || reg_add_child(fixture, rollback, "smps1") ||
	    reg_add_child(fixture, rollback, "unknown") ||
	    fdt_setprop_string(fixture->tree, rollback, "qcom,pmic-id",
			       "b") < 0)
		return EINVAL;
	empty = fdt_add_subnode(fixture->tree, 0, "empty");
	if (empty < 0 ||
	    fdt_setprop_string(fixture->tree, empty, "qcom,pmic-id", "c") < 0)
		return EINVAL;
	fixture->parent = of_path_offset(fixture->tree, "/regulators");
	if (fixture->parent < 0)
		return EINVAL;
	return 0;
}

static int reg_fixture_init(reg_test_fixture *fixture)
{
	static const qcom_cmd_db_fake_entry entries[] = {
		{.name = "smpa1", .address = REG_TEST_ARC_BASE + 0},
		{.name = "ldoa1", .address = REG_TEST_ARC_BASE + 1},
		{.name = "boba1", .address = REG_TEST_ARC_BASE + 2},
		{.name = "vsa1",  .address = REG_TEST_ARC_BASE + 3},
		{.name = "smpb1", .address = REG_TEST_ARC_BASE + 4},
	};
	int r;

	memzero(fixture, sizeof(*fixture));
	strlcpy(fixture->dev.id, "rpmh-regulator-selftest",
		sizeof(fixture->dev.id));
	r = qcom_cmd_db_fake_build(fixture->db, sizeof(fixture->db), entries,
				   ARRAY_SIZE(entries));
	if (r)
		return r;
	fixture->owned = qcom_cmd_db_test_snapshot(&fixture->owned_size);
	if (!qcom_cmd_db_test_restore(NULL, fixture->db, sizeof(fixture->db)))
		return EINVAL;
	return reg_build_tree(fixture);
}

static int reg_fixture_cleanup(reg_test_fixture *fixture)
{
	int r = reg_remove(fixture);

	(void)rpmh_unregister_controller(&fixture->rsc);
	(void)qcom_cmd_db_test_restore(fixture->owned, NULL, 0);
	return r;
}

static const struct {
	const char *compatible;
	unsigned int count;
} reg_expected[] = {
	{"qcom,pm8005-rpmh-regulators", 4},
	{"qcom,pm8009-rpmh-regulators", 9},
	{"qcom,pm8009-1-rpmh-regulators", 9},
	{"qcom,pm8010-rpmh-regulators", 7},
	{"qcom,pm8150-rpmh-regulators", 28},
	{"qcom,pm8150l-rpmh-regulators", 20},
	{"qcom,pm8350-rpmh-regulators", 22},
	{"qcom,pm8350c-rpmh-regulators", 24},
	{"qcom,pm8450-rpmh-regulators", 10},
	{"qcom,pm8550-rpmh-regulators", 19},
	{"qcom,pm8550ve-rpmh-regulators", 11},
	{"qcom,pm8550vs-rpmh-regulators", 9},
	{"qcom,pm8998-rpmh-regulators", 43},
	{"qcom,pmg1110-rpmh-regulators", 1},
	{"qcom,pmi8998-rpmh-regulators", 1},
	{"qcom,pm6150-rpmh-regulators", 24},
	{"qcom,pm6150l-rpmh-regulators", 20},
	{"qcom,pm6350-rpmh-regulators", 23},
	{"qcom,pmc8180-rpmh-regulators", 28},
	{"qcom,pmc8180c-rpmh-regulators", 20},
	{"qcom,pmc8380-rpmh-regulators", 11},
	{"qcom,pmcx0102-rpmh-regulators", 14},
	{"qcom,pmh0101-rpmh-regulators", 20},
	{"qcom,pmh0104-rpmh-regulators", 4},
	{"qcom,pmh0110-rpmh-regulators", 14},
	{"qcom,pmm8155au-rpmh-regulators", 28},
	{"qcom,pmm8654au-rpmh-regulators", 18},
	{"qcom,pmx55-rpmh-regulators", 23},
	{"qcom,pmx65-rpmh-regulators", 28},
	{"qcom,pmx75-rpmh-regulators", 30},
	{"qcom,pm7325-rpmh-regulators", 27},
	{"qcom,pm7550-rpmh-regulators", 30},
	{"qcom,pmr735a-rpmh-regulators", 10},
	{"qcom,pmr735b-rpmh-regulators", 12},
	{"qcom,pmr735d-rpmh-regulators", 7},
	{"qcom,pm660-rpmh-regulators", 24},
	{"qcom,pm660l-rpmh-regulators", 13},
};

static bool reg_check_tables(unsigned int *matches, unsigned int *distinct)
{
	static uint8_t seen[ARRAY_SIZE(reg_expected)];
	const struct rpmh_vreg_init_data *tables[64];
	const of_match *match;
	bool valid = true;

	*distinct = 0;
	for (match = rpmh_regulator_driver.of; match && match->compatible;
	     match++) {
		const struct rpmh_vreg_init_data *table = match->data;
		unsigned int count, found = UINT_MAX;

		(*matches)++;
		for (size_t i = 0; i < ARRAY_SIZE(reg_expected); i++)
			if (!strcmp(reg_expected[i].compatible, match->compatible))
				found = (unsigned int)i;
		if (found == UINT_MAX || seen[found])
			valid = false;
		else
			seen[found] = 1;
		if (found == UINT_MAX || !seen[found])
			continue;
		count = reg_table_count(table);
		if (count != reg_expected[found].count)
			valid = false;
		for (unsigned int i = 0; i < count; i++) {
			const struct rpmh_vreg_init_data *rail = &table[i];
			const struct rpmh_vreg_hw_data *hw = rail->hw_data;
			unsigned int last = 0;

			if (!rail->name || !*rail->name || strlen(rail->name) > 8 ||
			    rail->index <= 0 ||
			    (rail->supply_name && !*rail->supply_name) ||
			    !hw || !hw->ops ||
			    rail->vreg_hw_type >= NUM_REGULATOR_TYPES ||
			    (rail->vreg_hw_type == VS) !=
				    (hw->regulator_type == XOB))
				valid = false;
			if (!hw || !hw->voltage_ranges || hw->n_linear_ranges <= 0)
				continue;
			for (int range = 0; range < hw->n_linear_ranges; range++) {
				const struct linear_range *lr = &hw->voltage_ranges[range];

				if (lr->min_sel != last || lr->max_sel < lr->min_sel)
					valid = false;
				last = lr->max_sel + 1;
			}
			if (last != (unsigned int)hw->n_voltages &&
			    !(last == 216 && hw->n_voltages == 215))
				valid = false;
		}
	}
	for (size_t i = 0; i < ARRAY_SIZE(reg_expected); i++)
		if (!seen[i])
			valid = false;
	for (match = rpmh_regulator_driver.of; match && match->compatible;
	     match++) {
		unsigned int i;

		for (i = 0; i < *distinct; i++)
			if (tables[i] == match->data)
				break;
		if (i == *distinct)
			tables[(*distinct)++] = match->data;
	}
	return valid;
}

static const struct rpmh_vreg_init_data *reg_find_table(const char *compatible)
{
	for (const of_match *match = rpmh_regulator_driver.of;
	     match && match->compatible; match++)
		if (!strcmp(match->compatible, compatible))
			return match->data;
	return NULL;
}

static bool reg_platform_covered(const char *const pmics[], size_t count)
{
	for (size_t i = 0; i < count; i++)
		if (!reg_find_table(pmics[i]))
			return false;
	return true;
}

typedef struct down_test_fixture {
	uint8_t db[REG_TEST_STORAGE];
	uint8_t tree_storage[REG_TEST_TREE];
	uint8_t regs[REG_TEST_REGS];
	rpmh_rsc rsc;
	device dev;
	fdt tree;
	const void *owned;
	size_t owned_size;
	bool probed;
} down_test_fixture;

static bool down_vote(down_test_fixture *fixture, unsigned int state,
		      uint32_t address, uint32_t data)
{
	rpmh_tcs_group *group = &fixture->rsc.groups[state];

	for (unsigned int i = 0; i < group->count * group->commands_per_tcs; i++) {
		unsigned int tcs = group->offset + i / group->commands_per_tcs;
		unsigned int command = i % group->commands_per_tcs;
		uint8_t *slot = fixture->regs + fixture->rsc.tcs_stride * tcs +
			fixture->rsc.registers->command_stride * command;

		if (mmio_read32(slot + fixture->rsc.registers->command_address) == address &&
		    mmio_read32(slot + fixture->rsc.registers->command_data) == data)
			return true;
	}
	return false;
}

static int down_init_rsc(down_test_fixture *fixture)
{
	fixture->rsc = (rpmh_rsc){
		.dev = &fixture->dev,
		.base = fixture->regs,
		.tcs_base = fixture->regs,
		.size = REG_TEST_REGS,
		.tcs_size = REG_TEST_REGS,
		.registers = &rpmh_layout_v3,
		.tcs_stride = REG_TEST_STRIDE,
		.groups[RPMH_ACTIVE_TCS] = {
			.type = RPMH_ACTIVE_TCS, .offset = 0, .count = 2,
			.commands_per_tcs = RPMH_MAX_COMMANDS,
		},
		.groups[RPMH_SLEEP_TCS] = {
			.type = RPMH_SLEEP_TCS, .offset = 2, .count = 1,
			.commands_per_tcs = RPMH_MAX_COMMANDS,
		},
		.groups[RPMH_WAKE_TCS] = {
			.type = RPMH_WAKE_TCS, .offset = 3, .count = 1,
			.commands_per_tcs = RPMH_MAX_COMMANDS,
		},
	};
	spinlock_init(&fixture->rsc.lock);
	for (unsigned int tcs = 0; tcs < fixture->rsc.groups[RPMH_ACTIVE_TCS].count; tcs++)
		for (unsigned int command = 0;
		     command < fixture->rsc.groups[RPMH_ACTIVE_TCS].commands_per_tcs;
		     command++) {
			size_t offset = fixture->rsc.tcs_stride * tcs +
				fixture->rsc.registers->command_stride * command +
				fixture->rsc.registers->command_status;

			mmio_write32(fixture->regs + offset, RPMH_CMD_STATUS_COMPLETE);
		}
	return rpmh_register_controller(&fixture->rsc);
}

static int down_probe(down_test_fixture *fixture, int node)
{
	const of_match *match;
	int r;

	for (match = rpmh_downstream_driver.of; match && match->compatible;
	     match++)
		if (!fdt_node_check_compatible(fixture->tree, node,
					       match->compatible))
			break;
	if (!match || !match->compatible)
		return ENOENT;
	fixture->dev.status = DEVICE_STOPPED;
	fixture->dev.driver = &rpmh_downstream_driver;
	fixture->dev.data = zalloc(rpmh_downstream_driver.data_size);
	if (!fixture->dev.data)
		return ENOMEM;
	fixture->dev.of = (of_node){.fdt = &fixture->tree, .node = node};
	fixture->dev.of.match = (of_match *)match;
	if ((r = device_register(drv_system, &fixture->dev)) != 0)
		goto fail;
	if ((r = driver_call_probe(&fixture->dev)) != 0) {
		(void)device_unregister(&fixture->dev);
		goto fail;
	}
	fixture->probed = true;
	return 0;
fail:
	free(fixture->dev.data);
	fixture->dev.data = NULL;
	return r;
}

static int down_remove(down_test_fixture *fixture)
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

static int down_child(fdt tree, int parent, const char *name, const char *rail,
		      uint32_t set, int voltage)
{
	int node = fdt_add_subnode(tree, parent, name);

	if (node < 0 || fdt_setprop_string(tree, node, "regulator-name", rail) < 0 ||
	    fdt_setprop_u32(tree, node, "qcom,set", set) < 0)
		return -1;
	if (voltage >= 0 &&
	    fdt_setprop_u32(tree, node, "qcom,init-voltage", (uint32_t)voltage) < 0)
		return -1;
	return node;
}

static int down_parent(fdt tree, const char *name, const char *compatible,
		       const char *resource, const char *hw_type)
{
	int node = fdt_add_subnode(tree, 0, name);

	if (node < 0 || fdt_setprop_string(tree, node, "compatible", compatible) < 0 ||
	    fdt_setprop_string(tree, node, "qcom,resource-name", resource) < 0)
		return -1;
	if (hw_type && fdt_setprop_string(tree, node, "qcom,regulator-type", hw_type) < 0)
		return -1;
	return node;
}

static int down_build_tree(down_test_fixture *fixture)
{
	fdt32_t modes[] = {
		cpu_to_fdt32(1), cpu_to_fdt32(2), cpu_to_fdt32(3), cpu_to_fdt32(4),
	};
	fdt32_t thresholds[] = {
		cpu_to_fdt32(1000), cpu_to_fdt32(10000),
		cpu_to_fdt32(100000), cpu_to_fdt32(500000),
	};
	int node, vrm, arc, xob, pbs;

	fixture->tree = fixture->tree_storage;
	if (fdt_create_empty_tree(fixture->tree, REG_TEST_TREE) < 0)
		return ENOMEM;
	vrm = down_parent(fixture->tree, "vrm", "qcom,rpmh-vrm-regulator",
			  "vrm1", "pmic5-hfsmps");
	if (vrm < 0 ||
	    fdt_setprop(fixture->tree, vrm, "qcom,always-wait-for-ack", NULL, 0) < 0 ||
	    fdt_setprop(fixture->tree, vrm, "qcom,send-defaults", NULL, 0) < 0 ||
	    fdt_setprop(fixture->tree, vrm, "qcom,supported-modes", modes,
			sizeof(modes)) < 0 ||
	    fdt_setprop(fixture->tree, vrm, "qcom,mode-threshold-currents", thresholds,
			sizeof(thresholds)) < 0 ||
	    down_child(fixture->tree, vrm, "rail1", "vdd1", 3, 1000000) < 0 ||
	    down_child(fixture->tree, vrm, "rail2", "vdd2", 1, 900000) < 0 ||
	    fdt_setprop_u32(fixture->tree,
			    of_path_offset(fixture->tree, "/vrm/rail1"),
			    "qcom,init-enable", 1) < 0 ||
	    fdt_setprop_u32(fixture->tree,
			    of_path_offset(fixture->tree, "/vrm/rail1"),
			    "qcom,init-mode", 3) < 0)
		return EINVAL;
	arc = down_parent(fixture->tree, "arc", "qcom,rpmh-arc-regulator",
			  "arc1", "pmic5-ldo");
	if (arc < 0 || down_child(fixture->tree, arc, "cx", "vddcx", 3, -1) < 0 ||
	    down_child(fixture->tree, arc, "cx2", "vddcx2", 3, -1) < 0 ||
	    fdt_setprop_u32(fixture->tree, of_path_offset(fixture->tree, "/arc/cx"),
			    "qcom,init-voltage-level", 2) < 0 ||
	    fdt_setprop_u32(fixture->tree,
			    of_path_offset(fixture->tree, "/arc/cx2"),
			    "qcom,init-voltage-level", 3) < 0)
		return EINVAL;
	node = down_parent(fixture->tree, "arc-noenable", "qcom,rpmh-arc-regulator",
			   "arc2", "pmic5-ldo");
	if (node < 0 || down_child(fixture->tree, node, "mm", "vddmm", 3, -1) < 0 ||
	    fdt_setprop_u32(fixture->tree,
			    of_path_offset(fixture->tree, "/arc-noenable/mm"),
			    "qcom,init-voltage-level", 1) < 0)
		return EINVAL;
	node = down_parent(fixture->tree, "bad-arc", "qcom,rpmh-arc-regulator",
			   "arc1", "pmic5-ldo");
	if (node < 0 || down_child(fixture->tree, node, "cx", "vddbad", 3, -1) < 0 ||
	    fdt_setprop_u32(fixture->tree,
			    of_path_offset(fixture->tree, "/bad-arc/cx"),
			    "qcom,init-voltage-level", 99) < 0)
		return EINVAL;
	xob = down_parent(fixture->tree, "xob", "qcom,rpmh-xob-regulator",
			  "xob1", "pmic5-bob");
	node = xob < 0 ? -1 : down_child(fixture->tree, xob, "lvs1", "lvs1", 3, -1);
	if (node < 0 ||
	    fdt_setprop_u32(fixture->tree, node, "regulator-min-microvolt", 1800000) < 0 ||
	    fdt_setprop_u32(fixture->tree, node, "regulator-max-microvolt", 1800000) < 0)
		return EINVAL;
	pbs = down_parent(fixture->tree, "pbs", "qcom,rpmh-pbs-regulator",
			  "pbs1", "pmic5-ldo");
	if (pbs < 0 || down_child(fixture->tree, pbs, "trigger", "pbs-trigger", 3, -1) < 0)
		return EINVAL;
	node = down_parent(fixture->tree, "bad-type", "qcom,rpmh-vrm-regulator",
			   "vrm1", "bogus");
	if (node < 0 || down_child(fixture->tree, node, "rail", "vddbad", 3, 1000000) < 0)
		return EINVAL;
	node = down_parent(fixture->tree, "bad-set", "qcom,rpmh-vrm-regulator",
			   "vrm1", "pmic5-hfsmps");
	if (node < 0 || down_child(fixture->tree, node, "rail", "vddbad", 0, 1000000) < 0)
		return EINVAL;
	node = down_parent(fixture->tree, "bad-modes", "qcom,rpmh-vrm-regulator",
			   "vrm1", "pmic5-hfsmps");
	if (node < 0 ||
	    fdt_setprop(fixture->tree, node, "qcom,supported-modes", modes, 8) < 0 ||
	    fdt_setprop(fixture->tree, node, "qcom,mode-threshold-currents",
			(fdt32_t[]){cpu_to_fdt32(10000), cpu_to_fdt32(1000)}, 8) < 0 ||
	    down_child(fixture->tree, node, "rail", "vddbad", 3, 1000000) < 0)
		return EINVAL;
	node = down_parent(fixture->tree, "pmic7-ldo", "qcom,rpmh-vrm-regulator",
			   "vrm1", "pmic7-ldo");
	if (node < 0 ||
	    fdt_setprop(fixture->tree, node, "qcom,supported-modes", modes,
			sizeof(modes)) < 0 ||
	    fdt_setprop(fixture->tree, node, "qcom,mode-threshold-currents", thresholds,
			sizeof(thresholds)) < 0 ||
	    down_child(fixture->tree, node, "ldo", "vdd-pmic7", 3, 1200000) < 0 ||
	    fdt_setprop_u32(fixture->tree,
			    fdt_path_offset(fixture->tree, "/pmic7-ldo/ldo"),
			    "qcom,init-mode", 3) < 0)
		return EINVAL;
	node = down_parent(fixture->tree, "pmic7-ftsmps", "qcom,rpmh-vrm-regulator",
			   "vrm1", "pmic7-ftsmps");
	if (node < 0 ||
	    fdt_setprop(fixture->tree, node, "qcom,supported-modes",
			(fdt32_t[]){cpu_to_fdt32(1), cpu_to_fdt32(4)}, 8) < 0 ||
	    fdt_setprop(fixture->tree, node, "qcom,mode-threshold-currents",
			(fdt32_t[]){cpu_to_fdt32(0), cpu_to_fdt32(10000)}, 8) < 0 ||
	    down_child(fixture->tree, node, "smps", "vdd-pmic7", 3, 900000) < 0 ||
	    fdt_setprop_u32(fixture->tree,
			    fdt_path_offset(fixture->tree, "/pmic7-ftsmps/smps"),
			    "qcom,init-mode", 4) < 0)
		return EINVAL;
	node = down_parent(fixture->tree, "arc-wide", "qcom,rpmh-arc-regulator",
			   "arc3", NULL);
	if (node < 0 || down_child(fixture->tree, node, "gfx", "vddgfx", 3, -1) < 0 ||
	    fdt_setprop_u32(fixture->tree,
			    fdt_path_offset(fixture->tree, "/arc-wide/gfx"),
			    "qcom,init-voltage-level", 448) < 0)
		return EINVAL;
	node = down_parent(fixture->tree, "wrong-type", "qcom,rpmh-arc-regulator",
			   "vrm1", "pmic5-ldo");
	if (node < 0 || down_child(fixture->tree, node, "cx", "vddbad", 3, -1) < 0)
		return EINVAL;
	return 0;
}

static int down_fixture_init(down_test_fixture *fixture)
{
	static const uint8_t arc_aux[40] = {0, 0, 1, 0, 2, 0};
	static const uint8_t arc_wide_aux[] = {
		0, 0, 1, 0, 1, 0, 52, 0, 54, 0, 56, 0, 60, 0, 64, 0,
		76, 0, 80, 0, 128, 0, 144, 0, 192, 0, 224, 0, 0, 1,
		128, 1, 160, 1, 176, 1, 192, 1, 196, 1,
	};
	static const qcom_cmd_db_fake_entry entries[] = {
		{.name = "vrm1", .address = 0x41000},
		{.name = "pbs1", .address = 0x42000},
		{.name = "arc1", .address = 0x31000, .data = arc_aux,
		 .length = sizeof(arc_aux)},
		{.name = "arc2", .address = 0x32000, .data = arc_aux,
		 .length = sizeof(arc_aux)},
		{.name = "arc3", .address = 0x33000, .data = arc_wide_aux,
		 .length = sizeof(arc_wide_aux)},
		{.name = "xob1", .address = 0x03000},
	};
	int r;

	memzero(fixture, sizeof(*fixture));
	strlcpy(fixture->dev.id, "rpmh-downstream-selftest",
		sizeof(fixture->dev.id));
	r = qcom_cmd_db_fake_build(fixture->db, sizeof(fixture->db), entries,
				   ARRAY_SIZE(entries));
	if (r)
		return r;
	fixture->owned = qcom_cmd_db_test_snapshot(&fixture->owned_size);
	if (!qcom_cmd_db_test_restore(NULL, fixture->db, sizeof(fixture->db)))
		return EINVAL;
	return down_build_tree(fixture);
}

static int reg_downstream_test(unsigned int *passed, unsigned int *failed)
{
	static down_test_fixture fixture;
	rpmh_downstream_data *data;
	rpmh_downstream_rail *rail_all, *rail_active, *arc_first, *arc_second;
	int r;

#define check(condition, what) do { \
	if (condition) \
		(*passed)++; \
	else { \
		(*failed)++; \
		log_error("FAIL: %s", what); \
	} \
} while (0)

	check(!down_fixture_init(&fixture) && !down_init_rsc(&fixture) &&
	      !down_probe(&fixture, of_path_offset(fixture.tree, "/vrm")),
	      "probe a downstream VRM with two voters");
	data = fixture.dev.data;
	rail_all = NULL;
	rail_active = NULL;
	for (unsigned int i = 0; data && i < data->count; i++) {
		if (!strcmp(data->rails[i].name, "vdd1"))
			rail_all = &data->rails[i];
		else if (!strcmp(data->rails[i].name, "vdd2"))
			rail_active = &data->rails[i];
	}
	check(data && data->count == 2, "parse two downstream rails");
	check(data && data->mode_count == 4, "parse four downstream modes");
	check(data && data->always_wait_for_ack, "parse downstream always-wait");
	check(rail_all && rail_all->set == 3, "parse the sleep/active set bits");
	check(rail_active && rail_active->set == 1, "parse the active-only set bit");
	check(down_vote(&fixture, RPMH_ACTIVE_TCS, 0x41000, 1000),
	      "send the initial voltage default");
	check(down_vote(&fixture, RPMH_ACTIVE_TCS, 0x41004, 1),
	      "send the initial enable default");
	check(down_vote(&fixture, RPMH_ACTIVE_TCS, 0x41008, 6),
	      "send the initial mode default");
	check(rail_all && rail_all->mode == REGULATOR_MODE_NORMAL,
	      "translate the initial mode to the framework value");
	if (!rail_all || !rail_active)
		goto done;
	check(!rail_all->rdev->desc->ops->set_voltage_sel(rail_active->rdev, 1400),
	      "set an active-only rail voltage");
	check(down_vote(&fixture, RPMH_ACTIVE_TCS, 0x41000, 1400) &&
	      down_vote(&fixture, RPMH_WAKE_TCS, 0x41000, 1400),
	      "aggregate the active-only rail in the active set");
	check(down_vote(&fixture, RPMH_SLEEP_TCS, 0x41000, 1000),
	      "keep an active-only voter out of the sleep set");
	check(!rail_all->rdev->desc->ops->set_voltage_sel(rail_all->rdev, 1300),
	      "set a rail present in both voter sets");
	check(down_vote(&fixture, RPMH_ACTIVE_TCS, 0x41000, 1400),
	      "keep the active aggregate above the sleep vote");
	check(down_vote(&fixture, RPMH_SLEEP_TCS, 0x41000, 1300),
	      "update the sleep vote independently");
	check(!rail_all->rdev->desc->ops->set_mode(rail_all->rdev,
						   REGULATOR_MODE_FAST) &&
	      down_vote(&fixture, RPMH_ACTIVE_TCS, 0x41008, 7),
	      "set a downstream mode through the parsed map");
	check(rail_all->rdev->desc->ops->set_mode(rail_all->rdev, 6) == EINVAL &&
	      rail_active->rdev->desc->ops->set_voltage_sel(rail_active->rdev, 9000) ==
		      EINVAL,
	      "reject unknown mode and selector values");
	check(down_remove(&fixture) == 0,
	      "remove the downstream VRM provider");
	check(down_probe(&fixture, fdt_path_offset(fixture.tree, "/pmic7-ldo")) == 0,
	      "probe a PMIC7 LDO with AUTO mode");
	data = fixture.dev.data;
	check(data && data->count == 1 && data->mode_count == 4 &&
	      data->rails[0].mode == REGULATOR_MODE_NORMAL &&
	      data->rails[0].request[2] == 5,
	      "translate PMIC7 AUTO to the OPM hardware request");
	check(data && !data->rails[0].rdev->desc->ops->set_mode(
		      data->rails[0].rdev, REGULATOR_MODE_IDLE) &&
	      down_vote(&fixture, RPMH_ACTIVE_TCS, 0x41008, 4),
	      "switch a PMIC7 LDO to low power mode");
	check(data && !data->rails[0].rdev->desc->ops->set_mode(
		      data->rails[0].rdev, REGULATOR_MODE_NORMAL) &&
	      down_vote(&fixture, RPMH_ACTIVE_TCS, 0x41008, 5),
	      "restore a PMIC7 LDO to automatic mode");
	check(down_remove(&fixture) == 0, "remove the PMIC7 LDO provider");
	check(down_probe(&fixture, fdt_path_offset(fixture.tree, "/pmic7-ftsmps")) == 0,
	      "probe a PMIC7 FTSMPS with the PMIC5 mode encoding");
	data = fixture.dev.data;
	check(data && data->count == 1 && data->mode_count == 2 &&
	      data->rails[0].mode == REGULATOR_MODE_FAST &&
	      data->rails[0].request[2] == 7,
	      "translate PMIC7 FTSMPS high power mode");
	check(data && !data->rails[0].rdev->desc->ops->set_mode(
		      data->rails[0].rdev, REGULATOR_MODE_STANDBY) &&
	      down_vote(&fixture, RPMH_ACTIVE_TCS, 0x41008, 3),
	      "vote PMIC7 FTSMPS retention mode");
	check(down_remove(&fixture) == 0, "remove the PMIC7 FTSMPS provider");
	check(down_probe(&fixture, fdt_path_offset(fixture.tree, "/arc-wide")) == 0,
	      "probe an ARC resource with twenty unpadded levels");
	data = fixture.dev.data;
	check(data && data->level_count == 20 && data->levels[19] == 453 &&
	      data->rails[0].selector == 18,
	      "retain ARC levels beyond the old sixteen-level limit");
	check(data && !data->rails[0].rdev->desc->ops->enable(data->rails[0].rdev) &&
	      down_vote(&fixture, RPMH_ACTIVE_TCS, 0x33000, 19),
	      "hold the twentieth ARC boot corner until sync_state");
	check(down_remove(&fixture) == 0, "remove the twenty-level ARC provider");

	check(down_probe(&fixture, of_path_offset(fixture.tree, "/arc")) == 0,
	      "probe an ARC level regulator");
	data = fixture.dev.data;
	arc_first = arc_second = NULL;
	for (unsigned int i = 0; data && i < data->count; i++) {
		if (!strcmp(data->rails[i].name, "vddcx"))
			arc_first = &data->rails[i];
		if (!strcmp(data->rails[i].name, "vddcx2"))
			arc_second = &data->rails[i];
	}
	check(data && arc_first && arc_second && data->count == 2 && data->level_count == 3 &&
	      data->levels[2] == 3 && arc_first->selector == 1 &&
	      arc_second->selector == 2 &&
	      !(arc_second->valid & BIT(1)),
	      "parse ARC levels and leave the second enable unspecified");
	check(data && !down_vote(&fixture, RPMH_ACTIVE_TCS, 0x31000, 0),
	      "do not vote an ARC rail before a consumer requests it");
	check(arc_first && !arc_first->rdev->desc->ops->enable(arc_first->rdev) &&
	      down_vote(&fixture, RPMH_ACTIVE_TCS, 0x31000, 2),
	      "hold the boot corner when a consumer enables the rail");
	check(arc_first && !arc_first->rdev->desc->ops->set_voltage_sel(
		      arc_first->rdev, 0) &&
	      arc_first->selector == 0 &&
	      down_vote(&fixture, RPMH_ACTIVE_TCS, 0x31000, 2),
	      "keep a low consumer vote from dropping the boot corner");
	check(arc_first && !arc_first->rdev->desc->ops->set_voltage_sel(
		      arc_first->rdev, 1) &&
	      !rpmh_downstream_sync(data) && data->state_synced &&
	      down_vote(&fixture, RPMH_ACTIVE_TCS, 0x31000, 1),
	      "release the boot corner to the enabled consumer at sync_state");
	check(data && !rpmh_downstream_sync(data) &&
	      down_vote(&fixture, RPMH_ACTIVE_TCS, 0x31000, 1),
	      "keep the released vote across another sync_state");
	check(down_remove(&fixture) == 0, "remove the ARC provider");
	check(down_probe(&fixture, of_path_offset(fixture.tree, "/arc-noenable")) == 0,
	      "probe an ARC rail without an enable request");
	data = fixture.dev.data;
	check(data && rpmh_downstream_sync(data) == EAGAIN &&
	      !data->state_synced &&
	      !down_vote(&fixture, RPMH_ACTIVE_TCS, 0x32000, 0),
	      "never send off for a rail that was not enabled");
	check(down_remove(&fixture) == 0, "remove the unenabled ARC provider");
	check(down_probe(&fixture, of_path_offset(fixture.tree, "/bad-arc")) == EINVAL,
	      "reject an ARC level outside the parsed table");

	check(down_probe(&fixture, of_path_offset(fixture.tree, "/xob")) == 0,
	      "probe a fixed XOB regulator");
	data = fixture.dev.data;
	check(data && data->count == 1 && data->rails[0].desc.fixed_uV == 1800000 &&
	      !data->rails[0].rdev->desc->ops->enable(data->rails[0].rdev) &&
	      down_vote(&fixture, RPMH_ACTIVE_TCS, 0x03004, 1),
	      "enable an XOB in the enable register");
	check(down_remove(&fixture) == 0, "remove the XOB provider");

	check(down_probe(&fixture, of_path_offset(fixture.tree, "/pbs")) == 0,
	      "probe a PBS trigger");
	data = fixture.dev.data;
	check(data && data->count == 1 &&
	      !data->rails[0].rdev->desc->ops->enable(data->rails[0].rdev) &&
	      down_vote(&fixture, RPMH_ACTIVE_TCS, 0x42000, 1),
	      "trigger a PBS sequence in register zero");
	check(down_remove(&fixture) == 0, "remove the PBS provider");

	check(down_probe(&fixture, of_path_offset(fixture.tree, "/bad-type")) == EINVAL,
	      "reject an unknown downstream regulator type");
	check(down_probe(&fixture, of_path_offset(fixture.tree, "/bad-set")) == EINVAL,
	      "reject an empty downstream voter set");
	check(down_probe(&fixture, of_path_offset(fixture.tree, "/bad-modes")) == EINVAL,
	      "reject non-increasing mode thresholds");
	check(down_probe(&fixture, of_path_offset(fixture.tree, "/wrong-type")) == EINVAL,
	      "reject a mismatched Command DB resource type");
done:
	r = down_remove(&fixture);
	(void)rpmh_unregister_controller(&fixture.rsc);
	(void)qcom_cmd_db_test_restore(fixture.owned, NULL, 0);
	if (r)
		(*failed)++;
#undef check
	return r;
}

static int down_review_init(down_test_fixture *fixture, const uint8_t *levels,
			    size_t length)
{
	qcom_cmd_db_fake_entry entry = {
		.name = levels ? "arc16" : "vrm1",
		.address = levels ? 0x31000 : 0x41000,
		.data = levels, .length = length,
	};
	int r;

	memzero(fixture, sizeof(*fixture));
	strlcpy(fixture->dev.id, "rpmh-review-selftest", sizeof(fixture->dev.id));
	fixture->tree = fixture->tree_storage;
	if (fdt_create_empty_tree(fixture->tree, REG_TEST_TREE))
		return EINVAL;
	r = qcom_cmd_db_fake_build(fixture->db, sizeof(fixture->db), &entry, 1);
	if (r)
		return r;
	fixture->owned = qcom_cmd_db_test_snapshot(&fixture->owned_size);
	if (!qcom_cmd_db_test_restore(NULL, fixture->db, sizeof(fixture->db)))
		return EINVAL;
	return down_init_rsc(fixture);
}

static int down_review_cleanup(down_test_fixture *fixture)
{
	int r = down_remove(fixture);
	int removed = rpmh_unregister_controller(&fixture->rsc);
	bool restored = qcom_cmd_db_test_restore(fixture->db, fixture->owned,
					       fixture->owned_size);

	return r ? r : removed ? removed : restored ? 0 : EIO;
}

static int down_arc16_review(unsigned int *passed, unsigned int *failed)
{
	static const char *const socs[] = {"SM8550", "SM8750", "SC8280XP", "SDM845"};
	static const uint16_t corners[16] = {
		0, 16, 32, 48, 64, 80, 96, 128,
		144, 192, 224, 256, 288, 384, 416, 512,
	};
	static down_test_fixture fixture;
	uint8_t bytes[32];
	int r = 0;

#define check(condition, what) do { \
	if (condition) (*passed)++; \
	else { (*failed)++; log_error("FAIL: %s: %s", socs[soc], what); } \
} while (0)
	for (unsigned int soc = 0; soc < ARRAY_SIZE(socs); soc++) {
		for (unsigned int padded = 0; padded < 2; padded++) {
			unsigned int count = padded ? 8 + soc : ARRAY_SIZE(corners);
			unsigned int selected = count / 2;
			int node, child;

			memzero(bytes, sizeof(bytes));
			for (unsigned int level = 0; level < count; level++) {
				bytes[level * 2] = corners[level] & 0xff;
				bytes[level * 2 + 1] = corners[level] >> 8;
			}
			r = down_review_init(&fixture, bytes, sizeof(bytes));
			check(!r, "initialize a 32-byte command DB table");
			if (r)
				return r;
			node = down_parent(fixture.tree, "arc16", "qcom,rpmh-arc-regulator", "arc16", NULL);
			child = node < 0 ? -1 : down_child(fixture.tree, node, "rail", "arc16-review", 3, -1);
			r = child < 0 ? EINVAL : fdt_setprop_u32(fixture.tree, child,
				"qcom,init-voltage-level", corners[selected] + 1);
			if (!r)
				r = down_probe(&fixture, node);
			check(!r, "probe exact sixteen-level and zero-padded tables");
			if (!r) {
				rpmh_downstream_data *data = fixture.dev.data;
				rpmh_downstream_rail *rail = &data->rails[0];
				const regulator_ops *ops = rail->rdev->desc->ops;

				check(data->level_count == count, "preserve the valid level count");
				for (unsigned int level = 0; level < count; level++)
					check(data->levels[level] == corners[level] + 1U &&
					      ops->list_voltage(rail->rdev, level) == corners[level] + 1,
					      "preserve every little-endian corner and selector mapping");
				check(rail->selector == selected && ops->get_voltage_sel(rail->rdev) == selected,
				      "preserve the initial corner selector");
				check(ops->list_voltage(rail->rdev, count) == -EINVAL &&
				      ops->set_voltage_sel(rail->rdev, count) == EINVAL,
				      "reject selectors beyond valid levels or into zero padding");
				check(!ops->enable(rail->rdev) &&
				      down_vote(&fixture, RPMH_ACTIVE_TCS, 0x31000, count - 1),
				      "retain the exact maximum boot selector");
				check(!rpmh_downstream_sync(data) && data->state_synced &&
				      down_vote(&fixture, RPMH_ACTIVE_TCS, 0x31000, selected),
				      "release the boot vote to the original selected corner");
			}
			check(!down_review_cleanup(&fixture), "restore the command DB and RSC");
		}
	}
#undef check
	return r;
}

static int down_pmic7_review(unsigned int *passed, unsigned int *failed)
{
	static const struct {
		const char *name;
		uint32_t hardware[5], framework[5];
		bool bypass;
	} cases[] = {
		{"pmic7-ldo", {0, 3, 4, 5, 7},
		 {0, REGULATOR_MODE_STANDBY, REGULATOR_MODE_IDLE, REGULATOR_MODE_NORMAL, REGULATOR_MODE_FAST}, false},
		{"pmic7-hfsmps", {0, 3, 4, 6, 7},
		 {0, REGULATOR_MODE_STANDBY, REGULATOR_MODE_IDLE, REGULATOR_MODE_NORMAL, REGULATOR_MODE_FAST}, false},
		{"pmic7-ftsmps", {0, 3, 0, 0, 7},
		 {0, REGULATOR_MODE_STANDBY, 0, 0, REGULATOR_MODE_FAST}, false},
		{"pmic7-bob", {2, 0, 4, 6, 7},
		 {REGULATOR_MODE_STANDBY, 0, REGULATOR_MODE_IDLE, REGULATOR_MODE_NORMAL, REGULATOR_MODE_FAST}, false},
		{"pmic5-ldo", {0, 3, 4, 0, 7},
		 {0, REGULATOR_MODE_STANDBY, REGULATOR_MODE_IDLE, 0, REGULATOR_MODE_FAST}, false},
		{"pmic5-ldo", {0, 3, 4, 0, 7},
		 {0, REGULATOR_MODE_STANDBY, REGULATOR_MODE_IDLE, 0, REGULATOR_MODE_FAST}, true},
	};
	static const uint32_t inputs[] = {0, 1, 2, 3, 4, 5, UINT32_MAX};
	static down_test_fixture fixture;
	static rpmh_downstream_mode pmic5_modes[5];
	static bool pmic5_seen[5];
	int r = 0;
	memzero(pmic5_modes,sizeof(pmic5_modes));
	memzero(pmic5_seen,sizeof(pmic5_seen));

#define check(condition, what) do { \
	if (condition) (*passed)++; \
	else { (*failed)++; log_error("FAIL: %s mode %u: %s", cases[alias].name, mode, what); } \
} while (0)
	for (unsigned int alias = 0; alias < ARRAY_SIZE(cases); alias++) {
		for (unsigned int input = 0; input < ARRAY_SIZE(inputs); input++) {
			uint32_t mode = inputs[input];
			uint32_t framework = mode < 5 ? cases[alias].framework[mode] : 0;
			bool pmic5 = !strcmp(cases[alias].name, "pmic5-ldo");
			int node, child;
			if(pmic5&&!mode)continue;

			r = down_review_init(&fixture, NULL, 0);
			check(!r, "initialize PMIC7 command DB fixture");
			if (r)
				return r;
			node = down_parent(fixture.tree, "pmic7", "qcom,rpmh-vrm-regulator", "vrm1", cases[alias].name);
			child = node < 0 ? -1 : down_child(fixture.tree, node, "rail", "pmic7-review", 3, 1200000);
			r = child < 0 ? EINVAL : 0;
			if (!r)
				r = fdt_setprop_u32(fixture.tree, child, "qcom,init-mode", mode);
			if (!r)
				r = fdt_setprop_u32(fixture.tree, node, "qcom,supported-modes", mode);
			if (!r)
				r = fdt_setprop_u32(fixture.tree, node, "qcom,mode-threshold-currents", 0);
			if (!r && pmic5 && cases[alias].bypass && mode) {
				const fdt32_t modes[] = {0, cpu_to_fdt32(mode)};
				const fdt32_t thresholds[] = {0, cpu_to_fdt32(1)};
				r = fdt_setprop(fixture.tree, node, "qcom,supported-modes", modes, sizeof(modes));
				if (!r)
					r = fdt_setprop(fixture.tree, node, "qcom,mode-threshold-currents", thresholds, sizeof(thresholds));
			}
			check(!r, "describe the generic mode and initial vote");
			if (!r)
				r = down_probe(&fixture, fdt_path_offset(fixture.tree, "/pmic7"));
			check(r == (framework ? 0 : EINVAL),
				"accept exactly the Linux and vendor mode set");
			if (!r) {
				rpmh_downstream_data *data = fixture.dev.data;
				rpmh_downstream_rail *rail = &data->rails[0];
				const regulator_ops *ops = rail->rdev->desc->ops;
				rpmh_downstream_mode *parsed = &data->modes[0];
				check(data->mode_count == 1 &&
				      data->bypass_supported == cases[alias].bypass &&
				      parsed->generic == mode &&
				      parsed->hardware == cases[alias].hardware[mode] &&
				      parsed->framework == framework && rail->mode == framework &&
				      !rail->bypassed &&
				      rail->request[2] == cases[alias].hardware[mode],
				      "map the initial generic, framework and hardware modes exactly");
				if(pmic5){
					if(cases[alias].bypass){
						check(pmic5_seen[mode]&&
							pmic5_modes[mode].generic==parsed->generic&&
							pmic5_modes[mode].framework==parsed->framework&&
							pmic5_modes[mode].hardware==parsed->hardware,
							"keep this consumer's mode map when bypass support is added");
					}else{
						pmic5_modes[mode]=*parsed;
						pmic5_seen[mode]=true;
					}
				}
				check(!ops->enable(rail->rdev) &&
				      !ops->set_mode(rail->rdev, framework) &&
				      ops->get_mode(rail->rdev) == framework &&
				      down_vote(&fixture, RPMH_ACTIVE_TCS, 0x41008,
					       cases[alias].hardware[mode]),
				      "emit the exact mode register value");
				if (pmic5 && cases[alias].bypass) {
					bool bypassed = false;
					check(!ops->get_bypass(rail->rdev, &bypassed) && !bypassed,
					      "advertise bypass separately from the framework mode table");
					check(!ops->set_bypass(rail->rdev, true) &&
					      ops->get_mode(rail->rdev) == framework &&
					      !ops->get_bypass(rail->rdev, &bypassed) && bypassed &&
					      down_vote(&fixture, RPMH_ACTIVE_TCS, 0x41008, 2U),
					      "enable bypass without changing the selected framework mode");
					check(!ops->set_mode(rail->rdev, framework) &&
					      !ops->get_bypass(rail->rdev, &bypassed) && bypassed &&
					      rail->request[2] == 2U &&
					      rail->bypass_request == cases[alias].hardware[mode],
					      "select a mode without changing the bypass request");
					check(!ops->set_bypass(rail->rdev, false) &&
					      !ops->get_bypass(rail->rdev, &bypassed) && !bypassed &&
					      rail->request[2] == cases[alias].hardware[mode],
					      "restore the current mode encoding after bypass");
				} else if (pmic5) {
					bool bypassed = false;
					check(ops->set_bypass(rail->rdev, true) == EINVAL &&
					      ops->get_bypass(rail->rdev, &bypassed) == EINVAL,
					      "reject bypass when the supported-mode list omits it");
				}
				check(ops->set_mode(rail->rdev, 0) == EINVAL &&
				      ops->set_mode(rail->rdev, UINT_MAX) == EINVAL &&
				      ops->get_mode(rail->rdev) == framework,
				      "reject invalid framework modes without changing state");
			}
			check(!down_review_cleanup(&fixture), "restore the command DB and RSC");
		}
	}
#undef check
	return r;
}

static int down_supply_fixture(down_test_fixture *fixture, device *consumer)
{
	int node, first, child, parent;
	node = down_parent(fixture->tree, "chain", "qcom,rpmh-vrm-regulator",
			   "vrm1", "pmic7-ldo");
	first = node < 0 ? -1 : down_child(fixture->tree, node,
		"first", "first-rail", 3, 1000000);
	child = node < 0 ? -1 : down_child(fixture->tree, node, "child", "gfx-voter", 3, 900000);
	if (first < 0 || fdt_setprop_u32(fixture->tree, first, "phandle", 3) ||
	    child < 0 || fdt_setprop_u32(fixture->tree, child, "phandle", 2) ||
	    fdt_setprop_u32(fixture->tree, child, "gfx-voter-parent-supply", 1))
		return EINVAL;
	parent = down_child(fixture->tree, node, "parent", "gfx-parent", 3, 1200000);
	if (parent < 0 || fdt_setprop_u32(fixture->tree, parent, "phandle", 1))
		return EINVAL;
	node = fdt_add_subnode(fixture->tree, 0, "consumer");
	if (node < 0 || fdt_setprop_u32(fixture->tree, node, "vdd-supply", 2) ||
	    fdt_setprop_u32(fixture->tree, node, "first-rail-supply", 3))
		return EINVAL;
	consumer->of = (of_node){.fdt = &fixture->tree,
		.node = fdt_path_offset(fixture->tree, "/consumer")};
	return 0;
}

static int down_supply_review(unsigned int *passed, unsigned int *failed)
{
	static down_test_fixture fixture;
	device consumer = {0};
	regulator *supply = NULL;
	char long_name[120];
	int r;

#define check(condition, what) do { \
	if (condition) (*passed)++; \
	else { (*failed)++; log_error("FAIL: %s", what); } \
} while (0)
	r = down_review_init(&fixture, NULL, 0);
	check(!r, "initialize a long parent-supply property fixture");
	if (r)
		return r;
	if (!r) {
		int node = down_parent(fixture.tree, "long", "qcom,rpmh-vrm-regulator",
						"vrm1", "pmic7-ldo");
		char property[160];
		memset(long_name, 'a', sizeof(long_name) - 1U);
		long_name[sizeof(long_name) - 1U] = '\0';
		int child = node < 0 ? -1 : down_child(fixture.tree, node, "rail",
							    long_name, 3, 900000);
		int parent = node < 0 ? -1 : down_child(fixture.tree, node, "parent",
							       "long-parent", 3, 1200000);
		int property_length = snprintf(property, sizeof(property),
			"%s-parent-supply", long_name);
		check(child >= 0 && parent >= 0 && property_length > 127 &&
			!fdt_setprop_u32(fixture.tree, child, "phandle", 2) &&
			!fdt_setprop_u32(fixture.tree, parent, "phandle", 1) &&
			!fdt_setprop_u32(fixture.tree, child, property, 1),
			"describe an overlong parent-supply property name");
		if (child >= 0) {
			r = down_probe(&fixture, node);
			rpmh_downstream_data *data = fixture.dev.data;
			bool no_supply = !r && data;
			for (unsigned int i = 0; data && i < data->count; i++)
				if (data->rails[i].supply_name) no_supply = false;
			check(no_supply,
			      "omit an overlong parent-supply property without failing the probe");
		} else r = EINVAL;
		check(!down_review_cleanup(&fixture), "clean the overlong parent-supply fixture");
	}
	r = down_review_init(&fixture, NULL, 0);
	check(!r, "initialize a child-node parent-supply fixture");
	if (r)
		return r;
	if (!r)
		r = down_supply_fixture(&fixture, &consumer);
	check(!r, "build the child-node parent-supply fixture");
	if (r)
		goto out;
	rpmh_downstream_test_fail_supply_alloc(true);
	r = down_probe(&fixture, fdt_path_offset(fixture.tree, "/chain"));
	check(r == ENOMEM, "roll back the parent supply when its name allocation fails");
	check(!regulator_get_optional(&consumer, "first-rail"),
		"unregister earlier rails when a later parent-supply allocation fails");
	check(!down_review_cleanup(&fixture), "clean the failed parent-supply registration");
	r = down_review_init(&fixture, NULL, 0);
	if (!r)
		r = down_supply_fixture(&fixture, &consumer);
	check(!r, "rebuild the child-node parent-supply fixture after allocation failure");
	if (r)
		goto out;
	r = down_probe(&fixture, fdt_path_offset(fixture.tree, "/chain"));
	check(!r, "probe regulators with a parent phandle on the voter child");
	if (r)
		goto out;
	supply = regulator_get(&consumer, "vdd");
	check(supply != NULL, "resolve the GX-style voter supply");
	if (supply) {
		check(!regulator_enable(supply), "enable the voter and its parent");
		rpmh_downstream_data *data = fixture.dev.data;
		unsigned enabled = 0;
		for (unsigned int i = 0; i < data->count; i++)
			enabled += data->rails[i].enabled;
		check(enabled == 2, "retain both physical rail votes through the child-node supply");
		check(!regulator_disable(supply), "release the voter and parent together");
		check(!regulator_put_checked(supply), "release the voter handle");
	}
out:
	check(!r, "build the child-node parent-supply description");
	check(!down_review_cleanup(&fixture), "remove the child-node supply chain and restore fixtures");
#undef check
	return r;
}

static int qcom_rpmh_regulator_selftest(void)
{
	static reg_test_fixture fixture;
	unsigned int passed = 0, failed = 0, matches = 0, distinct = 0;
	const struct rpmh_vreg_init_data *table;
	rpmh_regulator_data *data;
	rpmh_vreg *smps, *ldo, *bob, *lvs;
	int r;

#define check(condition, what) do { \
	if (condition) \
		passed++; \
	else { \
		failed++; \
		log_error("FAIL: %s", what); \
	} \
} while (0)

	check(matches == 0 && reg_check_tables(&matches, &distinct) &&
	      matches == ARRAY_SIZE(reg_expected) && distinct == 35,
	      "match 37 PMIC compatibles through 35 complete data tables");
	{
		static const char *const sm8850[] = {
			"qcom,pmh0101-rpmh-regulators",
			"qcom,pmh0110-rpmh-regulators",
			"qcom,pmh0104-rpmh-regulators",
			"qcom,pmr735d-rpmh-regulators",
			"qcom,pm8010-rpmh-regulators",
		};
		static const char *const glymur[] = {
			"qcom,pmh0101-rpmh-regulators",
			"qcom,pmcx0102-rpmh-regulators",
			"qcom,pmh0110-rpmh-regulators",
		};
		static const char *const hamoa[] = {
			"qcom,pm8550-rpmh-regulators",
			"qcom,pm8550ve-rpmh-regulators",
			"qcom,pmc8380-rpmh-regulators",
		};
		static const char *const kodiak[] = {
			"qcom,pm7325-rpmh-regulators",
			"qcom,pm8350c-rpmh-regulators",
		};
		static const char *const milos[] = {
			"qcom,pm7550-rpmh-regulators",
			"qcom,pm8550vs-rpmh-regulators",
			"qcom,pmr735b-rpmh-regulators",
		};
		static const char *const sm8750[] = {
			"qcom,pm8550-rpmh-regulators",
			"qcom,pm8550vs-rpmh-regulators",
			"qcom,pm8550ve-rpmh-regulators",
			"qcom,pm8010-rpmh-regulators",
		};

		check(reg_platform_covered(sm8850, ARRAY_SIZE(sm8850)) &&
		      reg_platform_covered(glymur, ARRAY_SIZE(glymur)) &&
		      reg_platform_covered(hamoa, ARRAY_SIZE(hamoa)) &&
		      reg_platform_covered(kodiak, ARRAY_SIZE(kodiak)) &&
		      reg_platform_covered(milos, ARRAY_SIZE(milos)) &&
		      reg_platform_covered(sm8750, ARRAY_SIZE(sm8750)),
		      "cover SM8850, Glymur, Hamoa, Kodiak, Milos and SM8750 PMICs");
	}

	table = reg_find_table("qcom,pm8998-rpmh-regulators");
	for (unsigned int i = 0; table && table[i].name; i++) {
		if (!strcmp(table[i].name, "smps3"))
			check(table[i].vreg_hw_type == SMPS && table[i].index == 3 &&
			      reg_hw_is(table[i].hw_data, 320000, 8000, 216) &&
			      !strcmp(table[i].supply_name, "vdd-s3"),
			      "keep the PM8998 SMPS3 tuple");
		else if (!strcmp(table[i].name, "ldo7"))
			check(table[i].vreg_hw_type == LDO && table[i].index == 7 &&
			      reg_hw_is(table[i].hw_data, 1256000, 8000, 128) &&
			      !strcmp(table[i].supply_name, "vdd-l7-l12-l14-l15"),
			      "keep the PM8998 LDO7 tuple");
		else if (!strcmp(table[i].name, "lvs1"))
			check(table[i].vreg_hw_type == VS && table[i].index == 1 &&
			      table[i].hw_data &&
			      table[i].hw_data->regulator_type == XOB &&
			      !table[i].hw_data->voltage_ranges &&
			      !strcmp(table[i].supply_name, "vin-lvs-1-2"),
			      "keep the PM8998 LVS tuple");
	}
	table = reg_find_table("qcom,pmi8998-rpmh-regulators");
	check(table && table[0].vreg_hw_type == BOB &&
	      table[0].hw_data && table[0].hw_data->bypass_supported &&
	      table[0].hw_data->bypass_mode == PMIC4_BOB_MODE_PASS &&
	      reg_hw_is(table[0].hw_data, 1824000, 32000, 84) &&
	      table[1].name == NULL,
	      "keep the PMI8998 BOB tuple");

	check(!reg_fixture_init(&fixture) && !reg_init_rsc(&fixture) &&
	      !reg_probe(&fixture, fixture.parent),
	      "probe RPMh regulators through Command DB addresses");
	data = fixture.dev.data;
	smps = reg_find_vreg(&fixture, "smps1");
	ldo = reg_find_vreg(&fixture, "ldo1");
	bob = reg_find_vreg(&fixture, "bob1");
	lvs = reg_find_vreg(&fixture, "lvs1");
	check(data && data->count == 4 && smps && ldo && bob && lvs,
	      "register every enabled rail");
	if (!smps || !ldo || !bob || !lvs)
		goto done;
	check(smps && ldo && bob && lvs &&
	      smps->address == REG_TEST_ARC_BASE + 0 &&
	      ldo->address == REG_TEST_ARC_BASE + 1 &&
	      bob->address == REG_TEST_ARC_BASE + 2 &&
	      lvs->address == REG_TEST_ARC_BASE + 3 &&
	      smps->enabled == -1 && smps->voltage_selector == -1,
	      "resolve rail resources and start unvoted");
	check(ldo && ldo->rdev->supply_of_node.fdt == &fixture.tree &&
	      ldo->rdev->supply_of_node.node == fixture.parent,
	      "look up rail supplies on the PMIC parent node");
	check(bob && bob->always_wait_for_ack,
	      "honor qcom,always-wait-for-ack");

	check(ldo && ldo->hw_data->ops->list_voltage(ldo->rdev, 0) == 1800000 &&
	      ldo->hw_data->ops->list_voltage(ldo->rdev, 2) == 2200000 &&
	      ldo->hw_data->ops->list_voltage(ldo->rdev, 3) == 2608000 &&
	      ldo->hw_data->ops->list_voltage(ldo->rdev, 28) == 3008000 &&
	      ldo->hw_data->ops->list_voltage(ldo->rdev, 29) == 3104000 &&
	      ldo->hw_data->ops->list_voltage(ldo->rdev, 31) == 3312000 &&
	      ldo->hw_data->ops->list_voltage(ldo->rdev, 32) == -EINVAL,
	      "walk the four PMIC5 PLDO502LN voltage ranges");
	check(smps && smps->hw_data->ops->get_voltage_sel(smps->rdev) == -ENOTSUP,
	      "an unvoted rail has no selector to report");
	check(smps && smps->hw_data->ops->list_voltage(smps->rdev, 267) == 1368000 &&
	      smps->hw_data->ops->list_voltage(smps->rdev, 268) == 1376000 &&
	      smps->hw_data->ops->list_voltage(smps->rdev, 438) == 2736000 &&
	      smps->hw_data->ops->list_voltage(smps->rdev, 439) == -EINVAL,
	      "walk both PMIC5 FTSMPS525 voltage ranges");
	check(pmic5_ftsmps527.voltage_ranges[0].max_sel == 215 &&
	      pmic5_ftsmps527.voltage_ranges[0].min == 320000 &&
	      pmic5_ftsmps527.n_voltages == 215,
	      "keep the PMIC5 FTSMPS527 selector boundary");

	qcom_rpmh_regulator_test_reset();
	check(smps && !smps->hw_data->ops->enable(smps->rdev) &&
	      smps->enabled == 1 && qcom_rpmh_regulator_test_last_wait() &&
	      reg_test_vote(&fixture, smps->address + RPMH_REGULATOR_REG_ENABLE, 1),
	      "send an acknowledged enable vote");
	check(!smps->hw_data->ops->set_voltage_sel(smps->rdev, 268) &&
	      smps->voltage_selector == 268 &&
	      qcom_rpmh_regulator_test_last_wait() &&
	      reg_test_vote(&fixture, smps->address + RPMH_REGULATOR_REG_VRM_VOLTAGE,
			    1376),
	      "acknowledge a voltage increase");
	check(!smps->hw_data->ops->set_voltage_sel(smps->rdev, 0) &&
	      smps->voltage_selector == 0 &&
	      !qcom_rpmh_regulator_test_last_wait() &&
	      reg_test_vote(&fixture, smps->address + RPMH_REGULATOR_REG_VRM_VOLTAGE,
			    300),
	      "send a voltage decrease without waiting");
	check(!smps->hw_data->ops->set_mode(smps->rdev, REGULATOR_MODE_NORMAL) &&
	      smps->mode == REGULATOR_MODE_NORMAL &&
	      qcom_rpmh_regulator_test_last_wait() &&
	      reg_test_vote(&fixture, smps->address + RPMH_REGULATOR_REG_VRM_MODE,
			    PMIC5_SMPS_MODE_AUTO),
	      "translate and acknowledge the PMIC5 SMPS mode");
	check(ldo && ldo->hw_data->ops->set_mode(ldo->rdev, REGULATOR_MODE_FAST) ==
	      EINVAL,
	      "reject a mode the PMIC LDO table does not map");
	check(ldo && !ldo->hw_data->ops->set_mode(ldo->rdev, REGULATOR_MODE_NORMAL) &&
	      reg_test_vote(&fixture, ldo->address + RPMH_REGULATOR_REG_VRM_MODE,
			    PMIC5_LDO_MODE_HPM),
	      "translate the PMIC5 LDO mode");
	check(bob && !bob->hw_data->ops->set_mode(bob->rdev, REGULATOR_MODE_NORMAL) &&
	      !bob->hw_data->ops->set_bypass(bob->rdev, true) && bob->bypassed &&
	      reg_test_vote(&fixture, bob->address + RPMH_REGULATOR_REG_VRM_MODE,
			    PMIC4_BOB_MODE_PASS),
	      "vote PMIC4 BOB bypass mode");
	check(bob && !bob->hw_data->ops->set_bypass(bob->rdev, false) &&
	      !bob->bypassed &&
	      reg_test_vote(&fixture, bob->address + RPMH_REGULATOR_REG_VRM_MODE,
			    PMIC4_BOB_MODE_AUTO),
	      "restore the BOB automatic mode");

	r = reg_remove(&fixture);
	check(r == 0 && reg_probe(&fixture, fixture.parent) == 0,
	      "remove and re-probe the regulator provider");
	smps = reg_find_vreg(&fixture, "smps1");
	qcom_rpmh_regulator_test_reset();
	check(smps && !smps->hw_data->ops->set_voltage_sel(smps->rdev, 100) &&
	      smps->enabled == -1 && smps->voltage_selector == 100 &&
	      qcom_rpmh_regulator_test_writes() == 0,
	      "cache voltage while the rail is disabled");
	check(rpmh_unregister_controller(&fixture.rsc) == 0 &&
	      smps->hw_data->ops->enable(smps->rdev) == EPROBE_DEFER &&
	      smps->enabled == -1 && smps->voltage_selector == 100,
	      "keep rail state unchanged when the RSC is gone");
	check(rpmh_register_controller(&fixture.rsc) == 0 &&
	      !smps->hw_data->ops->enable(smps->rdev) && smps->enabled == 1,
	      "retry the deferred rail enable");

done:
	check(reg_remove(&fixture) == 0, "remove the re-probed provider");
	check(reg_probe(&fixture, of_path_offset(fixture.tree, "/bad-id")) == EINVAL,
	      "reject a missing qcom,pmic-id");
	check(reg_probe(&fixture, of_path_offset(fixture.tree, "/long-id")) == EINVAL,
	      "reject an over-long qcom,pmic-id");
	check(reg_probe(&fixture, of_path_offset(fixture.tree, "/rollback")) == EINVAL &&
	      reg_probe(&fixture, fixture.parent) == 0,
	      "roll back earlier rails when a later child is invalid");
	check(reg_remove(&fixture) == 0 &&
	      reg_probe(&fixture, of_path_offset(fixture.tree, "/empty")) == ENODEV,
	      "reject a PMIC with no enabled rails");
	r = reg_fixture_cleanup(&fixture);
	check(r == 0, "restore Command DB and unregister the RSC");
	r = reg_downstream_test(&passed, &failed);
	r = down_arc16_review(&passed, &failed);
	r = down_pmic7_review(&passed, &failed);
	r = down_supply_review(&passed, &failed);
	log_info("Qualcomm RPMh regulator self test: %u passed, %u failed",
		 passed, failed);
#undef check
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(qcom_rpmh_regulator, "qcom-rpmh-regulator",
	"Qualcomm RPMh regulator tables and votes",
	qcom_rpmh_regulator_selftest, SELFTEST_DEFAULT);
