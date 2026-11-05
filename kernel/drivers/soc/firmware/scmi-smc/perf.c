// SPDX-License-Identifier: LGPL-3.0-or-later
/* Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn> */

#define TAG "scmi-perf"
#include "scmi-smc.h"
#include <kernel/core/initdata.h>
#include <kernel/soc/cpu.h>

struct scmi_perf_level {
	uint32_t value;
	uint32_t index;
	uint64_t frequency;
	uint32_t latency_ns;
};

struct scmi_perf {
	scmi_smc_data *transport;
	power_domain domain;
	clk_hw clock;
	cpufreq_domain *cpufreq;
	mutex lock;
	struct scmi_perf_level *levels;
	unsigned int num_levels;
	uint32_t flags;
	uint32_t rate_limit_us;
	uint32_t power_vote;
	uint32_t clock_vote;
	uint32_t cpu_vote;
	bool cpu_vote_valid;
	bool cpu_read_unavailable;
	uint32_t observed_level;
	bool observed_valid;
	bool indexed;
	bool ready;
	bool clock_registered;
	char name[64];
	char clock_name[80];
};

static mutex scmi_cpu_lock = mutex_initiator("scmi-cpu-online");
static scmi_smc_data *scmi_cpu_providers;

static struct scmi_perf_level *scmi_perf_find(struct scmi_perf *perf, uint32_t value)
{
	unsigned int i;

	for (i = 0; i < perf->num_levels; i++)
		if (perf->levels[i].value == value)
			return &perf->levels[i];
	return NULL;
}

static uint32_t scmi_perf_normalize(struct scmi_perf *perf, uint32_t state)
{
	unsigned int i;
	uint32_t maximum = 0;

	if (state != POWER_DOMAIN_PERFORMANCE_MAX)
		return state;
	for (i = 0; i < perf->num_levels; i++)
		maximum = MAX(maximum, perf->levels[i].value);
	return maximum;
}

static int scmi_perf_validate(power_domain *domain, uint32_t state)
{
	struct scmi_perf *perf = domain ? domain->private : NULL;

	if (!perf)
		return EINVAL;
	if (!state)
		return 0;
	if (!perf->ready)
		return EBUSY;
	state = scmi_perf_normalize(perf, state);
	if (!state || !scmi_perf_find(perf, state))
		return ERANGE;
	return perf->flags & BIT(30) ? 0 : EACCES;
}

/* Frontends enter here before acquiring the transport lock. */
static int scmi_perf_vote(struct scmi_perf *perf, uint32_t vote, uint32_t *saved)
{
	struct scmi_perf_level *level;
	uint32_t target;
	uint8_t request[8];
	int r;

	r = scmi_perf_validate(&perf->domain, vote);
	if (r)
		return r;
	if (saved == &perf->cpu_vote &&
	    (!perf->ready || !(perf->flags & BIT(30)) ||
	     !scmi_perf_find(perf, vote)))
		return !perf->ready ? EBUSY : !(perf->flags & BIT(30)) ? EACCES : ERANGE;
	vote = scmi_perf_normalize(perf, vote);
	(void)mutex_lock_uninterruptible(&perf->lock);
	target = MAX(vote, saved == &perf->power_vote ? 0 : perf->power_vote);
	target = MAX(target, saved == &perf->clock_vote ? 0 : perf->clock_vote);
	target = MAX(target, saved == &perf->cpu_vote ? 0 : perf->cpu_vote);
	if (!target && saved != &perf->cpu_vote && !perf->cpu_vote_valid)
		goto accept;
	level = scmi_perf_find(perf, target);
	if (!level) {
		r = ERANGE;
		goto out;
	}
	if ((perf->cpu_vote_valid || perf->power_vote || perf->clock_vote) &&
	    target == MAX(perf->cpu_vote, MAX(perf->power_vote, perf->clock_vote)))
		goto accept;
	scmi_put_le32(request, perf->domain.id);
	scmi_put_le32(request + 4, perf->indexed ? level->index : level->value);
	r = scmi_xfer(perf->transport, SCMI_PROTOCOL_PERF, SCMI_PERF_LEVEL_SET,
		      request, sizeof(request), NULL, 0, NULL);
	if (r)
		goto out;
	/* An accepted request can precede completion of the transition. */
	perf->observed_valid = false;
accept:
	*saved = vote;
	if (saved == &perf->cpu_vote)
		perf->cpu_vote_valid = true;
out:
	mutex_unlock(&perf->lock);
	return r;
}

