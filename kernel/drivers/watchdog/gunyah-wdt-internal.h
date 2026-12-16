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
typedef int(*gunyah_watchdog_smc)(uint32_t func,uint32_t arg1,uint32_t arg2,uint64_t*elapsed_ms);
extern int gunyah_watchdog_start_service(watchdog_device*wd,
	gunyah_watchdog_invoke invoke,gunyah_watchdog_effective_state*state);
extern int gunyah_watchdog_adopt(gunyah_watchdog_invoke invoke,bool disabled,bool*take_over);
extern bool gunyah_watchdog_dt_present(const void*tree);
extern gunyah_watchdog_smc gunyah_watchdog_set_smc(gunyah_watchdog_smc smc);
extern int gunyah_watchdog_early_arm_with(const void*tree,gunyah_watchdog_smc smc);
extern bool gunyah_watchdog_early_armed(void);
extern int gunyah_watchdog_early_hand_over(void);
extern void gunyah_watchdog_early_reset(void);
extern device_handoff_participant*gunyah_watchdog_early_handoff(void);
extern int gunyah_watchdog_early_handoff_register(void);

#endif
