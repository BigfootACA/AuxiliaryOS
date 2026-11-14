// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-dpu-perf-test"
#include <stdlib.h>
#include <kernel/core/of.h>
#include <string.h>
#include <kernel/power/power_domain.h>
#include <kernel/soc/interconnect.h>
#include <kernel/tests/selftest.h>
#include "../../drivers/interaction/display/qcom/dpu/internal.h"
#include "../../drivers/interaction/display/qcom/dpu/catalog/catalog.h"
#include "../../drivers/interaction/display/qcom/mdss-perf.h"

struct perf_event {
	unsigned int kind;
	uint64_t value;
};

struct perf_fixture {
	fdt tree;
	device suppliers[3];
	device consumers[2];
	device mdss;
	device single;
	qcom_dpu dpus[2];
	clk_hw clocks[2];
	struct clk_hw *clock_slots[2];
	clk_provider clock_provider;
	power_domain domain;
	struct power_domain *domain_slot;
	power_domain_provider power_provider;
	icc_provider interconnect;
	void *nodes[6];
	struct qcom_mdss_bus *bus;
	struct qcom_mdss_bus *legacy_bus;
	struct qcom_mdss_vote *legacy_vote;
	clk *claim, *parent_clock, *other_clock;
	bool parent_held;
	bool gate_on[2];
	uint64_t rates[2];
	uint32_t average[3], peak[3], corner;
	struct perf_event events[128];
	unsigned int event_count, registered;
	unsigned int icc_failure_path, icc_failures;
	unsigned int clock_failures;
	unsigned int gate_failures;
	unsigned int disable_failures;
	uint32_t power_failure_level;
	unsigned int power_failures;
};

static const display_timing mode_1080 = {
	.clock_khz = 148500, .hdisplay = 1920, .hsync_start = 2008,
	.hsync_end = 2052, .htotal = 2200, .vdisplay = 1080,
	.vsync_start = 1084, .vsync_end = 1089, .vtotal = 1125,
};

static const display_timing mode_1440 = {
	.clock_khz = 497760, .hdisplay = 2560, .hsync_start = 2608,
	.hsync_end = 2640, .htotal = 2720, .vdisplay = 1440,
	.vsync_start = 1443, .vsync_end = 1448, .vtotal = 1525,
};

static void event(struct perf_fixture *test, unsigned int kind, uint64_t value)
{
	if (test->event_count < ARRAY_SIZE(test->events))
		test->events[test->event_count++] = (struct perf_event) {
			.kind = kind, .value = value,
		};
}

static int perf_icc_set(icc_provider *provider, const icc_path *request,
			const icc_endpoint *source, const icc_endpoint *destination,
			uint32_t average, uint32_t peak, bool releasing)
{
	struct perf_fixture *test = provider->data;
	unsigned int index = source->args[0] / 2;

	(void)request;
	(void)destination;
	(void)releasing;
	event(test, index, average);
	if (test->icc_failures && index == test->icc_failure_path) {
		test->icc_failures--;
		return EREMOTEIO;
	}
	test->average[index] = average;
	test->peak[index] = peak;
	return 0;
}

static int perf_power_set(power_domain *domain, uint32_t state)
{
	struct perf_fixture *test = domain->private;

	event(test, 8, state);
	if (test->power_failures && state == test->power_failure_level) {
		test->power_failures--;
		return EREMOTEIO;
	}
	test->corner = state;
	return 0;
}

static int perf_power_validate(power_domain *domain, uint32_t state)
{
	(void)domain;
	return !state || state == 64 || state == 128 || state == 256 ? 0 : ERANGE;
}

static const power_domain_ops perf_power_ops = {
	.set_performance_state = perf_power_set,
	.validate_performance_state = perf_power_validate,
};

static uint64_t perf_clock_get(clk_hw *hw, uint64_t parent_rate)
{
	struct perf_fixture *test = hw->private;

	(void)parent_rate;
	return test->rates[hw - test->clocks];
}