static int scmi_perf_set_state(power_domain *domain, uint32_t state)
{
	struct scmi_perf *perf = domain ? domain->private : NULL;

	return perf ? scmi_perf_vote(perf, state, &perf->power_vote) : EINVAL;
}

static const power_domain_ops scmi_perf_power_ops = {
	.set_performance_state = scmi_perf_set_state,
	.validate_performance_state = scmi_perf_validate,
};

static int scmi_perf_read_level(struct scmi_perf *perf)
{
	uint8_t request[4], response[4];
	uint32_t wire;
	size_t length;
	unsigned int i;
	int r;

	scmi_put_le32(request, perf->domain.id);
	r = scmi_xfer(perf->transport, SCMI_PROTOCOL_PERF, SCMI_PERF_LEVEL_GET,
		      request, sizeof(request), response, sizeof(response), &length);
	if (r)
		return r;
	if (length != sizeof(response))
		return EPROTO;
	wire = scmi_get_le32(response);
	for (i = 0; i < perf->num_levels; i++) {
		struct scmi_perf_level *level = &perf->levels[i];

		if ((perf->indexed ? level->index : level->value) != wire)
			continue;
		perf->observed_level = level->value;
		perf->observed_valid = true;
		return 0;
	}
	return EPROTO;
}

static int scmi_perf_rate(struct scmi_perf *perf, uint64_t *rate)
{
	struct scmi_perf_level *level;
	int r;

	*rate = 0;
	(void)mutex_lock_uninterruptible(&perf->lock);
	r = scmi_perf_read_level(perf);
	if (!r) {
		level = scmi_perf_find(perf, perf->observed_level);
		if (level)
			*rate = level->frequency;
		else
			r = EPROTO;
	}
	mutex_unlock(&perf->lock);
	return r;
}

static uint64_t scmi_perf_clock_rate(clk_hw *hw, uint64_t parent_rate)
{
	uint64_t rate;
	int r;

	(void)parent_rate;
	r = scmi_perf_rate(hw->private, &rate);
	SETERR(r);
	return rate;
}

static int64_t scmi_perf_clock_round(clk_hw *hw, uint64_t rate,
				     uint64_t *parent_rate)
{
	struct scmi_perf *perf = hw->private;
	uint64_t best = 0, distance = UINT64_MAX;
	unsigned int i;

	(void)parent_rate;
	if (!rate)
		return 0;
	for (i = 0; i < perf->num_levels; i++) {
		uint64_t freq = perf->levels[i].frequency;
		uint64_t delta = freq > rate ? freq - rate : rate - freq;

		if (delta < distance || (delta == distance && freq > best)) {
			best = freq;
			distance = delta;
		}
	}
	return !best || best > INT64_MAX ? -ERANGE : (int64_t)best;
}

static int scmi_perf_clock_set(clk_hw *hw, uint64_t rate, uint64_t parent_rate)
{
	struct scmi_perf *perf = hw->private;
	unsigned int i;

	(void)parent_rate;
	if (!rate)
		return scmi_perf_vote(perf, 0, &perf->clock_vote);
	for (i = 0; i < perf->num_levels; i++)
		if (perf->levels[i].frequency == rate)
			return scmi_perf_vote(perf, perf->levels[i].value, &perf->clock_vote);
	return ERANGE;
}

static int scmi_perf_clock_enabled(clk_hw *hw)
{
	(void)hw;
	return 1;
}

static const clk_ops scmi_perf_clock_ops = {
	.is_enabled = scmi_perf_clock_enabled,
	.recalc_rate = scmi_perf_clock_rate,
	.round_rate = scmi_perf_clock_round,
	.set_rate = scmi_perf_clock_set,
};

