// SPDX-License-Identifier: LGPL-3.0-or-later
#include <defines.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/task/sync.h>
#include "opp-private.h"

static mutex opp_lock = mutex_initiator("device-opp");
static struct device_opp *tables;
static int clear(struct device_opp *opp);

static struct device_opp_entry *find_ceil(struct device_opp *opp, uint64_t rate)
{
	for (size_t i = 0; i < opp->count; i++)
		if (opp->entries[i].rate >= rate)
			return &opp->entries[i];
	return NULL;
}

int device_opp_find_ceil(device_opp *opp, uint64_t rate, uint64_t *opp_hz)
{
	struct device_opp_entry *entry;

	if (!opp || !rate || !opp_hz)
		return EINVAL;
	entry = find_ceil(opp, rate);
	if (!entry)
		return ERANGE;
	*opp_hz = entry->rate;
	return 0;
}

int device_opp_get_max_rate(device_opp *opp, uint64_t *rate)
{
	if (!opp || !rate || !opp->count)
		return EINVAL;
	*rate = opp->entries[opp->count - 1].rate;
	return 0;
}

static void free_table(struct device_opp *opp)
{
	for (unsigned int i = 0; i < opp->domains; i++)
		power_domain_put(opp->domain[i]);
	clk_put(opp->clock);
	free(opp->entries);
	free(opp);
}

int device_opp_get(device *dev, const char *clock_name, device_opp **out)
{
	struct device_opp *opp, *other;
	int r;

	if (!out)
		return EINVAL;
	*out = NULL;
	if (!dev)
		return EINVAL;
	opp = zalloc(sizeof(*opp));
	if (!opp)
		return ENOMEM;
	opp->dev = dev;
	r = device_opp_parse(dev, opp);
	if (r)
		goto fail;
	opp->clock = clk_get(dev, clock_name);
	if (!opp->clock) {
		r = errno ? errno : ENODEV;
		goto fail;
	}
	for (unsigned int i = 0; i < opp->domains; i++) {
		opp->domain[i] = power_domain_get_index(dev, i);
		if (!opp->domain[i]) {
			r = errno ? errno : ENODEV;
			goto fail;
		}
		for (unsigned int j = 0; j < i; j++)
			if (opp->domain[i]->domain == opp->domain[j]->domain) {
				r = EINVAL;
				goto fail;
			}
	}
	(void)mutex_lock_uninterruptible(&opp_lock);
	for (other = tables; other; other = other->next)
		if (other->clock->hw == opp->clock->hw)
			break;
	if (other) {
		mutex_unlock(&opp_lock);
		r = EBUSY;
		goto fail;
	}
	opp->next = tables;
	tables = opp;
	mutex_unlock(&opp_lock);
	*out = opp;
	return 0;
fail:
	free_table(opp);
	return r;
}

static int set_level(struct device_opp *opp, unsigned int i, uint32_t level)
{
	opp->dirty_domains |= BIT(i);
	return power_domain_set_performance_state(opp->domain[i], level);
}

static int restore(struct device_opp *opp)
{
	int r;

	if (!opp->recovering)
		return 0;
	for (unsigned int i = 0; i < opp->domains; i++) {
		uint32_t level = opp->domain[i]->performance_state;

		if (!(opp->dirty_domains & BIT(i)))
			continue;
		if (level < opp->restore_level[i])
			level = opp->restore_level[i];
		/* Reassert even an unchanged vote after a failed provider write. */
		r = set_level(opp, i, level);
		if (r)
			return r;
	}
	if (opp->dirty_clock) {
		r = clk_set_rate(opp->clock, opp->restore_rate);
		if (r)
			return r;
		if (clk_get_rate(opp->clock) != opp->restore_rate)
			return EIO;
		opp->dirty_clock = false;
	}
	for (unsigned int n = opp->domains; n; n--) {
		unsigned int i = n - 1;

		if (!(opp->dirty_domains & BIT(i)))
			continue;
		if (opp->domain[i]->performance_state != opp->restore_level[i]) {
			r = power_domain_set_performance_state(opp->domain[i],
							       opp->restore_level[i]);
			if (r)
				return r;
		}
		opp->dirty_domains &= ~BIT(i);
	}
	opp->recovering = false;
	return 0;
}

bool device_opp_needs_retry(device_opp *opp)
{
	bool needed;

	if (!opp)
		return false;
	(void)mutex_lock_uninterruptible(&opp_lock);
	needed = opp->recovering || opp->closing;
	mutex_unlock(&opp_lock);
	return needed;
}

int device_opp_retry(device_opp *opp)
{
	int r;

	if (!opp)
		return EINVAL;
	(void)mutex_lock_uninterruptible(&opp_lock);
	r = restore(opp);
	if (!r && opp->closing)
		r = clear(opp);
	mutex_unlock(&opp_lock);
	return r;
}