static int64_t perf_clock_round(clk_hw *hw, uint64_t rate, uint64_t *parent_rate)
{
	(void)hw;
	(void)parent_rate;
	return (int64_t)rate;
}

static int perf_clock_set(clk_hw *hw, uint64_t rate, uint64_t parent_rate)
{
	struct perf_fixture *test = hw->private;
	unsigned int index = (unsigned int)(hw - test->clocks);

	(void)parent_rate;
	event(test, 10 + index, rate);
	if (test->clock_failures) {
		test->clock_failures--;
		return EIO;
	}
	test->rates[index] = rate;
	return 0;
}

static int perf_clock_enable(clk_hw *hw)
{
	struct perf_fixture *test = hw->private;

	event(test, 12 + (unsigned int)(hw - test->clocks), test->rates[hw - test->clocks]);
	test->gate_on[hw - test->clocks] = true;
	if (test->gate_failures) {
		test->gate_failures--;
		return EIO;
	}
	return 0;
}

static void perf_clock_disable(clk_hw *hw)
{
	struct perf_fixture *test = hw->private;

	if (test->disable_failures) {
		test->disable_failures--;
		return;
	}
	test->gate_on[hw - test->clocks] = false;
}

static int perf_clock_enabled(clk_hw *hw)
{
	struct perf_fixture *test = hw->private;

	return test->gate_on[hw - test->clocks];
}

static const clk_ops perf_clock_ops = {
	.recalc_rate = perf_clock_get,
	.round_rate = perf_clock_round,
	.set_rate = perf_clock_set,
	.enable = perf_clock_enable,
	.disable = perf_clock_disable,
	.is_enabled = perf_clock_enabled,
};

static int set_property(fdt tree, const char *path, const char *name,
			const void *data, int length)
{
	int node = of_path_offset(tree, path);

	return node < 0 ? node : fdt_setprop(tree, node, name, data, length);
}

static int set_u32(fdt tree, const char *path, const char *name, uint32_t value)
{
	fdt32_t data = cpu_to_fdt32(value);

	return set_property(tree, path, name, &data, sizeof(data));
}

