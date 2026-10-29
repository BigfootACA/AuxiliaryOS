/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_GUNYAH_WDT_INTERNAL_H
#define KERNEL_GUNYAH_WDT_INTERNAL_H
#include<kernel/soc/watchdog.h>

typedef int(*gunyah_watchdog_invoke)(uint32_t func,uint32_t arg1,uint32_t arg2);
extern int gunyah_watchdog_start_service(watchdog_device*wd,gunyah_watchdog_invoke invoke);

#endif
