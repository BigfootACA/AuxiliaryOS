/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "window-bufferqueue"
#include <defines.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/spinlock.h>
#include <kernel/mm/page.h>
#include <kernel/video/color.h>
#include "device-private.h"
#include "bufferqueue-private.h"

typedef struct window_buffer_queue_owner_charge window_buffer_queue_owner_charge;
typedef struct window_buffer_queue_output_charge window_buffer_queue_output_charge;
typedef struct window_buffer_queue_slot window_buffer_queue_slot;

struct window_buffer_queue_owner_charge {
	window_buffer_queue_owner_charge *next;
	uint32_t uid;
	size_t bytes;
};

struct window_buffer_queue_output_charge {
	window_buffer_queue_output_charge *next;
	uint32_t index;
	unsigned queues, queue_objects;
	size_t bytes;
};

struct window_buffer_queue_account {
	mutex lock;
	window_buffer_queue_limits limits;
	window_buffer_queue_owner_charge *owners;
	window_buffer_queue_output_charge *outputs;
	window_buffer_queue *retired_queues;
	size_t global_bytes;
	unsigned queues, queue_objects;
};

struct window_buffer_queue_slot {
	window_buffer_queue_phase phase;
	window_buffer_queue_result result;
	window_buffer_queue_backing *backing;
	uint64_t lease, ticket, acquire_seq, revision;
	int error;
	bool cancelled, released;
};

struct window_buffer_queue {
	window_buffer_queue *retired_next;
	mutex lock;
	window_buffer_queue_layout layout;
	window_buffer_queue_account *account;
	window_buffer_queue_backing_ops backing_ops;
	void *backing_opaque;
	uint32_t owner_uid, output_index;
	uint64_t revision;
	window_buffer_queue_state state;
	bool destroying, destroyed;
	window_buffer_queue_slot slots[WINDOW_BUFFER_QUEUE_SLOT_COUNT];
};

static int window_buffer_queue_staging_alloc(void *opaque, const window_buffer_queue_layout *layout,
					     window_buffer_queue_backing **result)
{
	window_buffer_queue_backing *backing;
	window_staging *staging;
	int r;
	(void)opaque;
	if (!layout || !result)
		RET(EINVAL);
	*result = NULL;
	backing = zalloc(sizeof(*backing));
	staging = zalloc(sizeof(*staging));
	if (!backing || !staging) {
		free(backing), free(staging);
		RET(ENOMEM);
	}
	r = window_staging_alloc(layout->width, layout->height, layout->format, layout->map_size,
				 false, staging);
	if (r) {
		free(staging), free(backing);
		return r;
	}
	backing->data = staging->buffer, backing->size = staging->buffer_size;
	backing->map_size = staging->map_size, backing->stride = staging->stride;
	backing->private_data = staging;
	*result = backing;
	return 0;
}

static void window_buffer_queue_staging_release(void *opaque, window_buffer_queue_backing *backing)
{
	window_staging *staging;
	(void)opaque;
	if (!backing)
		return;
	staging = backing->private_data;
	if (staging)
		window_staging_free(staging), free(staging);
	free(backing);
}

static const window_buffer_queue_backing_ops window_buffer_queue_staging = {
    .alloc = window_buffer_queue_staging_alloc,
    .release = window_buffer_queue_staging_release,
};

const window_buffer_queue_backing_ops *window_buffer_queue_staging_ops(void)
{
	return &window_buffer_queue_staging;
}

static spinlock window_buffer_queue_id_lock = spinlock_initiator;
static uint64_t window_buffer_queue_next_id;

static int window_buffer_queue_id(uint64_t *result)
{
	uintn_t flags;
	if (!result)
		RET(EINVAL);
	flags = spinlock_lock_irqsave(&window_buffer_queue_id_lock);
	if (window_buffer_queue_next_id == INT64_MAX) {
		spinlock_unlock_irqrestore(&window_buffer_queue_id_lock, flags);
		RET(EOVERFLOW);
	}
	*result = ++window_buffer_queue_next_id;
	spinlock_unlock_irqrestore(&window_buffer_queue_id_lock, flags);
	return 0;
}

void window_buffer_queue_test_set_next_id(uint64_t next_id)
{
	uintn_t flags;
	if (next_id > INT64_MAX)
		return;
	flags = spinlock_lock_irqsave(&window_buffer_queue_id_lock);
	window_buffer_queue_next_id = next_id;
	spinlock_unlock_irqrestore(&window_buffer_queue_id_lock, flags);
}

uint64_t window_buffer_queue_test_get_next_id(void)
{
	uintn_t flags;
	uint64_t next_id;
	flags = spinlock_lock_irqsave(&window_buffer_queue_id_lock);
	next_id = window_buffer_queue_next_id;
	spinlock_unlock_irqrestore(&window_buffer_queue_id_lock, flags);
	return next_id;
}

