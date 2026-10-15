// SPDX-License-Identifier: LGPL-3.0-or-later

#include <defines.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <libfdt.h>
#include <kernel/core/spinlock.h>
#include <kernel/task/sync.h>
#include <kernel/interaction/display/display-dp-events.h>

struct display_dp_event_subscription {
	display_dp_event_source *source;
	display_dp_event_subscription *next;
	display_dp_event_notify notify;
	void *private;
	uint64_t pending_lease;
};

struct display_dp_event_source {
	display_dp_event_source *next;
	display_dp_event_subscription *subscriptions;
	display_dp_event_snapshot snapshot;
	fdt tree;
	int node;
	mutex lock;
	completion drained;
	unsigned int users;
	unsigned int pending_acks;
	int prepare_error;
	bool prepare_waiter;
	bool prepared;
	bool registered;
};

static spinlock dp_event_lock = spinlock_initiator;
static display_dp_event_source *dp_event_sources;

static fdt dp_event_tree(const of_node *node)
{
	fdt tree = node ? of_node_get_fdt((of_node *)node) : NULL;

	if (!tree || fdt_check_header(tree) || !fdt_get_name(tree, node->node, NULL))
		return NULL;
	return tree;
}

static void dp_event_source_put(display_dp_event_source *source)
{
	bool release;

	spinlock_lock(&dp_event_lock);
	release = !--source->users;
	spinlock_unlock(&dp_event_lock);
	if (release)
		free(source);
}

display_dp_event_source *
display_dp_event_source_register(const of_node *connector)
{
	fdt tree = dp_event_tree(connector);
	display_dp_event_source *source;

	if (!tree)
		return PSETERR(EINVAL);
	source = zalloc(sizeof(*source));
	if (!source)
		return PSETERR(ENOMEM);
	source->tree = tree;
	source->node = connector->node;
	source->users = 1;
	source->registered = true;
	source->snapshot.available = true;
	mutex_init(&source->lock, "dp-events");
	completion_init(&source->drained, "dp-events-drained");
	spinlock_lock(&dp_event_lock);
	for (display_dp_event_source *it = dp_event_sources; it;
	     it = it->next) {
		if (it->tree == tree && it->node == connector->node) {
			spinlock_unlock(&dp_event_lock);
			free(source);
			return PSETERR(EEXIST);
		}
	}
	source->next = dp_event_sources;
	dp_event_sources = source;
	spinlock_unlock(&dp_event_lock);
	errno = 0;
	return source;
}

static void dp_event_notify(display_dp_event_source *source)
{
	for (display_dp_event_subscription *it = source->subscriptions; it;
	     it = it->next)
		it->notify(&source->snapshot, it->private);
}

static int dp_event_validate(const display_dp_event *event)
{
	if (!event ||
	    (unsigned int)event->orientation > DISPLAY_DP_ORIENTATION_REVERSE)
		return EINVAL;
	if (!event->active)
		return event->lanes || event->hpd || event->irq ? EINVAL : 0;
	if (event->orientation == DISPLAY_DP_ORIENTATION_NONE)
		return EINVAL;
	if (event->lanes != 1 && event->lanes != 2 && event->lanes != 4)
		return EINVAL;
	if ((event->usb3 && event->lanes > 2) || (event->irq && !event->hpd))
		return EINVAL;
	return 0;
}

static int dp_event_apply(display_dp_event_source *source,
			  const display_dp_event *event)
{
	display_dp_event_snapshot *state = &source->snapshot;
	bool changed;

	changed = state->preparing || state->orientation != event->orientation ||
		       state->lanes != event->lanes ||
		       state->active != event->active ||
		       state->usb3 != event->usb3 || state->hpd != event->hpd;
	if (!changed && !event->irq)
		return 0;
	if (state->sequence == UINT64_MAX ||
	    (changed && state->link_generation == UINT64_MAX) ||
	    (event->irq && state->irq_sequence == UINT64_MAX)) {
		return EOVERFLOW;
	}
	state->sequence++;
	if (changed)
		state->link_generation++;
	if (event->irq)
		state->irq_sequence++;
	state->orientation = event->orientation;
	state->lanes = event->lanes;
	state->active = event->active;
	state->usb3 = event->usb3;
	state->hpd = event->hpd;
	state->preparing = false;
	source->prepared = false;
	dp_event_notify(source);
	return 0;
}

