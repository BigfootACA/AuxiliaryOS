/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_GUNYAH_WDT_INTERNAL_H
#define KERNEL_GUNYAH_WDT_INTERNAL_H
#include<kernel/soc/watchdog.h>

typedef enum gunyah_watchdog_effective_state{
	GUNYAH_WATCHDOG_STATE_UNKNOWN,
	GUNYAH_WATCHDOG_STATE_DISABLED,
	GUNYAH_WATCHDOG_STATE_ENABLED,
}gunyah_watchdog_effective_state;

typedef int(*gunyah_watchdog_invoke)(uint32_t func,uint32_t arg1,uint32_t arg2);
extern int gunyah_watchdog_start_service(watchdog_device*wd,
	gunyah_watchdog_invoke invoke,gunyah_watchdog_effective_state*state);

#endif
