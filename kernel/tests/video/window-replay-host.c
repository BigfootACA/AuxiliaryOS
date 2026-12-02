// SPDX-License-Identifier: LGPL-3.0-or-later
#include "../../video/window/window-private.h"
#include <kernel/core/log.h>
#include <stdio.h>

#undef log_printf

struct display_layer {
	display_layer_state state;
};

static window_desktop desktop;
static window_compositor scene;
static display_layer layer, head_layer, tail_layer;
static window head, pending, tail;
static unsigned int unmatched, writes;
static bool supersede, invalid, scheduled;
workqueue *system_wq;

uintn_t spinlock_lock_irqsave(spinlock *lock)
{
	if (lock != &scene.lock || lock->val)
		invalid = true;
	return ++lock->val;
}

void spinlock_unlock_irqrestore(spinlock *lock, uintn_t flags)
{
	if (lock != &scene.lock || flags != 1)
		invalid = true;
	if (!lock->val)
		unmatched++;
	else
		lock->val--;
}

int display_layer_get_info(display_layer *item, display_layer_info *info)
{
	if (scene.lock.val || (item != &layer && item != &head_layer &&
		item != &tail_layer))
		invalid = true;
	info->state = item->state;
	return 0;
}

int display_layers_set_visibility(const display_layer_visibility *update, size_t count)
{
	if (count != 1 || scene.lock.val)
		invalid = true;
	update->layer->state.visible = update->visible;
	if (++writes == 1) {
		/* Publish the next request while the first display write is in flight. */
		window *target = supersede ? &pending : &head;
		uintn_t flags = spinlock_lock_irqsave(&scene.lock);

		target->visible = true;
		target->layer_state_pending = true;
		target->layer_state_sequence++;
		spinlock_unlock_irqrestore(&scene.lock, flags);
	}
	return 0;
}

bool mod_delayed_work(workqueue *queue, delayed_work *work, uint64_t ms)
{
	(void)queue;
	(void)ms;
	if (work != &scene.replay_work || scene.lock.val)
		invalid = true;
	scheduled = true;
	return true;
}

void log_printf(log_level level, const char *format, ...)
{
	(void)level;
	(void)format;
	invalid = true;
}

bool dyndbg_site_enabled(dyndbg_site *site)
{
	(void)site;
	return false;
}

void dyndbg_log_printf(dyndbg_site *site, const char *format, ...)
{
	(void)site;
	(void)format;
}

static int test_replay(bool newer)
{
	const char *name = newer ? "generation retry" : "non-pending head";
	bool applied, pass;

	layer.state.visible = true;
	head_layer.state.visible = false;
	tail_layer.state.visible = false;
	pending = (window){.registered = true, .desktop = &desktop,
		.layer = &layer, .layer_state_pending = true};
	tail = (window){.registered = true, .visible = true, .desktop = &desktop,
		.layer = &tail_layer, .layer_state_pending = !newer};
	head = (window){.registered = true, .desktop = &desktop,
		.layer = &head_layer, .next = newer ? NULL : &pending};
	pending.next = newer ? &head : &tail;
	scene = (window_compositor){.active_desktop = &desktop,
		.windows = newer ? &pending : &head};
	unmatched = writes = 0;
	invalid = scheduled = false;
	supersede = newer;
	applied = window_apply_pending_layer_states(&scene);
	pass = applied && !pending.layer_state_pending && scheduled == !newer;
	if (scheduled)
		pass &= window_apply_pending_layer_states(&scene);
	pass &= !scene.updating && !scene.lock.val && !invalid && !unmatched &&
		!head.layer_state_pending && !tail.layer_state_pending &&
		writes == (newer ? 2 : 3) && layer.state.visible == newer &&
		head_layer.state.visible == !newer && tail_layer.state.visible == !newer;
	printf("%s %s: unmatched releases=%u, display writes=%u\n",
		pass ? "PASS" : "FAIL", name, unmatched, writes);
	return !pass;
}

int main(void)
{
	int failures = test_replay(false);

	failures += test_replay(true);
	return failures != 0;
}