void window_buffer_queue_test_set_revision(window_buffer_queue *q, uint64_t revision)
{
	if (!q || revision > INT64_MAX)
		return;
	(void)mutex_lock_uninterruptible(&q->lock);
	q->revision = revision;
	mutex_unlock(&q->lock);
}

void window_buffer_queue_limits_default(window_buffer_queue_limits *limits)
{
	if (!limits)
		return;
	*limits = (window_buffer_queue_limits){
	    .max_slot_bytes = WINDOW_BUFFER_QUEUE_DEFAULT_MAX_SLOT_BYTES,
	    .max_owner_bytes = WINDOW_BUFFER_QUEUE_DEFAULT_MAX_OWNER_BYTES,
	    .max_output_bytes = WINDOW_BUFFER_QUEUE_DEFAULT_MAX_OUTPUT_BYTES,
	    .max_global_bytes = WINDOW_BUFFER_QUEUE_DEFAULT_MAX_GLOBAL_BYTES,
	    .max_queues = WINDOW_BUFFER_QUEUE_DEFAULT_MAX_QUEUES,
	    .max_output_queues = WINDOW_BUFFER_QUEUE_DEFAULT_MAX_OUTPUT_QUEUES,
	};
}

static void window_buffer_queue_limits_fill(window_buffer_queue_limits *limits)
{
	window_buffer_queue_limits defaults;
	window_buffer_queue_limits_default(&defaults);
	if (!limits)
		return;
	if (!limits->max_slot_bytes)
		limits->max_slot_bytes = defaults.max_slot_bytes;
	if (!limits->max_owner_bytes)
		limits->max_owner_bytes = defaults.max_owner_bytes;
	if (!limits->max_output_bytes)
		limits->max_output_bytes = defaults.max_output_bytes;
	if (!limits->max_global_bytes)
		limits->max_global_bytes = defaults.max_global_bytes;
	if (!limits->max_queues)
		limits->max_queues = defaults.max_queues;
	if (!limits->max_output_queues)
		limits->max_output_queues = defaults.max_output_queues;
}

int window_buffer_queue_account_init(window_buffer_queue_account *account,
				     const window_buffer_queue_limits *limits)
{
	if (!account)
		RET(EINVAL);
	memzero(account, sizeof(*account));
	mutex_init(&account->lock, "window-buffer-account");
	if (limits)
		account->limits = *limits;
	window_buffer_queue_limits_fill(&account->limits);
	return 0;
}

window_buffer_queue_account *
window_buffer_queue_account_create(const window_buffer_queue_limits *limits)
{
	window_buffer_queue_account *account = zalloc(sizeof(*account));
	if (!account || window_buffer_queue_account_init(account, limits) != 0) {
		free(account);
		return NULL;
	}
	return account;
}

static window_buffer_queue_owner_charge *
window_buffer_queue_owner_locked(window_buffer_queue_account *account, uint32_t uid, bool create)
{
	window_buffer_queue_owner_charge *owner;
	for (owner = account->owners; owner; owner = owner->next)
		if (owner->uid == uid)
			return owner;
	if (!create)
		return NULL;
	owner = zalloc(sizeof(*owner));
	if (!owner)
		return NULL;
	owner->uid = uid, owner->next = account->owners, account->owners = owner;
	return owner;
}

static window_buffer_queue_output_charge *
window_buffer_queue_output_locked(window_buffer_queue_account *account, uint32_t index, bool create)
{
	window_buffer_queue_output_charge *output;
	for (output = account->outputs; output; output = output->next)
		if (output->index == index)
			return output;
	if (!create)
		return NULL;
	output = zalloc(sizeof(*output));
	if (!output)
		return NULL;
	output->index = index, output->next = account->outputs, account->outputs = output;
	return output;
}

static int window_buffer_queue_add_queue(window_buffer_queue_account *account, uint32_t output)
{
	window_buffer_queue_output_charge *fresh = NULL, *entry;
	int r = 0;
	if (!account)
		RET(EINVAL);
	fresh = zalloc(sizeof(*fresh));
	(void)mutex_lock_uninterruptible(&account->lock);
	entry = window_buffer_queue_output_locked(account, output, false);
	if (account->queue_objects >= account->limits.max_queues)
		r = ENOSPC;
	else if (entry && entry->queue_objects >= account->limits.max_output_queues)
		r = ENOSPC;
	else if (!entry) {
		if (!fresh)
			r = ENOMEM;
		else
			fresh->index = output, fresh->next = account->outputs,
			account->outputs = fresh, entry = fresh, fresh = NULL;
	}
	if (!r)
		account->queues++, account->queue_objects++, entry->queues++, entry->queue_objects++;
	mutex_unlock(&account->lock);
	free(fresh);
	return r;
}