static int perf_tree(struct perf_fixture *test)
{
	static const char *const names[] = {
		"clocks", "power", "levels", "opps", "mdss", "interconnect",
		"consumer-a", "consumer-b", "memory-only",
	};
	static const char *const entries[] = { "opp-156", "opp-337", "opp-575" };
	static const uint64_t rates[] = { 156000000, 337000000, 575000000 };
	static const uint32_t levels[] = { 64, 128, 256 };
	static const char *const consumers[] = { "/consumer-a", "/consumer-b" };
	fdt32_t spec[12];
	fdt64_t rate;
	int node, parent, r;

	if (fdt_create_empty_tree(test->tree, 8192))
		return EINVAL;
	for (unsigned int i = 0; i < ARRAY_SIZE(names); i++) {
		node = fdt_add_subnode(test->tree, 0, names[i]);
		if (node < 0 || fdt_setprop_u32(test->tree, node, "phandle", i + 1))
			return EINVAL;
	}
	r = set_property(test->tree, "/levels", "compatible", "operating-points-v2",
			 sizeof("operating-points-v2"));
	r |= set_property(test->tree, "/opps", "compatible", "operating-points-v2",
			  sizeof("operating-points-v2"));
	r |= set_u32(test->tree, "/clocks", "#clock-cells", 1);
	r |= set_u32(test->tree, "/power", "#power-domain-cells", 1);
	r |= set_u32(test->tree, "/power", "operating-points-v2", 3);
	r |= set_u32(test->tree, "/interconnect", "#interconnect-cells", 1);
	if (r)
		return EINVAL;
	for (unsigned int i = 0; i < 3; i++) {
		parent = of_path_offset(test->tree, "/levels");
		node = fdt_add_subnode(test->tree, parent, entries[i]);
		if (node < 0 || fdt_setprop_u32(test->tree, node, "phandle", 10 + i) ||
		    fdt_setprop_u32(test->tree, node, "opp-level", levels[i]))
			return EINVAL;
		parent = of_path_offset(test->tree, "/opps");
		node = fdt_add_subnode(test->tree, parent, entries[i]);
		rate = cpu_to_fdt64(rates[i]);
		spec[0] = cpu_to_fdt32(10 + i);
		if (node < 0 || fdt_setprop(test->tree, node, "opp-hz", &rate, sizeof(rate)) ||
		    fdt_setprop(test->tree, node, "required-opps", spec, sizeof(*spec)))
			return EINVAL;
	}
	for (unsigned int i = 0; i < 2; i++) {
		spec[0] = cpu_to_fdt32(1);
		spec[1] = cpu_to_fdt32(i);
		r = set_property(test->tree, consumers[i], "clocks", spec, 2 * sizeof(*spec));
		r |= set_property(test->tree, consumers[i], "clock-names", "core", sizeof("core"));
		spec[0] = cpu_to_fdt32(2);
		spec[1] = 0;
		r |= set_property(test->tree, consumers[i], "power-domains", spec,
				  2 * sizeof(*spec));
		r |= set_u32(test->tree, consumers[i], "operating-points-v2", 4);
		if (r)
			return EINVAL;
	}
	/* Deliberately put the register path first, followed by two memory paths. */
	for (unsigned int i = 0; i < 6; i++) {
		static const uint32_t ids[] = { 2, 3, 0, 1, 4, 5 };

		spec[2 * i] = cpu_to_fdt32(6);
		spec[2 * i + 1] = cpu_to_fdt32(ids[i]);
	}
	r = set_property(test->tree, "/mdss", "interconnects", spec, sizeof(spec));
	r |= set_property(test->tree, "/mdss", "interconnect-names",
			  "cpu-cfg\0mdp0-mem\0mdp1-mem", sizeof("cpu-cfg\0mdp0-mem\0mdp1-mem"));
	spec[0] = cpu_to_fdt32(6);
	spec[1] = 0;
	spec[2] = cpu_to_fdt32(6);
	spec[3] = cpu_to_fdt32(1);
	r |= set_property(test->tree, "/memory-only", "interconnects", spec, 4 * sizeof(*spec));
	r |= set_property(test->tree, "/memory-only", "interconnect-names",
			  "mdp0-mem", sizeof("mdp0-mem"));
	return r ? EINVAL : 0;
}