static int scmi_perf_attributes(struct scmi_perf *perf, uint64_t *factor)
{
	uint8_t request[4], response[32];
	uint32_t sustained_khz, sustained_level;
	size_t length;
	int r;

	scmi_put_le32(request, perf->domain.id);
	r = scmi_xfer(perf->transport, SCMI_PROTOCOL_PERF,
		      SCMI_PERF_DOMAIN_ATTRIBUTES, request, sizeof(request),
		      response, sizeof(response), &length);
	if (r)
		return r;
	if (length != sizeof(response))
		return EPROTO;
	perf->flags = scmi_get_le32(response);
	perf->rate_limit_us = scmi_get_le32(response + 4) & 0xfffffU;
	sustained_khz = scmi_get_le32(response + 8);
	sustained_level = scmi_get_le32(response + 12);
	perf->indexed = (perf->transport->perf_protocol_version >> 16) >= 4U &&
			(perf->flags & BIT(25));
	memcpy(perf->name, response + 16, 16);
	if (!perf->name[0])
		snprintf(perf->name, sizeof(perf->name), "scmi-perf-%u", perf->domain.id);
	*factor = 1000;
	if (!perf->indexed && sustained_khz && sustained_level)
		*factor = (uint64_t)sustained_khz * 1000U / sustained_level;
	return *factor ? 0 : ERANGE;
}

static int scmi_perf_levels(struct scmi_perf *perf, uint64_t factor)
{
	scmi_smc_data *data = perf->transport;
	size_t capacity, length, entry_size;
	uint8_t request[8], *response;
	unsigned int total = 0, index = 0;
	int r = 0;

	if (data->transport_type == SCMI_TRANSPORT_VIRTIO) {
		if (data->virtio_buffer_size <= 8U)
			return EMSGSIZE;
		capacity = data->virtio_buffer_size - 8U;
	} else {
		if (data->shmem_size <= SCMI_SHMEM_PAYLOAD + 4U)
			return EMSGSIZE;
		capacity = data->shmem_size - SCMI_SHMEM_PAYLOAD - 4U;
	}
	entry_size = (data->perf_protocol_version >> 16) >= 4U ? 20U : 12U;
	capacity = MIN(capacity, 4U + SCMI_MAX_PERF_LEVELS * entry_size);
	if (capacity < 4U + entry_size)
		return EMSGSIZE;
	response = zalloc(capacity);
	if (!response)
		return ENOMEM;
	do {
		unsigned int returned, remaining, i, j;

		scmi_put_le32(request, perf->domain.id);
		scmi_put_le32(request + 4, index);
		r = scmi_xfer(data, SCMI_PROTOCOL_PERF, SCMI_PERF_DESCRIBE_LEVELS,
			      request, sizeof(request), response, capacity, &length);
		if (r)
			break;
		if (length < 4U) {
			r = EPROTO;
			break;
		}
		returned = (unsigned int)response[0] | ((unsigned int)response[1] << 8);
		remaining = (unsigned int)response[2] | ((unsigned int)response[3] << 8);
		if (!returned || returned > SCMI_MAX_PERF_LEVELS - index ||
		    remaining > SCMI_MAX_PERF_LEVELS - index - returned ||
		    length != 4U + returned * entry_size) {
			r = EPROTO;
			break;
		}
		if (!index) {
			total = returned + remaining;
			perf->levels = zalloc(total * sizeof(*perf->levels));
			if (!perf->levels) {
				r = ENOMEM;
				break;
			}
		}
		if (index + returned + remaining != total) {
			r = EPROTO;
			break;
		}
		for (i = 0; i < returned; i++) {
			const uint8_t *entry = response + 4U + i * entry_size;
			struct scmi_perf_level *level = &perf->levels[index + i];
			uint32_t freq;

			level->value = scmi_get_le32(entry);
			level->index = perf->indexed ? scmi_get_le32(entry + 16) : level->value;
			freq = perf->indexed ? scmi_get_le32(entry + 12) : level->value;
			if (freq > UINT64_MAX / factor) {
				r = ERANGE;
				break;
			}
			level->frequency = (uint64_t)freq * factor;
			level->latency_ns = (scmi_get_le32(entry + 8) & 0xffffU) * 1000U;
			for (j = 0; j < index + i; j++) {
				struct scmi_perf_level *previous = &perf->levels[j];

				if (previous->value == level->value ||
				    (perf->indexed && previous->index == level->index) ||
				    (data->perf_has_clocks &&
				     previous->frequency == level->frequency)) {
					r = EPROTO;
					break;
				}
			}
			if (r)
				break;
		}
		if (r)
			break;
		index += returned;
	} while (index < total);
	if (!r)
		perf->num_levels = total;
	free(response);
	return r;
}

