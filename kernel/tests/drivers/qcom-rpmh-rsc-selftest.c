// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-rpmh-rsc-test"

#include"../../drivers/soc/qcom/rpmh-rsc/rpmh-rsc.h"
#include<kernel/tests/selftest.h>

#define RSC_TEST_REGS 16384U
#define RSC_TEST_STRIDE 336U
#define RSC_TEST_ACTIVE_ADDR 0x00010000U
#define RSC_TEST_WAKE_ADDR 0x00020000U

typedef struct rsc_test_fixture {
	rpmh_rsc rsc;
	uint8_t *regs;
	device owner;
	device client;
	uint8_t storage[1024];
	fdt tree;
	int node;
} rsc_test_fixture;

static size_t rsc_test_command(rsc_test_fixture *fixture, unsigned int tcs,
			       unsigned int command, unsigned int reg)
{
	return fixture->rsc.tcs_stride * tcs + fixture->rsc.registers->command_stride * command + reg;
}

static void rsc_test_complete(rsc_test_fixture *fixture, unsigned int tcs,
			      unsigned int commands)
{
	for (unsigned int command = 0; command < commands; command++)
		mmio_write32(fixture->regs + rsc_test_command(
			fixture, tcs, command,
			fixture->rsc.registers->command_status),
			RPMH_CMD_STATUS_COMPLETE);
}

static void rsc_test_timeout(rsc_test_fixture *fixture, unsigned int tcs,
			     unsigned int commands)
{
	for (unsigned int command = 0; command < commands; command++)
		mmio_write32(fixture->regs + rsc_test_command(
			fixture, tcs, command,
			fixture->rsc.registers->command_status), 0);
}

static int rsc_test_init(rsc_test_fixture *fixture, const char *name,
			 unsigned int active, unsigned int sleep,
			 unsigned int wake)
{
	unsigned int offset = 0;
	int r;

	fixture->regs = zalloc(RSC_TEST_REGS);
	if (!fixture->regs)
		return ENOMEM;
	snprintf(fixture->owner.id, sizeof(fixture->owner.id), "%s", name);
	fixture->client = (device){.parent = &fixture->owner};
	snprintf(fixture->client.id, sizeof(fixture->client.id), "%s-client", name);
	fixture->rsc = (rpmh_rsc){
		.dev = &fixture->owner,
		.base = fixture->regs,
		.tcs_base = fixture->regs,
		.size = RSC_TEST_REGS,
		.tcs_size = RSC_TEST_REGS,
		.registers = &rpmh_layout_v3,
		.tcs_stride = RSC_TEST_STRIDE,
	};
	fixture->rsc.groups[RPMH_ACTIVE_TCS] = (rpmh_tcs_group){
		.type = RPMH_ACTIVE_TCS, .offset = offset, .count = active,
		.commands_per_tcs = RPMH_MAX_COMMANDS,
	};
	offset += active;
	fixture->rsc.groups[RPMH_SLEEP_TCS] = (rpmh_tcs_group){
		.type = RPMH_SLEEP_TCS, .offset = offset, .count = sleep,
		.commands_per_tcs = RPMH_MAX_COMMANDS,
	};
	offset += sleep;
	fixture->rsc.groups[RPMH_WAKE_TCS] = (rpmh_tcs_group){
		.type = RPMH_WAKE_TCS, .offset = offset, .count = wake,
		.commands_per_tcs = RPMH_MAX_COMMANDS,
	};
	spinlock_init(&fixture->rsc.lock);
	r = rpmh_register_controller(&fixture->rsc);
	if (r) {
		free(fixture->regs);
		fixture->regs = NULL;
	}
	return r;
}

static void rsc_test_free(rsc_test_fixture *fixture)
{
	(void)rpmh_unregister_controller(&fixture->rsc);
	free(fixture->regs);
	memzero(fixture, sizeof(*fixture));
}

static bool rsc_test_build_tree(rsc_test_fixture *fixture,
				const rpmh_register_layout *layout)
{
	uint32_t config[] = {
		cpu_to_fdt32(RPMH_ACTIVE_TCS), cpu_to_fdt32(1),
		cpu_to_fdt32(RPMH_SLEEP_TCS), cpu_to_fdt32(1),
		cpu_to_fdt32(RPMH_WAKE_TCS), cpu_to_fdt32(1),
		cpu_to_fdt32(RPMH_CONTROL_TCS), cpu_to_fdt32(0),
	};
	uint32_t hardware = 5U | (8U << RPMH_DRV_NCPT_SHIFT);

	fixture->tree = fixture->storage;
	if (fdt_create_empty_tree(fixture->tree, sizeof(fixture->storage)) < 0)
		return false;
	fixture->node = fdt_add_subnode(fixture->tree, 0, "rsc");
	if (fixture->node < 0 ||
	    fdt_setprop(fixture->tree, fixture->node, "qcom,tcs-config",
			config, sizeof(config)) < 0)
		return false;
	mmio_write32(fixture->regs + layout->parent_child_config, hardware);
	fixture->rsc.dev = &fixture->owner;
	fixture->rsc.base = fixture->regs;
	fixture->rsc.tcs_base = fixture->regs;
	fixture->rsc.size = RSC_TEST_REGS;
	fixture->rsc.tcs_size = RSC_TEST_REGS;
	fixture->rsc.registers = layout;
	fixture->rsc.channel = (of_node){.fdt = &fixture->tree, .node = fixture->node};
	fixture->rsc.driver_id = 0;
	memzero(fixture->rsc.groups, sizeof(fixture->rsc.groups));
	return true;
}

