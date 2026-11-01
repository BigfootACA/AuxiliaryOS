/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Provider clock metadata and common-clock state on ipcbus. */

#define TAG "clock-ipcbus"
#include "clock-core.h"
#include <stdio.h>
#include <kernel/ipc/ipcbus.h>
#include <kernel/ipc/ipcbus-collection.h>
#include <kernel/ipc/kobject-bus.h>

#define CLOCK_BUS_ROOT "/kernel/soc/clock"
#define CLOCK_PATH_MAX 192U

struct clk_bus_object{
	clk_hw *hw;
	unsigned int clock_id;
	spinlock lock;
	wait_queue wait;
	unsigned int refs;
	uint64_t sequence;
	char path[CLOCK_PATH_MAX];
	ipcbus_kproperty *info;
	ipcbus_kproperty *state;
	ipcbus_kchannel *changed;
	bool removed;
};

static mutex clk_bus_lock = mutex_initiator("clock-ipcbus");
static spinlock clk_bus_publish_lock = spinlock_initiator;
static ipcbus_collection clk_bus_collection;
static bool clk_bus_ready;

unsigned int clk_bus_test_refs(clk_hw *hw)
{
	struct clk_bus_object *object;
	unsigned int refs = 0;
	uintn_t flags;

	if (!hw)
		return 0;
	flags = spinlock_lock_irqsave(&clk_bus_publish_lock);
	object = __atomic_load_n(&hw->ipcbus, __ATOMIC_ACQUIRE);
	if (object) {
		spinlock_lock(&object->lock);
		refs = object->refs;
		spinlock_unlock(&object->lock);
	}
	spinlock_unlock_irqrestore(&clk_bus_publish_lock, flags);
	return refs;
}

static struct clk_bus_object *clk_bus_object(clk_hw *hw)
{
	struct clk_bus_object *object;
	uintn_t flags;

	if (!hw)
		return NULL;
	flags = spinlock_lock_irqsave(&clk_bus_publish_lock);
	object = __atomic_load_n(&hw->ipcbus, __ATOMIC_ACQUIRE);
	if (!object)
		goto out;
	spinlock_lock(&object->lock);
	if (object->removed) {
		spinlock_unlock(&object->lock);
		object = NULL;
		goto out;
	}
	object->refs++;
	spinlock_unlock(&object->lock);
out:
	spinlock_unlock_irqrestore(&clk_bus_publish_lock, flags);
	return object;
}

static void clk_bus_put(struct clk_bus_object *object)
{
	bool wake = false;

	if (!object)
		return;
	spinlock_lock(&object->lock);
	if (!--object->refs)
		wake = true;
	else if (object->removed && object->refs == 1)
		wake = true;
	spinlock_unlock(&object->lock);
	if (wake)
		wait_queue_wake_all(&object->wait);
}

static int clk_bus_info_read(ipcbus_writer *w, const ipcbus_kread *read,
	void *priv)
{
	clk_hw *hw = priv;
	struct clk_bus_object *object = clk_bus_object(hw);
	clk_provider *provider = hw->provider;
	int r;

	if (!object)
		return ENODEV;
	(void)read;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w, "name");
	ipcbus_write_string(w, hw->name);
	ipcbus_write_key(w, "provider");
	ipcbus_write_string(w, provider && provider->dev ? provider->dev->id : "");
	ipcbus_write_key(w, "clock_id");
	ipcbus_write_int(w, object->clock_id);
	ipcbus_write_key(w, "parents");
	ipcbus_write_array_begin(w);
	for (unsigned int i = 0; i < hw->num_parents; i++)
		ipcbus_write_string(w, hw->parents && hw->parents[i] ?
			hw->parents[i]->name : "");
	ipcbus_write_array_end(w);
	ipcbus_write_key(w, "can_set_rate");
	ipcbus_write_bool(w, hw->ops && hw->ops->set_rate);
	ipcbus_write_key(w, "critical");
	ipcbus_write_bool(w, hw->flags & CLK_IS_CRITICAL);
	ipcbus_write_map_end(w);
	r = w->error;
	clk_bus_put(object);
	return r;
}

static int clk_bus_state_read(ipcbus_writer *w, const ipcbus_kread *read,
	void *priv)
{
	clk_hw *hw = priv;
	struct clk_bus_object *object = clk_bus_object(hw);
	clk_hw *parent;
	unsigned int enable_count, prepare_count;
	uint64_t generation;
	uint64_t rate;
	bool enabled, stable = false;
	int r;

	if (!object)
		return ENODEV;
	(void)read;
	for (unsigned int attempt = 0; attempt < 16; attempt++) {
		spinlock_lock(&clock_lock);
		generation = hw->state_generation;
		enable_count = hw->enable_count;
		prepare_count = hw->prepare_count;
		spinlock_unlock(&clock_lock);
		parent = hw_parent(hw);
		rate = clk_hw_get_rate(hw);
		if (hw->ops && hw->ops->is_enabled) {
			r = hw->ops->is_enabled(hw);
			enabled = r < 0 ? enable_count != 0 : r > 0;
		} else
			enabled = enable_count != 0;
		spinlock_lock(&clock_lock);
		stable = generation == hw->state_generation;
		spinlock_unlock(&clock_lock);
		if (stable)
			break;
	}
	if (!stable) {
		clk_bus_put(object);
		return EAGAIN;
	}
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w, "rate_hz");
	ipcbus_write_int(w, MIN(rate, (uint64_t)INT64_MAX));
	ipcbus_write_key(w, "enabled");
	ipcbus_write_bool(w, enabled);
	ipcbus_write_key(w, "enable_count");
	ipcbus_write_int(w, enable_count);
	ipcbus_write_key(w, "prepare_count");
	ipcbus_write_int(w, prepare_count);
	ipcbus_write_key(w, "parent");
	if (parent)
		ipcbus_write_string(w, parent->name);
	else
		ipcbus_write_null(w);
	ipcbus_write_map_end(w);
	r = w->error;
	clk_bus_put(object);
	return r;
}

