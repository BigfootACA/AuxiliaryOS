/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _POWER_SUSPEND_PRIVATE_H
#define _POWER_SUSPEND_PRIVATE_H

#include<kernel/core/spinlock.h>
#include<kernel/power/suspend.h>
#include<kernel/task/handoff.h>

enum suspend_phase{SUSPEND_AWAKE,SUSPEND_PREPARING,SUSPEND_IDLE,SUSPEND_RESUMING};
enum suspend_reason{
	SUSPEND_NONE,SUSPEND_RTC,SUSPEND_HELD,SUSPEND_DISABLED,SUSPEND_CONFLICT,
	SUSPEND_SOURCE_LOST,SUSPEND_FREEZE_TIMEOUT,SUSPEND_SAFETY_TIMEOUT,SUSPEND_ERROR,
};

typedef struct suspend_status{
	uint64_t seq,active,cycle,entries,resumes,aborts,rtc_events,idle_ms;
	bool supported,autosleep,entered;
	enum suspend_phase phase;
	enum suspend_reason reason;
	int error;
}suspend_status;

extern spinlock wake_lock;
extern uint64_t wake_active_locked(void);
extern uint64_t wake_epoch_value;
extern unsigned wake_irq_count,wake_armed_count;
extern void suspend_changed_locked(enum suspend_reason reason);
extern void suspend_get_status(suspend_status*out);
extern int suspend_start(uint64_t owner,const bool*gone);
extern void suspend_stop(uint64_t owner);
extern void suspend_disconnect(uint64_t owner,bool*gone);
extern int suspend_bus_init(void);
extern void suspend_bus_publish(const suspend_status*s,bool completed);
extern void suspend_bus_reap(void);

extern int wake_lease_reserve(uint64_t owner,const char*tag,int64_t timeout,wake_lease_id*out);
extern int wake_lease_activate(uint64_t owner,wake_lease_id id);
extern bool wake_lease_exists(uint64_t owner,wake_lease_id id);

#ifdef CONFIG_SELFTEST
extern void suspend_test_hooks(void(*prepared)(void),void(*sample)(sched_handoff*,bool));
extern unsigned suspend_test_inhibitors(void);
#endif

#endif
