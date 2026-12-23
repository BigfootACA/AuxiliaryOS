// SPDX-License-Identifier: LGPL-3.0-or-later
/*
 * adb root and adb unroot
 *
 * Every program adbd starts for a root session is in the control group
 * ADB_ROOT_CGROUP, and so is whatever it forks, in any process group or
 * session and after the stream is gone. Unroot ends the root sessions of
 * every transport and the whole group, with the groups below it. A program is
 * out of its reach only where root moved it to a group elsewhere or had a
 * service manager start it; a shell session, with what su runs in it, never
 * is in the group. A root program that cannot join the group does not start.
 */
#define TAG "usb-adb"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <kernel/core/log.h>
#include <kernel/task/wait-event.h>
#include <kernel/time/timer.h>
#include "adb.h"

/* Before the tx_lock of a transport. */
static spinlock adb_states_lock = spinlock_initiator;
static adb_state *adb_states;
/* Woken when a root session ends and when adb_root_busy is let go of. */
static wait_queue adb_root_wait = wait_queue_initiator("adbd-root");
/* Held by the one adb root or adb unroot that runs. */
static bool adb_root_busy;
/* Counts each unroot when it begins and when it ends. */
static uint64_t adb_unroots;
static mutex adb_root_group_lock = mutex_initiator("adbd-root-group");
static cgroup *adb_root_group;

void adb_state_register(adb_state *state)
{
	uintn_t flags = spinlock_lock_irqsave(&adb_states_lock);

	state->next = adb_states;
	adb_states = state;
	spinlock_unlock_irqrestore(&adb_states_lock, flags);
}

void adb_state_unregister(adb_state *state)
{
	uintn_t flags = spinlock_lock_irqsave(&adb_states_lock);

	for (adb_state **link = &adb_states; *link; link = &(*link)->next) {
		if (*link != state)
			continue;
		*link = state->next;
		state->next = NULL;
		break;
	}
	spinlock_unlock_irqrestore(&adb_states_lock, flags);
}

void adb_root_session_ended(void)
{
	wait_queue_wake_all(&adb_root_wait);
}

int adb_root_group_join(task *child, cgroup_forked *seen)
{
	int r;

	(void)mutex_lock_uninterruptible(&adb_root_group_lock);
	for (;;) {
		if (!adb_root_group) {
			r = cgroup_mkdir(&cgroup_root, ADB_ROOT_CGROUP,
					 &adb_root_group, NULL);
			if (r)
				break;
		}
		r = cgroup_task_fork_into(child, adb_root_group, seen);
		if (r != ENOENT)
			break;
		/* Removed while it was empty. */
		cgroup_put(adb_root_group);
		adb_root_group = NULL;
	}
	mutex_unlock(&adb_root_group_lock);
	if (r)
		log_error("cannot place a root program in its control group: %s",
			  strerror(r));
	return r;
}

cgroup *adb_root_group_get(void)
{
	cgroup *cg;

	(void)mutex_lock_uninterruptible(&adb_root_group_lock);
	cg = cgroup_get(adb_root_group);
	mutex_unlock(&adb_root_group_lock);
	return cg;
}

/* Leave root mode on every transport and tell its root sessions to end. */
static void adb_root_sessions_stop(void)
{
	uintn_t flags = spinlock_lock_irqsave(&adb_states_lock);

	for (adb_state *state = adb_states; state; state = state->next) {
		uintn_t state_flags = spinlock_lock_irqsave(&state->tx_lock);

		state->root = false;
		for (unsigned int i = 0; i < ADB_MAX_SESSIONS; i++) {
			adb_session *s = &state->sessions[i];

			if (s->root && s->active && !s->finished)
				s->stopped_by_unroot = true;
		}
		spinlock_unlock_irqrestore(&state->tx_lock, state_flags);
		wait_queue_wake_all(&state->changed);
	}
	spinlock_unlock_irqrestore(&adb_states_lock, flags);
}

static unsigned int adb_root_sessions_left(void)
{
	uintn_t flags = spinlock_lock_irqsave(&adb_states_lock);
	unsigned int left = 0;

	for (adb_state *state = adb_states; state; state = state->next) {
		uintn_t state_flags = spinlock_lock_irqsave(&state->tx_lock);

		for (unsigned int i = 0; i < ADB_MAX_SESSIONS; i++) {
			const adb_session *s = &state->sessions[i];

			left += s->root && s->active && !s->finished;
		}
		spinlock_unlock_irqrestore(&state->tx_lock, state_flags);
	}
	spinlock_unlock_irqrestore(&adb_states_lock, flags);
	return left;
}

