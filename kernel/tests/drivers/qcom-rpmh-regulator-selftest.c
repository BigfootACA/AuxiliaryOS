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
#include"../../drivers/power/regulator/core/regulator-private.h"
#include"../../drivers/soc/qcom/rpmh-rsc/rpmh-rsc.h"
#include"qcom-cmd-db-fake.h"

#define REG_TEST_STORAGE 4096U
#define REG_TEST_TREE 2048U
#define REG_TEST_REGS 16384U
#define REG_TEST_STRIDE 336U
#define REG_TEST_ARC_BASE 0x40000U

extern driver rpmh_regulator_driver;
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
	node = fdt_path_offset(fixture->tree, "/regulators/bob1");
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
	fixture->parent = fdt_path_offset(fixture->tree, "/regulators");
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
	      ldo->hw_data->ops->list_voltage(ldo->rdev, 32) == EINVAL,
	      "walk the four PMIC5 PLDO502LN voltage ranges");
	check(smps && smps->hw_data->ops->list_voltage(smps->rdev, 267) == 1368000 &&
	      smps->hw_data->ops->list_voltage(smps->rdev, 268) == 1376000 &&
	      smps->hw_data->ops->list_voltage(smps->rdev, 438) == 2736000 &&
	      smps->hw_data->ops->list_voltage(smps->rdev, 439) == EINVAL,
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
	check(reg_probe(&fixture, fdt_path_offset(fixture.tree, "/bad-id")) == EINVAL,
	      "reject a missing qcom,pmic-id");
	check(reg_probe(&fixture, fdt_path_offset(fixture.tree, "/long-id")) == EINVAL,
	      "reject an over-long qcom,pmic-id");
	check(reg_probe(&fixture, fdt_path_offset(fixture.tree, "/rollback")) == EINVAL &&
	      reg_probe(&fixture, fixture.parent) == 0,
	      "roll back earlier rails when a later child is invalid");
	check(reg_remove(&fixture) == 0 &&
	      reg_probe(&fixture, fdt_path_offset(fixture.tree, "/empty")) == ENODEV,
	      "reject a PMIC with no enabled rails");
	r = reg_fixture_cleanup(&fixture);
	check(r == 0, "restore Command DB and unregister the RSC");
	log_info("Qualcomm RPMh regulator self test: %u passed, %u failed",
		 passed, failed);
#undef check
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(qcom_rpmh_regulator, "qcom-rpmh-regulator",
	"Qualcomm RPMh regulator tables and votes",
	qcom_rpmh_regulator_selftest, SELFTEST_DEFAULT);
