/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_WATCHDOG_H
#define _KERNEL_WATCHDOG_H
#include<defines.h>
#include<assert.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<errno.h>
#include<limits.h>
#include<kernel/core/device-handoff.h>
#include<kernel/core/reboot.h>
#include<kernel/task/sync.h>

typedef struct device device;
typedef struct task task;
typedef struct watchdog_device watchdog_device;
typedef struct watchdog_ops watchdog_ops;
typedef struct watchdog_pretimeout watchdog_pretimeout;

struct watchdog_pretimeout{
	int(*dump)(void*data);
	void*data;
	watchdog_pretimeout*next;
};

/* Set before registering when the hardware already counts, as the firmware may leave it. */
#define WDOG_ACTIVE BIT(0)
#define WDOG_NO_WAY_OUT BIT(1)

typedef enum watchdog_reboot_operation{
	WDOG_REBOOT_STOP,
	WDOG_REBOOT_KEEP,
	WDOG_REBOOT_RESTART,
}watchdog_reboot_operation;

extern watchdog_reboot_operation watchdog_reboot_action(kern_reboot_mode mode,bool final,unsigned flags);

struct watchdog_ops{
	int(*start)(watchdog_device*wd);
	int(*stop)(watchdog_device*wd);
	int(*ping)(watchdog_device*wd);
	int(*set_timeout)(watchdog_device*wd,uint32_t seconds);
	int(*get_timeleft)(watchdog_device*wd,uint32_t*seconds);
};
struct watchdog_device{
	const char*name;
	device*dev;
	const watchdog_ops*ops;
	uint32_t timeout;
	uint32_t min_timeout;
	uint32_t max_timeout;
	uint32_t options;
	mutex lock;
	watchdog_device*next;
	task*supervisor;
	device_handoff_participant handoff;
	bool supervisor_stop;
	bool supervisor_exited;
	bool registered;
	bool running;
	bool handoff_registered;
};

extern int watchdog_register(watchdog_device*wd);
#ifdef CONFIG_SELFTEST
/* Runs before watchdog_register() returns, to order the caller after the supervisor. */
extern void(*watchdog_test_registered)(watchdog_device*wd);
/* Stands in for the start that takes a running watchdog over. */
extern int(*watchdog_test_start)(watchdog_device*wd);
#endif
extern int watchdog_unregister(watchdog_device*wd);
extern watchdog_device*watchdog_get(const char*name);
extern int watchdog_start(watchdog_device*wd);
extern int watchdog_stop(watchdog_device*wd);
extern int watchdog_ping(watchdog_device*wd);
extern int watchdog_set_timeout(watchdog_device*wd,uint32_t seconds);
extern int watchdog_get_timeleft(watchdog_device*wd,uint32_t*seconds);
/* notify queues worker delivery; callbacks return errno.
 * Registry changes return EBUSY while delivery owns the entries. */
extern int watchdog_pretimeout_register(watchdog_pretimeout*entry);
extern int watchdog_pretimeout_unregister(watchdog_pretimeout*entry);
extern int watchdog_pretimeout_notify(void);
/* Gunyah hypervisor watchdog behind SMCCC; ENODEV when the hypervisor lacks it. */
extern int gunyah_watchdog_register(device*dev);
#ifdef CONFIG_WATCHDOG_QCOM
extern int gunyah_watchdog_early_arm(const void*tree);
#else
static inline int gunyah_watchdog_early_arm(const void*tree){
	(void)tree;
	return ENODEV;
}
#endif

#endif