static uint64_t adb_root_time_left(uint64_t deadline)
{
	uint64_t now = timer_read_milliseconds();

	/* No time at all would wait for ever. */
	return now < deadline ? deadline - now : 1;
}

/*
 * A child joins the group before it looks for stopped_by_unroot, which is set
 * before the kill: it either sees the one or is reached by the other. A child
 * that is still loading its image takes no signal: its session kills it once
 * it does, and the second kill reaches what it forked until then. No session
 * is left to start another by that time. Waits in the worker of the unroot
 * session, which holds no lock.
 */
static int adb_root_end(uint64_t deadline)
{
	cgroup *cg;
	int r = 0, error;

	adb_root_sessions_stop();
	cg = adb_root_group_get();
	if (cg)
		r = cgroup_kill(cg, NULL);
	error = wait_event_timeout(&adb_root_wait, !adb_root_sessions_left(),
				   adb_root_time_left(deadline));
	if (!r)
		r = error;
	if (cg) {
		error = cgroup_kill(cg, NULL);
		if (!r)
			r = error;
		error = cgroup_wait_empty(cg, adb_root_time_left(deadline));
		if (!r)
			r = error;
	}
	cgroup_put(cg);
	return r;
}

static bool adb_root_claim(void)
{
	return !__atomic_exchange_n(&adb_root_busy, true, __ATOMIC_ACQ_REL);
}

#ifdef CONFIG_SELFTEST
bool adb_root_test_hold(bool hold)
{
	if (hold)
		return adb_root_claim();
	__atomic_store_n(&adb_root_busy, false, __ATOMIC_RELEASE);
	wait_queue_wake_all(&adb_root_wait);
	return true;
}
#endif

static int adb_account_check_locked(const adb_session *s)
{
	return adb_session_stopped_locked(s) || !s->state->connected ? ESHUTDOWN : 0;
}

int adb_account_service(adb_session *s, bool root)
{
	adb_state *state = s->state;
	uint64_t deadline = timer_read_milliseconds() + ADB_UNROOT_MS;
	uint64_t unroots = __atomic_load_n(&adb_unroots, __ATOMIC_ACQUIRE);
	const char *name = root ? "root" : "unroot";
	char reply[128];
	uintn_t flags;
	bool no_auth, claimed;
	int r;

	flags = spinlock_lock_irqsave(&state->tx_lock);
	r = adb_account_check_locked(s);
	no_auth = state->no_auth;
	spinlock_unlock_irqrestore(&state->tx_lock, flags);
	if (r)
		return r;
	if (no_auth) {
		snprintf(reply, sizeof(reply),
			 "adb %s requires an authenticated transport\n", name);
		return adb_stream_write(s, reply, strlen(reply));
	}
	/* Held until the reply is queued: no root mode comes back before it. */
	r = wait_event_timeout(&adb_root_wait, adb_root_claim(), ADB_UNROOT_MS);
	claimed = !r;
	if (!claimed) {
		/*
		 * Root mode ends even so. An adb root that is under way either
		 * finds the count changed or has set the mode this clears.
		 */
		if (!root) {
			__atomic_add_fetch(&adb_unroots, 1, __ATOMIC_ACQ_REL);
			(void)adb_root_end(deadline);
		}
		goto reply;
	}
	if (root) {
		flags = spinlock_lock_irqsave(&state->tx_lock);
		r = adb_account_check_locked(s);
		/* A request that waited for an unroot is as old as what it ended. */
		if (!r && unroots != adb_unroots)
			r = ECANCELED;
		if (!r)
			state->root = true;
		spinlock_unlock_irqrestore(&state->tx_lock, flags);
	} else {
		__atomic_add_fetch(&adb_unroots, 1, __ATOMIC_ACQ_REL);
		r = adb_root_end(deadline);
		__atomic_add_fetch(&adb_unroots, 1, __ATOMIC_ACQ_REL);
	}
reply:
	if (r) {
		if (r != ESHUTDOWN)
			log_error("adb %s failed: %s, %u root sessions left",
				  name, strerror(r), adb_root_sessions_left());
		snprintf(reply, sizeof(reply), "adb %s failed: %s%s\n", name,
			 strerror(r), root ? "" : "; root programs may still be running");
	} else {
		snprintf(reply, sizeof(reply), "adbd is running as %s\n",
			 root ? "root" : "shell");
	}
	r = adb_stream_submit(s, reply, strlen(reply));
	if (claimed) {
		__atomic_store_n(&adb_root_busy, false, __ATOMIC_RELEASE);
		wait_queue_wake_all(&adb_root_wait);
	}
	return r ? r : adb_stream_flush(s);
}