static void window_buffer_queue_retire_account(window_buffer_queue *q)
{
	window_buffer_queue_output_charge **at, *gone = NULL;
	window_buffer_queue_account *account;
	uint32_t output;
	if (!q)
		return;
	account = q->account;
	output = q->output_index;
	if (!account)
		return;
	(void)mutex_lock_uninterruptible(&account->lock);
	if (account->queues)
		account->queues--;
	for (at = &account->outputs; *at; at = &(*at)->next)
		if ((*at)->index == output) {
			if ((*at)->queues)
				(*at)->queues--;
			if (!(*at)->queues && !(*at)->queue_objects && !(*at)->bytes)
				gone = *at, *at = (*at)->next;
			break;
		}
	q->retired_next = account->retired_queues;
	account->retired_queues = q;
	mutex_unlock(&account->lock);
	free(gone);
}

static void window_buffer_queue_uncharge(window_buffer_queue_account *account, uint32_t uid,
					 uint32_t output, size_t bytes);

static int window_buffer_queue_charge(window_buffer_queue_account *account, uint32_t uid,
				      uint32_t output, size_t bytes)
{
	window_buffer_queue_owner_charge *owner;
	window_buffer_queue_output_charge *out;
	if (!bytes)
		return 0;
	(void)mutex_lock_uninterruptible(&account->lock);
	owner = window_buffer_queue_owner_locked(account, uid, true);
	out = window_buffer_queue_output_locked(account, output, true);
	if (!owner || !out) {
		mutex_unlock(&account->lock);
		window_buffer_queue_uncharge(account, uid, output, 0);
		return ENOMEM;
	}
	if (bytes > account->limits.max_slot_bytes ||
	    owner->bytes > account->limits.max_owner_bytes ||
	    bytes > account->limits.max_owner_bytes - owner->bytes ||
	    out->bytes > account->limits.max_output_bytes ||
	    bytes > account->limits.max_output_bytes - out->bytes ||
	    account->global_bytes > account->limits.max_global_bytes ||
	    bytes > account->limits.max_global_bytes - account->global_bytes) {
		mutex_unlock(&account->lock);
		window_buffer_queue_uncharge(account, uid, output, 0);
		return ENOSPC;
	}
	owner->bytes += bytes, out->bytes += bytes, account->global_bytes += bytes;
	mutex_unlock(&account->lock);
	return 0;
}

static void window_buffer_queue_uncharge(window_buffer_queue_account *account, uint32_t uid,
					 uint32_t output, size_t bytes)
{
	window_buffer_queue_owner_charge **owner_at, *owner_gone = NULL;
	window_buffer_queue_output_charge **out_at, *out_gone = NULL;
	if (!account)
		return;
	(void)mutex_lock_uninterruptible(&account->lock);
	for (owner_at = &account->owners; *owner_at; owner_at = &(*owner_at)->next)
		if ((*owner_at)->uid == uid) {
			if (bytes) {
				if ((*owner_at)->bytes >= bytes)
					(*owner_at)->bytes -= bytes;
				else
					(*owner_at)->bytes = 0;
			}
			if (!(*owner_at)->bytes)
				owner_gone = *owner_at, *owner_at = (*owner_at)->next;
			break;
		}
	for (out_at = &account->outputs; *out_at; out_at = &(*out_at)->next)
		if ((*out_at)->index == output) {
			if (bytes) {
				if ((*out_at)->bytes >= bytes)
					(*out_at)->bytes -= bytes;
				else
					(*out_at)->bytes = 0;
			}
			if (!(*out_at)->bytes && !(*out_at)->queues && !(*out_at)->queue_objects)
				out_gone = *out_at, *out_at = (*out_at)->next;
			break;
		}
	if (bytes) {
		if (account->global_bytes >= bytes)
			account->global_bytes -= bytes;
		else
			account->global_bytes = 0;
	}
	mutex_unlock(&account->lock);
	free(owner_gone), free(out_gone);
}

int window_buffer_queue_account_destroy(window_buffer_queue_account *account)
{
	window_buffer_queue_owner_charge *owners;
	window_buffer_queue_output_charge *outputs;
	window_buffer_queue *retired;
	if (!account)
		RET(EINVAL);
	(void)mutex_lock_uninterruptible(&account->lock);
	if (account->queues || account->global_bytes || account->owners) {
		mutex_unlock(&account->lock);
		RET(EBUSY);
	}
	outputs = account->outputs, account->outputs = NULL;
	owners = account->owners, account->owners = NULL;
	retired = account->retired_queues, account->retired_queues = NULL;
	mutex_unlock(&account->lock);
	while (outputs) {
		window_buffer_queue_output_charge *next = outputs->next;
		free(outputs), outputs = next;
	}
	while (owners) {
		window_buffer_queue_owner_charge *next = owners->next;
		free(owners), owners = next;
	}
	while (retired) {
		window_buffer_queue *next = retired->retired_next;
		free(retired);
		retired = next;
	}
	return 0;
}

