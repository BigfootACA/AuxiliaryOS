// SPDX-License-Identifier: LGPL-3.0-or-later
#include "clock-core.h"
#include <kernel/task/sync.h>

#define CLK_HANDOFF_MAX_DEPTH 64U

struct clk_boot_consumer;

struct clk_boot_binding {
	clk_provider *provider;
	struct clk_boot_consumer *owner;
	unsigned int index;
	unsigned int depth;
	struct clk_hw *path[CLK_HANDOFF_MAX_DEPTH];
	struct clk_boot_binding *next;
};

struct clk_boot_consumer {
	device *consumer;
	of_phandle_args *specs;
	unsigned int count;
	struct clk_boot_binding *bindings;
	struct clk_boot_consumer *next;
};

static mutex handoff_lock = mutex_initiator("clock-handoff");
static struct clk_boot_consumer *boot_consumers;

bool clk_hw_boot_protected(const clk_hw *hw)
{
	return hw && __atomic_load_n(&hw->boot_handoff_count, __ATOMIC_ACQUIRE);
}

static void clk_boot_binding_free(struct clk_boot_binding *binding, bool held)
{
	if (held)
		for (unsigned int i = 0; i < binding->depth; i++)
			__atomic_sub_fetch(&binding->path[i]->boot_handoff_count, 1,
					   __ATOMIC_RELEASE);
	free(binding);
}

static void clk_boot_consumer_free(struct clk_boot_consumer *entry)
{
	while (entry->bindings) {
		struct clk_boot_binding *binding = entry->bindings;

		entry->bindings = binding->next;
		clk_boot_binding_free(binding, true);
	}
	free(entry->specs);
	free(entry);
}

int clk_boot_handoff_register(device *consumer)
{
	struct clk_boot_consumer *entry, *it;
	int count, r;

	if (!consumer || consumer->status != DEVICE_STARTED ||
	    !consumer->features.early ||
	    (!consumer->features.logger && !consumer->features.console))
		return EINVAL;
	/* ACPI-only devices have no OF node and therefore no OF clock list. */
	if (!consumer->of.fdt || consumer->of.node < 0)
		return 0;
	count = clk_get_count(consumer);
	if (count == -ENOENT || !count)
		return 0;
	if (count < 0)
		return -count;
	entry = zalloc(sizeof(*entry));
	if (!entry)
		return ENOMEM;
	entry->specs = zalloc((size_t)count * sizeof(*entry->specs));
	if (!entry->specs) {
		free(entry);
		return ENOMEM;
	}
	entry->consumer = consumer;
	entry->count = (unsigned int)count;
	for (int i = 0; i < count; i++) {
		r = clk_get_args(&consumer->of, NULL, (unsigned int)i, &entry->specs[i]);
		if (r) {
			clk_boot_consumer_free(entry);
			return r;
		}
	}
	(void)mutex_lock_uninterruptible(&handoff_lock);
	for (it = boot_consumers; it; it = it->next)
		if (it->consumer == consumer)
			break;
	if (it) {
		mutex_unlock(&handoff_lock);
		clk_boot_consumer_free(entry);
		return 0;
	}
	entry->next = boot_consumers;
	boot_consumers = entry;
	mutex_unlock(&handoff_lock);
	return 0;
}

static bool clk_boot_provider_matches(clk_provider *provider, const of_node *node)
{
	of_node *provider_node = &provider->dev->of;
	fdt tree = provider->of_node_valid ? provider->of_fdt :
		   of_node_get_fdt(provider_node);
	int offset = provider->of_node_valid ? provider->of_node : provider_node->node;

	return tree && tree == of_node_get_fdt((of_node *)node) && offset == node->node;
}

static int clk_boot_build_path(struct clk_boot_binding *binding, clk_hw *hw, bool complete)
{
	while (hw) {
		unsigned int parent = 0;

		if (binding->depth == CLK_HANDOFF_MAX_DEPTH)
			return ELOOP;
		for (unsigned int i = 0; i < binding->depth; i++)
			if (binding->path[i] == hw)
				return ELOOP;
		binding->path[binding->depth++] = hw;
		if (!hw->num_parents)
			break;
		if (hw->ops && hw->ops->get_parent)
			parent = hw->ops->get_parent(hw);
		if (parent >= hw->num_parents)
			return EINVAL;
		if (!hw->parents)
			return complete ? EPROBE_DEFER : 0;
		hw = hw->parents[parent];
		if (!hw)
			return complete ? EPROBE_DEFER : 0;
	}
	return 0;
}

int clk_boot_handoff_ready(clk_hw *hw)
{
	struct clk_boot_binding path;

	if (!clk_hw_boot_protected(hw))
		return 0;
	path.depth = 0;
	return clk_boot_build_path(&path, hw, true);
}

