// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "device-opp-test"
#include <defines.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <libfdt.h>
#include <kernel/core/of.h>
#include <kernel/core/driver.h>
#include <kernel/power/opp.h>
#include <kernel/power/power_domain.h>
#include <kernel/soc/clock.h>
#include <kernel/tests/selftest.h>
#include "../../drivers/power/opp/opp-private.h"

struct opp_test_event {
	unsigned int kind;
	uint64_t value;
};

struct opp_fixture {
	fdt tree;
	device suppliers[3];
	device consumers[2];
	device boot_consumers[4];
	clk_hw clocks[2];
	struct clk_hw *clock_slots[2];
	clk_provider clock_provider;
	power_domain domains[2];
	struct power_domain *domain_slots[2];
	power_domain_provider providers[2];
	power_domain_handle *peer;
	uint32_t boot_minimum[2];
	device_opp *opps[2];
	clk *gate;
	uint64_t rates[2];
	struct opp_test_event events[64];
	unsigned int event_count;
	unsigned int clocks_registered;
	unsigned int clock_failures;
	uint32_t domain_fail_level[2];
	unsigned int domain_failures[2];
	bool round_up;
	bool gate_on[2];
	bool always_on;
	bool safe_parent;
	int quiesce_error;
};

static void record(struct opp_fixture *test, unsigned int kind, uint64_t value)
{
	if (test->event_count < ARRAY_SIZE(test->events))
		test->events[test->event_count++] = (struct opp_test_event) {
			.kind = kind, .value = value,
		};
}

static int opp_test_level(power_domain *domain, uint32_t state)
{
	struct opp_fixture *test = domain->private;
	unsigned int i = (unsigned int)(domain - test->domains);

	record(test, i, state);
	if (test->domain_failures[i] && test->domain_fail_level[i] == state) {
		test->domain_failures[i]--;
		return EREMOTEIO;
	}
	return 0;
}

static int opp_test_validate(power_domain *domain, uint32_t state)
{
	(void)domain;
	return state == 0 || state == 64 || state == 128 ? 0 : ERANGE;
}

static int opp_test_power_on(power_domain *domain)
{
	struct opp_fixture *test = domain->private;
	unsigned int i = (unsigned int)(domain - test->domains);

	return domain->performance_state >= test->boot_minimum[i] ? 0 : EIO;
}

static const power_domain_ops opp_test_domain_ops = {
	.power_on = opp_test_power_on,
	.set_performance_state = opp_test_level,
	.validate_performance_state = opp_test_validate,
};

static uint64_t opp_test_rate(clk_hw *hw, uint64_t parent_rate)
{
	struct opp_fixture *test = hw->private;

	(void)parent_rate;
	return test->rates[hw - test->clocks];
}

static int64_t opp_test_round(clk_hw *hw, uint64_t rate, uint64_t *parent_rate)
{
	struct opp_fixture *test = hw->private;

	(void)parent_rate;
	return test->round_up && rate < 150 ? 150 : (int64_t)rate;
}

static int opp_test_set_rate(clk_hw *hw, uint64_t rate, uint64_t parent_rate)
{
	struct opp_fixture *test = hw->private;
	unsigned int i = (unsigned int)(hw - test->clocks);

	(void)parent_rate;
	record(test, i + 2, rate);
	if (test->clock_failures) {
		test->clock_failures--;
		test->rates[i] = 80;
		return EIO;
	}
	test->rates[i] = rate;
	return 0;
}

static int opp_test_enable(clk_hw *hw)
{
	struct opp_fixture *test = hw->private;

	test->gate_on[hw - test->clocks] = true;
	test->safe_parent = false;
	return 0;
}

static void opp_test_disable(clk_hw *hw)
{
	struct opp_fixture *test = hw->private;

	test->gate_on[hw - test->clocks] = test->always_on;
	test->safe_parent = true;
}

static int opp_test_enabled(clk_hw *hw)
{
	struct opp_fixture *test = hw->private;

	return test->gate_on[hw - test->clocks];
}