void window_buffer_queue_account_usage(window_buffer_queue_account *account, size_t *owner_bytes,
				       size_t *output_bytes, size_t *global_bytes, unsigned *queues)
{
	if (!account)
		return;
	(void)mutex_lock_uninterruptible(&account->lock);
	if (owner_bytes) {
		*owner_bytes = 0;
		for (window_buffer_queue_owner_charge *o = account->owners; o; o = o->next)
			if (o->bytes > *owner_bytes)
				*owner_bytes = o->bytes;
	}
	if (output_bytes) {
		*output_bytes = 0;
		for (window_buffer_queue_output_charge *o = account->outputs; o; o = o->next)
			if (o->bytes > *output_bytes)
				*output_bytes = o->bytes;
	}
	if (global_bytes)
		*global_bytes = account->global_bytes;
	if (queues)
		*queues = account->queues;
	mutex_unlock(&account->lock);
}

static int window_buffer_queue_layout_validate(window_buffer_queue_layout *layout, size_t max_slot)
{
	size_t bytes, required;
	if (!layout || !layout->width || !layout->height || !layout->epoch)
		RET(EINVAL);
	bytes = color_format_bytes(layout->format);
	if (!bytes || layout->width > SIZE_MAX / bytes)
		RET(EOVERFLOW);
	if (layout->stride < layout->width * bytes)
		RET(EINVAL);
	if (layout->height > SIZE_MAX / layout->stride)
		RET(EOVERFLOW);
	required = layout->height * layout->stride;
	if (required > SIZE_MAX - (PAGE_SIZE - 1U))
		RET(EOVERFLOW);
	if (!layout->map_size)
		layout->map_size = round_up(required, PAGE_SIZE);
	if (layout->map_size < required || layout->map_size % PAGE_SIZE)
		RET(EINVAL);
	if (layout->map_size > max_slot)
		RET(ENOSPC);
	layout->buffer_size = required;
	return 0;
}

int window_buffer_queue_create(const window_buffer_queue_config *config,
			       window_buffer_queue **result)
{
	window_buffer_queue *q;
	int r;
	if (result)
		*result = NULL;
	if (!config || !result || !config->account || !config->backing_ops ||
	    !config->backing_ops->alloc || !config->backing_ops->release)
		RET(EINVAL);
	window_buffer_queue_layout layout = config->layout;
	r = window_buffer_queue_layout_validate(&layout,
							 config->account->limits.max_slot_bytes);
	if (r != 0)
		return r;
	q = zalloc(sizeof(*q));
	if (!q)
		RET(ENOMEM);
	mutex_init(&q->lock, "window-buffer-queue");
	q->layout = layout, q->account = config->account, q->owner_uid = config->owner_uid;
	q->output_index = config->output_index, q->revision = 1;
	q->backing_ops = *config->backing_ops, q->backing_opaque = config->backing_opaque;
	for (unsigned i = 0; i < ARRAY_SIZE(q->slots); i++)
		q->slots[i].phase = WINDOW_BUFFER_QUEUE_FREE;
	r = window_buffer_queue_add_queue(q->account, q->output_index);
	if (r != 0) {
		free(q);
		return r;
	}
	*result = q;
	return 0;
}

static void window_buffer_queue_backing_release(window_buffer_queue_backing *backing)
{
	if (!backing)
		return;
	window_buffer_queue_uncharge(backing->account, backing->owner_uid, backing->output_index,
				     backing->charge);
	backing->release(backing->private_data ? backing->private_data : backing->opaque, backing);
}

void window_buffer_queue_backing_get(window_buffer_queue_backing *backing)
{
	if (backing)
		__atomic_add_fetch(&backing->refs, 1U, __ATOMIC_RELAXED);
}

void window_buffer_queue_backing_put(window_buffer_queue_backing *backing)
{
	if (backing && !__atomic_sub_fetch(&backing->refs, 1U, __ATOMIC_ACQ_REL))
		window_buffer_queue_backing_release(backing);
}

void *window_buffer_queue_backing_data(window_buffer_queue_backing *backing)
{
	return backing ? backing->data : NULL;
}

static void window_buffer_queue_slot_reset(window_buffer_queue_slot *slot)
{
	window_buffer_queue_backing *backing = slot->backing;
	*slot = (window_buffer_queue_slot){.phase = WINDOW_BUFFER_QUEUE_FREE};
	if (backing)
		window_buffer_queue_backing_put(backing);
}

static int window_buffer_queue_revision(window_buffer_queue *q)
{
	if (q->revision >= INT64_MAX)
		return EOVERFLOW;
	q->revision++;
	return 0;
}

