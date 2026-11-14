// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-rpmh-rsc-test"

#include"../../drivers/soc/qcom/rpmh-rsc/rpmh-rsc.h"
#include<kernel/core/of.h>
#include<string.h>
#include<kernel/tests/selftest.h>
#include<kernel/soc/qcom/icc-rpmh.h>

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

struct rsc_lazy_fixture {
	uint8_t storage[1536];
	fdt tree;
	device owner, clockdev, voterdev, consumer;
	device_mem resource, tcs;
	clk_hw hw, *slot;
	clk_provider provider;
	const driver *driver, *voter_driver;
	uint8_t *regs, *before;
	unsigned int enabled, disabled;
	bool fail_enable;
};

static int rsc_lazy_clock_enable(clk_hw *hw)
{
	struct rsc_lazy_fixture *fixture = hw->private;

	if (fixture->fail_enable)
		return EIO;
	fixture->enabled++;
	return 0;
}

static void rsc_lazy_clock_disable(clk_hw *hw)
{
	struct rsc_lazy_fixture *fixture = hw->private;

	fixture->disabled++;
}

static void rsc_test_lazy(unsigned int *passed, unsigned int *failed)
{
	static const clk_ops ops = {
		.enable = rsc_lazy_clock_enable, .disable = rsc_lazy_clock_disable,
	};
	struct rsc_lazy_fixture *fixture = zalloc(sizeof(*fixture));
	fdt32_t config[] = {
		cpu_to_fdt32(RPMH_ACTIVE_TCS), cpu_to_fdt32(1),
		cpu_to_fdt32(RPMH_SLEEP_TCS), cpu_to_fdt32(1),
		cpu_to_fdt32(RPMH_WAKE_TCS), cpu_to_fdt32(1),
		cpu_to_fdt32(RPMH_CONTROL_TCS), cpu_to_fdt32(0),
	};
	rpmh_rsc *rsc;
	bcm_voter *voter;
	int node, r;

#define check(c, w) do { \
	if (c) (*passed)++; \
	else { (*failed)++; log_error("FAIL: %s", w); } \
} while (0)
	if (!fixture) {
		check(false, "allocate an on-demand RSC fixture");
		return;
	}
	fixture->tree = fixture->storage;
	if (fdt_create_empty_tree(fixture->tree, sizeof(fixture->storage)) ||
	    (node = fdt_add_subnode(fixture->tree, 0, "clock")) < 0 ||
	    fdt_setprop_u32(fixture->tree, node, "phandle", 1) ||
	    fdt_setprop_u32(fixture->tree, node, "#clock-cells", 0) ||
	    (node = fdt_add_subnode(fixture->tree, 0, "rsc")) < 0 ||
	    fdt_setprop_string(fixture->tree, node, "compatible", "qcom,tcs-drv") ||
	    fdt_setprop_u32(fixture->tree, node, "qcom,drv-id", 0) ||
	    fdt_setprop_u32(fixture->tree, node, "clocks", 1) ||
	    fdt_setprop(fixture->tree, node, "qcom,tcs-config", config, sizeof(config)) ||
	    (node = fdt_add_subnode(fixture->tree, node, "voter")) < 0 ||
	    fdt_setprop_u32(fixture->tree, node, "phandle", 2) ||
	    (node = fdt_add_subnode(fixture->tree, 0, "consumer")) < 0 ||
	    fdt_setprop_u32(fixture->tree, node, "qcom,bcm-voters", 2)) {
		check(false, "construct an on-demand RSC binding");
		goto done;
	}
	fixture->regs = zalloc(RSC_TEST_REGS);
	fixture->before = malloc(RSC_TEST_REGS);
	fixture->driver = driver_find_by_id("qcom-rpmh-rsc");
	fixture->voter_driver = driver_find_by_id("qcom-bcm-voter");
	if (!fixture->regs || !fixture->before || !fixture->driver || !fixture->voter_driver) {
		check(false, "allocate on-demand RSC resources");
		goto done;
	}
	fixture->owner = (device){.status = DEVICE_STARTED, .driver = fixture->driver};
	fixture->owner.of = (of_node){.fdt = &fixture->tree,
		.node = of_path_offset(fixture->tree, "/rsc")};
	fixture->owner.data = zalloc(fixture->driver->data_size);
	fixture->voterdev = (device){.parent = &fixture->owner, .status = DEVICE_STARTED,
		.driver = fixture->voter_driver};
	fixture->voterdev.of = (of_node){.fdt = &fixture->tree,
		.node = of_path_offset(fixture->tree, "/rsc/voter")};
	fixture->voterdev.data = zalloc(fixture->voter_driver->data_size);
	fixture->consumer.of = (of_node){.fdt = &fixture->tree,
		.node = of_path_offset(fixture->tree, "/consumer")};
	if (!fixture->owner.data || !fixture->voterdev.data) {
		check(false, "allocate on-demand RSC driver state");
		goto done;
	}
	fixture->tcs = (device_mem){.base = (uintptr_t)(fixture->regs + 4096),
		.length = RSC_TEST_REGS - 4096};
	fixture->resource = (device_mem){.base = (uintptr_t)fixture->regs,
		.length = 4096, .next = &fixture->tcs};
	fixture->owner.res = &fixture->resource;
	mmio_write32(fixture->regs, 3U << 16);
	mmio_write32(fixture->regs + 12, 3U | (8U << RPMH_DRV_NCPT_SHIFT));
	mmio_write32(fixture->regs + 4096, 0xa5);
	memcpy(fixture->before, fixture->regs, RSC_TEST_REGS);
	fixture->hw = (clk_hw){.name = "rsc-lazy-test-clock", .ops = &ops, .private = fixture};
	fixture->clockdev.status = DEVICE_STARTED;
	strlcpy(fixture->clockdev.id, "rsc-lazy-clock", sizeof(fixture->clockdev.id));
	fixture->slot = &fixture->hw;
	r = clk_hw_register(&fixture->hw);
	check(!r, "register the on-demand RSC interface clock");
	if (r)
		goto done;
	fixture->provider = (clk_provider){.dev = &fixture->clockdev,
		.of_fdt = fixture->tree, .of_node = of_path_offset(fixture->tree, "/clock"),
		.of_node_valid = true, .clocks = &fixture->slot, .num_clocks = 1};
	r = clk_provider_register(&fixture->provider);
	check(!r, "publish the on-demand RSC interface clock");
	if (r)
		goto unregister_clock;
	check(!fdt_setprop_u32(fixture->tree, fixture->owner.of.node, "clocks", 0xdead),
	      "construct an invalid RSC clock reference");
	r = fixture->driver->probe(&fixture->owner);
	check(r && !fixture->enabled && !memcmp(fixture->before, fixture->regs, RSC_TEST_REGS),
	      "reject an invalid clock reference before hardware access");
	check(!fdt_setprop(fixture->tree, fixture->owner.of.node, "clocks", "x", 1),
	      "construct a truncated RSC clock property");
	r = fixture->driver->probe(&fixture->owner);
	check(r && !fixture->enabled && !memcmp(fixture->before, fixture->regs, RSC_TEST_REGS),
	      "reject a truncated clock property before hardware access");
	check(!fdt_setprop_u32(fixture->tree, fixture->owner.of.node, "clocks", 1),
	      "restore the RSC clock reference for a clean retry");
	r = fixture->driver->probe(&fixture->owner);
	check(!r, "register a clocked RSC without starting hardware");
	if (r)
		goto unregister_provider;
	rsc = fixture->owner.data;
	check(!rsc->started && !rsc->registers && !fixture->enabled &&
	      !memcmp(fixture->before, fixture->regs, RSC_TEST_REGS),
	      "keep an unused RSC and its clocks untouched");
	r = fixture->voter_driver->probe(&fixture->voterdev);
	check(!r, "register voter metadata below a dormant RSC");
	if (r)
		goto remove_controller;
	voter = qcom_icc_bcm_voter_get(&fixture->consumer, NULL);
	check(!voter && errno == EPROBE_DEFER && !fixture->enabled,
	      "leave dormant voters out of initial interconnect votes");
	qcom_icc_bcm_voter_put(voter);
	voter = qcom_icc_bcm_voter_get_active(&fixture->consumer, NULL);
	check(voter && !fixture->enabled, "resolve a demanded voter without an eager transfer");
	qcom_icc_bcm_voter_put(voter);
	fixture->fail_enable = true;
	check(qcom_rpmh_invalidate(&fixture->voterdev) == EIO && !rsc->started && !rsc->clock_count,
	      "roll back a failed first activation and preserve its error");
	fixture->fail_enable = false;
	mmio_write32(fixture->regs + 12, 2U | (8U << RPMH_DRV_NCPT_SHIFT));
	check(qcom_rpmh_invalidate(&fixture->voterdev) == ERANGE && !rsc->started &&
	      !rsc->clock_count && fixture->enabled == fixture->disabled,
	      "unwind clocks after a partially parsed hardware configuration");
	mmio_write32(fixture->regs + 12, 3U | (8U << RPMH_DRV_NCPT_SHIFT));
	check(!qcom_rpmh_invalidate(&fixture->voterdev) && rsc->started && fixture->enabled == 2 &&
	      !qcom_rpmh_client_dormant(&fixture->voterdev),
	      "start hardware on a demanded transfer");
	check(!qcom_rpmh_invalidate(&fixture->voterdev) && fixture->enabled == 2,
	      "reuse the initialized controller on later transfers");
	check(rsc->major == 3 && rsc->total_tcs == 3 && !mmio_read32(fixture->regs + 4096),
	      "initialize hardware TCS state only after enabling its clock");
	check(!fixture->voter_driver->remove(&fixture->voterdev), "remove the demanded voter");
remove_controller:
	check(!fixture->driver->remove(&fixture->owner), "remove the on-demand RSC");
	check(fixture->disabled == fixture->enabled, "release the interface clock on removal");
unregister_provider:
	check(!clk_provider_unregister(&fixture->provider), "unpublish the test interface clock");
unregister_clock:
	check(!clk_hw_unregister(&fixture->hw), "unregister the test interface clock");
done:
	free(fixture->voterdev.data);
	free(fixture->owner.data);
	free(fixture->before);
	free(fixture->regs);
	free(fixture);
#undef check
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
	rsc_test_lazy(&passed, &failed);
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