static void clk_bus_members_destroy(struct clk_bus_object *object)
{
	ipcbus_kchannel_destroy(object->changed);
	object->changed = NULL;
	ipcbus_kproperty_destroy(object->state);
	object->state = NULL;
	ipcbus_kproperty_destroy(object->info);
	object->info = NULL;
}

int clk_bus_add(clk_hw *hw, bool registering)
{
	struct clk_bus_object *object = NULL;
	clk_provider *provider;
	char base[CLOCK_PATH_MAX];
	unsigned int index;
	int r;

	if (!hw)
		return EINVAL;
	provider = hw->provider;
	if (!provider || (!provider->registered && !registering) || !provider->dev ||
	    !provider->dev->id[0])
		return EINVAL;
	for (index = 0; index < provider->num_clocks; index++)
		if (provider->clocks[index] == hw)
			break;
	if (index == provider->num_clocks)
		return EINVAL;
	if ((r = mutex_lock_uninterruptible(&clk_bus_lock)))
		return r;
	if (hw->ipcbus) {
		mutex_unlock(&clk_bus_lock);
		return 0;
	}
	if (!clk_bus_ready) {
		if ((r = ipcbus_collection_init(&clk_bus_collection,
		    CLOCK_BUS_ROOT))) {
			mutex_unlock(&clk_bus_lock);
			return r;
		}
		clk_bus_ready = true;
	}
	if ((r = kobject_bus_path(base, sizeof(base), CLOCK_BUS_ROOT,
	    provider->dev->id))) {
		mutex_unlock(&clk_bus_lock);
		return r;
	}
	if (!(object = zalloc(sizeof(*object)))) {
		mutex_unlock(&clk_bus_lock);
		return ENOMEM;
	}
	object->hw = hw;
	object->clock_id = index;
	object->refs = 1;
	spinlock_init(&object->lock);
	object->wait = wait_queue_initiator("clock-ipcbus");
	if (snprintf(object->path, sizeof(object->path), "%s/clock%u", base,
	    index) >= (int)sizeof(object->path)) {
		r = ENAMETOOLONG;
		goto fail;
	}
	if ((r = ipcbus_kproperty_create_lazy(object->path, "Info",
	    IPCBUS_PROP_READONLY, 0444, NULL, clk_bus_info_read, hw,
	    &object->info))) goto fail;
	if ((r = ipcbus_kproperty_create_lazy(object->path, "State",
	    IPCBUS_PROP_READONLY, 0444, NULL, clk_bus_state_read, hw,
	    &object->state))) goto fail;
	if ((r = ipcbus_kchannel_create_mode(object->path, "Changed", 0444,
	    &object->changed))) goto fail;
	if ((r = ipcbus_collection_add(&clk_bus_collection, object->path,
	    index))) goto fail;
	__atomic_store_n(&hw->ipcbus, object, __ATOMIC_RELEASE);
	mutex_unlock(&clk_bus_lock);
	return 0;
fail:
	if (object->path[0])
		ipcbus_collection_remove(&clk_bus_collection, object->path);
	clk_bus_members_destroy(object);
	free(object);
	mutex_unlock(&clk_bus_lock);
	return r;
}

void clk_bus_remove(clk_hw *hw)
{
	struct clk_bus_object *object;
	uintn_t flags;

	if (!hw)
		return;
	flags = spinlock_lock_irqsave(&clk_bus_publish_lock);
	object = __atomic_exchange_n(&hw->ipcbus, NULL, __ATOMIC_ACQ_REL);
	if (!object) {
		spinlock_unlock_irqrestore(&clk_bus_publish_lock, flags);
		return;
	}
	spinlock_lock(&object->lock);
	object->removed = true;
	spinlock_unlock(&object->lock);
	spinlock_unlock_irqrestore(&clk_bus_publish_lock, flags);
	ipcbus_collection_remove(&clk_bus_collection, object->path);
	spinlock_lock(&object->lock);
	while (object->refs > 1)
		(void)wait_queue_wait_guarded_uninterruptible(&object->wait,
			&object->lock);
	spinlock_unlock(&object->lock);
	clk_bus_members_destroy(object);
	free(object);
}

void clk_bus_changed(clk_hw *hw)
{
	struct clk_bus_object *object = clk_bus_object(hw);
	const void *data;
	size_t length;
	uint64_t sequence;
	ipcbus_writer w;

	if (!object)
		return;
	spinlock_lock(&object->lock);
	if (object->sequence < (uint64_t)INT64_MAX)
		object->sequence++;
	sequence = object->sequence;
	spinlock_unlock(&object->lock);
	ipcbus_writer_init(&w, NULL, 0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w, "sequence");
	ipcbus_write_int(&w, MIN(sequence, (uint64_t)INT64_MAX));
	ipcbus_write_key(&w, "field");
	ipcbus_write_string(&w, "State");
	ipcbus_write_map_end(&w);
	if (!w.error &&
	    !ipcbus_writer_finish(&w, &data, &length) && object->changed)
		(void)ipcbus_kchannel_send(object->changed, data, length);
	ipcbus_writer_fini(&w);
	clk_bus_put(object);
}