static int scmi_cpufreq_get(cpufreq_domain *domain, unsigned int *index)
{
	struct scmi_perf *perf = cpufreq_domain_driver_data(domain);
	int r = 0;

	(void)mutex_lock_uninterruptible(&perf->lock);
	/* Keep the requested CPU level separate from firmware throttle readback. */
	if (!perf->cpu_vote_valid) {
		r = scmi_perf_read_level(perf);
		if (!r) {
			perf->cpu_vote = perf->observed_level;
			perf->cpu_vote_valid = true;
		}
	}
	if (!r)
		*index = perf->cpu_vote;
	mutex_unlock(&perf->lock);
	if (r == ENOTSUP || r == EACCES) {
		/* With no readable starting level, establish the lowest known level. */
		struct scmi_perf_level *lowest = &perf->levels[0];

		for (unsigned int i = 1; i < perf->num_levels; i++)
			if (perf->levels[i].frequency < lowest->frequency)
				lowest = &perf->levels[i];
		r = scmi_perf_vote(perf, lowest->value, &perf->cpu_vote);
		if (!r) {
			__atomic_store_n(&perf->cpu_read_unavailable, true, __ATOMIC_RELEASE);
			*index = lowest->value;
		}
	}
	return r;
}

static int scmi_cpufreq_target(cpufreq_domain *domain, unsigned int index)
{
	struct scmi_perf *perf = cpufreq_domain_driver_data(domain);

	return scmi_perf_vote(perf, index, &perf->cpu_vote);
}

static int scmi_cpufreq_rate(cpufreq_domain *domain, uint64_t *rate)
{
	struct scmi_perf *perf = cpufreq_domain_driver_data(domain);
	int r;

	if (__atomic_load_n(&perf->cpu_read_unavailable, __ATOMIC_ACQUIRE))
		return ENOTSUP;
	r = scmi_perf_rate(perf, rate);
	return r == EACCES ? ENOTSUP : r;
}

static const cpufreq_domain_ops scmi_cpufreq_ops = {
	.get_driver_index = scmi_cpufreq_get,
	.set_driver_index = scmi_cpufreq_target,
	.read_rate = scmi_cpufreq_rate,
};

static int scmi_cpu_domain_id(scmi_smc_data *data, cpu *processor, uint32_t *id)
{
	of_phandle_args args;
	int r;

	if (!processor || !of_is_enabled(&processor->of) ||
	    of_node_get_fdt(&processor->of) != of_node_get_fdt(&data->perf_node))
		return ENODEV;
	r = of_parse_phandle_with_args_by_name(&processor->of, "power-domains",
			"#power-domain-cells", "power-domain-names", "perf", &args);
	if (r == ENOENT)
		r = of_parse_phandle_with_args(&processor->of, "clocks",
					      "#clock-cells", 0, &args);
	if (r)
		return r == ENOENT ? ENODEV : r;
	if (of_node_get_fdt(&args.node) != of_node_get_fdt(&data->perf_node) ||
	    args.node.node != data->perf_node.node)
		return ENODEV;
	if (args.args_count != 1)
		return EINVAL;
	if (args.args[0] >= data->num_perf_domains)
		return ERANGE;
	*id = args.args[0];
	return 0;
}