static int opp_test_quiesced(clk_hw *hw, bool *quiesced)
{
	struct opp_fixture *test = hw->private;

	*quiesced = !test->gate_on[hw - test->clocks] ||
		    (test->always_on && test->safe_parent);
	return test->quiesce_error;
}

static const clk_ops opp_test_clock_ops = {
	.recalc_rate = opp_test_rate,
	.round_rate = opp_test_round,
	.set_rate = opp_test_set_rate,
	.enable = opp_test_enable,
	.disable = opp_test_disable,
	.is_enabled = opp_test_enabled,
	.is_quiesced = opp_test_quiesced,
};

static int property(fdt tree, const char *path, const char *name,
		    const void *value, int length)
{
	int node = of_path_offset(tree, path);

	return node < 0 ? node : fdt_setprop(tree, node, name, value, length);
}

static int property_u32(fdt tree, const char *path, const char *name,
			uint32_t value)
{
	fdt32_t encoded = cpu_to_fdt32(value);

	return property(tree, path, name, &encoded, sizeof(encoded));
}

static const char *const boot_paths[] = {
	"/boot-default", "/boot-sparse", "/boot-malformed", "/boot-disabled",
};

static int fixture_tree(struct opp_fixture *test)
{
	static const char *const roots[] = {
		"clocks", "domain-a", "domain-b", "opps", "required-a",
		"required-b", "consumer-a", "consumer-b",
	};
	static const char *const tables[] = {
		"/opps", "/required-a", "/required-b",
	};
	static const char *const low[] = {
		"/opps/opp-100", "/required-a/opp-100", "/required-b/opp-100",
	};
	static const char *const high[] = {
		"/opps/opp-200", "/required-a/opp-200", "/required-b/opp-200",
	};
	static const char *const consumers[] = { "/consumer-a", "/consumer-b" };
	static const char *const domains[] = { "/domain-a", "/domain-b" };
	fdt32_t refs[4];
	fdt64_t hz;
	int r, node;

	if (fdt_create_empty_tree(test->tree, 8192))
		return EINVAL;
	for (size_t i = 0; i < ARRAY_SIZE(roots); i++) {
		node = fdt_add_subnode(test->tree, 0, roots[i]);
		if (node < 0)
			return EINVAL;
		r = fdt_setprop_u32(test->tree, node, "phandle", (uint32_t)i + 1);
		if (r)
			return EINVAL;
	}
	for (size_t i = 0; i < ARRAY_SIZE(boot_paths); i++)
		if (fdt_add_subnode(test->tree, 0, boot_paths[i] + 1) < 0)
			return EINVAL;
	for (size_t i = 0; i < ARRAY_SIZE(tables); i++) {
		r = property(test->tree, tables[i], "compatible",
			     "operating-points-v2", sizeof("operating-points-v2"));
		if (r)
			return EINVAL;
		node = of_path_offset(test->tree, tables[i]);
		if (node < 0 || fdt_add_subnode(test->tree, node, "opp-100") < 0)
			return EINVAL;
		node = of_path_offset(test->tree, tables[i]);
		if (node < 0 || fdt_add_subnode(test->tree, node, "opp-200") < 0)
			return EINVAL;
		if (!i) {
			hz = cpu_to_fdt64(100);
			r = property(test->tree, low[i], "opp-hz", &hz, sizeof(hz));
			hz = cpu_to_fdt64(200);
			r |= property(test->tree, high[i], "opp-hz", &hz, sizeof(hz));
		} else {
			r = property_u32(test->tree, low[i], "opp-level", 64);
			r |= property_u32(test->tree, high[i], "opp-level", 128);
			r |= property_u32(test->tree, low[i], "phandle", 9 + (uint32_t)i);
			r |= property_u32(test->tree, high[i], "phandle", 19 + (uint32_t)i);
		}
		if (r)
			return EINVAL;
	}
	refs[0] = cpu_to_fdt32(10);
	refs[1] = cpu_to_fdt32(11);
	r = property(test->tree, low[0], "required-opps", refs, 2 * sizeof(*refs));
	refs[0] = cpu_to_fdt32(20);
	refs[1] = cpu_to_fdt32(21);
	r |= property(test->tree, high[0], "required-opps", refs, 2 * sizeof(*refs));
	node = of_path_offset(test->tree, "/opps");
	if (node < 0 || fdt_add_subnode(test->tree, node, "opp-4294967297") < 0)
		return EINVAL;
	hz = cpu_to_fdt64(UINT64_C(4294967297));
	r |= property(test->tree, "/opps/opp-4294967297", "opp-hz", &hz, sizeof(hz));
	r |= property(test->tree, "/opps/opp-4294967297", "required-opps",
		      refs, 2 * sizeof(*refs));
	r |= property_u32(test->tree, "/clocks", "#clock-cells", 1);
	if (r)
		return EINVAL;
	for (unsigned int i = 0; i < 2; i++) {
		r = property_u32(test->tree, domains[i], "#power-domain-cells", 1);
		r |= property_u32(test->tree, domains[i], "operating-points-v2", i + 5);
		refs[0] = cpu_to_fdt32(1);
		refs[1] = cpu_to_fdt32(i);
		r |= property(test->tree, consumers[i], "clocks", refs, 2 * sizeof(*refs));
		refs[0] = cpu_to_fdt32(2);
		refs[1] = cpu_to_fdt32(0);
		refs[2] = cpu_to_fdt32(3);
		refs[3] = cpu_to_fdt32(0);
		r |= property(test->tree, consumers[i], "power-domains", refs, sizeof(refs));
		r |= property_u32(test->tree, consumers[i], "operating-points-v2", 4);
		if (r)
			return EINVAL;
	}
	node = of_path_offset(test->tree, "/required-a");
	if (node < 0 || fdt_add_subnode(test->tree, node, "opp-disabled") < 0)
		return EINVAL;
	r = property_u32(test->tree, "/required-a/opp-disabled", "phandle", 30);
	r |= property_u32(test->tree, "/required-a/opp-disabled", "opp-level", 64);
	r |= property(test->tree, "/required-a/opp-disabled", "status",
		      "disabled", sizeof("disabled"));
	refs[0] = cpu_to_fdt32(2);
	refs[1] = 0;
	refs[2] = cpu_to_fdt32(3);
	refs[3] = 0;
	for (size_t i = 0; i < ARRAY_SIZE(boot_paths); i++)
		r |= property(test->tree, boot_paths[i], "power-domains", refs, sizeof(refs));
	refs[0] = cpu_to_fdt32(10);
	refs[1] = cpu_to_fdt32(21);
	r |= property(test->tree, boot_paths[0], "required-opps", refs, 2 * sizeof(*refs));
	r |= property(test->tree, boot_paths[2], "required-opps", refs, 3);
	refs[0] = 0;
	r |= property(test->tree, boot_paths[1], "required-opps", refs, 2 * sizeof(*refs));
	refs[0] = cpu_to_fdt32(30);
	r |= property(test->tree, boot_paths[3], "required-opps", refs, 2 * sizeof(*refs));
	return r ? EINVAL : 0;
}