int window_buffer_queue_dequeue(window_buffer_queue *q, uint64_t epoch, uint32_t *slot,
				uint64_t *lease, window_buffer_queue_backing **backing)
{
	window_buffer_queue_slot *entry = NULL;
	window_buffer_queue_backing *new_backing = NULL;
	uint64_t new_lease;
	int r;
	if (!q || !slot || !lease || !backing)
		RET(EINVAL);
	*backing = NULL;
	(void)mutex_lock_uninterruptible(&q->lock);
	if (q->state == WINDOW_BUFFER_QUEUE_STATE_RETIRED)
		r = ENODEV;
	else if (epoch != q->layout.epoch)
		r = ESTALE;
	else if (q->slots[0].phase == WINDOW_BUFFER_QUEUE_DEQUEUED ||
		 q->slots[1].phase == WINDOW_BUFFER_QUEUE_DEQUEUED ||
		 q->slots[0].phase == WINDOW_BUFFER_QUEUE_ALLOCATING ||
		 q->slots[1].phase == WINDOW_BUFFER_QUEUE_ALLOCATING)
		r = EAGAIN;
	else {
		for (unsigned i = 0; i < ARRAY_SIZE(q->slots); i++)
			if (q->slots[i].phase == WINDOW_BUFFER_QUEUE_FREE) {
				entry = &q->slots[i];
				break;
			}
		if (!entry)
			r = EAGAIN;
		else {
			r = window_buffer_queue_id(&new_lease);
			if (r != 0)
				goto unlock;
			r = window_buffer_queue_revision(q);
			if (r != 0)
				goto unlock;
			entry->phase = WINDOW_BUFFER_QUEUE_ALLOCATING, entry->lease = new_lease;
		}
	}
	unlock:
	mutex_unlock(&q->lock);
	if (r)
		return r;
	r = window_buffer_queue_charge(q->account, q->owner_uid, q->output_index,
					       q->layout.map_size);
	if (r != 0)
		goto fail;
	r = q->backing_ops.alloc(q->backing_opaque, &q->layout, &new_backing);
	if (r != 0)
		goto uncharge;
	if (!new_backing) {
		r = EINVAL;
		goto uncharge;
	}
	new_backing->refs = 1, new_backing->account = q->account,
	new_backing->owner_uid = q->owner_uid;
	new_backing->output_index = q->output_index, new_backing->charge = q->layout.map_size;
	new_backing->release = q->backing_ops.release;
	if (!new_backing->private_data)
		new_backing->private_data = q->backing_opaque;
	if (!new_backing->data || new_backing->size < q->layout.buffer_size ||
	    new_backing->map_size < q->layout.map_size) {
		r = EINVAL;
		goto invalid;
	}
	(void)mutex_lock_uninterruptible(&q->lock);
	if (q->state == WINDOW_BUFFER_QUEUE_STATE_RETIRED ||
	    entry->phase != WINDOW_BUFFER_QUEUE_ALLOCATING) {
		mutex_unlock(&q->lock);
		r = ENODEV;
		goto invalid;
	}
	r = window_buffer_queue_revision(q);
	if (r != 0) {
		mutex_unlock(&q->lock);
		goto invalid;
	}
	entry->backing = new_backing, entry->phase = WINDOW_BUFFER_QUEUE_DEQUEUED;
	window_buffer_queue_backing_get(new_backing);
	*slot = (uint32_t)(entry - q->slots), *lease = entry->lease, *backing = new_backing;
	mutex_unlock(&q->lock);
	return 0;
invalid:
	if (new_backing) {
		window_buffer_queue_backing_put(new_backing);
		new_backing = NULL;
	}
	goto fail;
uncharge:
	window_buffer_queue_uncharge(q->account, q->owner_uid, q->output_index, q->layout.map_size);
fail:
	(void)mutex_lock_uninterruptible(&q->lock);
	if (entry && entry->phase == WINDOW_BUFFER_QUEUE_ALLOCATING)
		window_buffer_queue_slot_reset(entry);
	mutex_unlock(&q->lock);
	return r;
}

static int window_buffer_queue_check_lease(window_buffer_queue *q, uint64_t epoch, uint32_t slot,
					   uint64_t lease, window_buffer_queue_slot **result)
{
	if (!q || !result)
		return EINVAL;
	if (epoch != q->layout.epoch)
		return ESTALE;
	if (slot >= ARRAY_SIZE(q->slots))
		return EINVAL;
	*result = &q->slots[slot];
	if (!lease || (*result)->lease != lease)
		return ESTALE;
	return 0;
}