static bool rsc_test_vote(rsc_test_fixture *fixture, unsigned int state,
			  uint32_t address, uint32_t data)
{
	rpmh_tcs_group *group = &fixture->rsc.groups[state];

	for (unsigned int i = 0; i < group->count * group->commands_per_tcs; i++) {
		unsigned int tcs = group->offset + i / group->commands_per_tcs;
		unsigned int command = i % group->commands_per_tcs;
		uint8_t *slot = fixture->regs + fixture->rsc.tcs_stride * tcs;

		if (mmio_read32(slot + fixture->rsc.registers->command_stride * command +
				fixture->rsc.registers->command_address) == address &&
		    mmio_read32(slot + fixture->rsc.registers->command_stride * command +
				fixture->rsc.registers->command_data) == data)
			return true;
	}
	return false;
}

static int qcom_rpmh_rsc_selftest(void)
{
	static rsc_test_fixture a, b;
	qcom_rpmh_command one = {.address = RSC_TEST_ACTIVE_ADDR, .data = 1};
	qcom_rpmh_command split[6];
	qcom_rpmh_command oversize[RPMH_MAX_COMMANDS + 1];
	size_t counts[3] = {2, 3, 1};
	size_t too_many[1] = {RPMH_MAX_COMMANDS + 1};
	qcom_rpmh_command wake = {.address = RSC_TEST_WAKE_ADDR, .data = 3};
	unsigned int passed = 0, failed = 0;
	uint32_t enabled;
	int r;

#define check(condition, what) do { \
	if (condition) \
		passed++; \
	else { \
		failed++; \
		log_error("FAIL: %s", what); \
	} \
} while (0)

	memzero(&a, sizeof(a));
	memzero(&b, sizeof(b));
	check(rpmh_layout_v2.command_stride == 20 &&
	      rpmh_layout_v2.command_status == 0x3c &&
	      rpmh_layout_v3.command_stride == 24 &&
	      rpmh_layout_v3.command_status == 0x40,
	      "describe the v2 and v3 TCS register layouts");
	check(!rsc_test_init(&a, "rsc-test-a", 3, 1, 1) &&
	      rsc_test_build_tree(&a, &rpmh_layout_v3),
	      "parse a v3 TCS configuration");
	r = rpmh_parse_tcs_config(&a.rsc);
	check(!r, "parse a v3 TCS configuration");
	check(a.rsc.groups[RPMH_ACTIVE_TCS].offset == 0 &&
	      a.rsc.groups[RPMH_SLEEP_TCS].offset == 1 &&
	      a.rsc.groups[RPMH_WAKE_TCS].offset == 2 &&
	      a.rsc.total_tcs == 3 &&
	      a.rsc.groups[RPMH_ACTIVE_TCS].commands_per_tcs == 8,
	      "assign TCS offsets and commands from the hardware configuration");
	memzero(a.rsc.groups, sizeof(a.rsc.groups));
	a.rsc.registers = &rpmh_layout_v2;
	check(!rpmh_parse_tcs_config(&a.rsc) &&
	      a.rsc.total_tcs == 3,
	      "parse the same TCS configuration with the v2 layout");

	memzero(a.rsc.groups, sizeof(a.rsc.groups));
	a.rsc.registers = &rpmh_layout_v3;
	a.rsc.groups[RPMH_ACTIVE_TCS] = (rpmh_tcs_group){
		.type = RPMH_ACTIVE_TCS, .offset = 0, .count = 3,
		.commands_per_tcs = RPMH_MAX_COMMANDS,
	};
	a.rsc.groups[RPMH_SLEEP_TCS] = (rpmh_tcs_group){
		.type = RPMH_SLEEP_TCS, .offset = 3, .count = 1,
		.commands_per_tcs = RPMH_MAX_COMMANDS,
	};
	a.rsc.groups[RPMH_WAKE_TCS] = (rpmh_tcs_group){
		.type = RPMH_WAKE_TCS, .offset = 4, .count = 1,
		.commands_per_tcs = RPMH_MAX_COMMANDS,
	};
	for (unsigned int i = 0; i < ARRAY_SIZE(split); i++)
		split[i] = (qcom_rpmh_command){
			.address = RSC_TEST_ACTIVE_ADDR + i, .data = i + 1,
		};
	for (unsigned int i = 0; i < ARRAY_SIZE(oversize); i++)
		oversize[i] = (qcom_rpmh_command){
			.address = RSC_TEST_ACTIVE_ADDR + 0x100U + i, .data = i,
		};
	for (unsigned int tcs = 0; tcs < 3; tcs++)
		rsc_test_complete(&a, tcs, RPMH_MAX_COMMANDS);
	r = qcom_rpmh_write_batch(&a.client, QCOM_RPMH_ACTIVE_ONLY_STATE,
				  split, counts, ARRAY_SIZE(counts));
	check(!r,
	      "split an active batch at VCD boundaries");
	check(rsc_test_vote(&a, RPMH_ACTIVE_TCS,
			    RSC_TEST_ACTIVE_ADDR + 5, 6),
	      "program the final split batch on the active path");
	check(qcom_rpmh_write_batch(&a.client, QCOM_RPMH_ACTIVE_ONLY_STATE,
				    oversize, too_many, 1) == EINVAL,
	      "reject an active batch larger than one TCS");

	mmio_write32(a.regs + a.rsc.tcs_stride + a.rsc.registers->command_enable,
		     BIT(0));
	mmio_write32(a.regs + a.rsc.tcs_stride +
		     a.rsc.registers->command_address, RSC_TEST_ACTIVE_ADDR);
	a.rsc.tcs_in_use = BIT(1);
	check(qcom_rpmh_write(&a.client, QCOM_RPMH_ACTIVE_ONLY_STATE,
			      &one, 1) == EBUSY,
	      "reject a conflicting address that is already in flight");
	a.rsc.tcs_in_use = 0;
	a.rsc.tcs_in_use = BIT(0) | BIT(1) | BIT(2);
	check(qcom_rpmh_write(&a.client, QCOM_RPMH_ACTIVE_ONLY_STATE,
			      &one, 1) == EBUSY,
	      "report EBUSY when every active TCS is claimed");
	a.rsc.tcs_in_use = 0;
	mmio_write32(a.regs + a.rsc.tcs_stride + a.rsc.registers->command_enable, 0);

	rsc_test_timeout(&a, 0, 1);
	a.rsc.timeouts = 0;
	one.data = 7;
	check(qcom_rpmh_write(&a.client, QCOM_RPMH_ACTIVE_ONLY_STATE,
			      &one, 1) == ETIMEDOUT &&
	      a.rsc.timeouts == 1,
	      "wait for fake hardware completion before reporting success");
	rsc_test_complete(&a, 0, 1);
	one.data = 5;
	check(!qcom_rpmh_write(&a.client, QCOM_RPMH_ACTIVE_ONLY_STATE,
			       &one, 1),
	      "accept an active vote after the fake hardware ACK arrives");
	enabled = mmio_read32(a.regs + a.rsc.registers->command_enable);
	check(!enabled && rsc_test_vote(&a, RPMH_ACTIVE_TCS,
					RSC_TEST_ACTIVE_ADDR, 5),
	      "clear the TCS enable bit after completion");

	check(!rsc_test_init(&b, "rsc-test-b", 0, 1, 1) &&
	      !qcom_rpmh_write(&b.client, QCOM_RPMH_WAKE_ONLY_STATE, &wake, 1),
	      "prepare a controller without dedicated active TCSes");
	rsc_test_complete(&b, 1, 1);
	one = (qcom_rpmh_command){.address = RSC_TEST_ACTIVE_ADDR, .data = 9};
	check(!qcom_rpmh_write(&b.client, QCOM_RPMH_ACTIVE_ONLY_STATE,
			       &one, 1) && b.rsc.dirty,
	      "borrow a wake TCS for an active-only transfer");
	check(b.rsc.cache[0].valid && b.rsc.cache[0].data == 3,
	      "retain the overwritten wake vote in the controller cache");
	check(!qcom_rpmh_flush(&b.client) && !b.rsc.dirty &&
	      rsc_test_vote(&b, RPMH_WAKE_TCS, RSC_TEST_WAKE_ADDR, 3),
	      "restore the wake vote after returning the borrowed TCS");

	b.rsc.active_users = 1;
	check(rpmh_unregister_controller(&b.rsc) == EBUSY && b.rsc.registered,
	      "refuse removal while a client is in flight");
	b.rsc.active_users = 0;
	check(!rpmh_unregister_controller(&b.rsc) && !b.rsc.registered,
	      "allow removal after the in-flight client leaves");

	r = failed ? EIO : 0;
	log_info("Qualcomm RPMh RSC self test: %u passed, %u failed", passed, failed);
	rsc_test_free(&b);
	rsc_test_free(&a);
#undef check
	return r;
}

REGISTER_DRIVER_SELFTEST(qcom_rpmh_rsc, "qcom-rpmh-rsc",
	"Qualcomm RPMh active TCS and completion semantics",
	qcom_rpmh_rsc_selftest, SELFTEST_DEFAULT);