static int scmi_cpufreq_register_locked(scmi_smc_data *data, cpu **cpus, size_t count, uint32_t only)
{
	cpu **members;
	uint32_t *ids;
	unsigned int i, j;
	size_t c, used;
	int r = 0, error = 0;

	if (!count || !of_node_get_fdt(&data->perf_node))
		return 0;
	if (!cpus || count > SIZE_MAX / sizeof(*members) ||
	    count > SIZE_MAX / sizeof(*ids))
		return EINVAL;
	members = zalloc(count * sizeof(*members));
	ids = zalloc(count * sizeof(*ids));
	if (!members || !ids) {
		r = ENOMEM;
		goto out;
	}
	for (c = 0; c < count; c++) {
		ids[c] = UINT32_MAX;
		r = scmi_cpu_domain_id(data, cpus[c], &ids[c]);
		if (r == ENODEV || only != UINT32_MAX)
			r = 0;
		if (r)
			goto out;
	}
	for (i = 0; i < data->num_perf_domains; i++) {
		struct scmi_perf *perf = &data->perf_domains[i];
		cpufreq_domain_config config;
		cpufreq_opp *opps;
		bool online = false;

		if ((only != UINT32_MAX && i != only) || perf->cpufreq || !(perf->flags & BIT(30)))
			continue;
		used = 0;
		for (c = 0; c < count; c++)
			if (ids[c] == i) {
				members[used++] = cpus[c];
				online |= __atomic_load_n(&cpus[c]->status, __ATOMIC_ACQUIRE) == CPU_RUNNING;
			}
		if (!used || !online)
			continue;
		opps = zalloc(perf->num_levels * sizeof(*opps));
		if (!opps) {
			r = ENOMEM;
			goto out;
		}
		for (j = 0; j < perf->num_levels; j++) {
			opps[j] = (cpufreq_opp) {
				.frequency_hz = perf->levels[j].frequency,
				.driver_index = perf->levels[j].value,
				.clock_latency_ns = perf->levels[j].latency_ns,
			};
		}
		config = (cpufreq_domain_config) {
			.name = perf->name,
			.dev = data->dev,
			.cpus = members,
			.cpu_count = used,
			.opps = opps,
			.opp_count = perf->num_levels,
			.ops = &scmi_cpufreq_ops,
			.driver_data = perf,
		};
		perf->cpufreq = cpufreq_domain_register(&config);
		if (!perf->cpufreq) {
			r = errno ? errno : EIO;
			dev_warn(data->dev, "SCMI CPU domain %s: %s", perf->name, strerror(r));
			if (!error)
				error = r;
			r = 0;
		}
		free(opps);
	}
out:
	free(ids);
	free(members);
	return error ? error : r;
}

int scmi_cpufreq_register(scmi_smc_data *data, cpu **cpus, size_t count)
{
	int r;

	mutex_lock_uninterruptible(&scmi_cpu_lock);
	r = scmi_cpufreq_register_locked(data, cpus, count, UINT32_MAX);
	mutex_unlock(&scmi_cpu_lock);
	return r;
}

static void scmi_cpufreq_online(cpu *processor)
{
	mutex_lock_uninterruptible(&scmi_cpu_lock);
	for (scmi_smc_data *data = scmi_cpu_providers; data; data = data->perf_online_next) {
		uint32_t id;
		int r = scmi_cpu_domain_id(data, processor, &id);

		if (r || data->perf_domains[id].cpufreq)
			continue;
		r = scmi_cpufreq_register_locked(data, cpus_virt_map, ARRAY_SIZE(cpus_virt_map), id);
		if (r)
			dev_warn(data->dev, "SCMI CPU domain %u online: %s", id, strerror(r));
	}
	mutex_unlock(&scmi_cpu_lock);
}

REGISTER_CPU_ONLINE(scmi_cpufreq_online);

int scmi_unpublish_perf_clocks(scmi_smc_data *data)
{
	clk_hw **active = data->perf_clock_hws;
	bool removed = data->perf_clock_provider.registered;
	bool subset = false, any = false;
	unsigned int i;
	int r = 0;

	for (i = 0; i < data->num_perf_domains; i++) {
		if (!data->perf_clock_hws[i])
			continue;
		if (data->perf_domains[i].clock_registered)
			any = true;
		else
			subset = true;
	}
	if (any && subset) {
		active = zalloc(data->num_perf_domains * sizeof(*active));
		if (!active)
			return ENOMEM;
		for (i = 0; i < data->num_perf_domains; i++)
			if (data->perf_domains[i].clock_registered)
				active[i] = data->perf_clock_hws[i];
	}
	if (removed) {
		r = clk_provider_unregister(&data->perf_clock_provider);
		if (r)
			goto out;
	}
	if (any) {
		r = clk_hw_bulk_unregister(active, data->num_perf_domains);
		if (r) {
			if (removed) {
				int rr = scmi_publish_perf_clocks(data);

				if (rr)
					r = rr;
			}
			goto out;
		}
	}
	for (i = 0; i < data->num_perf_domains; i++)
		data->perf_domains[i].clock_registered = false;
out:
	if (active != data->perf_clock_hws)
		free(active);
	return r;
}

