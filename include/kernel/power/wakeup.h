/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_POWER_WAKEUP_H
#define _KERNEL_POWER_WAKEUP_H

#include <defines.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct wake_source wake_source;
typedef uint64_t wake_lease_id;

#define WAKE_SOURCE_LIMIT 16U
#define WAKE_LEASE_LIMIT 128U
#define WAKE_OWNER_LEASE_LIMIT 32U
#define WAKE_TAG_MAX 32U
#define WAKE_LEASE_MIN_MS 1U
#define WAKE_LEASE_MAX_MS 300000U

/* A source represents one coalesced unit of driver work. */
extern int wake_source_register(const char *name, wake_source **out);
extern int wake_source_unregister(wake_source *source);
extern int wake_source_hold(wake_source *source);
extern int wake_source_event(wake_source *source);
extern int wake_source_relax(wake_source *source);

/* Bus integration must use kernel-stamped (bus instance,euid), never caller owner. */
extern int wake_lease_acquire(uint64_t owner, const char *tag,
	int64_t timeout_ms, wake_lease_id *out);
extern int wake_lease_release(uint64_t owner, wake_lease_id id);
extern int wake_lease_owner_gone(uint64_t owner);

extern uint64_t wake_active_count(void);
extern uint64_t wake_epoch(void);
extern size_t wake_source_count(void);
extern size_t wake_lease_count(void);

#if defined(CONFIG_SELFTEST)
/* Deterministic hooks used only by the kernel selftest. */
extern void wake_test_clock_set(uint64_t now);
extern void wake_test_clock_clear(void);
extern void wake_test_timer_fire(uint64_t now);
extern void wake_test_timer_fire_stale(uint64_t now, uint64_t token);
extern uint64_t wake_test_timer_token(void);
extern uint64_t wake_test_timer_due(void);
extern bool wake_test_timer_armed(void);
extern void wake_test_timer_set_running(bool running);
extern void wake_test_set_timer_reschedule_hook(void(*hook)(void));
extern void wake_test_set_relax_hook(void(*hook)(wake_source*));
#endif

#endif