static int clear(struct device_opp *opp)
{
	bool quiesced;
	int r;

	if (opp->active || opp->closing) {
		r = clk_is_quiesced(opp->clock, &quiesced);
		if (r)
			return r;
		if (!quiesced)
			return EBUSY;
		opp->closing = true;
		for (unsigned int n = opp->domains; n; n--) {
			unsigned int i = n - 1;

			if (!opp->domain[i]->performance_state)
				continue;
			r = power_domain_set_performance_state(opp->domain[i], 0);
			if (r)
				return r;
		}
	}
	opp->closing = false;
	opp->active = false;
	return 0;
}

int device_opp_set_rate(device_opp *opp, uint64_t rate)
{
	struct device_opp_entry *entry;
	uint64_t previous;
	bool quiesced;
	int r, rollback;

	if (!opp || rate > INT64_MAX)
		return EINVAL;
	(void)mutex_lock_uninterruptible(&opp_lock);
	if (opp->recovering || (rate && opp->closing)) {
		r = EBUSY;
		goto out;
	}
	if (!rate) {
		r = clear(opp);
		goto out;
	}
	if (!opp->active) {
		r = clk_is_quiesced(opp->clock, &quiesced);
		if (r)
			goto out;
		if (!quiesced) {
			r = EBUSY;
			goto out;
		}
	}
	if (opp->clock->hw->ops && opp->clock->hw->ops->round_rate) {
		int64_t rounded = clk_round_rate(opp->clock, rate);

		if (rounded <= 0) {
			r = rounded < 0 && rounded >= -INT_MAX ? (int)-rounded : ERANGE;
			goto out;
		}
		rate = (uint64_t)rounded;
	}
	entry = find_ceil(opp, rate);
	if (!entry) {
		r = ERANGE;
		goto out;
	}
	errno = 0;
	previous = clk_get_rate(opp->clock);
	if (!previous && errno) {
		r = errno;
		goto out;
	}
	if (opp->active && previous != opp->current_rate) {
		r = EBUSY;
		goto out;
	}
	opp->restore_rate = previous;
	for (unsigned int i = 0; i < opp->domains; i++)
		opp->restore_level[i] = opp->domain[i]->performance_state;
	opp->recovering = true;
	for (unsigned int i = 0; i < opp->domains; i++) {
		if (entry->level[i] <= opp->domain[i]->performance_state)
			continue;
		r = set_level(opp, i, entry->level[i]);
		if (r)
			goto failed;
	}
	/* A failed provider may have changed a parent before reporting error. */
	opp->dirty_clock = true;
	r = clk_set_rate(opp->clock, rate);
	if (r)
		goto failed;
	if (clk_get_rate(opp->clock) != rate) {
		r = EIO;
		goto failed;
	}
	for (unsigned int n = opp->domains; n; n--) {
		unsigned int i = n - 1;

		if (entry->level[i] >= opp->domain[i]->performance_state)
			continue;
		r = set_level(opp, i, entry->level[i]);
		if (r)
			goto failed;
	}
	opp->current_rate = rate;
	opp->active = true;
	opp->recovering = false;
	opp->dirty_clock = false;
	opp->dirty_domains = 0;
	r = 0;
	goto out;
failed:
	rollback = restore(opp);
	if (rollback)
		r = rollback;
out:
	mutex_unlock(&opp_lock);
	return r;
}

/*
 * Take over a clock the firmware left running: vote the levels its current
 * rate needs, and keep the rate, so a later device_opp_set_rate() changes it
 * from there as from one this table set.
 */
int device_opp_adopt(device_opp *opp, uint64_t *rate)
{
	struct device_opp_entry *entry;
	uint64_t running;
	int r = 0;

	if (!opp || !rate)
		return EINVAL;
	(void)mutex_lock_uninterruptible(&opp_lock);
	if (opp->recovering || opp->closing || opp->active) {
		r = EBUSY;
		goto out;
	}
	errno = 0;
	running = clk_get_rate(opp->clock);
	if (!running) {
		r = errno ? errno : ENODEV;
		goto out;
	}
	entry = find_ceil(opp, running);
	if (!entry) {
		r = ERANGE;
		goto out;
	}
	for (unsigned int i = 0; i < opp->domains; i++) {
		opp->restore_level[i] = opp->domain[i]->performance_state;
		if (entry->level[i] <= opp->domain[i]->performance_state)
			continue;
		r = set_level(opp, i, entry->level[i]);
		if (r) {
			opp->recovering = true;
			(void)restore(opp);
			goto out;
		}
	}
	opp->current_rate = running;
	opp->active = true;
	opp->dirty_domains = 0;
	*rate = running;
out:
	mutex_unlock(&opp_lock);
	return r;
}

int device_opp_put(device_opp **owner)
{
	struct device_opp *opp, **at;
	int r;

	if (!owner)
		return EINVAL;
	opp = *owner;
	if (!opp)
		return 0;
	(void)mutex_lock_uninterruptible(&opp_lock);
	r = restore(opp);
	if (!r)
		r = clear(opp);
	if (r) {
		mutex_unlock(&opp_lock);
		return r;
	}
	for (at = &tables; *at && *at != opp; at = &(*at)->next)
		;
	if (*at)
		*at = opp->next;
	*owner = NULL;
	mutex_unlock(&opp_lock);
	free_table(opp);
	return 0;
}