int scmi_publish_perf_clocks(scmi_smc_data *data)
{
	unsigned int i;
	bool ready;
	int r = 0;

	if (!data->perf_has_clocks || !data->num_perf_domains)
		return 0;
	ready = data->perf_domains[0].ready;
	for (i = 0; i < data->num_perf_domains; i++)
		data->perf_domains[i].ready = false;
	for (i = 0; i < data->num_perf_domains; i++) {
		struct scmi_perf *perf = &data->perf_domains[i];

		if (perf->clock_registered)
			continue;
		r = clk_hw_register(&perf->clock);
		if (r)
			goto out;
		perf->clock_registered = true;
		data->perf_clock_hws[i] = &perf->clock;
	}
	if (!data->perf_clock_provider.registered)
		r = clk_provider_register(&data->perf_clock_provider);
out:
	for (i = 0; i < data->num_perf_domains; i++)
		data->perf_domains[i].ready = ready;
	return r;
}

int scmi_unregister_performance_domains(scmi_smc_data *data)
{
	unsigned int i;
	int r = 0;

	mutex_lock_uninterruptible(&scmi_cpu_lock);
	if (data->perf_provider.registered) {
		r = power_domain_provider_unregister(&data->perf_provider);
		if (r)
			goto unlock;
	}
	if (data->perf_clock_hws) {
		bool registered = false;

		for (i = 0; i < data->num_perf_domains; i++)
			registered |= data->perf_domains[i].clock_registered;
		if (registered) {
			r = scmi_unpublish_perf_clocks(data);
			if (r)
				goto unlock;
		}
	}
	for (i = 0; i < data->num_perf_domains; i++)
		if (data->perf_domains[i].domain.parents_held) {
			r = EBUSY;
			goto unlock;
		}
	for (scmi_smc_data **at = &scmi_cpu_providers; *at; at = &(*at)->perf_online_next) {
		if (*at != data)
			continue;
		*at = data->perf_online_next;
		data->perf_online_next = NULL;
		break;
	}
unlock:
	mutex_unlock(&scmi_cpu_lock);
	if (r)
		return r;
	for (i = 0; i < data->num_perf_domains; i++) {
		struct scmi_perf *perf = &data->perf_domains[i];

		if (!perf->cpufreq)
			continue;
		r = cpufreq_domain_unregister(perf->cpufreq);
		if (r)
			return r;
		perf->cpufreq = NULL;
	}
	for (i = 0; i < data->num_perf_domains; i++)
		free(data->perf_domains[i].levels);
	free(data->perf_domains);
	free(data->perf_domain_ptrs);
	free(data->perf_clock_hws);
	data->perf_domains = NULL;
	data->perf_domain_ptrs = NULL;
	data->perf_clock_hws = NULL;
	data->num_perf_domains = 0;
	return 0;
}