static int perf_register(struct perf_fixture *test)
{
	static const char *const paths[] = { "/clocks", "/power", "/interconnect" };
	static const char *const supplier_ids[] = { "dpu-perf-clocks",
		"dpu-perf-power", "dpu-perf-interconnect" };
	static const char *const consumers[] = { "/consumer-a", "/consumer-b" };
	static const char *const names[] = { "dpu-perf-test-a", "dpu-perf-test-b" };
	int r;

	for (unsigned int i = 0; i < 3; i++) {
		test->suppliers[i].status = DEVICE_STARTED;
		strlcpy(test->suppliers[i].id, supplier_ids[i],
			sizeof(test->suppliers[i].id));
		test->suppliers[i].of = (of_node) {
			.fdt = &test->tree, .node = of_path_offset(test->tree, paths[i]),
		};
	}
	for (unsigned int i = 0; i < 2; i++) {
		test->consumers[i].status = DEVICE_STARTED;
		test->consumers[i].of = (of_node) {
			.fdt = &test->tree, .node = of_path_offset(test->tree, consumers[i]),
		};
		test->clocks[i] = (clk_hw) {
			.name = names[i], .ops = &perf_clock_ops, .private = test,
		};
		test->clock_slots[i] = &test->clocks[i];
		test->rates[i] = 50000000;
		r = clk_hw_register(&test->clocks[i]);
		if (r)
			return r;
		test->registered++;
		test->dpus[i].dev = &test->consumers[i];
		test->dpus[i].variant = &dpu_v12_0_sm8750;
		test->dpus[i].perf_required = true;
		for (unsigned int j = 0; j < QCOM_DPU_MAX_PIPES; j++)
			test->dpus[i].pipes[j].dpu = &test->dpus[i];
	}
	test->mdss.of = (of_node) {
		.fdt = &test->tree, .node = of_path_offset(test->tree, "/mdss"),
	};
	test->single.of = (of_node) {
		.fdt = &test->tree, .node = of_path_offset(test->tree, "/memory-only"),
	};
	test->clock_provider = (clk_provider) {
		.dev = &test->suppliers[0], .clocks = test->clock_slots,
		.num_clocks = 2, .clock_cells = 1, .of_fdt = test->tree,
		.of_node = test->suppliers[0].of.node, .of_node_valid = true,
	};
	r = clk_provider_register(&test->clock_provider);
	if (r)
		return r;
	test->domain = (power_domain) {
		.name = "dpu-perf-domain", .ops = &perf_power_ops, .private = test,
	};
	test->domain_slot = &test->domain;
	test->power_provider = (power_domain_provider) {
		.dev = &test->suppliers[1], .domains = &test->domain_slot,
		.num_domains = 1, .power_domain_cells = 1, .of_fdt = test->tree,
		.of_node = test->suppliers[1].of.node, .of_node_valid = true,
	};
	r = power_domain_provider_register(&test->power_provider);
	if (r)
		return r;
	for (unsigned int i = 0; i < ARRAY_SIZE(test->nodes); i++)
		test->nodes[i] = &test->nodes[i];
	test->interconnect = (icc_provider) {
		.dev = &test->suppliers[2], .cells = 1, .xlate = icc_provider_onecell_xlate,
		.set = perf_icc_set, .nodes = test->nodes, .num_nodes = ARRAY_SIZE(test->nodes),
		.data = test,
	};
	return icc_provider_register(&test->interconnect);
}

static display_layer_view perf_layer(const display_timing *mode)
{
	return (display_layer_view) { .info = {
		.width = mode->hdisplay, .height = mode->vdisplay, .format = FORMAT_BGRA8888,
		.state = { .visible = true, .opacity = 255 },
	} };
}

static int perf_cleanup(struct perf_fixture *test)
{
	int r;

	test->icc_failures = test->clock_failures = test->power_failures = test->gate_failures = 0;
	test->disable_failures = 0;
	clk_boot_handoff_cancel(&test->consumers[0]);
	{
		clk *handles[] = { test->claim, test->parent_clock, test->other_clock };

		for (unsigned int i = 0; i < ARRAY_SIZE(handles); i++) {
			if (!handles[i])
				continue;
			while (handles[i]->enable_count)
				clk_disable(handles[i]);
			while (handles[i]->prepare_count)
				clk_unprepare(handles[i]);
			clk_put(handles[i]);
		}
	}
	r = qcom_mdss_bus_vote_put(&test->legacy_vote);
	if (r)
		return r;
	r = qcom_mdss_bus_destroy(&test->legacy_bus);
	if (r)
		return r;
	for (unsigned int i = 0; i < 2; i++) {
		test->dpus[i].pipes[0].mode_on = false;
		r = dpu_perf_release(&test->dpus[i]);
		if (r)
			return r;
	}
	r = qcom_mdss_bus_destroy(&test->bus);
	if (r)
		return r;
	for (unsigned int i = 0; i < 2; i++) {
		r = power_domain_detach_all(&test->consumers[i]);
		if (r)
			return r;
	}
	if (test->interconnect.registered) {
		r = icc_provider_unregister(&test->interconnect);
		if (r)
			return r;
	}
	if (test->power_provider.registered) {
		r = power_domain_provider_unregister(&test->power_provider);
		if (r)
			return r;
	}
	if (test->clock_provider.registered) {
		r = clk_provider_unregister(&test->clock_provider);
		if (r)
			return r;
	}
	while (test->registered) {
		r = clk_hw_unregister(&test->clocks[test->registered - 1]);
		if (r)
			return r;
		test->registered--;
	}
	free(test->tree);
	free(test);
	return 0;
}