static int fixture_register(struct opp_fixture *test)
{
	static const char *const suppliers[] = { "/clocks", "/domain-a", "/domain-b" };
	static const char *const supplier_ids[] = { "opp-test-clocks",
		"opp-test-domain-a", "opp-test-domain-b" };
	static const char *const consumers[] = { "/consumer-a", "/consumer-b" };
	static const char *const names[] = { "opp-test-clock-a", "opp-test-clock-b" };
	int r;

	for (unsigned int i = 0; i < 3; i++) {
		test->suppliers[i].status = DEVICE_STARTED;
		strlcpy(test->suppliers[i].id, supplier_ids[i],
			sizeof(test->suppliers[i].id));
		test->suppliers[i].of = (of_node) {
			.fdt = &test->tree, .node = of_path_offset(test->tree, suppliers[i]),
		};
	}
	for (size_t i = 0; i < ARRAY_SIZE(boot_paths); i++) {
		test->boot_consumers[i].status = DEVICE_STARTED;
		test->boot_consumers[i].of = (of_node) {
			.fdt = &test->tree, .node = of_path_offset(test->tree, boot_paths[i]),
		};
	}
	for (unsigned int i = 0; i < 2; i++) {
		test->consumers[i].status = DEVICE_STARTED;
		test->consumers[i].of = (of_node) {
			.fdt = &test->tree, .node = of_path_offset(test->tree, consumers[i]),
		};
		test->rates[i] = 50;
		test->clocks[i] = (clk_hw) {
			.name = names[i], .ops = &opp_test_clock_ops, .private = test,
		};
		test->clock_slots[i] = &test->clocks[i];
		r = clk_hw_register(&test->clocks[i]);
		if (r)
			return r;
		test->clocks_registered++;
		test->domains[i] = (power_domain) {
			.name = names[i], .ops = &opp_test_domain_ops, .private = test,
		};
		test->domain_slots[i] = &test->domains[i];
		test->providers[i] = (power_domain_provider) {
			.dev = &test->suppliers[i + 1], .domains = &test->domain_slots[i],
			.num_domains = 1, .power_domain_cells = 1,
			.of_fdt = test->tree, .of_node_valid = true,
			.of_node = test->suppliers[i + 1].of.node,
		};
		r = power_domain_provider_register(&test->providers[i]);
		if (r)
			return r;
	}
	test->clock_provider = (clk_provider) {
		.dev = &test->suppliers[0], .clocks = test->clock_slots,
		.num_clocks = 2, .clock_cells = 1, .of_fdt = test->tree,
		.of_node = test->suppliers[0].of.node, .of_node_valid = true,
	};
	return clk_provider_register(&test->clock_provider);
}

