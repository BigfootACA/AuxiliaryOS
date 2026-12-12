/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "wakeup-selftest"
#include <defines.h>
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <kernel/core/log.h>
#include <kernel/power/wakeup.h>
#include <kernel/task/task-api.h>
#include <kernel/tests/selftest.h>
#include <kernel/time/timer.h>

static unsigned passed;
static unsigned failed;
static wake_lease_id timer_race_id;
static wake_lease_id timer_arm_keep;
static wake_lease_id timer_arm_new;
static bool timer_arm_race_active;
static wake_source*relax_race_source;

static bool check(bool condition, const char *message)
{
	if (condition)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", message);
	}
	return condition;
}

static void clear_clock(void)
{
	wake_test_clock_clear();
	/* No lease is allowed to escape a case. */
	check(!wake_lease_count(), "case cleanup leaves no leases");
	check(!wake_active_count(), "case cleanup leaves no active wake");
}

static void test_invalid_requests(void)
{
	wake_lease_id id = 0;
	char long_tag[WAKE_TAG_MAX + 2U];

	memset(long_tag, 'a', sizeof(long_tag));
	long_tag[sizeof(long_tag) - 1U] = 0;
	wake_test_clock_set(1000);
	check(wake_lease_acquire(0, "bad-owner", 1, &id) == EINVAL,
		"zero owner is rejected");
	check(wake_lease_acquire(1, "", 1, &id) == EINVAL,
		"empty tag is rejected");
	check(wake_lease_acquire(1, "bad/tag", 1, &id) == EINVAL,
		"tag punctuation outside the contract is rejected");
	check(wake_lease_acquire(1, long_tag, 1, &id) == EINVAL,
		"an overlong tag is rejected");
	check(wake_lease_acquire(1, "valid", 0, &id) == ERANGE,
		"zero timeout is rejected");
	check(wake_lease_acquire(1, "valid", -1, &id) == ERANGE,
		"negative timeout is rejected");
	check(wake_lease_acquire(1, "valid", WAKE_LEASE_MAX_MS + 1U, &id) == ERANGE,
		"timeout over the bound is rejected");
	wake_test_clock_set(UINT64_MAX - 1U);
	check(wake_lease_acquire(1, "valid", 2, &id) == ERANGE,
		"deadline addition overflow is rejected");
	clear_clock();
}

static void test_lazy_expiry(void)
{
	wake_lease_id ids[WAKE_LEASE_LIMIT];
	wake_lease_id id;

	wake_test_clock_set(4000);
	for (unsigned i = 0; i < WAKE_OWNER_LEASE_LIMIT; i++)
		check(!wake_lease_acquire(401, "owner-expiry", 10, &ids[i]),
			"owner quota fills before lazy expiry");
	wake_test_clock_set(4011);
	check(!wake_lease_acquire(401, "owner-reuse", 10, &id),
		"acquire sweeps an expired owner quota");
	check(wake_lease_count() == 1 && wake_active_count() == 1,
		"expired owner leases are gone before counting");
	check(!wake_lease_release(401, id),
		"new lease after owner expiry is released");

	wake_test_clock_set(5000);
	for (unsigned i = 0; i < WAKE_LEASE_LIMIT; i++)
		check(!wake_lease_acquire(500 + i, "global-expiry", 10, &ids[i]),
			"global quota fills before lazy expiry");
	wake_test_clock_set(5011);
	check(!wake_lease_count() && !wake_active_count(),
		"expired global leases are gone before counting");
	check(!wake_lease_acquire(999, "global-reuse", 10, &id),
		"acquire reuses the expired global quota");
	check(!wake_lease_release(999, id),
		"new lease after global expiry is released");
	clear_clock();
}

static void test_same_tag_and_expiry(void)
{
	wake_lease_id first, second;
	uint64_t stale_token;

	wake_test_clock_set(1000);
	check(!wake_lease_acquire(7, "worker", 50, &first),
		"first lease is acquired");
	check(!wake_lease_acquire(7, "worker", 50, &second),
		"same tag acquires an independent lease");
	check(first != second && wake_lease_count() == 2 && wake_active_count() == 2,
		"same-tag leases have distinct ids and active accounting");
	check(!wake_lease_release(7, first) && wake_active_count() == 1,
		"releasing one lease leaves the other active");
	check(wake_lease_release(8, second) == ENOENT && wake_active_count() == 1,
		"another owner cannot release a lease");
	check(!wake_lease_release(7, second) && !wake_active_count(),
		"the final release reaches zero");
	check(wake_lease_release(7, second) == ENOENT,
		"double release is rejected without underflow");
	check(!wake_lease_acquire(7, "old", 10, &first),
		"lease for stale timer fixture is acquired");
	stale_token = wake_test_timer_token();
	check(!wake_lease_release(7, first), "stale timer fixture is released");
	wake_test_clock_set(1005);
	check(!wake_lease_acquire(7, "new", 10, &second),
		"slot is reused for a new lease");
	wake_test_timer_fire_stale(1010, stale_token);
	check(wake_lease_count() == 1 && wake_active_count() == 1,
		"an old deadline cannot retire a reused lease");
	wake_test_timer_fire(1015);
	check(!wake_lease_count() && !wake_active_count(),
		"the current deadline retires the current lease");
	clear_clock();
}