int window_buffer_queue_queue(window_buffer_queue *q, uint64_t epoch, uint32_t slot, uint64_t lease,
			      uint64_t acquire_seq, uint64_t *ticket)
{
	window_buffer_queue_slot *entry;
	int r;
	if (ticket)
		*ticket = 0;
	if (!q || !ticket)
		RET(EINVAL);
	(void)mutex_lock_uninterruptible(&q->lock);
	if (q->state == WINDOW_BUFFER_QUEUE_STATE_RETIRED)
		r = ENODEV;
	else {
		r = window_buffer_queue_check_lease(q, epoch, slot, lease, &entry);
		if (r != 0)
			goto queue_unlock;
		if (entry->phase != WINDOW_BUFFER_QUEUE_DEQUEUED)
			r = EBUSY;
		else {
			r = window_buffer_queue_id(ticket);
			if (r != 0)
				goto queue_unlock;
			r = window_buffer_queue_revision(q);
			if (r != 0)
				goto queue_unlock;
			entry->ticket = *ticket, entry->acquire_seq = acquire_seq;
			entry->result = WINDOW_BUFFER_QUEUE_RESULT_PENDING;
			entry->phase = WINDOW_BUFFER_QUEUE_QUEUED;
			entry->revision = q->revision;
		}
	}
	queue_unlock:
	mutex_unlock(&q->lock);
	return r;
}

int window_buffer_queue_cancel(window_buffer_queue *q, uint64_t epoch, uint32_t slot,
			       uint64_t lease, uint64_t acquire_seq, uint64_t *ticket)
{
	window_buffer_queue_slot *entry;
	window_buffer_queue_backing *backing = NULL;
	int r;
	if (ticket)
		*ticket = 0;
	if (!q || !ticket)
		RET(EINVAL);
	(void)mutex_lock_uninterruptible(&q->lock);
	if (q->state == WINDOW_BUFFER_QUEUE_STATE_RETIRED)
		r = ENODEV;
	else {
		r = window_buffer_queue_check_lease(q, epoch, slot, lease, &entry);
		if (r != 0)
			goto cancel_unlock;
		if (entry->phase != WINDOW_BUFFER_QUEUE_DEQUEUED)
			r = EBUSY;
		else if (!acquire_seq) {
			r = window_buffer_queue_revision(q);
			if (r == 0) {
				backing = entry->backing;
				*entry = (window_buffer_queue_slot){.phase = WINDOW_BUFFER_QUEUE_FREE};
			}
		} else {
			r = window_buffer_queue_id(ticket);
			if (r != 0)
				goto cancel_unlock;
			r = window_buffer_queue_revision(q);
			if (r != 0)
				goto cancel_unlock;
			entry->ticket = *ticket, entry->acquire_seq = acquire_seq,
			entry->cancelled = true;
			entry->result = WINDOW_BUFFER_QUEUE_RESULT_PENDING;
			entry->phase = WINDOW_BUFFER_QUEUE_QUEUED;
			entry->revision = q->revision;
		}
	}
	cancel_unlock:
	mutex_unlock(&q->lock);
	if (backing)
		window_buffer_queue_backing_put(backing);
	return r;
}

int window_buffer_queue_read_begin(window_buffer_queue *q, uint64_t epoch, uint32_t *slot,
				   uint64_t *ticket, window_buffer_queue_backing **backing)
{
	window_buffer_queue_slot *entry = NULL;
	if (!q || !slot || !ticket || !backing)
		RET(EINVAL);
	*backing = NULL;
	(void)mutex_lock_uninterruptible(&q->lock);
	if (epoch != q->layout.epoch) {
		mutex_unlock(&q->lock);
		RET(ESTALE);
	}
	if (q->state == WINDOW_BUFFER_QUEUE_STATE_RETIRED) {
		mutex_unlock(&q->lock);
		RET(ENODEV);
	}
	for (unsigned i = 0; i < ARRAY_SIZE(q->slots); i++)
		if (q->slots[i].phase == WINDOW_BUFFER_QUEUE_READING) {
			mutex_unlock(&q->lock);
			RET(EAGAIN);
		}
	for (unsigned i = 0; i < ARRAY_SIZE(q->slots); i++)
		if (q->slots[i].phase == WINDOW_BUFFER_QUEUE_QUEUED &&
		    (!entry || q->slots[i].ticket < entry->ticket))
			entry = &q->slots[i];
	if (!entry) {
		mutex_unlock(&q->lock);
		RET(q->state == WINDOW_BUFFER_QUEUE_STATE_RETIRED ? ENODEV : EAGAIN);
	}
	if (window_buffer_queue_revision(q) != 0) {
		mutex_unlock(&q->lock);
		RET(EOVERFLOW);
	}
	entry->phase = WINDOW_BUFFER_QUEUE_READING;
	entry->revision = q->revision;
	window_buffer_queue_backing_get(entry->backing);
	*slot = (uint32_t)(entry - q->slots), *ticket = entry->ticket, *backing = entry->backing;
	mutex_unlock(&q->lock);
	return 0;
}