static bool reject_property(struct opp_fixture *test, const char *path,
			    const char *name, const void *data, int length, int error)
{
	fdt copy = malloc(8192);
	device *dev = zalloc(sizeof(*dev));
	device_opp *opp = NULL;
	int r = ENOMEM;

	if (copy && dev && !fdt_open_into(test->tree, copy, 8192) &&
	    !property(copy, path, name, data, length)) {
		dev->of = (of_node) {
			.fdt = &copy, .node = of_path_offset(copy, "/consumer-a"),
		};
		r = device_opp_get(dev, NULL, &opp);
	}
	(void)device_opp_put(&opp);
	free(dev);
	free(copy);
	return r == error;
}

static int parse_bandwidth(struct opp_fixture *test, const fdt32_t *peak,
			   int peak_length, const fdt32_t *avg, int avg_length)
{
	fdt copy = malloc(8192);
	device dev = {0};
	struct device_opp opp = {0};
	int r = ENOMEM;

	if (copy && !fdt_open_into(test->tree, copy, 8192) &&
	    (!peak || !property(copy, "/opps/opp-100", "opp-peak-kBps", peak,
				peak_length)) &&
	    (!avg || !property(copy, "/opps/opp-100", "opp-avg-kBps", avg,
			       avg_length))) {
		dev.of = (of_node) {
			.fdt = &copy, .node = of_path_offset(copy, "/consumer-a"),
		};
		r = device_opp_parse(&dev, &opp);
	}
	free(opp.entries);
	free(copy);
	return r;
}