int display_dp_event_publish(display_dp_event_source *source,
			     const display_dp_event *event)
{
	int r = dp_event_validate(event);

	if (!source || r)
		return r ?: EINVAL;
	r = mutex_lock(&source->lock);
	if (r)
		return r;
	if (!source->registered)
		r = ENODEV;
	else if (source->snapshot.preparing || source->prepare_waiter)
		r = EBUSY;
	else
		r = dp_event_apply(source, event);
	mutex_unlock(&source->lock);
	return r;
}

static void dp_event_cancel(display_dp_event_source *source)
{
	display_dp_event_snapshot *state = &source->snapshot;

	for (display_dp_event_subscription *it = source->subscriptions; it;
	     it = it->next)
		it->pending_lease = 0;
	source->pending_acks = 0;
	source->prepared = false;
	state->preparing = false;
	if (state->sequence != UINT64_MAX)
		state->sequence++;
	if (state->link_generation != UINT64_MAX)
		state->link_generation++;
	dp_event_notify(source);
}

int display_dp_event_prepare(display_dp_event_source *source,
			     uint64_t timeout_ms, uint64_t *lease_id)
{
	display_dp_event_snapshot *state;
	int r;

	if (!source || !lease_id || !timeout_ms)
		return EINVAL;
	*lease_id = 0;
	r = mutex_lock(&source->lock);
	if (r)
		return r;
	state = &source->snapshot;
	if (!source->registered) {
		r = ENODEV;
		goto out;
	}
	if (state->preparing || source->prepare_waiter) {
		r = EBUSY;
		goto out;
	}
	if (state->lease_id == UINT64_MAX ||
	    state->sequence >= UINT64_MAX - 1 ||
	    state->link_generation >= UINT64_MAX - 1) {
		r = EOVERFLOW;
		goto out;
	}
	spinlock_lock(&dp_event_lock);
	if (source->users == UINT_MAX)
		r = EOVERFLOW;
	else
		source->users++;
	spinlock_unlock(&dp_event_lock);
	if (r)
		goto out;
	completion_reinit(&source->drained);
	source->prepare_error = 0;
	source->prepare_waiter = true;
	source->prepared = false;
	state->lease_id++;
	state->sequence++;
	state->link_generation++;
	state->preparing = true;
	state->active = false;
	state->hpd = false;
	state->usb3 = false;
	state->lanes = 0;
	state->orientation = DISPLAY_DP_ORIENTATION_NONE;
	for (display_dp_event_subscription *it = source->subscriptions; it;
	     it = it->next) {
		it->pending_lease = state->lease_id;
		source->pending_acks++;
	}
	dp_event_notify(source);
	if (!source->pending_acks)
		complete(&source->drained);
	mutex_unlock(&source->lock);
	r = wait_for_completion_timeout(&source->drained, timeout_ms);
	(void)mutex_lock_uninterruptible(&source->lock);
	if (source->prepare_error)
		r = source->prepare_error;
	else if (!source->registered)
		r = ENODEV;
	else if (!r && source->pending_acks)
		r = EIO;
	source->prepare_waiter = false;
	if (r) {
		if (source->registered)
			dp_event_cancel(source);
	} else {
		source->prepared = true;
		*lease_id = state->lease_id;
	}
	mutex_unlock(&source->lock);
	dp_event_source_put(source);
	return r;
out:
	mutex_unlock(&source->lock);
	return r;
}

int display_dp_event_commit(display_dp_event_source *source, uint64_t lease_id,
			    const display_dp_event *event)
{
	int r = dp_event_validate(event);

	if (!source || !lease_id || r)
		return r ?: EINVAL;
	r = mutex_lock(&source->lock);
	if (r)
		return r;
	if (!source->registered)
		r = ENODEV;
	else if (!source->snapshot.preparing ||
		 source->snapshot.lease_id != lease_id)
		r = ESTALE;
	else if (!source->prepared || source->prepare_waiter)
		r = EBUSY;
	else
		r = dp_event_apply(source, event);
	mutex_unlock(&source->lock);
	return r;
}

int display_dp_event_abort(display_dp_event_source *source, uint64_t lease_id)
{
	int r;

	if (!source || !lease_id)
		return EINVAL;
	r = mutex_lock(&source->lock);
	if (r)
		return r;
	if (!source->registered)
		r = ENODEV;
	else if (!source->snapshot.preparing ||
		 source->snapshot.lease_id != lease_id)
		r = ESTALE;
	else if (source->prepare_waiter)
		r = EBUSY;
	else
		dp_event_cancel(source);
	mutex_unlock(&source->lock);
	return r;
}

