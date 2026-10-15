// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "clock-idle-test"
#include "../../drivers/soc/clock/qcom/qcom-gcc/core/qcom-gcc-private.h"
#include <kernel/tests/selftest.h>

struct clock_idle_fixture {
	qcom_gcc_data data;
	qcom_gcc_bank bank;
	qcom_gcc_clock clocks[3];
	qcom_gcc_clock_desc descs[3];
	clk_hw *parents[2][1];
	clk *parent_handles[2][1];
	clk_ops parent_ops;
	device supplier;
	uint32_t registers[32];
	clk leaf, sibling, root;
	unsigned int registered;
};

static int idle_fixture_init(struct clock_idle_fixture *test)
{
	static const char *const names[] = {
		"idle-proof-aon", "idle-proof-shared-root", "idle-proof-sibling",
	};
	int r;

	test->bank = (qcom_gcc_bank) {
		.base = (uint8_t *)test->registers, .size = sizeof(test->registers),
	};
	test->data.dev = &test->supplier;
	test->data.banks = &test->bank;
	test->data.num_banks = 1;
	spinlock_init(&test->data.lock);
	test->descs[0] = (qcom_gcc_clock_desc) {
		.name = names[0], .type = QCOM_CLK_BRANCH, .flags = QCOM_CLK_NO_DISABLE,
		.reg = 0, .mask = 1, .parent_count = 1, .halt_check = QCOM_BRANCH_HALT_SKIP,
	};
	test->descs[1] = (qcom_gcc_clock_desc) {
		.name = names[1], .type = QCOM_CLK_RCG2, .flags = QCOM_CLK_RCG_SHARED,
		.reg = 0x10, .width = 5, .safe_src = 2,
	};
	test->descs[2] = (qcom_gcc_clock_desc) {
		.name = names[2], .type = QCOM_CLK_BRANCH, .reg = 8, .mask = 1,
		.parent_count = 1, .halt_check = QCOM_BRANCH_HALT_SKIP,
	};
	test->parent_ops = *qcom_clock_ops(QCOM_CLK_RCG2);
	/* Ownership tests need no running RCG; parking failures use its real ops. */
	test->parent_ops.enable = NULL;
	test->parent_ops.disable = NULL;
	for (unsigned int i = 0; i < 3; i++) {
		qcom_gcc_clock *clock = &test->clocks[i];

		clock->owner = &test->data;
		clock->desc = &test->descs[i];
		clock->hw = (clk_hw) {
			.name = names[i], .private = clock,
			.ops = i == 1 ? &test->parent_ops : qcom_clock_ops(QCOM_CLK_BRANCH),
		};
		if (i != 1) {
			unsigned int index = i == 0 ? 0 : 1;

			test->parents[index][0] = &test->clocks[1].hw;
			clock->parent_hws = test->parents[index];
			clock->parent_handles = test->parent_handles[index];
			clock->hw.parents = test->parents[index];
			clock->hw.num_parents = 1;
		}
	}
	/* Register the source before its two consumers. */
	r = clk_hw_register(&test->clocks[1].hw);
	if (r)
		return r;
	test->registered = 1;
	r = clk_hw_register(&test->clocks[0].hw);
	if (r)
		return r;
	test->registered = 2;
	r = clk_hw_register(&test->clocks[2].hw);
	if (r)
		return r;
	test->registered = 3;
	test->leaf.hw = &test->clocks[0].hw;
	test->sibling.hw = &test->clocks[2].hw;
	test->root.hw = &test->clocks[1].hw;
	test->clocks[1].parked_valid = true;
	test->clocks[1].parked = true;
	test->registers[0] = 1;
	test->registers[5] = 2U << 8;
	return 0;
}

static int idle_fixture_release(struct clock_idle_fixture *test)
{
	static const unsigned int order[] = { 1, 0, 2 };
	clk *handles[] = { &test->leaf, &test->sibling, &test->root };
	int r;

	test->clocks[0].hw.boot_handoff_count = 0;
	test->clocks[1].hw.boot_handoff_count = 0;
	test->bank.size = sizeof(test->registers);
	for (unsigned int i = 0; i < ARRAY_SIZE(handles); i++) {
		while (handles[i]->enable_count)
			clk_disable(handles[i]);
		while (handles[i]->prepare_count)
			clk_unprepare(handles[i]);
	}
	while (test->registered) {
		r = clk_hw_unregister(&test->clocks[order[test->registered - 1]].hw);
		if (r)
			return r;
		test->registered--;
	}
	free(test);
	return 0;
}