static int fixture_release(struct opp_fixture *test)
{
	int r;

	test->clock_failures = 0;
	test->quiesce_error = 0;
	test->domain_failures[0] = test->domain_failures[1] = 0;
	if (test->gate) {
		clk_disable_unprepare(test->gate);
		clk_put(test->gate);
		test->gate = NULL;
	}
	for (unsigned int i = 0; i < 2; i++) {
		r = device_opp_put(&test->opps[i]);
		if (r)
			return r;
	}
	for (size_t i = 0; i < ARRAY_SIZE(boot_paths); i++) {
		r = power_domain_detach_all(&test->boot_consumers[i]);
		if (r)
			return r;
	}
	r = power_domain_detach_all(&test->consumers[1]);
	if (r)
		return r;
	if (test->peer) {
		if (test->peer->enable_count && (r = power_domain_power_off(test->peer)))
			return r;
		power_domain_put(test->peer);
		test->peer = NULL;
	}
	if (test->clock_provider.registered) {
		r = clk_provider_unregister(&test->clock_provider);
		if (r)
			return r;
	}
	for (unsigned int i = 0; i < 2; i++) {
		if (!test->providers[i].registered)
			continue;
		r = power_domain_provider_unregister(&test->providers[i]);
		if (r)
			return r;
	}
	while (test->clocks_registered) {
		r = clk_hw_unregister(&test->clocks[test->clocks_registered - 1]);
		if (r)
			return r;
		test->clocks_registered--;
	}
	free(test->tree);
	free(test);
	return 0;
}