int display_dp_events_ack(display_dp_event_subscription *subscription,
			  uint64_t lease_id, int error)
{
	display_dp_event_source *source;
	int r;

	if (!subscription || !lease_id || error < 0)
		return EINVAL;
	source = subscription->source;
	r = mutex_lock(&source->lock);
	if (r)
		return r;
	if (!source->registered)
		r = ENODEV;
	else if (!source->snapshot.preparing || !source->prepare_waiter ||
		 subscription->pending_lease != lease_id)
		r = ESTALE;
	else {
		subscription->pending_lease = 0;
		source->pending_acks--;
		if (error && !source->prepare_error)
			source->prepare_error = error;
		if (error || !source->pending_acks)
			complete(&source->drained);
	}
	mutex_unlock(&source->lock);
	return r;
}

void display_dp_event_source_unregister(display_dp_event_source *source)
{
	display_dp_event_source **at;
	display_dp_event_snapshot *state;

	if (!source)
		return;
	spinlock_lock(&dp_event_lock);
	at = &dp_event_sources;
	while (*at && *at != source)
		at = &(*at)->next;
	if (!*at) {
		spinlock_unlock(&dp_event_lock);
		return;
	}
	*at = source->next;
	source->next = NULL;
	spinlock_unlock(&dp_event_lock);
	(void)mutex_lock_uninterruptible(&source->lock);
	source->registered = false;
	source->prepare_error = ENODEV;
	source->prepared = false;
	source->pending_acks = 0;
	for (display_dp_event_subscription *it = source->subscriptions; it;
	     it = it->next)
		it->pending_lease = 0;
	complete(&source->drained);
	state = &source->snapshot;
	if (state->sequence != UINT64_MAX)
		state->sequence++;
	if (state->link_generation != UINT64_MAX)
		state->link_generation++;
	state->available = false;
	state->preparing = false;
	state->active = false;
	state->hpd = false;
	state->usb3 = false;
	state->lanes = 0;
	state->orientation = DISPLAY_DP_ORIENTATION_NONE;
	dp_event_notify(source);
	mutex_unlock(&source->lock);
	dp_event_source_put(source);
}

display_dp_event_subscription *
display_dp_events_subscribe(const of_node *connector,
			    display_dp_event_notify notify, void *private)
{
	fdt tree = dp_event_tree(connector);
	display_dp_event_subscription *subscription;
	display_dp_event_source *source;
	int r = 0;

	if (!tree || !notify)
		return PSETERR(EINVAL);
	subscription = zalloc(sizeof(*subscription));
	if (!subscription)
		return PSETERR(ENOMEM);
	spinlock_lock(&dp_event_lock);
	source = dp_event_sources;
	while (source &&
	       (source->tree != tree || source->node != connector->node))
		source = source->next;
	if (!source)
		r = EPROBE_DEFER;
	else if (source->users == UINT_MAX)
		r = EOVERFLOW;
	else
		source->users++;
	spinlock_unlock(&dp_event_lock);
	if (r)
		goto fail;
	(void)mutex_lock_uninterruptible(&source->lock);
	if (!source->registered || source->snapshot.preparing) {
		mutex_unlock(&source->lock);
		dp_event_source_put(source);
		r = EPROBE_DEFER;
		goto fail;
	}
	subscription->source = source;
	subscription->notify = notify;
	subscription->private = private;
	subscription->next = source->subscriptions;
	source->subscriptions = subscription;
	notify(&source->snapshot, private);
	mutex_unlock(&source->lock);
	errno = 0;
	return subscription;
fail:
	free(subscription);
	return PSETERR(r);
}

void display_dp_events_unsubscribe(display_dp_event_subscription *subscription)
{
	display_dp_event_source *source;
	display_dp_event_subscription **at;

	if (!subscription)
		return;
	source = subscription->source;
	(void)mutex_lock_uninterruptible(&source->lock);
	at = &source->subscriptions;
	while (*at && *at != subscription)
		at = &(*at)->next;
	if (*at)
		*at = subscription->next;
	if (subscription->pending_lease && source->prepare_waiter) {
		source->pending_acks--;
		if (!source->prepare_error)
			source->prepare_error = ECANCELED;
		complete(&source->drained);
	}
	mutex_unlock(&source->lock);
	free(subscription);
	dp_event_source_put(source);
}