int clk_provider_boot_handoff(clk_provider *provider)
{
	struct clk_boot_consumer *entry;
	struct clk_boot_binding *pending = NULL, *binding;
	clk_provider_xlate xlate;
	int r = 0;

	if (!provider || !provider->dev || !provider->clocks)
		return EINVAL;
	xlate = provider->xlate ? provider->xlate : clk_provider_simple_xlate;
	(void)mutex_lock_uninterruptible(&handoff_lock);
	for (entry = boot_consumers; entry; entry = entry->next) {
		for (unsigned int i = 0; i < entry->count; i++) {
			of_phandle_args *spec = &entry->specs[i];
			clk_hw *hw;

			if (!clk_boot_provider_matches(provider, &spec->node))
				continue;
			for (binding = entry->bindings; binding; binding = binding->next)
				if (binding->index == i)
					break;
			if (binding) {
				if (binding->provider != provider) {
					r = EBUSY;
					goto fail;
				}
				continue;
			}
			hw = xlate(provider, spec->args, (unsigned int)spec->args_count);
			if (!hw) {
				r = EINVAL;
				goto fail;
			}
			binding = zalloc(sizeof(*binding));
			if (!binding) {
				r = ENOMEM;
				goto fail;
			}
			binding->provider = provider;
			binding->owner = entry;
			binding->index = i;
			binding->next = pending;
			pending = binding;
			r = clk_boot_build_path(binding, hw, false);
			if (r)
				goto fail;
		}
	}
	while (pending) {
		binding = pending;
		pending = binding->next;
		for (unsigned int i = 0; i < binding->depth; i++)
			__atomic_add_fetch(&binding->path[i]->boot_handoff_count, 1,
					   __ATOMIC_RELEASE);
		binding->next = binding->owner->bindings;
		binding->owner->bindings = binding;
	}
	mutex_unlock(&handoff_lock);
	return 0;
fail:
	while (pending) {
		binding = pending;
		pending = binding->next;
		clk_boot_binding_free(binding, false);
	}
	mutex_unlock(&handoff_lock);
	return r;
}

void clk_provider_boot_handoff_abort(clk_provider *provider)
{
	struct clk_boot_consumer *entry;

	(void)mutex_lock_uninterruptible(&handoff_lock);
	for (entry = boot_consumers; entry; entry = entry->next) {
		struct clk_boot_binding **at = &entry->bindings;

		while (*at) {
			struct clk_boot_binding *binding = *at;

			if (binding->provider != provider) {
				at = &binding->next;
				continue;
			}
			*at = binding->next;
			clk_boot_binding_free(binding, true);
		}
	}
	mutex_unlock(&handoff_lock);
}

int clk_boot_handoff_complete(device *consumer)
{
	struct clk_boot_consumer **at, *entry;
	struct clk_boot_binding path;
	int r = 0;

	if (!consumer)
		return EINVAL;
	(void)mutex_lock_uninterruptible(&handoff_lock);
	for (at = &boot_consumers; *at && (*at)->consumer != consumer; at = &(*at)->next)
		;
	entry = *at;
	if (!entry)
		goto out;
	for (unsigned int i = 0; i < entry->count; i++) {
		struct clk_boot_binding *binding;

		for (binding = entry->bindings; binding; binding = binding->next)
			if (binding->index == i)
				break;
		if (!binding || !clk_consumer_owns_hw(consumer, binding->path[0])) {
			r = EBUSY;
			goto out;
		}
		path.depth = 0;
		r = clk_boot_build_path(&path, binding->path[0], true);
		if (r)
			goto out;
		spinlock_lock(&clock_lock);
		for (unsigned int j = 0; j < path.depth; j++)
			if (!path.path[j]->prepare_count || !path.path[j]->enable_count) {
				r = EBUSY;
				break;
			}
		spinlock_unlock(&clock_lock);
		if (r)
			goto out;
	}
	*at = entry->next;
	clk_boot_consumer_free(entry);
out:
	mutex_unlock(&handoff_lock);
	return r;
}

void clk_boot_handoff_cancel(device *consumer)
{
	struct clk_boot_consumer **at, *entry;

	(void)mutex_lock_uninterruptible(&handoff_lock);
	for (at = &boot_consumers; *at && (*at)->consumer != consumer; at = &(*at)->next)
		;
	entry = *at;
	if (entry) {
		*at = entry->next;
		clk_boot_consumer_free(entry);
	}
	mutex_unlock(&handoff_lock);
}

void clk_boot_handoff_cancel_type(driver_type type)
{
	struct clk_boot_consumer **at, *entry;

	(void)mutex_lock_uninterruptible(&handoff_lock);
	for (at = &boot_consumers; *at;) {
		entry = *at;
		if (!entry->consumer || !entry->consumer->driver ||
			entry->consumer->driver->type != type) {
			at = &entry->next;
			continue;
		}
		*at = entry->next;
		clk_boot_consumer_free(entry);
	}
	mutex_unlock(&handoff_lock);
}