static void timer_reschedule_race_hook(void)
{
	if (!timer_race_id)
		check(!wake_lease_acquire(77, "timer-new", WAKE_LEASE_MAX_MS,
			&timer_race_id),
			"a new lease reuses a slot during timer replacement");
}

static void test_timer_reschedule_race(void)
{
	wake_lease_id old=0;

	wake_test_clock_clear();
	timer_race_id=0;
	check(!wake_lease_acquire(77, "timer-old", WAKE_LEASE_MAX_MS, &old),
		"the timer race starts with an armed lease");
	wake_test_set_timer_reschedule_hook(timer_reschedule_race_hook);
	check(!wake_lease_release(77, old),
		"releasing the last lease enters timer replacement");
	wake_test_set_timer_reschedule_hook(NULL);
	check(timer_race_id && wake_test_timer_armed(),
		"a stale disarm cannot cancel the replacement timer");
	check(!wake_lease_release(77, timer_race_id),
		"the replacement lease is released");
	timer_race_id=0;
	clear_clock();
}

static void timer_arm_race_hook(void)
{
	if (timer_arm_race_active)
		return;
	timer_arm_race_active=true;
	wake_test_set_timer_reschedule_hook(NULL);
	check(!wake_lease_release(78, timer_arm_keep),
		"the timer arm race releases the pending lease");
	check(!wake_lease_acquire(78, "timer-arm-new", 10000, &timer_arm_new),
		"the timer arm race installs a replacement lease");
	wake_test_timer_set_running(false);
}

static void test_timer_arm_race(void)
{
	wake_lease_id old=0;
	uint64_t now, due;

	wake_test_clock_clear();
	timer_arm_keep=timer_arm_new=0;
	timer_arm_race_active=false;
	check(!wake_lease_acquire(78, "timer-arm-old", 10000, &old),
		"the timer arm race starts with an old lease");
	check(!wake_lease_acquire(78, "timer-arm-keep", WAKE_LEASE_MAX_MS,
		&timer_arm_keep),
		"the timer arm race keeps a later lease active");
	wake_test_timer_set_running(true);
	wake_test_set_timer_reschedule_hook(timer_arm_race_hook);
	check(!wake_lease_release(78, old),
		"the timer arm race enters replacement before arming");
	wake_test_set_timer_reschedule_hook(NULL);
	now=timer_read_milliseconds();
	due=wake_test_timer_due();
	check(timer_arm_new&&due>=now&&due-now<1000,
		"a stale timer arm cannot overwrite the replacement deadline");
	check(!wake_lease_release(78, timer_arm_new),
		"the timer arm replacement lease is released");
	timer_arm_keep=timer_arm_new=0;
	clear_clock();
}

static void test_source_batches(void)
{
	wake_source *source = NULL;
	uint64_t epoch;

	check(!wake_source_register("rtc0", &source) && source,
		"a bounded source is registered");
	check(!wake_source_hold(source) && wake_active_count() == 1,
		"a driver work batch holds the source");
	check(wake_source_hold(source) == EALREADY,
		"a duplicate driver hold is rejected");
	check(!wake_source_relax(source) && !wake_active_count(),
		"the driver work batch relaxes");
	epoch = wake_epoch();
	check(!wake_source_event(source) && wake_active_count() == 1 &&
		wake_epoch() == epoch + 1U,
		"the first source event holds one active batch");
	check(!wake_source_event(source) && wake_active_count() == 1 &&
		wake_epoch() == epoch + 2U,
		"a repeated IRQ advances epoch without double counting active work");
	check(!wake_source_relax(source) && wake_active_count() == 1,
		"one relax leaves the repeated event hold active");
	check(!wake_source_relax(source) && !wake_active_count(),
		"source work relaxes after every event");
	check(wake_source_relax(source) == EALREADY,
		"double source relax is rejected");
	check(!wake_source_unregister(source) && !wake_source_count(),
		"source unregister releases its slot");
	check(wake_source_event(source) == ENOENT,
		"events after unregister are rejected");
}

static void relax_event_race_hook(wake_source*source)
{
	check(source==relax_race_source&&!wake_source_event(source),
		"a second event arrives during the first relax");
}

static void test_source_relax_race(void)
{
	wake_source*source=NULL;

	check(!wake_source_register("relax-race",&source),
		"relax race source is registered");
	check(!wake_source_hold(source),"relax race starts with one hold");
	relax_race_source=source;
	wake_test_set_relax_hook(relax_event_race_hook);
	check(!wake_source_relax(source),
		"the first relax completes after the second event");
	wake_test_set_relax_hook(NULL);
	relax_race_source=NULL;
	check(wake_active_count()==1,
		"a late relax cannot drop the second event hold");
	check(!wake_source_relax(source)&&!wake_active_count(),
		"the second event hold is eventually relaxed");
	check(!wake_source_unregister(source),"relax race source is unregistered");
}

