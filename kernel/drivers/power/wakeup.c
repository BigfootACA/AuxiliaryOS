/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "wakeup"
#include <defines.h>
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <kernel/core/log.h>
#include <kernel/core/spinlock.h>
#include <kernel/power/wakeup.h>
#include <kernel/task/ktimer.h>
#include <kernel/time/timer.h>
#include "suspend-private.h"

struct wake_source {
	bool registered;
	bool active;
	uint64_t holds;
	/* Effective state, counted in wake_irq_count and wake_armed_count. */
	bool irq;
	bool armed;
	/* The driver's request, kept while suspend_wake_irq_enabled() is false. */
	bool irq_wanted;
	bool arm_wanted;
	uint64_t irq_event;
	char name[WAKE_TAG_MAX + 1U];
};

typedef struct wake_lease {
	bool active;
	bool reserved;
	uint64_t id;
	uint64_t owner;
	uint64_t deadline;
	uint64_t generation;
	char tag[WAKE_TAG_MAX + 1U];
} wake_lease;

typedef struct wake_timer_slot {
	ktimer timer;
	uint64_t token;
	uint64_t due;
	bool in_use;
	bool running;
} wake_timer_slot;

spinlock wake_lock = spinlock_initiator;
static wake_source wake_sources[WAKE_SOURCE_LIMIT];
static wake_lease wake_leases[WAKE_LEASE_LIMIT];
static unsigned wake_sources_used;
static unsigned wake_leases_used;
static uint64_t wake_active_value;
static uint64_t wake_next_id = 1;
uint64_t wake_epoch_value;
unsigned wake_irq_count,wake_armed_count;
static uint64_t wake_timer_sequence;
#define WAKE_TIMER_SLOTS 4U

#if defined(CONFIG_SELFTEST)
static bool wake_test_clock_enabled;
static uint64_t wake_test_clock_value;
static void(*wake_test_timer_reschedule_hook)(void);
static void(*wake_test_relax_hook)(wake_source*);
#endif

static void wake_timer_fn(ktimer *timer);
static wake_timer_slot wake_timer_slots[WAKE_TIMER_SLOTS] = {
	{ .timer = ktimer_initiator(wake_timer_fn) },
	{ .timer = ktimer_initiator(wake_timer_fn) },
	{ .timer = ktimer_initiator(wake_timer_fn) },
	{ .timer = ktimer_initiator(wake_timer_fn) },
};
static wake_timer_slot *wake_timer_active;

static uint64_t wake_now(void)
{
#if defined(CONFIG_SELFTEST)
	if (__atomic_load_n(&wake_test_clock_enabled, __ATOMIC_ACQUIRE))
		return __atomic_load_n(&wake_test_clock_value, __ATOMIC_ACQUIRE);
#endif
	return timer_read_milliseconds();
}

