// SPDX-License-Identifier: LGPL-3.0-or-later
#include <defines.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <libfdt.h>
#include <kernel/core/driver.h>
#include <kernel/task/sync.h>
#include <kernel/soc/interconnect.h>
#include <kernel/soc/clock.h>
#include "mdss-perf.h"

#define MDSS_PERF_PATHS 4U

struct qcom_mdss_vote {
	struct qcom_mdss_bus *bus;
	uint64_t average;
	uint32_t peak;
	bool retiring;
	struct qcom_mdss_vote *next;
};

struct qcom_mdss_bus {
	mutex lock;
	struct icc_path *paths[MDSS_PERF_PATHS];
	bool memory[MDSS_PERF_PATHS];
	bool ebi[MDSS_PERF_PATHS];
	unsigned int count;
	unsigned int memory_count;
	uint32_t register_peak;
	uint32_t bootstrap_peak;
	bool register_on;
	bool applied;
	bool applied_register;
	uint64_t applied_average;
	uint32_t applied_peak;
	struct qcom_mdss_vote *votes;
	struct qcom_mdss_vote *retiring;
};

static uint64_t divide_up(uint64_t value, uint64_t divisor)
{
	return value / divisor + !!(value % divisor);
}

int qcom_mdss_handoff_clock(clk *claim, clk *const *parents, bool *held,
			    unsigned int count, bool quiesced, bool *attempted)
{
	bool idle;
	int r;

	if (attempted)
		*attempted = false;
	if (!claim || !claim->hw || (count && (!parents || !held)))
		return EINVAL;
	if (claim->enable_count || claim->prepare_count)
		return EBUSY;
	if (!quiesced)
		return ENOTSUP;
	for (unsigned int i = 0; i < count; i++)
		if (held[i] && (!parents[i] || !parents[i]->hw || parents[i] == claim))
			return EINVAL;
	if (clk_hw_boot_protected(claim->hw))
		return EBUSY;
	r = clk_is_quiesced(claim, &idle);
	if (r || idle)
		return r;
	if (attempted)
		*attempted = true;
	r = clk_prepare_enable(claim);
	if (r)
		return r;
	if (!clk_hw_boot_protected(claim->hw)) {
		for (unsigned int i = 0; i < count; i++) {
			if (!held[i] || parents[i]->hw != claim->hw)
				continue;
			while (parents[i]->enable_count)
				clk_disable(parents[i]);
			while (parents[i]->prepare_count)
				clk_unprepare(parents[i]);
			held[i] = false;
		}
	}
	clk_disable_unprepare(claim);
	r = clk_is_quiesced(claim, &idle);
	return r ? r : (idle ? 0 : EBUSY);
}

static int bus_target(struct qcom_mdss_bus *bus, uint64_t *average, uint32_t *peak)
{
	struct qcom_mdss_vote *vote;
	uint64_t total = 0;
	uint32_t maximum = bus->register_on && bus->memory_count ? bus->bootstrap_peak : 0;

	for (vote = bus->votes; vote; vote = vote->next) {
		if (vote->retiring)
			continue;
		if (vote->average > UINT64_MAX - total)
			return EOVERFLOW;
		total += vote->average;
		maximum = MAX(maximum, vote->peak);
	}
	if (!bus->memory_count && (total || maximum))
		return ENODEV;
	*average = bus->memory_count ? divide_up(total, bus->memory_count) : 0;
	if (*average > UINT32_MAX)
		return EOVERFLOW;
	*peak = MAX(maximum, (uint32_t)*average);
	return 0;
}

static int bus_apply(struct qcom_mdss_bus *bus)
{
	uint64_t average;
	uint32_t peak;
	int r = bus_target(bus, &average, &peak);

	if (r)
		return r;
	/* Like Linux, only send changed votes; each one is a blocking RPMh round. */
	if (bus->applied && bus->applied_average == average && bus->applied_peak == peak &&
	    bus->applied_register == bus->register_on)
		return 0;
	bus->applied = false;
	for (unsigned int i = 0; i < bus->count; i++) {
		uint64_t share = bus->ebi[i] ? MIN(average * bus->memory_count, (uint64_t)UINT32_MAX) : average;

		r = icc_set_bw(bus->paths[i], bus->memory[i] ? (uint32_t)share : 0,
			       bus->memory[i] ? peak : (bus->register_on ? bus->register_peak : 0));
		if (r)
			return r;
	}
	bus->applied = true;
	bus->applied_average = average;
	bus->applied_peak = peak;
	bus->applied_register = bus->register_on;
	return 0;
}