typedef enum race_kind {
	RACE_RELEASE,
	RACE_OWNER_GONE,
	RACE_EXPIRE,
} race_kind;

typedef struct race_worker {
	race_kind kind;
	wake_lease_id id;
	volatile bool started;
	volatile bool go;
	int result;
} race_worker;

static int race_worker_main(void *argument)
{
	race_worker *worker = argument;

	__atomic_store_n(&worker->started, true, __ATOMIC_RELEASE);
	while (!__atomic_load_n(&worker->go, __ATOMIC_ACQUIRE))
		task_yield();
	switch (worker->kind) {
	case RACE_RELEASE:
		worker->result = wake_lease_release(11, worker->id);
		break;
	case RACE_OWNER_GONE:
		worker->result = wake_lease_owner_gone(11);
		break;
	case RACE_EXPIRE:
		wake_test_timer_fire(2020);
		worker->result = 0;
		break;
	}
	return 0;
}

static void test_release_expire_owner_race(void)
{
	race_worker workers[3] = {
		{ .kind = RACE_RELEASE },
		{ .kind = RACE_OWNER_GONE },
		{ .kind = RACE_EXPIRE },
	};
	task * tasks[ARRAY_SIZE(workers)] = { 0 };
	wake_lease_id id;

	wake_test_clock_set(2000);
	check(!wake_lease_acquire(11, "race", 20, &id),
		"race lease is acquired");
	for (size_t i = 0; i < ARRAY_SIZE(workers); i++) {
		workers[i].id = id;
		tasks[i] = task_create_kernel_ex("wake-race", race_worker_main,
			&workers[i], TASK_PRIORITY_DEFAULT, false);
		check(tasks[i] && !task_start(tasks[i]), "race worker starts");
	}
	for (size_t i = 0; i < ARRAY_SIZE(workers); i++)
		selftest_wait_while(!__atomic_load_n(&workers[i].started,
			__ATOMIC_ACQUIRE))
			task_yield();
	wake_test_clock_set(2020);
	for (size_t i = 0; i < ARRAY_SIZE(workers); i++)
		__atomic_store_n(&workers[i].go, true, __ATOMIC_RELEASE);
	for (size_t i = 0; i < ARRAY_SIZE(workers); i++) {
		if (tasks[i])
			selftest_task_join(tasks[i], NULL);
	}
	check(!wake_lease_count() && !wake_active_count(),
		"release, expiry and owner-gone retire one lease exactly once");
	check(workers[1].result == 0 || workers[1].result == 1,
		"owner-gone reports at most one reclamation");
	clear_clock();
}

static void test_limits(void)
{
	wake_source *sources[WAKE_SOURCE_LIMIT] = { 0 };
	wake_lease_id ids[WAKE_LEASE_LIMIT];
	wake_source *extra_source = NULL;
	wake_lease_id id;
	char name[WAKE_TAG_MAX + 1U];

	for (unsigned i = 0; i < WAKE_SOURCE_LIMIT; i++) {
		snprintf(name, sizeof(name), "s%u", i);
		check(!wake_source_register(name, &sources[i]),
			"source table accepts its final configured slot");
	}
	check(wake_source_register("overflow", &extra_source) == ENOSPC,
		"source table rejects slot N+1");
	for (unsigned i = 0; i < WAKE_SOURCE_LIMIT; i++)
		check(!wake_source_unregister(sources[i]), "source slot is returned");

	wake_test_clock_set(3000);
	for (unsigned i = 0; i < WAKE_LEASE_LIMIT; i++)
		check(!wake_lease_acquire(i + 1U, "limit", 100, &ids[i]),
			"lease table accepts its final configured slot");
	check(wake_lease_acquire(WAKE_LEASE_LIMIT + 1U, "overflow", 100, &id) == ENOSPC,
		"lease table rejects slot N+1");
	for (unsigned i = 0; i < WAKE_LEASE_LIMIT; i++)
		check(wake_lease_owner_gone(i + 1U) == 1,
			"lease slot is returned");

	for (unsigned i = 0; i < WAKE_OWNER_LEASE_LIMIT; i++)
		check(!wake_lease_acquire(99, "owner-limit", 100, &ids[0]),
			"one owner accepts its configured lease quota");
	check(wake_lease_acquire(99, "owner-overflow", 100, &id) == EDQUOT,
		"one owner rejects quota N+1");
	check(wake_lease_owner_gone(99) == WAKE_OWNER_LEASE_LIMIT,
		"owner cleanup returns every lease");
	clear_clock();
}

static int wakeup_selftest(void)
{
	passed = failed = 0;
	test_invalid_requests();
	test_same_tag_and_expiry();
	test_timer_reschedule_race();
	test_timer_arm_race();
	test_lazy_expiry();
	test_source_batches();
	test_source_relax_race();
	test_release_expire_owner_race();
	test_limits();
	log_info("wakeup self test done: %u passed, %u failed", passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(wakeup, "wakeup", "bounded wake source and lease core",
	wakeup_selftest, SELFTEST_DEFAULT);