int window_buffer_queue_copy_complete(window_buffer_queue *q, uint64_t epoch, uint32_t slot,
				      uint64_t ticket, int error)
{
	window_buffer_queue_slot *entry;
	int r;
	if (!q || error < 0)
		RET(EINVAL);
	(void)mutex_lock_uninterruptible(&q->lock);
	if (epoch != q->layout.epoch)
		r = ESTALE;
	else if (slot >= ARRAY_SIZE(q->slots))
		r = EINVAL;
	else {
		entry = &q->slots[slot];
		if (entry->ticket != ticket || !ticket)
			r = ESTALE;
		else if (entry->phase != WINDOW_BUFFER_QUEUE_READING)
			r = EBUSY;
		else {
			r = window_buffer_queue_revision(q);
			if (r == 0) {
				entry->error = entry->cancelled ? 0 : error;
				entry->result = entry->cancelled ? WINDOW_BUFFER_QUEUE_RESULT_CANCELLED
						: error		 ? WINDOW_BUFFER_QUEUE_RESULT_FAILED
							 : WINDOW_BUFFER_QUEUE_RESULT_LATCHED;
				entry->released = true;
				entry->phase = WINDOW_BUFFER_QUEUE_DONE;
				entry->revision = q->revision;
			}
		}
	}
	mutex_unlock(&q->lock);
	return r;
}

int window_buffer_queue_ack(window_buffer_queue *q, uint64_t epoch, uint32_t slot, uint64_t ticket)
{
	window_buffer_queue_slot *entry;
	window_buffer_queue_backing *backing = NULL;
	int r;
	if (!q || !ticket)
		RET(EINVAL);
	(void)mutex_lock_uninterruptible(&q->lock);
	if (epoch != q->layout.epoch)
		r = ESTALE;
	else if (slot >= ARRAY_SIZE(q->slots))
		r = EINVAL;
	else {
		entry = &q->slots[slot];
		if (entry->ticket != ticket)
			r = ESTALE;
		else if (entry->phase != WINDOW_BUFFER_QUEUE_DONE || !entry->released)
			r = EAGAIN;
		else {
			r = window_buffer_queue_revision(q);
			if (r == 0) {
				backing = entry->backing;
				*entry = (window_buffer_queue_slot){
					.phase = q->state == WINDOW_BUFFER_QUEUE_STATE_RETIRED ?
						WINDOW_BUFFER_QUEUE_RETIRED : WINDOW_BUFFER_QUEUE_FREE};
			}
		}
	}
	mutex_unlock(&q->lock);
	if (backing)
		window_buffer_queue_backing_put(backing);
	return r;
}

int window_buffer_queue_slot_info(window_buffer_queue *q, uint64_t epoch, uint32_t slot,
				  window_buffer_queue_slot_state *info)
{
	window_buffer_queue_slot *entry;
	if (!q || !info)
		RET(EINVAL);
	(void)mutex_lock_uninterruptible(&q->lock);
	if (epoch != q->layout.epoch) {
		mutex_unlock(&q->lock);
		RET(ESTALE);
	}
	if (slot >= ARRAY_SIZE(q->slots)) {
		mutex_unlock(&q->lock);
		RET(EINVAL);
	}
	entry = &q->slots[slot];
	*info = (window_buffer_queue_slot_state){
	    .phase = entry->phase,
	    .result = entry->result,
	    .lease = entry->lease,
	    .ticket = entry->ticket,
	    .acquire_seq = entry->acquire_seq,
	    .revision = entry->revision,
	    .error = entry->error,
	    .cancelled = entry->cancelled,
	    .released = entry->released,
	};
	mutex_unlock(&q->lock);
	return 0;
}

int window_buffer_queue_close(window_buffer_queue *q)
{
	window_buffer_queue_backing *release[ARRAY_SIZE(q->slots)] = {0};
	int r;
	if (!q)
		RET(EINVAL);
	(void)mutex_lock_uninterruptible(&q->lock);
	if (q->state == WINDOW_BUFFER_QUEUE_STATE_RETIRED) {
		mutex_unlock(&q->lock);
		return 0;
	}
	r = window_buffer_queue_revision(q);
	q->state = WINDOW_BUFFER_QUEUE_STATE_RETIRED;
	for (unsigned i = 0; i < ARRAY_SIZE(q->slots); i++) {
		window_buffer_queue_slot *entry = &q->slots[i];
		if (entry->phase == WINDOW_BUFFER_QUEUE_DEQUEUED && !entry->acquire_seq) {
			release[i] = entry->backing;
			*entry = (window_buffer_queue_slot){.phase = WINDOW_BUFFER_QUEUE_RETIRED};
		} else if (entry->phase == WINDOW_BUFFER_QUEUE_DEQUEUED && entry->acquire_seq) {
			int id_r = window_buffer_queue_id(&entry->ticket);
			if (!id_r) {
				entry->phase = WINDOW_BUFFER_QUEUE_QUEUED;
				entry->cancelled = true;
				entry->result = WINDOW_BUFFER_QUEUE_RESULT_PENDING;
			} else
				r = id_r;
		} else if (entry->phase == WINDOW_BUFFER_QUEUE_QUEUED && !entry->acquire_seq) {
			release[i] = entry->backing;
			*entry = (window_buffer_queue_slot){.phase = WINDOW_BUFFER_QUEUE_RETIRED};
		} else if (entry->phase == WINDOW_BUFFER_QUEUE_QUEUED)
			entry->cancelled = true;
		else if (entry->phase == WINDOW_BUFFER_QUEUE_READING)
			entry->cancelled = true;
		else if (entry->phase == WINDOW_BUFFER_QUEUE_ALLOCATING)
			entry->phase = WINDOW_BUFFER_QUEUE_RETIRED;
	}
	mutex_unlock(&q->lock);
	for (unsigned i = 0; i < ARRAY_SIZE(release); i++)
		window_buffer_queue_backing_put(release[i]);
	return r;
}