int scmi_register_performance_domains(scmi_smc_data *data)
{
	uint8_t response[16];
	uint32_t cells;
	size_t length;
	unsigned int count, i;
	int r;

	if (!data->perf_node_valid)
		return 0;
	if (data->transport_type == SCMI_TRANSPORT_VIRTIO) {
		data->perf_has_power_domains = true;
	} else {
		r = of_read_u32(&data->perf_node, "#power-domain-cells", &cells);
		if (!r) {
			if (cells != 1U ||
			    of_count_u32(&data->perf_node, "#power-domain-cells") != 1)
				return EINVAL;
			data->perf_has_power_domains = true;
		} else if (r != -FDT_ERR_NOTFOUND)
			return EINVAL;
		r = of_read_u32(&data->perf_node, "#clock-cells", &cells);
		if (!r) {
			if (cells != 1U ||
			    of_count_u32(&data->perf_node, "#clock-cells") != 1)
				return EINVAL;
			data->perf_has_clocks = true;
		} else if (r != -FDT_ERR_NOTFOUND)
			return EINVAL;
	}
	if (!data->perf_has_power_domains && !data->perf_has_clocks)
		return EINVAL;
	r = scmi_protocol_version(data, SCMI_PROTOCOL_PERF, &data->perf_protocol_version);
	if (r)
		return r;
	if ((data->perf_protocol_version >> 16) < 1U ||
	    (data->perf_protocol_version >> 16) > 4U)
		return ENOTSUP;
	r = scmi_xfer(data, SCMI_PROTOCOL_PERF, SCMI_PROTOCOL_ATTRIBUTES,
		      NULL, 0, response, sizeof(response), &length);
	if (r)
		return r;
	if (length != sizeof(response))
		return EPROTO;
	count = scmi_get_le32(response) & 0xffffU;
	if (!count || count > SCMI_MAX_POWER_DOMAINS)
		return ERANGE;
	data->perf_domains = zalloc(count * sizeof(*data->perf_domains));
	data->perf_domain_ptrs = zalloc(count * sizeof(*data->perf_domain_ptrs));
	if (data->perf_has_clocks)
		data->perf_clock_hws = zalloc(count * sizeof(*data->perf_clock_hws));
	if (!data->perf_domains || !data->perf_domain_ptrs ||
	    (data->perf_has_clocks && !data->perf_clock_hws)) {
		r = ENOMEM;
		goto fail;
	}
	data->num_perf_domains = count;
	for (i = 0; i < count; i++) {
		struct scmi_perf *perf = &data->perf_domains[i];
		uint64_t factor;

		perf->transport = data;
		mutex_init(&perf->lock, "scmi-performance");
		perf->domain = (power_domain){
			.name = perf->name,
			.id = i,
			.ops = &scmi_perf_power_ops,
			.private = perf,
			.powered = true,
			.flags = POWER_DOMAIN_ALWAYS_ON,
		};
		r = scmi_perf_attributes(perf, &factor);
		if (r)
			goto fail;
		r = scmi_perf_levels(perf, factor);
		if (r)
			goto fail;
		data->perf_domain_ptrs[i] = &perf->domain;
		snprintf(perf->clock_name, sizeof(perf->clock_name),
			 "scmi-perf-%u-%s", i, perf->name);
		perf->clock = (clk_hw){
			.name = perf->clock_name,
			.ops = &scmi_perf_clock_ops,
			.private = perf,
		};
	}
	data->perf_provider = (power_domain_provider) {
		.dev = data->transport_type == SCMI_TRANSPORT_VIRTIO ?
			&data->perf_owner : data->dev,
		.domains = data->perf_domain_ptrs,
		.num_domains = count,
		.power_domain_cells = 1,
		.of_fdt = data->transport_type == SCMI_TRANSPORT_VIRTIO ?
			NULL : of_node_get_fdt(&data->perf_node),
		.of_node = data->transport_type == SCMI_TRANSPORT_VIRTIO ?
			-1 : data->perf_node.node,
		.of_node_valid = data->transport_type != SCMI_TRANSPORT_VIRTIO,
	};
	data->perf_clock_provider = (clk_provider) {
		.dev = &data->perf_owner,
		.clocks = data->perf_clock_hws,
		.num_clocks = count,
		.clock_cells = 1,
		.of_fdt = of_node_get_fdt(&data->perf_node),
		.of_node = data->perf_node.node,
		.of_node_valid = data->transport_type != SCMI_TRANSPORT_VIRTIO,
	};
	if (data->perf_has_clocks) {
		r = scmi_publish_perf_clocks(data);
		if (r)
			goto fail;
	}
	if (data->perf_has_power_domains) {
		r = power_domain_provider_register(&data->perf_provider);
		if (r)
			goto fail;
	}
	for (i = 0; i < count; i++)
		data->perf_domains[i].ready = true;
	mutex_lock_uninterruptible(&scmi_cpu_lock);
	data->perf_online_next = scmi_cpu_providers;
	scmi_cpu_providers = data;
	/* A CPU policy error must not remove unrelated SCMI clocks or domains. */
	r = scmi_cpufreq_register_locked(data, cpus_virt_map, ARRAY_SIZE(cpus_virt_map), UINT32_MAX);
	mutex_unlock(&scmi_cpu_lock);
	if (r)
		dev_warn(data->dev, "SCMI CPU policy setup incomplete: %s", strerror(r));
	dev_info(data->dev, "SCMI performance protocol %u.%u: %u domains",
		 data->perf_protocol_version >> 16, data->perf_protocol_version & 0xffff, count);
	return 0;
fail:
	{
		int cleanup = scmi_unregister_performance_domains(data);

		if (cleanup) {
			data->dev->remove_pending = true;
			return cleanup;
		}
	}
	return r;
}