static int clock_idle_selftest(void)
{
	struct clock_idle_fixture *test = zalloc(sizeof(*test));
	clk_hw unknown_hw = { 0 };
	clk unknown = { .hw = &unknown_hw };
	bool quiet = true;
	unsigned int passed = 0, failed = 0;
	int r = EIO, cleanup;

	if (!test)
		return ENOMEM;
#define check(expr, what) do { \
	if (!(expr)) { \
		failed++; \
		log_error("FAIL: %s", what); \
		goto out; \
	} \
	passed++; \
} while (0)
	check(!idle_fixture_init(test), "register the native Qualcomm clock providers");
	check(!clk_is_quiesced(&test->leaf, &quiet) && quiet && test->registers[0] == 1,
	      "prove an always-on branch idle from the actual safe source configuration");
	test->registers[5] = 5U << 8;
	check(!clk_is_quiesced(&test->leaf, &quiet) && !quiet,
	      "reject an initialization cache flag while hardware still selects a running source");
	test->registers[5] = (2U << 8) | 1;
	check(!clk_is_quiesced(&test->leaf, &quiet) && !quiet,
	      "reject a source match with a stale divider");
	test->registers[5] = 2U << 8;
	test->registers[4] = QCOM_RCG_CMD_UPDATE;
	check(!clk_is_quiesced(&test->leaf, &quiet) && !quiet,
	      "reject a pending hardware configuration latch");
	test->registers[4] = QCOM_RCG_CMD_ROOT_EN;
	check(!clk_is_quiesced(&test->leaf, &quiet) && !quiet,
	      "reject a root still force enabled during a failed park");
	test->registers[4] = 0;
	test->clocks[1].parked = false;
	check(!clk_is_quiesced(&test->leaf, &quiet) && !quiet,
	      "require a completed shared-root park alongside hardware readback");
	test->clocks[1].parked = true;
	test->clocks[0].hw.boot_handoff_count = 1;
	check(!clk_is_quiesced(&test->leaf, &quiet) && !quiet &&
	      test->clocks[0].hw.boot_handoff_count == 1,
	      "preserve the leaf boot owner even at the safe source");
	test->clocks[0].hw.boot_handoff_count = 0;
	test->clocks[1].hw.boot_handoff_count = 1;
	check(!clk_is_quiesced(&test->leaf, &quiet) && !quiet &&
	      test->clocks[1].hw.boot_handoff_count == 1,
	      "preserve the shared-root boot owner");
	test->clocks[1].hw.boot_handoff_count = 0;
	check(!clk_prepare(&test->root) && !clk_is_quiesced(&test->leaf, &quiet) && !quiet,
	      "reject an unreleased prepare lease on the controlled shared root");
	clk_unprepare(&test->root);
	check(!clk_prepare_enable(&test->sibling) &&
	      !clk_is_quiesced(&test->leaf, &quiet) && !quiet,
	      "reject a live sibling reference on the controlled shared root");
	clk_disable_unprepare(&test->sibling);
	check(!clk_is_quiesced(&test->leaf, &quiet) && quiet,
	      "accept safe hardware after the last sibling releases its references");
	test->registers[0] = 0;
	check(!clk_prepare(&test->leaf) && !clk_is_quiesced(&test->leaf, &quiet) && !quiet,
	      "an off readback cannot retire an outstanding prepare lease");
	clk_unprepare(&test->leaf);
	check(!clk_is_quiesced(&test->leaf, &quiet) && quiet,
	      "accept an ordinary physical gate-off proof after references retire");
	check(!clk_prepare_enable(&test->leaf), "take a live leaf lease");
	test->registers[0] = 0;
	check(!clk_is_quiesced(&test->leaf, &quiet) && !quiet,
	      "an off readback cannot retire an outstanding enable lease");
	clk_disable_unprepare(&test->leaf);
	check(clk_is_quiesced(&unknown, &quiet) == ENOTSUP && !quiet,
	      "do not infer physical idle from a provider without a hardware witness");
	test->registers[0] = 1;
	test->bank.size = 4;
	check(clk_is_quiesced(&test->leaf, &quiet) == ERANGE && !quiet,
	      "preserve errors while reading the actual parent registers");
	test->bank.size = sizeof(test->registers);
	test->clocks[1].dfs_enabled = true;
	check(clk_is_quiesced(&test->leaf, &quiet) == ENOTSUP && !quiet,
	      "reject unsupported DFS ownership");
	test->clocks[1].dfs_enabled = false;
	test->registers[5] = 5U << 8;
	test->clocks[1].parked = true;
	qcom_rcg_disable(&test->clocks[1].hw);
	check(!test->clocks[1].parked &&
	      !clk_is_quiesced(&test->leaf, &quiet) && !quiet,
	      "a real failed park cannot retain a successful cached proof");
	r = 0;
out:
	cleanup = idle_fixture_release(test);
	log_info("Clock idle proof self test: %u passed, %u failed", passed, failed);
	return cleanup ? cleanup : r;
#undef check
}

REGISTER_DRIVER_SELFTEST(clock_idle, "clock-idle", "clock idle hardware proofs",
			 clock_idle_selftest, SELFTEST_DEFAULT);
