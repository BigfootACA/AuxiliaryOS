// SPDX-License-Identifier: LGPL-3.0-or-later
/* The MDSS probe cycles a core domain that discards retained state, once. */
#define TAG "qcom-mdss-retained-test"
#include <defines.h>
#include <errno.h>
#include <libfdt.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/driver.h>
#include <kernel/core/fdt.h>
#include <kernel/core/log.h>
#include <kernel/power/power_domain.h>
#include <kernel/soc/reset.h>
#include <kernel/tests/selftest.h>

/* Runs the probe step on a probe's power, in drivers/interaction/display/qcom/mdss.c. */
extern int qcom_mdss_retained_core_selftest(device *dev, power_domain_handle *gdsc, reset_control *reset,
					    uint32_t scanout, bool *gdsc_on);

struct retained_fixture {
	uint64_t storage[128];
	fdt tree;
	device provider_dev, consumer;
	power_domain domain;
	power_domain *domains[1];
	power_domain_provider provider;
	reset_controller resets;
	unsigned int ons, offs;
	/* the power state each power_on/power_off call left, in order */
	char sequence[8];
	unsigned int events;
	unsigned int step_ons, step_offs;
	char step[8];
	int off_error;
};

static struct retained_fixture *retained;
static unsigned int passed, failed;

static void check(bool good, const char *message)
{
	if (good)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", message);
	}
}

static int domain_on(power_domain *domain)
{
	struct retained_fixture *f = domain->private;

	f->ons++;
	if (f->events < sizeof(f->sequence) - 1U)
		f->sequence[f->events++] = '+';
	return 0;
}

static int domain_off(power_domain *domain)
{
	struct retained_fixture *f = domain->private;

	if (f->off_error)
		return f->off_error;
	f->offs++;
	if (f->events < sizeof(f->sequence) - 1U)
		f->sequence[f->events++] = '-';
	return 0;
}

static const power_domain_ops domain_ops = {
	.power_on = domain_on,
	.power_off = domain_off,
};

static int reset_line(reset_controller *controller, uint32_t id)
{
	(void)controller, (void)id;
	return 0;
}

static const reset_controller_ops reset_ops = {
	.assert_reset = reset_line,
	.deassert_reset = reset_line,
};

static int fixture_init(struct retained_fixture *f)
{
	const fdt32_t resets[] = { cpu_to_fdt32(0x600), cpu_to_fdt32(0) };
	int node;

	f->tree = f->storage;
	if (fdt_create_empty_tree(f->tree, sizeof(f->storage)))
		return EIO;
	node = fdt_add_subnode(f->tree, 0, "dispcc");
	if (node < 0 || fdt_setprop_u32(f->tree, node, "#power-domain-cells", 0) ||
	    fdt_setprop_u32(f->tree, node, "#reset-cells", 1) ||
	    fdt_setprop_u32(f->tree, node, "phandle", 0x600))
		return EIO;
	node = fdt_add_subnode(f->tree, 0, "mdss");
	if (node < 0 || fdt_setprop_u32(f->tree, node, "power-domains", 0x600) ||
	    fdt_setprop(f->tree, node, "resets", resets, sizeof(resets)))
		return EIO;
	strlcpy(f->provider_dev.id, "mdss-retained-dispcc", sizeof(f->provider_dev.id));
	strlcpy(f->consumer.id, "mdss-retained-consumer", sizeof(f->consumer.id));
	f->provider_dev.status = DEVICE_STARTED;
	f->provider_dev.of = (of_node) { .fdt = &f->tree, .node = fdt_path_offset(f->tree, "/dispcc") };
	f->consumer.of = (of_node) { .fdt = &f->tree, .node = fdt_path_offset(f->tree, "/mdss") };
	f->domain = (power_domain) { .name = "mdss-retained-gdsc", .ops = &domain_ops, .private = f };
	f->domains[0] = &f->domain;
	f->provider = (power_domain_provider) {
		.dev = &f->provider_dev, .domains = f->domains, .num_domains = 1,
		.of_fdt = f->tree, .of_node = f->provider_dev.of.node, .of_node_valid = true,
	};
	f->resets = (reset_controller) {
		.dev = &f->provider_dev, .ops = &reset_ops, .count = 1, .private = f,
		.of_fdt = f->tree, .of_node = f->provider_dev.of.node, .of_node_valid = true,
	};
	if (power_domain_provider_register(&f->provider))
		return EIO;
	if (reset_controller_register(&f->resets)) {
		(void)power_domain_provider_unregister(&f->provider);
		return EIO;
	}
	return 0;
}