static int device_opp_selftest(void)
{
	struct opp_fixture *test = zalloc(sizeof(*test));
	device_opp *duplicate = NULL;
	uint64_t ceiling = 0;
	fdt64_t rates[] = { cpu_to_fdt64(100), cpu_to_fdt64(200) };
	fdt64_t invalid_rate = cpu_to_fdt64(UINT64_MAX);
	fdt32_t zero = 0, level = cpu_to_fdt32(64);
	fdt32_t refs[] = { cpu_to_fdt32(10), cpu_to_fdt32(10) };
	fdt32_t votes[] = { cpu_to_fdt32(0x27100), cpu_to_fdt32(0x186a0) };
	unsigned int passed = 0, failed = 0;
	int r = EIO, cleanup;

	if (!test)
		return ENOMEM;
	test->tree = malloc(8192);
	if (!test->tree) {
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
	check(!fixture_tree(test) && !fixture_register(test),
	      "register native clock and domain providers");
	{
		device bare = {
			.of = {
				.fdt = &test->tree,
				.node = of_path_offset(test->tree, "/clocks"),
			},
		};
		device_opp *absent = NULL;

		check(device_opp_get(&bare, NULL, &absent) == ENOENT && !absent,
		      "report an absent OPP table as not found");
	}
	check(reject_property(test, "/opps", "opp-shared", NULL, 0, ENOTSUP),
	      "reject unsupported shared switching");
	check(reject_property(test, "/opps/opp-100", "opp-hz", rates, sizeof(rates), EINVAL),
	      "reject multiple clocks in a single-clock table");
	check(reject_property(test, "/opps/opp-100", "opp-microvolt", &level,
			      sizeof(level), ENOTSUP),
	      "reject regulator bindings without voltage ownership");
	check(reject_property(test, "/opps/opp-100", "opp-supported-hw", &level,
			      sizeof(level), ENOTSUP),
	      "reject hardware filtering without a selected hardware mask");
	check(!parse_bandwidth(test, votes, sizeof(votes), votes, sizeof(votes)),
	      "accept downstream interconnect bandwidth votes");
	check(parse_bandwidth(test, votes, sizeof(votes), votes, sizeof(*votes)) == EINVAL,
	      "reject mismatched peak and average path counts");
	check(parse_bandwidth(test, votes, sizeof(votes) - 1, NULL, 0) == EINVAL,
	      "reject truncated interconnect bandwidth votes");
	check(parse_bandwidth(test, NULL, 0, votes, sizeof(votes)) == 0,
	      "accept average bandwidth without a peak vote");
	check(reject_property(test, "/required-a/opp-100", "opp-level", &zero,
			      sizeof(zero), EINVAL),
	      "reject zero required performance levels");
	check(reject_property(test, "/opps/opp-100", "required-opps", refs, sizeof(refs), EINVAL),
	      "reject required OPPs mapped to the wrong domain table");
	check(reject_property(test, "/opps/opp-200", "opp-hz", rates, sizeof(*rates), EEXIST),
	      "reject duplicate frequencies after sorting");
	check(reject_property(test, "/required-a/opp-100", "opp-level", rates, 3, EINVAL),
	      "reject malformed levels before acquiring any supplier");
	check(reject_property(test, "/opps/opp-100", "opp-hz", &zero, sizeof(zero), EINVAL),
	      "require a full 64-bit frequency");
	check(reject_property(test, "/opps/opp-100", "opp-hz", &invalid_rate,
			      sizeof(invalid_rate), ERANGE),
	      "reject frequencies beyond the clock range");
	check(reject_property(test, "/opps/opp-100", "required-opps", refs, 3, EINVAL),
	      "reject truncated dependency lists");
	check(reject_property(test, "/opps", "status", "disabled", sizeof("disabled"), ENODEV),
	      "respect disabled OPP tables");
	test->suppliers[2].status = DEVICE_STOPPED;
	check(device_opp_get(&test->consumers[0], NULL, &duplicate) == EPROBE_DEFER && !duplicate,
	      "defer missing providers without leaving a partial acquired owner");
	test->suppliers[2].status = DEVICE_STARTED;
	check(!device_opp_get(&test->consumers[0], NULL, &test->opps[0]) &&
	      !device_opp_get(&test->consumers[1], NULL, &test->opps[1]),
	      "acquire independent consumer votes from a shared description");
	check(device_opp_get(&test->consumers[0], NULL, &duplicate) == EBUSY && !duplicate,
	      "reject competing owners of one controlled clock");
	check(!device_opp_get_max_rate(test->opps[0], &ceiling) &&
	      ceiling == UINT64_C(4294967297) &&
	      !device_opp_find_ceil(test->opps[0], 75, &ceiling) && ceiling == 100 &&
	      !device_opp_find_ceil(test->opps[0], 150, &ceiling) && ceiling == 200 &&
	      !device_opp_find_ceil(test->opps[0], 201, &ceiling) &&
	      ceiling == UINT64_C(4294967297) &&
	      device_opp_find_ceil(test->opps[0], UINT64_C(4294967298), &ceiling) == ERANGE,
	      "sort table entries and enforce the highest OPP ceiling");
	test->gate = clk_get_index(&test->consumers[0], 0);
	check(test->gate && !clk_prepare_enable(test->gate) &&
	      device_opp_set_rate(test->opps[0], 75) == EBUSY &&
	      !test->domains[0].performance_state,
	      "require a gated first takeover before holding a performance vote");
	clk_disable_unprepare(test->gate);
	clk_put(test->gate);
	test->gate = NULL;
	test->event_count = 0;
	check(!device_opp_set_rate(test->opps[0], 75) && test->rates[0] == 75 &&
	      test->events[0].kind == 0 && test->events[1].kind == 1 &&
	      test->events[2].kind == 2 && test->domains[0].performance_state == 64,
	      "raise both corners before programming the requested clock below its OPP");
	test->round_up = true;
	check(!device_opp_set_rate(test->opps[0], 120) && test->rates[0] == 150 &&
	      test->domains[0].performance_state == 128,
	      "choose the ceiling after provider rounding");
	test->round_up = false;
	test->event_count = 0;
	check(!device_opp_set_rate(test->opps[0], 75) && test->events[0].kind == 2 &&
	      test->events[1].kind == 1 && test->events[2].kind == 0,
	      "lower the clock before lowering corners in reverse order");
	check(!device_opp_set_rate(test->opps[0], UINT64_C(4294967297)) &&
	      test->rates[0] == UINT64_C(4294967297) &&
	      !device_opp_set_rate(test->opps[0], 75),
	      "retain all frequency bits through parsing, ceiling and clock programming");
	check(!device_opp_set_rate(test->opps[1], 150) &&
	      !device_opp_set_rate(test->opps[0], 75) &&
	      test->domains[0].performance_state == 128,
	      "one consumer cannot lower another consumer performance vote");
	check(!device_opp_put(&test->opps[1]) && !test->opps[1] &&
	      test->domains[0].performance_state == 64,
	      "checked teardown removes only the retiring consumer vote");
	test->domain_fail_level[1] = 128;
	test->domain_failures[1] = 1;
	check(device_opp_set_rate(test->opps[0], 150) == EREMOTEIO &&
	      test->rates[0] == 75 && test->domains[0].performance_state == 64 &&
	      test->domains[1].performance_state == 64 &&
	      !device_opp_needs_retry(test->opps[0]),
	      "undo earlier raised suppliers when a later supplier fails");
	test->clock_failures = 1;
	check(device_opp_set_rate(test->opps[0], 150) == EIO && test->rates[0] == 75 &&
	      test->domains[0].performance_state == 64 &&
	      !device_opp_needs_retry(test->opps[0]),
	      "restore a clock changed by a failing provider before withdrawing corners");
	test->clock_failures = 2;
	check(device_opp_set_rate(test->opps[0], 150) == EIO &&
	      device_opp_needs_retry(test->opps[0]) &&
	      test->domains[0].performance_state == 128 &&
	      device_opp_set_rate(test->opps[0], 75) == EBUSY,
	      "failed rollback retains high corners and rejects another transaction");
	check(!device_opp_retry(test->opps[0]) && test->rates[0] == 75 &&
	      test->domains[0].performance_state == 64 &&
	      !device_opp_needs_retry(test->opps[0]),
	      "retry restores the exact previous clock and owned levels");
	check(!device_opp_set_rate(test->opps[0], 150), "prepare a downward transition");
	test->domain_fail_level[0] = 64;
	test->domain_failures[0] = 1;
	test->event_count = 0;
	check(device_opp_set_rate(test->opps[0], 75) == EREMOTEIO &&
	      test->rates[0] == 150 && test->domains[0].performance_state == 128 &&
	      test->domains[1].performance_state == 128 &&
	      test->events[3].kind == 0 && test->events[3].value == 128 &&
	      test->events[4].kind == 1 && test->events[4].value == 128 &&
	      test->events[5].kind == 2 && test->events[5].value == 150,
	      "restore lowered corners before restoring the previous faster clock");
	test->gate = clk_get_index(&test->consumers[0], 0);
	check(test->gate && !clk_prepare_enable(test->gate), "hold a real external clock gate");
	check(device_opp_put(&test->opps[0]) == EBUSY && test->opps[0],
	      "retain votes while the controlled clock is enabled");
	clk_disable_unprepare(test->gate);
	clk_put(test->gate);
	test->gate = NULL;
	test->domain_fail_level[0] = 0;
	test->domain_failures[0] = 1;
	check(device_opp_put(&test->opps[0]) == EREMOTEIO && test->opps[0] &&
	      device_opp_needs_retry(test->opps[0]) &&
	      test->domains[1].performance_state == 0 &&
	      power_domain_provider_unregister(&test->providers[1]) == EBUSY &&
	      device_opp_set_rate(test->opps[0], 75) == EBUSY,
	      "partial teardown retains every supplier handle and blocks reuse");
	check(!device_opp_retry(test->opps[0]) && !device_opp_put(&test->opps[0]) &&
	      !test->opps[0] && !test->domains[0].performance_state,
	      "retry completes only the unfinished vote removal before releasing owners");
	test->always_on = true;
	test->gate_on[0] = true;
	test->safe_parent = true;
	check(!device_opp_get(&test->consumers[0], NULL, &test->opps[0]) &&
	      !device_opp_set_rate(test->opps[0], 75) && test->gate_on[0] &&
	      test->domains[0].performance_state == 64,
	      "claim an always-on branch only with a provider-proven safe parent");
	test->safe_parent = false;
	check(device_opp_put(&test->opps[0]) == EBUSY && test->opps[0] &&
	      test->domains[0].performance_state == 64,
	      "retain the owner when the always-on parent is no longer safe");
	test->safe_parent = true;
	test->quiesce_error = EREMOTEIO;
	check(device_opp_put(&test->opps[0]) == EREMOTEIO && test->opps[0] &&
	      test->domains[0].performance_state == 64,
	      "ignore a true output paired with a failed provider proof");
	test->quiesce_error = 0;
	check(!device_opp_put(&test->opps[0]) && !test->opps[0] && test->gate_on[0] &&
	      test->safe_parent && !test->domains[0].performance_state,
	      "withdraw performance only after the always-on parent remains safely parked");
	check(!power_domain_attach_all(&test->consumers[1]) &&
	      !test->domains[0].performance_state && !test->domains[1].performance_state &&
	      !power_domain_detach_all(&test->consumers[1]),
	      "power consumers without required OPPs without adding performance votes");
	test->boot_minimum[0] = 64;
	test->boot_minimum[1] = 128;
	check(!power_domain_attach_all(&test->boot_consumers[0]) &&
	      test->domains[0].performance_state == 64 &&
	      test->domains[1].performance_state == 128,
	      "apply each indexed minimum before its domain can power on");
	check(!power_domain_attach_all(&test->boot_consumers[0]) &&
	      test->domains[0].use_count == 1 && test->domains[1].use_count == 1,
	      "repeat automatic attachment without duplicating votes or power references");
	test->peer = power_domain_get_index(&test->consumers[1], 0);
	check(test->peer && !power_domain_set_performance_state(test->peer, 128) &&
	      !power_domain_power_on(test->peer), "hold an independent higher peer vote");
	check(!power_domain_detach_all(&test->boot_consumers[0]) &&
	      test->domains[0].performance_state == 128 &&
	      !test->domains[1].performance_state && !test->domains[1].use_count,
	      "withdraw automatic minimums while preserving the independent peer");
	check(!power_domain_power_off(test->peer) &&
	      !power_domain_set_performance_state(test->peer, 0), "retire the peer vote");
	power_domain_put(test->peer);
	test->peer = NULL;
	check(power_domain_attach_all(&test->boot_consumers[2]) == EINVAL &&
	      !test->domains[0].use_count && !test->domains[1].use_count,
	      "reject truncated boot requirements without retaining supplier handles");
	check(power_domain_attach_all(&test->boot_consumers[3]) == ENODEV &&
	      !test->domains[0].performance_state && !test->domains[1].performance_state,
	      "reject a disabled required state before powering its consumer");
	test->boot_minimum[0] = 0;
	check(!power_domain_attach_all(&test->boot_consumers[1]) &&
	      !test->domains[0].performance_state && test->domains[1].performance_state == 128 &&
	      !power_domain_detach_all(&test->boot_consumers[1]),
	      "preserve a null requirement for one domain while applying the next");
	test->boot_minimum[0] = 64;
	test->domain_fail_level[1] = 128;
	test->domain_failures[1] = 1;
	check(power_domain_attach_all(&test->boot_consumers[0]) == EREMOTEIO &&
	      !test->domains[0].performance_state && !test->domains[1].performance_state &&
	      !test->domains[0].use_count && !test->domains[1].use_count,
	      "unwind earlier domain minimums when a later provider rejects its vote");
	check(!power_domain_attach_all(&test->boot_consumers[0]) &&
	      !power_domain_detach_all(&test->boot_consumers[0]) &&
	      !test->domains[0].performance_state && !test->domains[1].performance_state,
	      "retry a failed attachment and release all automatic minimums");
	r = 0;
out:
	(void)device_opp_put(&duplicate);
	cleanup = fixture_release(test);
	log_info("Device OPP v2 self test: %u passed, %u failed", passed, failed);
	return cleanup ? cleanup : r;
#undef check
}

REGISTER_DRIVER_SELFTEST(device_opp, "device-opp", "device OPP v2 transactions",
			 device_opp_selftest, SELFTEST_DEFAULT);