int qcom_mdss_bus_create(device *dev, uint32_t register_peak,
			 uint32_t bootstrap_memory_peak, struct qcom_mdss_bus **out)
{
	struct qcom_mdss_bus *bus;
	fdt tree;
	int count, names, r;

	if (!dev || !out)
		return EINVAL;
	*out = NULL;
	tree = of_node_get_fdt(&dev->of);
	if (!tree)
		return ENODEV;
	count = of_count_phandle_with_args(&dev->of, "interconnects", "#interconnect-cells");
	if (count == -ENOENT)
		count = 0;
	if (count < 0)
		return -count;
	if (count % 2 || count / 2 > MDSS_PERF_PATHS)
		return EINVAL;
	names = fdt_stringlist_count(tree, dev->of.node, "interconnect-names");
	if ((count && names != count / 2) || (!count && names > 0))
		return EINVAL;
	bus = zalloc(sizeof(*bus));
	if (!bus)
		return ENOMEM;
	mutex_init(&bus->lock, "mdss-performance");
	bus->register_peak = register_peak;
	bus->bootstrap_peak = bootstrap_memory_peak;
	for (int i = 0; i < count / 2; i++) {
		const char *name = fdt_stringlist_get(tree, dev->of.node,
						    "interconnect-names", i, NULL);

		bool reg_path;

		if (!name || (strcmp(name, "mdp0-mem") && strcmp(name, "mdp1-mem") &&
			      strcmp(name, "cpu-cfg") && strcmp(name, "qcom,sde-data-bus0") &&
			      strcmp(name, "qcom,sde-data-bus1") && strcmp(name, "qcom,sde-ebi-bus") &&
			      strcmp(name, "qcom,sde-reg-bus"))) {
			r = ENOTSUP;
			goto fail;
		}
		if (fdt_stringlist_search(tree, dev->of.node, "interconnect-names", name) != i) {
			r = EEXIST;
			goto fail;
		}
		/* Downstream splits the memory path at the LLCC; the EBI half carries the sum of the data buses. */
		reg_path = !strcmp(name, "cpu-cfg") || !strcmp(name, "qcom,sde-reg-bus");
		bus->ebi[i] = !strcmp(name, "qcom,sde-ebi-bus");
		bus->memory[i] = !reg_path;
		bus->memory_count += bus->memory[i] && !bus->ebi[i];
		bus->paths[i] = icc_get_index(dev, (unsigned int)i);
		if (!bus->paths[i]) {
			r = errno ? errno : EPROBE_DEFER;
			goto fail;
		}
		bus->count++;
	}
	*out = bus;
	return 0;
fail:
	for (unsigned int i = 0; i < bus->count; i++)
		icc_put(bus->paths[i]);
	free(bus);
	return r;
}

int qcom_mdss_bus_register_vote(struct qcom_mdss_bus *bus, bool enabled)
{
	int r;

	if (!bus)
		return EINVAL;
	(void)mutex_lock_uninterruptible(&bus->lock);
	if (bus->retiring || (!enabled && bus->votes))
		r = EBUSY;
	else {
		bus->register_on = enabled;
		r = bus_apply(bus);
	}
	mutex_unlock(&bus->lock);
	return r;
}

int qcom_mdss_bus_vote_get(struct qcom_mdss_bus *bus, struct qcom_mdss_vote **out)
{
	struct qcom_mdss_vote *vote;

	if (!bus || !out)
		return EINVAL;
	*out = NULL;
	vote = zalloc(sizeof(*vote));
	if (!vote)
		return ENOMEM;
	vote->bus = bus;
	(void)mutex_lock_uninterruptible(&bus->lock);
	if (bus->retiring) {
		mutex_unlock(&bus->lock);
		free(vote);
		return EBUSY;
	}
	vote->next = bus->votes;
	bus->votes = vote;
	mutex_unlock(&bus->lock);
	*out = vote;
	return 0;
}

int qcom_mdss_bus_reserve(struct qcom_mdss_vote *vote, uint64_t average, uint32_t peak)
{
	struct qcom_mdss_bus *bus;
	uint64_t target;
	uint32_t maximum;
	uint64_t previous_average;
	uint32_t previous_peak;
	int r;

	if (!vote)
		return EINVAL;
	bus = vote->bus;
	(void)mutex_lock_uninterruptible(&bus->lock);
	if (bus->retiring || vote->retiring) {
		r = EBUSY;
		goto out;
	}
	previous_average = vote->average;
	previous_peak = vote->peak;
	vote->average = MAX(vote->average, average);
	vote->peak = MAX(vote->peak, peak);
	r = bus_target(bus, &target, &maximum);
	if (r) {
		vote->average = previous_average;
		vote->peak = previous_peak;
		goto out;
	}
	/* Failed raises keep the reservation; retry reasserts every path. */
	r = bus_apply(bus);
out:
	mutex_unlock(&bus->lock);
	return r;
}

int qcom_mdss_bus_vote_put(struct qcom_mdss_vote **owner)
{
	struct qcom_mdss_vote *vote, **at;
	struct qcom_mdss_bus *bus;
	int r;

	if (!owner)
		return EINVAL;
	vote = *owner;
	if (!vote)
		return 0;
	bus = vote->bus;
	(void)mutex_lock_uninterruptible(&bus->lock);
	if (bus->retiring && bus->retiring != vote) {
		r = EBUSY;
		goto out;
	}
	vote->retiring = true;
	bus->retiring = vote;
	r = bus_apply(bus);
	if (r)
		goto out;
	for (at = &bus->votes; *at && *at != vote; at = &(*at)->next)
		;
	if (*at)
		*at = vote->next;
	bus->retiring = NULL;
	*owner = NULL;
	free(vote);
out:
	mutex_unlock(&bus->lock);
	return r;
}

int qcom_mdss_bus_destroy(struct qcom_mdss_bus **owner)
{
	struct qcom_mdss_bus *bus;
	int r;

	if (!owner)
		return EINVAL;
	bus = *owner;
	if (!bus)
		return 0;
	(void)mutex_lock_uninterruptible(&bus->lock);
	if (bus->votes) {
		mutex_unlock(&bus->lock);
		return EBUSY;
	}
	bus->register_on = false;
	r = bus_apply(bus);
	mutex_unlock(&bus->lock);
	if (r)
		return r;
	for (unsigned int i = 0; i < bus->count; i++)
		icc_put(bus->paths[i]);
	*owner = NULL;
	free(bus);
	return 0;
}