/*
 * Probes the step once on a powered GDSC handle; returns the step's result.
 * flags are the domain capability, reset/scanout what the probe found.
 */
static int run_case(struct retained_fixture *f, unsigned int flags, bool with_reset, uint32_t scanout,
		    bool *gdsc_on)
{
	power_domain_handle *gdsc;
	reset_control *reset = NULL;
	int r, cleanup = 0;

	f->domain.flags = flags;
	gdsc = power_domain_get_index(&f->consumer, 0);
	if (!gdsc)
		return EIO;
	if (power_domain_power_on(gdsc)) {
		power_domain_put(gdsc);
		return EIO;
	}
	if (with_reset && !(reset = reset_control_get_optional(&f->consumer, NULL))) {
		(void)power_domain_power_off(gdsc);
		power_domain_put(gdsc);
		return EIO;
	}
	f->ons = f->offs = f->events = 0;
	memset(f->sequence, 0, sizeof(f->sequence));
	r = qcom_mdss_retained_core_selftest(&f->consumer, gdsc, reset, scanout, gdsc_on);
	/* what the probe step did, before this case releases the domain */
	f->step_ons = f->ons;
	f->step_offs = f->offs;
	memcpy(f->step, f->sequence, sizeof(f->step));
	if (reset)
		reset_control_put(reset);
	f->off_error = 0;
	if (*gdsc_on)
		cleanup = power_domain_power_off(gdsc);
	power_domain_put(gdsc);
	return cleanup && !r ? cleanup : r;
}

static void retained_cases(struct retained_fixture *f)
{
	bool on = false;
	int r;

	r = run_case(f, POWER_DOMAIN_CYCLE_DISCARDS_STATE, false, 0, &on);
	check(!r && on && f->step_offs == 1 && f->step_ons == 1 && !strcmp(f->step, "-+"),
	      "cycle a domain that discards retained state exactly once, off then on");
	r = run_case(f, 0, false, 0, &on);
	check(!r && on && !f->step_offs && !f->step_ons,
	      "leave a domain without the capability powered as it is");
	r = run_case(f, POWER_DOMAIN_CYCLE_DISCARDS_STATE, true, 0, &on);
	check(!r && on && !f->step_offs && !f->step_ons,
	      "a DT core reset replaces the domain cycle");
	r = run_case(f, POWER_DOMAIN_CYCLE_DISCARDS_STATE, false, BIT(1), &on);
	check(!r && on && !f->step_offs && !f->step_ons,
	      "a kept firmware scanout keeps its domain powered");
	f->off_error = EIO;
	r = run_case(f, POWER_DOMAIN_CYCLE_DISCARDS_STATE, false, 0, &on);
	check(r == EIO && on && !f->step_ons,
	      "a failed collapse fails the probe step and leaves the domain held");
	r = qcom_mdss_retained_core_selftest(&f->consumer, NULL, NULL, 0, &on);
	check(!r && !on, "an MDSS without a core domain skips the cycle");
}

static int qcom_mdss_retained_selftest(void)
{
	struct retained_fixture *f;
	int r;

	if (retained)
		return EBUSY;
	f = zalloc(sizeof(*f));
	if (!f)
		return ENOMEM;
	passed = failed = 0;
	r = fixture_init(f);
	if (r) {
		free(f);
		return r;
	}
	retained_cases(f);
	r = reset_controller_unregister(&f->resets);
	if (!r)
		r = power_domain_provider_unregister(&f->provider);
	check(!r, "unregister the display clock controller model");
	if (r)
		retained = f;
	else
		free(f);
	log_info("MDSS retained core domain self test done: %u passed, %u failed", passed, failed);
	return r ? r : (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(qcom_mdss_retained, "qcom-mdss-retained", "MDSS retained core domain cycle",
			 qcom_mdss_retained_selftest, SELFTEST_DEFAULT);