static bool wake_tag_valid(const char *tag)
{
	size_t length;

	if (!tag)
		return false;
	length = strnlen(tag, WAKE_TAG_MAX + 1U);
	if (!length || length > WAKE_TAG_MAX)
		return false;
	for (size_t i = 0; i < length; i++) {
		char c = tag[i];
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
			(c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-'))
			return false;
	}
	return true;
}

static int wake_epoch_advance_locked(void)
{
	if (wake_epoch_value == UINT64_MAX)
		return EOVERFLOW;
	wake_epoch_value++;
	return 0;
}

static uint64_t wake_next_deadline_locked(void)
{
	uint64_t due = UINT64_MAX;

	for (unsigned i = 0; i < WAKE_LEASE_LIMIT; i++) {
		wake_lease *lease = &wake_leases[i];
		if (lease->active && lease->deadline < due)
			due = lease->deadline;
	}
	return due;
}

static bool wake_expire_due_locked(uint64_t now)
{
	bool changed = false;

	for (unsigned i = 0; i < WAKE_LEASE_LIMIT; i++) {
		wake_lease *lease = &wake_leases[i];
		if (!lease->active || lease->deadline > now)
			continue;
		lease->active = false;
		lease->generation++;
		wake_leases_used--;
		wake_active_value--;
		changed = true;
	}
	if (changed) {
		wake_timer_sequence++;
		suspend_changed_locked(SUSPEND_NONE);
	}
	return changed;
}

uint64_t wake_active_locked(void)
{
	wake_expire_due_locked(wake_now());
	return wake_active_value;
}

/* Timer arm and disarm stay synchronized with slot publication. */
static void wake_timer_reschedule(void)
{
	wake_timer_slot *old, *next = NULL;
	uint64_t due;
	bool test_clock = false;

#if defined(CONFIG_SELFTEST)
	test_clock = __atomic_load_n(&wake_test_clock_enabled, __ATOMIC_ACQUIRE);
#endif
	uintn_t flags = spinlock_lock_irqsave(&wake_lock);

	old = wake_timer_active;
	due = wake_next_deadline_locked();
	if (due == UINT64_MAX) {
		wake_timer_active = NULL;
		if (old && !old->running) {
			(void)ktimer_disarm(&old->timer);
			old->in_use = false;
		}
	} else {
		for (unsigned i = 0; i < WAKE_TIMER_SLOTS; i++) {
			wake_timer_slot *slot = &wake_timer_slots[i];
			if (!slot->in_use && !slot->running) {
				next = slot;
				break;
			}
		}
		/* A non-running timer can be re-armed in place. */
		if (!next && old && !old->running)
			next = old;
		if (next) {
			next->token = wake_timer_sequence;
			next->due = due;
			next->in_use = true;
			wake_timer_active = next;
		}
		if (old && old != next && !old->running) {
			(void)ktimer_disarm(&old->timer);
			old->in_use = false;
		}
	}
	if (next && !test_clock)
		ktimer_arm(&next->timer, due);
	spinlock_unlock_irqrestore(&wake_lock, flags);

	#if defined(CONFIG_SELFTEST)
	if (old && old != next && wake_test_timer_reschedule_hook)
		wake_test_timer_reschedule_hook();
	#endif
	if (old && old != next) {
		flags = spinlock_lock_irqsave(&wake_lock);
		if (!old->running && wake_timer_active != old)
			old->in_use = false;
		spinlock_unlock_irqrestore(&wake_lock, flags);
	}
}

static void wake_expire_at(uint64_t now, uint64_t token)
{
	bool changed;
	uintn_t flags = spinlock_lock_irqsave(&wake_lock);
	if (token != wake_timer_sequence) {
		spinlock_unlock_irqrestore(&wake_lock, flags);
		return;
	}
	changed = wake_expire_due_locked(now);
	spinlock_unlock_irqrestore(&wake_lock, flags);
	if (changed)
		wake_timer_reschedule();
}

static void wake_timer_fn(ktimer *timer)
{
	wake_timer_slot *slot = container_of(timer, wake_timer_slot, timer);
	uint64_t token, now;
	bool valid;
	uintn_t flags = spinlock_lock_irqsave(&wake_lock);
	slot->running = true;
	token = slot->token;
	now = wake_now();
	valid = slot->in_use && wake_timer_active == slot &&
		token == wake_timer_sequence && now >= slot->due;
	spinlock_unlock_irqrestore(&wake_lock, flags);
	if (valid)
		wake_expire_at(now, token);
	wake_timer_reschedule();
	flags = spinlock_lock_irqsave(&wake_lock);
	slot->running = false;
	if (wake_timer_active != slot)
		slot->in_use = false;
	spinlock_unlock_irqrestore(&wake_lock, flags);
}

int wake_source_register(const char *name, wake_source **out)
{
	wake_source *source = NULL;
	uintn_t flags;

	if (!out || !wake_tag_valid(name))
		return EINVAL;
	*out = NULL;
	flags = spinlock_lock_irqsave(&wake_lock);
	for (unsigned i = 0; i < WAKE_SOURCE_LIMIT; i++) {
		if (!wake_sources[i].registered) {
			source = &wake_sources[i];
			break;
		}
	}
	if (!source) {
		spinlock_unlock_irqrestore(&wake_lock, flags);
		return ENOSPC;
	}
	memzero(source, sizeof(*source));
	source->registered = true;
	strlcpy(source->name, name, sizeof(source->name));
	wake_sources_used++;
	spinlock_unlock_irqrestore(&wake_lock, flags);
	*out = source;
	return 0;
}

int wake_source_unregister(wake_source *source)
{
	uintn_t flags;

	if (!source)
		return EINVAL;
	flags = spinlock_lock_irqsave(&wake_lock);
	if (!source->registered) {
		spinlock_unlock_irqrestore(&wake_lock, flags);
		return EINVAL;
	}
	wake_epoch_advance_locked();
	if (source->active) {
		source->active = false;
		source->holds = 0;
		wake_active_value--;
	}
	if (source->armed)
		wake_armed_count--;
	if (source->irq)
		wake_irq_count--;
	source->registered = false;
	wake_sources_used--;
	suspend_changed_locked(source->irq && !wake_irq_count ? SUSPEND_SOURCE_LOST : SUSPEND_NONE);
	spinlock_unlock_irqrestore(&wake_lock, flags);
	return 0;
}

int wake_source_hold(wake_source *source)
{
	int result;
	uintn_t flags;

	if (!source)
		return EINVAL;
	flags = spinlock_lock_irqsave(&wake_lock);
	if (!source->registered) {
		spinlock_unlock_irqrestore(&wake_lock, flags);
		return ENOENT;
	}
	if (source->holds) {
		spinlock_unlock_irqrestore(&wake_lock, flags);
		return EALREADY;
	}
	result = wake_epoch_advance_locked();
	if (result) {
		spinlock_unlock_irqrestore(&wake_lock, flags);
		return result;
	}
	source->active = true;
	source->holds = 1;
	wake_active_value++;
	suspend_changed_locked(SUSPEND_HELD);
	spinlock_unlock_irqrestore(&wake_lock, flags);
	return 0;
}

int wake_source_event(wake_source *source)
{
	int result;
	uintn_t flags;

	if (!source)
		return EINVAL;
	flags = spinlock_lock_irqsave(&wake_lock);
	if (!source->registered) {
		spinlock_unlock_irqrestore(&wake_lock, flags);
		return ENOENT;
	}
	if (source->holds == UINT64_MAX) {
		spinlock_unlock_irqrestore(&wake_lock, flags);
		return EOVERFLOW;
	}
	result = wake_epoch_advance_locked();
	if (result) {
		spinlock_unlock_irqrestore(&wake_lock, flags);
		return result;
	}
	source->holds++;
	if (!source->active) {
		source->active = true;
		wake_active_value++;
	}
	suspend_changed_locked(SUSPEND_HELD);
	spinlock_unlock_irqrestore(&wake_lock, flags);
	return 0;
}

int wake_source_relax(wake_source *source)
{
	uintn_t flags;
#if defined(CONFIG_SELFTEST)
	void(*hook)(wake_source*)=NULL;
#endif

	if (!source)
		return EINVAL;
	flags = spinlock_lock_irqsave(&wake_lock);
	if (!source->registered) {
		spinlock_unlock_irqrestore(&wake_lock, flags);
		return ENOENT;
	}
	if (!source->holds) {
		spinlock_unlock_irqrestore(&wake_lock, flags);
		return EALREADY;
	}
#if defined(CONFIG_SELFTEST)
	hook=wake_test_relax_hook;
	if (hook) {
		spinlock_unlock_irqrestore(&wake_lock, flags);
		hook(source);
		flags=spinlock_lock_irqsave(&wake_lock);
		if (!source->registered) {
			spinlock_unlock_irqrestore(&wake_lock, flags);
			return ENOENT;
		}
	}
#endif
	source->holds--;
	if (!source->holds) {
		source->active = false;
		wake_active_value--;
		suspend_changed_locked(SUSPEND_NONE);
	}
	spinlock_unlock_irqrestore(&wake_lock, flags);
	return 0;
}

/*
 * Make one source's effective IRQ state follow its request while wake IRQs
 * are enabled, and withdraw it while they are not. Returns whether anything
 * changed; *reason is the suspend reason the change implies.
 */
static bool wake_irq_apply_locked(wake_source *source, enum suspend_reason *reason)
{
	bool irq = source->registered && source->irq_wanted &&
		suspend_wake_irq_enabled();
	bool armed = irq && source->arm_wanted;
	bool changed = false, lost = false;

	*reason = SUSPEND_NONE;
	if (source->armed != armed) {
		source->armed = armed;
		changed = true;
		if (armed)
			wake_armed_count++;
		else {
			wake_armed_count--;
			lost = true;
			*reason = SUSPEND_SOURCE_LOST;
		}
	}
	if (source->irq != irq) {
		source->irq = irq;
		changed = true;
		if (irq)
			wake_irq_count++;
		else {
			wake_irq_count--;
			lost = true;
			*reason = !wake_irq_count ? SUSPEND_SOURCE_LOST : SUSPEND_NONE;
		}
	}
	if (lost)
		wake_epoch_advance_locked();
	return changed;
}

void wake_irq_reevaluate(void)
{
	enum suspend_reason reason, lost = SUSPEND_NONE;
	uintn_t flags = spinlock_lock_irqsave(&wake_lock);

	for (unsigned i = 0; i < WAKE_SOURCE_LIMIT; i++) {
		if (wake_sources[i].registered &&
			wake_irq_apply_locked(&wake_sources[i], &reason) && reason)
			lost = reason;
	}
	/* Publish the new support state even when no source changed. */
	suspend_changed_locked(lost);
	spinlock_unlock_irqrestore(&wake_lock, flags);
}

void wake_source_set_irq(wake_source*source,bool available)
{
	enum suspend_reason reason;

	if (!source)
		return;
	uintn_t flags = spinlock_lock_irqsave(&wake_lock);
	if (source->registered && source->irq_wanted != available) {
		source->irq_wanted = available;
		if (!available)
			source->arm_wanted = false;
		if (wake_irq_apply_locked(source, &reason))
			suspend_changed_locked(reason);
	}
	spinlock_unlock_irqrestore(&wake_lock, flags);
}

void wake_source_arm_irq(wake_source*source,bool armed)
{
	enum suspend_reason reason;

	if (!source)
		return;
	uintn_t flags = spinlock_lock_irqsave(&wake_lock);
	if (source->registered && source->irq_wanted && source->arm_wanted != armed) {
		source->arm_wanted = armed;
		if (wake_irq_apply_locked(source, &reason))
			suspend_changed_locked(reason);
	}
	spinlock_unlock_irqrestore(&wake_lock, flags);
}

uint64_t wake_source_signal_irq(wake_source*source)
{
	if (!source)
		return 0;
	uint64_t event = 0;
	bool had_irq;
	uintn_t flags = spinlock_lock_irqsave(&wake_lock);
	/* The alarm is consumed even while its wake IRQ is withdrawn. */
	if (source->registered && source->irq_wanted && source->arm_wanted)
		source->arm_wanted = false;
	if (source->registered && source->irq && source->armed) {
		source->armed = false;
		wake_armed_count--;
		if (!wake_epoch_advance_locked()) {
			had_irq = !!source->irq_event;
			event = source->irq_event = wake_epoch_value;
			if (!had_irq)
				source->holds++;
			if (!source->active) {
				source->active = true;
				wake_active_value++;
			}
		}
		suspend_changed_locked(SUSPEND_RTC);
	}
	spinlock_unlock_irqrestore(&wake_lock, flags);
	return event;
}

void wake_source_finish_irq(wake_source*source,uint64_t event)
{
	if (!source || !event)
		return;
	uintn_t flags = spinlock_lock_irqsave(&wake_lock);
	if (source->registered && source->active && source->irq_event == event &&
		source->holds) {
		source->irq_event = 0;
		source->holds--;
		if (!source->holds) {
			source->active = false;
			wake_active_value--;
			suspend_changed_locked(SUSPEND_NONE);
		}
	}
	spinlock_unlock_irqrestore(&wake_lock, flags);
}

static int wake_lease_create(uint64_t owner, const char *tag,
	int64_t timeout_ms, wake_lease_id *out, bool reserve)
{
	wake_lease *lease = NULL;
	uint64_t now, deadline;
	unsigned owner_count = 0;
	bool expired;
	uintn_t flags;
	int result;

	if (!owner || !out || !wake_tag_valid(tag))
		return EINVAL;
	if (timeout_ms < (int64_t)WAKE_LEASE_MIN_MS ||
		timeout_ms > (int64_t)WAKE_LEASE_MAX_MS)
		return ERANGE;
	flags = spinlock_lock_irqsave(&wake_lock);
	now = wake_now();
	expired = wake_expire_due_locked(now);
	if (timeout_ms > UINT64_MAX - now) {
		spinlock_unlock_irqrestore(&wake_lock, flags);
		if (expired)
			wake_timer_reschedule();
		return ERANGE;
	}
	deadline = now + timeout_ms;
	if (wake_next_id > INT64_MAX) {
		spinlock_unlock_irqrestore(&wake_lock, flags);
		if (expired)
			wake_timer_reschedule();
		return EOVERFLOW;
	}
	for (unsigned i = 0; i < WAKE_LEASE_LIMIT; i++) {
		if (wake_leases[i].active || wake_leases[i].reserved) {
			if (wake_leases[i].owner == owner)
				owner_count++;
			continue;
		}
		if (!lease)
			lease = &wake_leases[i];
	}
	if (!lease) {
		spinlock_unlock_irqrestore(&wake_lock, flags);
		if (expired)
			wake_timer_reschedule();
		return ENOSPC;
	}
	if (owner_count >= WAKE_OWNER_LEASE_LIMIT) {
		spinlock_unlock_irqrestore(&wake_lock, flags);
		if (expired)
			wake_timer_reschedule();
		return EDQUOT;
	}
	result = reserve ? 0 : wake_epoch_advance_locked();
	if (result) {
		spinlock_unlock_irqrestore(&wake_lock, flags);
		if (expired)
			wake_timer_reschedule();
		return result;
	}
	memzero(lease, sizeof(*lease));
	lease->active = !reserve;
	lease->reserved = reserve;
	lease->id = wake_next_id++;
	lease->owner = owner;
	lease->deadline = deadline;
	lease->generation = 1;
	strlcpy(lease->tag, tag, sizeof(lease->tag));
	*out = lease->id;
	if (!reserve) {
		wake_leases_used++;
		wake_active_value++;
		wake_timer_sequence++;
		suspend_changed_locked(SUSPEND_HELD);
	}
	spinlock_unlock_irqrestore(&wake_lock, flags);
	if (!reserve || expired)
		wake_timer_reschedule();
	return 0;
}

int wake_lease_acquire(uint64_t owner, const char *tag,
	int64_t timeout_ms, wake_lease_id *out)
{
	return wake_lease_create(owner, tag, timeout_ms, out, false);
}

int wake_lease_reserve(uint64_t owner,const char*tag,int64_t timeout,wake_lease_id*out)
{
	return wake_lease_create(owner, tag, timeout, out, true);
}

int wake_lease_activate(uint64_t owner,wake_lease_id id)
{
	int result = ENOENT;
	uintn_t flags = spinlock_lock_irqsave(&wake_lock);
	for (unsigned i = 0; i < WAKE_LEASE_LIMIT; i++) {
		wake_lease *lease = &wake_leases[i];
		if (!lease->reserved || lease->id != id || lease->owner != owner)
			continue;
		lease->reserved = false;
		result = lease->deadline <= wake_now() ? ETIMEDOUT : wake_epoch_advance_locked();
		if (!result) {
			lease->active = true;
			wake_leases_used++;
			wake_active_value++;
			wake_timer_sequence++;
			suspend_changed_locked(SUSPEND_HELD);
		}
		break;
	}
	spinlock_unlock_irqrestore(&wake_lock, flags);
	if (!result)
		wake_timer_reschedule();
	return result;
}

bool wake_lease_exists(uint64_t owner,wake_lease_id id)
{
	bool exists = false;
	uintn_t flags = spinlock_lock_irqsave(&wake_lock);
	const uint64_t now = wake_now();
	for (unsigned i = 0; i < WAKE_LEASE_LIMIT; i++) {
		wake_lease *lease = &wake_leases[i];
		if (lease->owner == owner && lease->id == id && lease->active && lease->deadline > now) {
			exists = true;
			break;
		}
	}
	spinlock_unlock_irqrestore(&wake_lock, flags);
	return exists;
}

int wake_lease_release(uint64_t owner, wake_lease_id id)
{
	uintn_t flags;

	if (!owner || !id)
		return ENOENT;
	flags = spinlock_lock_irqsave(&wake_lock);
	for (unsigned i = 0; i < WAKE_LEASE_LIMIT; i++) {
		wake_lease *lease = &wake_leases[i];
		if ((!lease->active && !lease->reserved) || lease->id != id)
			continue;
		if (lease->owner != owner) {
			spinlock_unlock_irqrestore(&wake_lock, flags);
			return ENOENT;
		}
		if (lease->reserved) {
			lease->reserved = false;
			spinlock_unlock_irqrestore(&wake_lock, flags);
			return 0;
		}
		if (lease->deadline <= wake_now()) {
			spinlock_unlock_irqrestore(&wake_lock, flags);
			return ENOENT;
		}
		lease->active = false;
		lease->generation++;
		wake_leases_used--;
		wake_active_value--;
		wake_timer_sequence++;
		suspend_changed_locked(SUSPEND_NONE);
		spinlock_unlock_irqrestore(&wake_lock, flags);
		wake_timer_reschedule();
		return 0;
	}
	spinlock_unlock_irqrestore(&wake_lock, flags);
	return ENOENT;
}

int wake_lease_owner_gone(uint64_t owner)
{
	unsigned released = 0;
	uintn_t flags;

	if (!owner)
		return EINVAL;
	flags = spinlock_lock_irqsave(&wake_lock);
	for (unsigned i = 0; i < WAKE_LEASE_LIMIT; i++) {
		wake_lease *lease = &wake_leases[i];
		if (!lease->active || lease->owner != owner)
			continue;
		lease->active = false;
		lease->generation++;
		wake_leases_used--;
		wake_active_value--;
		released++;
	}
	if (released) {
		wake_timer_sequence++;
		suspend_changed_locked(SUSPEND_NONE);
	}
	spinlock_unlock_irqrestore(&wake_lock, flags);
	if (released)
		wake_timer_reschedule();
	return (int)released;
}

uint64_t wake_active_count(void)
{
	uint64_t value;
	bool expired;
	uintn_t flags = spinlock_lock_irqsave(&wake_lock);
	expired = wake_expire_due_locked(wake_now());
	value = wake_active_value;
	spinlock_unlock_irqrestore(&wake_lock, flags);
	if (expired)
		wake_timer_reschedule();
	return value;
}

uint64_t wake_epoch(void)
{
	uint64_t value;
	bool expired;
	uintn_t flags = spinlock_lock_irqsave(&wake_lock);
	expired = wake_expire_due_locked(wake_now());
	value = wake_epoch_value;
	spinlock_unlock_irqrestore(&wake_lock, flags);
	if (expired)
		wake_timer_reschedule();
	return value;
}

size_t wake_source_count(void)
{
	size_t value;
	bool expired;
	uintn_t flags = spinlock_lock_irqsave(&wake_lock);
	expired = wake_expire_due_locked(wake_now());
	value = wake_sources_used;
	spinlock_unlock_irqrestore(&wake_lock, flags);
	if (expired)
		wake_timer_reschedule();
	return value;
}

size_t wake_lease_count(void)
{
	size_t value;
	bool expired;
	uintn_t flags = spinlock_lock_irqsave(&wake_lock);
	expired = wake_expire_due_locked(wake_now());
	value = wake_leases_used;
	spinlock_unlock_irqrestore(&wake_lock, flags);
	if (expired)
		wake_timer_reschedule();
	return value;
}

#if defined(CONFIG_SELFTEST)
void wake_test_clock_set(uint64_t now)
{
	__atomic_store_n(&wake_test_clock_value, now, __ATOMIC_RELEASE);
	__atomic_store_n(&wake_test_clock_enabled, true, __ATOMIC_RELEASE);
}

void wake_test_clock_clear(void)
{
	__atomic_store_n(&wake_test_clock_enabled, false, __ATOMIC_RELEASE);
}

void wake_test_timer_fire(uint64_t now)
{
	uint64_t token;
	uintn_t flags = spinlock_lock_irqsave(&wake_lock);
	token = wake_timer_sequence;
	spinlock_unlock_irqrestore(&wake_lock, flags);
	wake_expire_at(now, token);
}

void wake_test_timer_fire_stale(uint64_t now, uint64_t token)
{
	wake_expire_at(now, token);
}

uint64_t wake_test_timer_token(void)
{
	uint64_t token;
	uintn_t flags = spinlock_lock_irqsave(&wake_lock);
	token = wake_timer_active ? wake_timer_active->token : wake_timer_sequence;
	spinlock_unlock_irqrestore(&wake_lock, flags);
	return token;
}

uint64_t wake_test_timer_due(void)
{
	uint64_t due;
	uintn_t flags=spinlock_lock_irqsave(&wake_lock);
	due=wake_timer_active ? wake_timer_active->timer.due : UINT64_MAX;
	spinlock_unlock_irqrestore(&wake_lock,flags);
	return due;
}

bool wake_test_timer_armed(void)
{
	bool armed;
	uintn_t flags=spinlock_lock_irqsave(&wake_lock);
	armed=wake_timer_active&&wake_timer_active->timer.armed;
	spinlock_unlock_irqrestore(&wake_lock,flags);
	return armed;
}

void wake_test_timer_set_running(bool running)
{
	uintn_t flags=spinlock_lock_irqsave(&wake_lock);
	if (running) {
		if (wake_timer_active)
			wake_timer_active->running=true;
	} else {
		for (unsigned i=0;i<WAKE_TIMER_SLOTS;i++)
			wake_timer_slots[i].running=false;
	}
	spinlock_unlock_irqrestore(&wake_lock,flags);
}

void wake_test_set_timer_reschedule_hook(void(*hook)(void))
{
	wake_test_timer_reschedule_hook=hook;
}

void wake_test_set_relax_hook(void(*hook)(wake_source*))
{
	wake_test_relax_hook=hook;
}
#endif