int window_buffer_queue_consumer_detach(window_buffer_queue *q, bool acquire_quiesced)
{
	window_buffer_queue_backing *release[ARRAY_SIZE(q->slots)] = {0};
	window_buffer_queue_backing *release_consumer[ARRAY_SIZE(q->slots)] = {0};
	int r = 0;
	if (!q)
		RET(EINVAL);
	(void)mutex_lock_uninterruptible(&q->lock);
	if (q->state != WINDOW_BUFFER_QUEUE_STATE_RETIRED) {
		mutex_unlock(&q->lock);
		RET(EBUSY);
	}
	for (unsigned i = 0; i < ARRAY_SIZE(q->slots); i++) {
		window_buffer_queue_slot *entry = &q->slots[i];
		if ((entry->phase == WINDOW_BUFFER_QUEUE_DEQUEUED ||
		     entry->phase == WINDOW_BUFFER_QUEUE_ALLOCATING) && acquire_quiesced) {
			release[i] = entry->backing;
			*entry = (window_buffer_queue_slot){.phase = WINDOW_BUFFER_QUEUE_RETIRED};
		} else if (entry->phase == WINDOW_BUFFER_QUEUE_QUEUED &&
		    (acquire_quiesced || !entry->acquire_seq)) {
			release[i] = entry->backing;
			*entry = (window_buffer_queue_slot){.phase = WINDOW_BUFFER_QUEUE_RETIRED};
		} else if (entry->phase == WINDOW_BUFFER_QUEUE_READING && acquire_quiesced) {
			/* The detached consumer has relinquished its read reference. */
			release_consumer[i] = entry->backing;
			release[i] = entry->backing;
			*entry = (window_buffer_queue_slot){.phase = WINDOW_BUFFER_QUEUE_RETIRED};
		} else if (entry->phase == WINDOW_BUFFER_QUEUE_DONE && entry->released) {
			release[i] = entry->backing;
			*entry = (window_buffer_queue_slot){.phase = WINDOW_BUFFER_QUEUE_RETIRED};
		} else if (entry->phase != WINDOW_BUFFER_QUEUE_FREE &&
			   entry->phase != WINDOW_BUFFER_QUEUE_RETIRED) {
			r = EBUSY;
		}
	}
	mutex_unlock(&q->lock);
	for (unsigned i = 0; i < ARRAY_SIZE(release); i++) {
		window_buffer_queue_backing_put(release_consumer[i]);
		window_buffer_queue_backing_put(release[i]);
	}
	return r;
}

int window_buffer_queue_destroy(window_buffer_queue *q)
{
	int r;
	if (!q)
		RET(EINVAL);
	(void)mutex_lock_uninterruptible(&q->lock);
	if (q->destroying || q->destroyed) {
		mutex_unlock(&q->lock);
		RET(ENOENT);
	}
	q->destroying = true;
	mutex_unlock(&q->lock);
	r = window_buffer_queue_close(q);
	if (r != 0) {
		(void)mutex_lock_uninterruptible(&q->lock);
		q->destroying = false;
		mutex_unlock(&q->lock);
		return r;
	}
	r = window_buffer_queue_consumer_detach(q, false);
	if (r != 0) {
		(void)mutex_lock_uninterruptible(&q->lock);
		q->destroying = false;
		mutex_unlock(&q->lock);
		return r;
	}
	(void)mutex_lock_uninterruptible(&q->lock);
	for (unsigned i = 0; i < ARRAY_SIZE(q->slots); i++)
		if (q->slots[i].phase != WINDOW_BUFFER_QUEUE_FREE &&
		    q->slots[i].phase != WINDOW_BUFFER_QUEUE_RETIRED) {
			mutex_unlock(&q->lock);
			(void)mutex_lock_uninterruptible(&q->lock);
			q->destroying = false;
			mutex_unlock(&q->lock);
			RET(EBUSY);
		}
	mutex_unlock(&q->lock);
	(void)mutex_lock_uninterruptible(&q->lock);
	q->destroyed = true;
	q->destroying = false;
	mutex_unlock(&q->lock);
	window_buffer_queue_retire_account(q);
	return 0;
}