static int dpu_perf_selftest(void)
{
	struct perf_fixture *test = zalloc(sizeof(*test));
	const struct dpu_perf_cfg *cfg = dpu_v12_0_sm8750.perf;
	struct dpu_perf_demand demand;
	display_layer_view *layers = NULL;
	display_layer_view *overload = NULL;
	display_timing wide = {
		.clock_khz = 969645, .hdisplay = 3200, .hsync_start = 3434,
		.hsync_end = 3466, .htotal = 3498, .vdisplay = 2136,
		.vsync_start = 2204, .vsync_end = 2206, .vtotal = 2310,
	};
	display_timing short_blank = mode_1080;
	display_layer_view first = perf_layer(&mode_1080), larger = perf_layer(&mode_1440);
	qcom_dpu_pipe *pipe, *other, *idle;
	uint32_t previous;
	unsigned int passed = 0, failed = 0;
	int r = EIO, cleanup;

	if (!test)
		return ENOMEM;
	layers = calloc(7, sizeof(*layers));
	overload = calloc(64, sizeof(*overload));
	if (!layers || !overload) {
		free(layers);
		free(overload);
		free(test);
		return ENOMEM;
	}
	test->tree = malloc(8192);
	if (!test->tree) {
		free(layers);
		free(overload);
		free(test);
		return ENOMEM;
	}
#define check(expr, what) do { \
	if (!(expr)) { \
		failed++; \
		log_error("FAIL: %s", what); \
		goto out; \
	} \
	passed++; \
} while (0)
	check(!dpu_perf_calculate(cfg, &mode_1080, 1, 575000000, 1920, 1080, 1080, 4,
				   &demand) && demand.bytes_per_second == 622080000 &&
	      demand.core_hz == 136080000, "derive uncompressed timing bandwidth and core margin");
	check(!dpu_perf_calculate(cfg, &wide, 2, 575000000, 3200, 2136, 2136, 4, &demand) &&
	      demand.bytes_per_second == UINT64_C(4257792000) &&
	      demand.full_core_hz == 931392000 && demand.core_hz == 575000000,
	      "admit a merged 120 Hz mode while retaining full reads and clamping the core");
	wide.hsync_start = 3242;
	wide.hsync_end = 3274;
	wide.htotal = 3306;
	wide.clock_khz = 1099707;
	check(!dpu_perf_calculate(cfg, &wide, 2, 575000000, 3200, 2136, 2136, 4, &demand) &&
	      demand.bytes_per_second == UINT64_C(5109350400) &&
	      demand.full_core_hz == UINT64_C(1117670400) && demand.core_hz == 575000000,
	      "admit a merged 144 Hz mode without a DSC memory reduction");
	check(dpu_perf_calculate(cfg, &wide, 1, 575000000, 0, 0, 0, 0, &demand) == ERANGE,
	      "require the actual second mixer for a wide mode");
	wide.clock_khz = 1400000;
	check(dpu_perf_calculate(cfg, &wide, 2, 575000000, 0, 0, 0, 0, &demand) == ERANGE,
	      "reject modes beyond the parallel admission limit");
	wide.hsync_start = 3818;
	wide.hsync_end = 3850;
	wide.htotal = 3882;
	wide.clock_khz = 807067;
	check(!dpu_perf_calculate(cfg, &wide, 2, 575000000, 3200, 2136, 2136, 4, &demand) &&
	      demand.bytes_per_second == UINT64_C(3193344000),
	      "retain the reference 90 Hz timing group");
	wide.hsync_start = 3434;
	wide.hsync_end = 3466;
	wide.htotal = 3498;
	wide.vsync_start = 4514;
	wide.vsync_end = 4516;
	wide.vtotal = 4620;
	wide.clock_khz = 969645;
	check(!dpu_perf_calculate(cfg, &wide, 2, 575000000, 3200, 2136, 2136, 4, &demand) &&
	      demand.bytes_per_second == UINT64_C(4257792000),
	      "retain the 60 Hz group with its stretched vertical front porch");
	short_blank.vsync_start = 1082;
	short_blank.vsync_end = 1084;
	short_blank.vtotal = 1088;
	short_blank.clock_khz = 143616;
	check(!dpu_perf_calculate(cfg, &short_blank, 1, 575000000, 1920, 1080, 1080, 4,
				   &demand) && demand.bytes_per_second > UINT64_C(2000000000),
	      "raise prefill bandwidth when the blanking window is shorter than hardware latency");
	check(dpu_perf_calculate(cfg, &mode_1080, 1, 575000000, 1920, 5400, 1080,
				  4, &demand) == ERANGE,
	      "reject scaling beyond the available processing capacity");
	check(dpu_perf_calculate(cfg, &mode_1080, 1, UINT64_MAX, 1920, 1080, 1080,
				  UINT32_MAX, &demand) == EOVERFLOW,
	      "reject prefill bandwidth arithmetic overflow");
	check(!perf_tree(test) && !perf_register(test),
	      "register real clock, power and ICC providers");
	check(!qcom_mdss_bus_create(&test->single, 57000, 400000, &test->legacy_bus) &&
	      !qcom_mdss_bus_register_vote(test->legacy_bus, true) && test->peak[0] == 400000,
	      "classify a lone memory path without mistaking it for the register path");
	check(!qcom_mdss_bus_vote_get(test->legacy_bus, &test->legacy_vote) &&
	      !qcom_mdss_bus_reserve(test->legacy_vote, 123, 456) &&
	      test->average[0] == 123 && test->peak[0] == 400000 &&
	      !qcom_mdss_bus_vote_put(&test->legacy_vote) && test->peak[0] == 400000,
	      "preserve the independent legacy bootstrap vote across dynamic consumers");
	check(!qcom_mdss_bus_destroy(&test->legacy_bus) && !test->peak[0],
	      "retire the legacy bootstrap owner only when the bus is destroyed");
	test->claim = clk_get_index(&test->consumers[0], 0);
	test->parent_clock = clk_get_index(&test->consumers[0], 0);
	test->other_clock = clk_get_index(&test->consumers[0], 0);
	check(test->claim && test->parent_clock && test->other_clock &&
	      !clk_prepare_enable(test->parent_clock),
	      "hold the parent core gate with a real handle");
	test->parent_held = true;
	check(qcom_mdss_handoff_clock(test->claim, &test->parent_clock,
				      &test->parent_held, 1, false, NULL) == ENOTSUP &&
	      test->parent_clock->enable_count == 1 && test->parent_held && test->gate_on[0],
	      "do not change firmware gates before reset has proved DMA quiescence");
	test->consumers[0].features.early = true;
	test->consumers[0].features.logger = true;
	check(!clk_boot_handoff_register(&test->consumers[0]) &&
	      !clk_provider_boot_handoff(&test->clock_provider) &&
	      qcom_mdss_handoff_clock(test->claim, &test->parent_clock,
				     &test->parent_held, 1, true, NULL) == EBUSY &&
	      test->parent_held && clk_hw_boot_protected(&test->clocks[0]),
	      "preserve the registered boot consumer until its actual owner completes handoff");
	check(!clk_boot_handoff_complete(&test->consumers[0]) &&
	      !clk_hw_boot_protected(&test->clocks[0]) &&
	      !clk_prepare_enable(test->other_clock),
	      "complete the real boot owner and hold a sibling gate");
	check(qcom_mdss_handoff_clock(test->claim, &test->parent_clock,
				      &test->parent_held, 1, true, NULL) == EBUSY &&
	      !test->parent_held && !test->parent_clock->enable_count &&
	      !test->claim->enable_count && test->other_clock->enable_count == 1 &&
	      test->gate_on[0],
	      "retain a sibling gate and remember the parent reference already handed off");
	clk_disable_unprepare(test->other_clock);
	test->gate_on[0] = true;
	test->gate_failures = 1;
	check(qcom_mdss_handoff_clock(test->claim, &test->parent_clock,
				      &test->parent_held, 1, true, NULL) == EIO &&
	      !test->parent_held && !test->claim->enable_count && !test->claim->prepare_count &&
	      test->gate_on[0],
	      "retain exact software counts when a temporary hardware claim fails");
	check(!qcom_mdss_handoff_clock(test->claim, &test->parent_clock,
				       &test->parent_held, 1, true, NULL) &&
	      !test->gate_on[0] && !test->claim->enable_count && !test->claim->prepare_count,
	      "claim and release an untracked firmware gate before the first OPP set");
	clk_put(test->claim);
	clk_put(test->parent_clock);
	clk_put(test->other_clock);
	test->claim = test->parent_clock = test->other_clock = NULL;
	check(!qcom_mdss_bus_create(&test->mdss, 57000, 0, &test->bus) &&
	      !qcom_mdss_bus_register_vote(test->bus, true) &&
	      test->peak[1] == 57000 && !test->peak[0] && !test->peak[2],
	      "classify the first register path and both named memory paths");
	check(!power_domain_attach_all(&test->consumers[0]) &&
	      !power_domain_attach_all(&test->consumers[1]) && test->domain.powered,
	      "hold automatic domain power independently from OPP performance votes");
	check(!dpu_perf_init(&test->dpus[0], test->bus) &&
	      !dpu_perf_init(&test->dpus[1], test->bus), "acquire independent OPP consumers");
	check(qcom_mdss_bus_destroy(&test->bus) == EBUSY && test->bus,
	      "hold the parent bus throughout performance ownership before the first fetch");
	pipe = &test->dpus[0].pipes[0];
	other = &test->dpus[1].pipes[0];
	idle = &test->dpus[0].pipes[1];
	for (unsigned int i = 0; i < 7; i++)
		layers[i] = first;
	check(!dpu_perf_check_layers(pipe, &mode_1080, layers, 7, &demand) &&
	      demand.bytes_per_second == UINT64_C(4354560000),
	      "sum seven fullscreen source rates before a multi-plane commit");
	layers[0].info.state.x = mode_1080.hdisplay;
	layers[1].info.state.visible = false;
	check(!dpu_perf_check_layers(pipe, &mode_1080, layers, 7, &demand) &&
	      demand.bytes_per_second == UINT64_C(3110400000),
	      "invisible and offscreen sources consume no fetch bandwidth");
	for (unsigned int i = 0; i < 64; i++)
		overload[i] = first;
	check(dpu_perf_check_layers(pipe, &mode_1080, overload, 64, &demand) == ERANGE,
	      "reject a source plan beyond catalog bandwidth before programming hardware");
	test->event_count = 0;
	check(!dpu_perf_prepare(pipe, &mode_1080, &first) &&
	      test->average[0] == 311040 && test->average[2] == 311040 &&
	      test->peak[0] == 800000 && test->rates[0] == 156000000 && test->corner == 64 &&
	      test->events[2].kind == 2 && test->events[3].kind == 8 &&
	      test->events[4].kind == 10 && test->events[5].kind == 12,
	      "raise split ICC votes then the power corner and core before enabling fetch clocks");
	pipe->mode_on = true;
	previous = test->average[2];
	test->icc_failure_path = 2;
	test->icc_failures = 1;
	check(dpu_perf_prepare(pipe, &mode_1440, &larger) == EREMOTEIO &&
	      test->average[0] > previous && test->average[2] == previous &&
	      test->rates[0] == 156000000 && dpu_perf_busy(pipe),
	      "failed ICC raises retain the exact reservation and never roll bandwidth down");
	test->clock_failures = 1;
	check(dpu_perf_prepare(pipe, &mode_1440, &larger) == EIO &&
	      test->average[0] > previous && test->average[0] == test->average[2] &&
	      test->rates[0] == 156000000 && test->corner == 64,
	      "failed OPP programming preserves raised bandwidth and restores the prior core");
	check(!dpu_perf_prepare(pipe, &mode_1080, &first) && test->rates[0] == 575000000,
	      "a smaller retry preserves the unfinished high reservation until checked stop");
	check(!dpu_perf_prepare(other, &mode_1080, &first) &&
	      test->average[0] == 1435392 && test->rates[1] == 156000000 &&
	      test->corner == 256,
	      "aggregate two consumers while retaining independent power votes");
	other->mode_on = true;
	previous = test->average[0];
	check(dpu_perf_stop(pipe) == EBUSY && test->average[0] == previous,
	      "retain performance owners until DMA stop is proven");
	pipe->mode_on = false;
	test->power_failure_level = 64;
	test->power_failures = 1;
	check(dpu_perf_stop(pipe) == EREMOTEIO && dpu_perf_busy(pipe) &&
	      test->average[0] == previous && test->corner == 256,
	      "failed corner removal retains memory and the retiring owner");
	r=dpu_perf_prepare(idle, &mode_1080, &first);
	if(r)log_error("failed-retirement competing prepare returned %s",strerror(r));
	check(!r,
	      "a failed retirement does not block another owner indefinitely");
	check(!dpu_perf_stop(idle),"release the probe pipe after a failed retirement");
	test->icc_failure_path = 2;
	test->icc_failures = 1;
	check(dpu_perf_stop(pipe) == EREMOTEIO && dpu_perf_busy(pipe) &&
	      test->corner == 64 && test->average[0] == 311040 &&
	      test->average[2] == previous,
	      "partial stopped retirement preserves its exact remaining ICC state");
	r=dpu_perf_prepare(idle, &mode_1080, &first);
	check(r==EBUSY,
	      "a partial ICC retirement keeps its old reservation exclusive");
	check(!dpu_perf_stop(idle),"release the probe pipe after partial retirement");
	check(!dpu_perf_stop(pipe) && !dpu_perf_busy(pipe) && test->corner == 64 &&
	      test->average[0] == 311040 && test->average[2] == 311040,
	      "retry removes only the stopped consumer and preserves the running one");
	other->mode_on = false;
	test->disable_failures = 2;
	check(dpu_perf_stop(other) == EBUSY && dpu_perf_busy(other) &&
	      test->gate_on[1] && test->corner == 64 && test->average[0] == 311040,
	      "retain the corner, bandwidth and owner when disabling and parking both fail");
	check(!dpu_perf_stop(other) && !test->corner && !test->average[0] &&
	      !test->average[2] && test->peak[1] == 57000,
	      "last checked stop removes fetch votes while retaining register access");
	other = &test->dpus[0].pipes[1];
	check(!dpu_perf_prepare(pipe, &mode_1080, &first) &&
	      !dpu_perf_prepare(other, &mode_1080, &first) &&
	      test->average[0] == 622080 && test->average[2] == 622080 &&
	      test->rates[0] == 156000000,
	      "sum two primary-pipe bandwidth requests while sharing their maximum core rate");
	check(!dpu_perf_stop(pipe) && test->average[0] == 311040 &&
	      test->rates[0] == 156000000 && test->corner == 64 &&
	      !dpu_perf_stop(other) && !test->corner && !test->average[0],
	      "retire one output without lowering the remaining output resources");
	check(!dpu_perf_release(&test->dpus[0]) && !dpu_perf_release(&test->dpus[1]) &&
	      !qcom_mdss_bus_destroy(&test->bus) && !test->peak[1] &&
	      !test->interconnect.users, "release every owner after successful vote removal");
	r = 0;
out:
	cleanup = perf_cleanup(test);
	free(overload);
	free(layers);
	log_info("Qualcomm DPU performance self test: %u passed, %u failed", passed, failed);
	return cleanup ? cleanup : r;
#undef check
}

REGISTER_DRIVER_SELFTEST(qcom_dpu_perf, "qcom-dpu-perf", "Qualcomm DPU performance votes",
			 dpu_perf_selftest, SELFTEST_DEFAULT);
